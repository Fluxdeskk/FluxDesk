"""Directory sign-in against GLAuth and password rotation against OpenLDAP.

GLAuth and OpenLDAP serve LDAPS and StartTLS with the run's certificate.
OpenLDAP is an upstream build: the slapd that macOS ships passes simple binds
to Apple's password server, so no password bind succeeds there. For the
network failures, a TLS front on loopback relays to OpenLDAP's plain port and
drops the connection in the middle of a password change."""
import base64
import hashlib
import importlib.util
import io
import json
import os
import re
import secrets
import subprocess

from harness import LOOPBACK, TOOLS, Clock, Skip, TlsFront, free_port, tool

from team import directory

BASE = "dc=corp,dc=example"
GROUPS = {"svcaccts": 6000, "desk-support": 6001, "desk-all": 6002, "marketing": 6003, "rotation": 6004}
PASSWORDS = {"svc-flux": "service-account-secret", "ada": "ada-directory-secret", "bob": "bob-directory-secret",
             "eve": "eve-directory-secret", "dan": "dan-directory-secret", "carol": "carol-directory-secret"}
MAPPING = {f"ou=desk-support,ou=groups,{BASE}": {"role": "member", "team": "Support"},
           f"ou=desk-all,ou=groups,{BASE}": {"role": "viewer", "team": "Staff"}}
PASSWORD_MODIFY = b"1.3.6.1.4.1.4203.1.11.1"


def glauth_config(run, ports, groups_of, cert=None, key=None):
    cert, key = cert or run.authority.server, key or run.authority.server_key
    lines = ["[ldap]", "  enabled = true", f'  listen = "{LOOPBACK}:{ports["ldap"]}"', "  tls = true",
             f'  tlsCertPath = "{cert}"', f'  tlsKeyPath = "{key}"',
             "[ldaps]", "  enabled = true", f'  listen = "{LOOPBACK}:{ports["ldaps"]}"', f'  cert = "{cert}"',
             f'  key = "{key}"', "[backend]", '  datastore = "config"', f'  baseDN = "{BASE}"',
             "[behaviors]", "  IgnoreCapabilities = false", "  LimitFailedBinds = false", "[api]", "  enabled = false"]
    for number, (name, password) in enumerate(PASSWORDS.items()):
        lines += ["[[users]]", f'  name = "{name}"', f"  uidnumber = {5000 + number}",
                  f"  primarygroup = {GROUPS[groups_of[name]]}", f'  mail = "{name}@corp.example"',
                  f'  passsha256 = "{hashlib.sha256(password.encode()).hexdigest()}"']
        if name == "dan":
            lines.append("  disabled = true")
        if name == "svc-flux":
            lines += ["  [[users.capabilities]]", '    action = "search"', '    object = "*"']
    for name, number in GROUPS.items():
        lines += ["[[groups]]", f'  name = "{name}"', f"  gidnumber = {number}"]
    path = run.folder / "glauth.cfg"
    path.write_text("\n".join(lines) + "\n")
    return path


def post(ws, path, body, remote="127.0.0.1"):
    """A request to a workspace route, as the WSGI server would pass it."""
    data = json.dumps(body).encode()
    answer = []
    env = {"REQUEST_METHOD": "POST", "PATH_INFO": path, "CONTENT_TYPE": "application/json",
           "CONTENT_LENGTH": str(len(data)), "wsgi.input": io.BytesIO(data), "REMOTE_ADDR": remote}
    output = b"".join(ws.application(env, lambda status, headers: answer.append(int(status.split()[0]))))
    return answer[0], json.loads(output)


def slapd_binary():
    """An upstream slapd. Not /usr/libexec/slapd of macOS, whose simple binds always fail."""
    return tool("FLUX_INTEROP_SLAPD", TOOLS / "openldap" / "libexec" / "slapd", "/usr/sbin/slapd",
                "/usr/local/libexec/slapd", "/opt/homebrew/opt/openldap/libexec/slapd")


def schema_folder(slapd):
    places = [os.path.join(os.path.dirname(os.path.dirname(slapd)), "etc", "openldap", "schema"),
              "/etc/openldap/schema", "/etc/ldap/schema", "/usr/local/etc/openldap/schema"]
    return next((p for p in places if os.path.isfile(os.path.join(p, "inetorgperson.schema"))), None)


def check(run):
    binary = tool("FLUX_INTEROP_GLAUTH", TOOLS / "bin" / "glauth")
    if not binary:
        raise Skip("GLAuth is not built (go build -o build-tools/interop/bin/glauth . in glauth/v2)")
    if importlib.util.find_spec("ldap3") is None:
        raise Skip("ldap3 is missing")
    ports = {"ldap": free_port(), "ldaps": free_port()}
    groups_of = {"svc-flux": "svcaccts", "ada": "desk-support", "bob": "desk-all", "eve": "marketing",
                 "dan": "desk-support", "carol": "rotation"}
    glauth = run.server("glauth", [binary, "-c", glauth_config(run, ports, groups_of)], [ports["ldap"], ports["ldaps"]])
    version = subprocess.run([binary, "--version"], capture_output=True, text=True).stdout.split("\n")[0]
    run.step(f"{version} with LDAPS on {ports['ldaps']} and StartTLS on {ports['ldap']}")

    settings = {"FLUX_LDAP_URL": f"ldaps://{LOOPBACK}:{ports['ldaps']}", "FLUX_LDAP_CA": str(run.authority.ca),
                "FLUX_LDAP_BASE": BASE, "FLUX_LDAP_BIND_DN": f"cn=svc-flux,ou=svcaccts,{BASE}",
                "FLUX_LDAP_BIND_PASSWORD_ENV": "LDAP_SERVICE_PASSWORD", "LDAP_SERVICE_PASSWORD": PASSWORDS["svc-flux"],
                "FLUX_LDAP_GROUPS": json.dumps(MAPPING), "FLUX_LDAP_JIT": "1", "FLUX_LDAP_SYNC_MINUTES": "5"}

    run.step("the defaults objectClass=person and entryUUID find nobody in GLAuth, as its schema differs")
    ws = run.workspace(settings, path="defaults.sqlite")
    ws.initialize("Defaults", "Owner")
    run.assertEqual(post(ws, "/ldap/login", {"username": "ada", "password": PASSWORDS["ada"]})[0], 401)

    clock = Clock()
    glauth_settings = dict(settings, FLUX_LDAP_FILTER="(&(objectClass=posixAccount)(uid={username}))",
                           FLUX_LDAP_ID_ATTRIBUTE="uidNumber")
    ws = run.workspace(glauth_settings, clock)
    owner = ws.call(ws.initialize("Studio", "Owner"), "login", {})["session"]

    def sign_in(name, password=None, expected=200, workspace=None):
        status, answer = post(workspace or ws, "/ldap/login", {"username": name, "password": password or PASSWORDS[name]})
        run.assertEqual(status, expected, (name, answer))
        return (workspace or ws).call(answer["key"], "login", {})["session"] if status == 200 else answer["error"]

    def me(session, workspace=None):
        found = (workspace or ws).call(session, "directory", {})
        return next((m["name"], m["role"], m["team"]) for m in found["members"] if m["id"] == found["me"])

    run.step("LDAPS sign-in creates the account with the mapped role and group")
    ada = sign_in("ada")
    run.assertEqual(me(ada), ("ada", "member", "Support"))
    run.assertEqual(tuple(ws.db.execute("SELECT issuer, sub FROM identities").fetchone()),
                    (f"ldap:{LOOPBACK}", "5001"))

    run.step("wrong passwords, unknown names and unmapped groups are refused")
    for name, password in (("ada", "wrong-password"), ("nobody", "whatever"), ("eve", None)):
        run.assertEqual(sign_in(name, password, 401), "Directory sign-in failed. Check your username and password.")
    names = {m["name"] for m in ws.call(owner, "directory", {})["members"]}
    run.assertFalse({"eve", "nobody"} & names)

    run.step("GLAuth's disabled flag only sets accountStatus=inactive and still accepts the bind")
    # Only Active Directory's userAccountControl is read. With GLAuth, withdraw access through the groups.
    run.assertEqual(me(sign_in("dan")), ("dan", "member", "Support"))

    run.step("a local member linked with ldap-bind keeps its own role and group")
    local = ws.call(owner, "issue", dict(name="Bob Local", role="member", team="Audio", days=0))
    run.assertEqual(ws.call(owner, "ldap-bind", {"member": local["id"], "username": "bob"}), {"mapped": True})
    run.assertEqual(me(sign_in("bob")), ("Bob Local", "member", "Audio"))

    run.step("StartTLS on the plain LDAP port works the same way")
    start_tls = dict(glauth_settings, FLUX_LDAP_URL=f"ldap://{LOOPBACK}:{ports['ldap']}", FLUX_LDAP_STARTTLS="1")
    other = run.workspace(start_tls, clock, path="starttls.sqlite")
    other.initialize("StartTLS", "Owner")
    run.assertEqual(me(sign_in("ada", workspace=other), other), ("ada", "member", "Support"))

    run.step("the background check follows a group change in the directory and ends sign-ins without a mapping")
    groups_of["ada"] = "desk-all"
    glauth_config(run, ports, groups_of)
    glauth.restart()
    clock.offset += 400
    directory.tick(ws)
    run.assertEqual(me(ada), ("ada", "viewer", "Staff"))
    groups_of["ada"] = "marketing"
    glauth_config(run, ports, groups_of)
    glauth.restart()
    clock.offset += 400
    directory.tick(ws)
    with run.assertRaises(Exception):
        ws.call(ada, "directory", {})
    actions = [e["action"] for e in ws.call(owner, "audit", {})["events"]]
    run.assertIn("LDAP updated", actions)
    run.assertIn("directory access removed", actions)
    run.assertEqual(sign_in("ada", expected=401), "Directory sign-in failed. Check your username and password.")
    groups_of["ada"] = "desk-support"
    glauth_config(run, ports, groups_of)
    glauth.restart()
    run.assertEqual(me(sign_in("ada")), ("ada", "member", "Support"))

    run.step("IP addresses and DNS names are both verified against the certificate, on any Python version")
    by_name = run.workspace(dict(glauth_settings, FLUX_LDAP_URL=f"ldaps://localhost:{ports['ldaps']}"), clock,
                            path="by-name.sqlite")
    by_name.initialize("By name", "Owner")
    run.assertEqual(me(sign_in("ada", workspace=by_name), by_name), ("ada", "member", "Support"))
    cert, key = run.authority.issue("ldap-elsewhere", ["ldap.elsewhere.example"])  # Trusted, but for another name.
    glauth_config(run, ports, groups_of, cert, key)
    glauth.restart()
    for workspace in (ws, by_name, other):
        run.assertEqual(post(workspace, "/ldap/login", {"username": "ada", "password": PASSWORDS["ada"]}),
                        (503, {"error": "Directory unavailable."}))
    glauth_config(run, ports, groups_of)
    glauth.restart()

    run.step("an untrusted directory certificate and a stopped directory answer 503 without counting a failure")
    stranger = run.folder / "stranger.pem"
    from cryptography.hazmat.primitives.serialization import Encoding
    stranger.write_bytes(run.authority.stranger()[0].public_bytes(Encoding.PEM))
    other = run.workspace(dict(glauth_settings, FLUX_LDAP_CA=str(stranger)), clock, path="untrusted.sqlite")
    other.initialize("Untrusted", "Owner")
    run.assertEqual(post(other, "/ldap/login", {"username": "ada", "password": PASSWORDS["ada"]}),
                    (503, {"error": "Directory unavailable."}))
    glauth.stop()
    for _ in range(6):
        run.assertEqual(post(ws, "/ldap/login", {"username": "bob", "password": PASSWORDS["bob"]})[0], 503)
    glauth.start()
    run.assertEqual(me(sign_in("bob")), ("Bob Local", "member", "Audio"))
    for _ in range(5):
        sign_in("bob", "wrong-password", 401)
    run.assertEqual(post(ws, "/ldap/login", {"username": "bob", "password": PASSWORDS["bob"]})[0], 429)

    rotation(run, ports)


def rotation(run, glauth_ports):
    """The vault changes directory passwords with the RFC 3062 password modify operation."""
    import ldap3
    slapd = slapd_binary()
    schema = schema_folder(slapd) if slapd else None
    if not slapd or not schema:
        raise Skip("OpenLDAP slapd is missing, so only directory sign-in was checked")
    data = run.folder / "slapd-data"
    data.mkdir()
    port, secure = free_port(), free_port()
    root = secrets.token_urlsafe(16)
    config = run.folder / "slapd.conf"
    authority = run.authority
    config.write_text("\n".join([*(f"include {schema}/{s}.schema" for s in ("core", "cosine", "inetorgperson", "nis")),
                                 f"pidfile {run.folder}/slapd.pid", f"argsfile {run.folder}/slapd.args",
                                 f"TLSCACertificateFile {authority.ca}", f"TLSCertificateFile {authority.server}",
                                 f"TLSCertificateKeyFile {authority.server_key}",
                                 "database ldif", f"directory {data}", f'suffix "{BASE}"',
                                 f'rootdn "cn=admin,{BASE}"', f"rootpw {root}",
                                 "access to attrs=userPassword", "  by self write",
                                 f'  by dn.exact="cn=rotation,ou=service,{BASE}" write', "  by anonymous auth",
                                 "  by * none", "access to *", "  by * read", ""]))
    server = run.server("slapd", [slapd, "-f", config, "-h", f"ldap://{LOOPBACK}:{port}/ ldaps://{LOOPBACK}:{secure}/",
                                  "-d", "0"], [port, secure])
    version = re.search(r"slapd ([\d.]+)", subprocess.run([slapd, "-VV"], capture_output=True, text=True).stderr)
    run.step(f"OpenLDAP slapd {version[1] if version else ''} with LDAPS on {secure} and StartTLS on {port}")

    def plain(user, password):
        return ldap3.Connection(ldap3.Server(LOOPBACK, port=port, get_info=ldap3.NONE), user, password)

    admin = plain(f"cn=admin,{BASE}", root)
    run.assertTrue(admin.bind())
    accounts = {"ada": "ada-openldap-old-1", "bob": "bob-openldap-old-1", "kai": "kai-openldap-old-1",
                "lee": "lee-openldap-old-1"}
    service = {"rotation": "rotation-service-secret", "reader": "reader-service-secret"}
    admin.add(BASE, ["dcObject", "organization"], {"o": "Corp", "dc": "corp"})
    for ou in ("people", "service"):
        admin.add(f"ou={ou},{BASE}", "organizationalUnit", {"ou": ou})
    for name, password in accounts.items():
        run.assertTrue(admin.add(f"uid={name},ou=people,{BASE}", "inetOrgPerson",
                                 {"cn": name, "sn": name, "uid": name, "userPassword": password}), admin.result)
    for name, password in service.items():
        admin.add(f"cn={name},ou=service,{BASE}", ["applicationProcess", "simpleSecurityObject"],
                  {"cn": name, "userPassword": password})
    admin.unbind()
    front = TlsFront(run, port)

    def binds(name, password):
        conn = plain(f"uid={name},ou=people,{BASE}", password)
        try:
            return conn.bind()
        finally:
            conn.unbind()

    url = f"ldaps://{LOOPBACK}:{secure}"
    targets = {"openldap": {"url": url, "kind": "ldap", "ca": str(run.authority.ca)},
               "openldap-starttls": {"url": f"ldap://{LOOPBACK}:{port}", "starttls": True, "kind": "ldap",
                                     "ca": str(run.authority.ca)},
               "openldap-flaky": {"url": f"ldaps://{LOOPBACK}:{front.port}", "kind": "ldap", "ca": str(run.authority.ca)},
               "openldap-reset": {"url": url, "kind": "ldap", "ca": str(run.authority.ca),
                                  "bindDn": f"cn=rotation,ou=service,{BASE}", "passwordEnv": "ROTATION_PASSWORD"},
               "openldap-reader": {"url": url, "kind": "ldap", "ca": str(run.authority.ca),
                                   "bindDn": f"cn=reader,ou=service,{BASE}", "passwordEnv": "READER_PASSWORD"},
               "glauth": {"url": f"ldap://{LOOPBACK}:{glauth_ports['ldap']}", "starttls": True, "kind": "ldap",
                          "ca": str(run.authority.ca)}}
    bases = {name: [f"ou=people,{BASE}"] for name in targets} | {"glauth": [f"ou=rotation,{BASE}"]}
    ws = run.workspace({"FLUX_VAULT_KEY": base64.urlsafe_b64encode(secrets.token_bytes(32)).decode().rstrip("="),
                        "FLUX_VAULT_LDAP": json.dumps(targets), "FLUX_VAULT_LDAP_BASES": json.dumps(bases),
                        "ROTATION_PASSWORD": service["rotation"], "READER_PASSWORD": service["reader"]}, path="vault.sqlite")
    owner = ws.call(ws.initialize("Vault", "Owner"), "login", {})["session"]

    def entry(name, directory_name, dn, secret=None, eid=None):
        """Creates an entry, or with eid moves an entry to another configured directory."""
        fields = {"name": name, "kind": "password", "username": dn, "account": {"directory": directory_name, "dn": dn}}
        return ws.call(owner, "vault-save", dict(fields, **({"id": eid} if eid else {"secret": secret})))["id"]

    def current(eid):
        found = ws.call(owner, "vault-checkout", {"id": eid, "reason": "interop check"})
        ws.call(owner, "vault-checkin", {"checkout": found["checkout"]})
        return found["version"], found["secret"]

    def rotate(eid, status=None):
        if status is None:
            return ws.call(owner, "vault-rotate-target", {"id": eid})
        with run.assertRaises(Exception) as failed:
            ws.call(owner, "vault-rotate-target", {"id": eid})
        run.assertEqual(getattr(failed.exception, "status", None), status, failed.exception)
        return str(failed.exception)

    run.step("self-service: the account changes its own password with the stored one, over LDAPS")
    ada = entry("ada", "openldap", f"uid=ada,ou=people,{BASE}", accounts["ada"])
    run.assertEqual(rotate(ada)["version"], 2)
    version, secret = current(ada)
    run.assertEqual(version, 2)
    run.assertTrue(binds("ada", secret))
    run.assertFalse(binds("ada", accounts["ada"]))
    run.assertIn("vault target rotated", [e["action"] for e in ws.call(owner, "audit", {})["events"]])

    run.step("self-service over StartTLS on the plain port")
    lee = entry("lee", "openldap-starttls", f"uid=lee,ou=people,{BASE}", accounts["lee"])
    run.assertEqual(rotate(lee)["version"], 2)
    run.assertTrue(binds("lee", current(lee)[1]))
    run.assertFalse(binds("lee", accounts["lee"]))

    run.step("a stored password the directory no longer accepts is refused and nothing changes")
    kai = entry("kai", "openldap", f"uid=kai,ou=people,{BASE}", "not-the-directory-password")
    run.assertIn("stored password invalidCredentials", rotate(kai, 409))
    run.assertEqual(current(kai), (1, "not-the-directory-password"))
    run.assertTrue(binds("kai", accounts["kai"]))

    run.step("a service account resets another account's password; one without write access is refused")
    bob = entry("bob", "openldap-reset", f"uid=bob,ou=people,{BASE}", "unknown-to-the-vault")
    run.assertEqual(rotate(bob)["version"], 2)
    run.assertTrue(binds("bob", current(bob)[1]))
    kai_reader = entry("kai via reader", "openldap-reader", f"uid=kai,ou=people,{BASE}", accounts["kai"])
    run.assertIn("insufficientAccessRights", rotate(kai_reader, 409))
    run.assertTrue(binds("kai", accounts["kai"]))

    run.step("the service account may write every password, but accounts outside FLUX_VAULT_LDAP_BASES are refused")
    for dn in (f"cn=reader,ou=service,{BASE}", f"cn=reader\\,ou=people,ou=service,{BASE}"):
        with run.assertRaises(Exception) as outside:
            entry("reader via reset", "openldap-reset", dn, "unknown-to-the-vault")
        run.assertEqual(getattr(outside.exception, "status", None), 400, outside.exception)
    planted = entry("planted", "openldap-reset", f"uid=kai,ou=people,{BASE}", "unknown-to-the-vault")
    with ws.db:  # As if saved before the setting existed.
        ws.db.execute("UPDATE vault_entries SET account=? WHERE id=?",
                      (json.dumps({"directory": "openldap-reset", "dn": f"cn=reader,ou=service,{BASE}"}), planted))
    run.assertIn("outside the base DNs", rotate(planted, 409))
    reader = plain(f"cn=reader,ou=service,{BASE}", service["reader"])
    run.assertTrue(reader.bind())
    reader.unbind()

    run.step("the connection drops after the directory took the change: the new password is confirmed by a bind")
    entry("ada", "openldap-flaky", f"uid=ada,ou=people,{BASE}", eid=ada)
    front.cut = lambda data: "after" if PASSWORD_MODIFY in data else None
    run.assertEqual(rotate(ada)["version"], 3)
    front.cut = None
    run.assertTrue(binds("ada", current(ada)[1]))

    run.step("the request never arrives: the old password stays and the next rotation tries both")
    front.cut = lambda data: "before" if PASSWORD_MODIFY in data else None
    run.assertIn("did not answer", rotate(ada, 504))
    front.cut = None
    version, secret = current(ada)
    run.assertEqual(version, 3)
    run.assertTrue(binds("ada", secret))
    run.assertEqual(rotate(ada)["version"], 4)
    run.assertTrue(binds("ada", current(ada)[1]))

    run.step("a stopped directory leaves the old password current")
    entry("ada", "openldap", f"uid=ada,ou=people,{BASE}", eid=ada)
    server.stop()
    run.assertIn("unavailable", rotate(ada, 503))
    server.start()
    run.assertTrue(binds("ada", current(ada)[1]))

    run.step("GLAuth over StartTLS has no password modify operation: refused, old password kept")
    carol = entry("carol", "glauth", f"cn=carol,ou=rotation,{BASE}", PASSWORDS["carol"])
    run.assertIn("protocolError", rotate(carol, 409))
    run.assertEqual(current(carol), (1, PASSWORDS["carol"]))
    actions = [e["action"] for e in ws.call(owner, "audit", {})["events"]]
    run.assertEqual(actions.count("vault target rotated"), 5)
    run.assertNotIn(accounts["ada"].encode(), (run.folder / "vault.sqlite").read_bytes())
