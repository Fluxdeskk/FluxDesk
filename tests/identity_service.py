import base64
import hashlib
import io
import json
import pathlib
import re
import sys
import tempfile
import time
import unittest
from urllib.parse import parse_qs, quote, urlsplit

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
from team.service import Workspace, DEFAULT, Error, totp

try:
    import jwt
    from cryptography.hazmat.primitives.asymmetric import rsa
except ImportError:
    jwt = None


class Directory(unittest.TestCase):
    def setUp(self):
        self.now = int(time.time())
        self.config = {"FLUX_OIDC_ISSUER":"https://id.test", "FLUX_PUBLIC_ORIGIN":"https://desk.test",
                       "FLUX_OIDC_CLIENT":"flux","FLUX_OIDC_SECRET":"private","FLUX_SCIM_TOKEN":"s"*43,
                       "FLUX_OIDC_AUTHORIZE":"https://id.test/auth", "FLUX_OIDC_TOKEN":"https://id.test/token",
                       "FLUX_OIDC_JWKS":"https://id.test/keys", "FLUX_NETWORKS":"127.0.0.0/8",
                       "FLUX_GROUP_ROUTES":'[["Sales","Support"]]'}
        self.ws = Workspace(":memory:", lambda:self.now, self.config)
        self.addCleanup(self.ws.db.close)
        self.owner = self.ws.call(self.ws.initialize("Team","Owner"),"login",{})["session"]
        self.link = "flux://127.0.0.1:4444/"+"a"*43
        self.user = dict(userName="new@desk.test",externalId="123",active=True)

    def http(self, method="GET", path="/scim/v2/Users", body=None, status=200, token="s"*43,
             query="", cookie="", ip="127.0.0.1"):
        payload = json.dumps(body).encode()
        env = dict(REQUEST_METHOD=method, PATH_INFO=path, REMOTE_ADDR=ip,
                   HTTP_AUTHORIZATION="Bearer "+token, HTTP_COOKIE=cookie,
                   CONTENT_TYPE="application/scim+json", CONTENT_LENGTH=str(len(payload)), QUERY_STRING=query)
        env["wsgi.input"] = io.BytesIO(payload)
        record = []
        output = b"".join(self.ws.application(env, lambda code, headers:record.extend([code,dict(headers)])))
        self.assertEqual(int(record[0][:3]),status,output)
        self.assertEqual(record[1]["Cache-Control"],"no-store")
        if path.startswith("/sso/"):
            return record[1], output.decode()
        return json.loads(output) if output else {}

    def test_scim(self):
        self.http(ip="203.0.113.1",status=403)
        self.http(token=self.owner,status=401)
        self.http("GET", "/scim/v2/Users/1", status=404)
        self.http("POST", body=dict(self.user,roles=["owner"]),status=400)
        item = self.http("POST",body=self.user,status=201)
        self.http("POST",body=self.user,status=409)
        self.assertEqual(self.http(query='filter=userName eq "NEW@desk.test"')["Resources"], [item])
        self.assertEqual(self.http(query="startIndex=2&count=1")["Resources"],[])
        path = "/scim/v2/Users/" + item["id"]
        self.http("PUT",path,dict(self.user,externalId="456"),400)
        self.assertEqual(self.http("PUT",path,dict(self.user,userName="renamed"))["userName"],"renamed")
        uid = int(item["id"])
        for action in ["rotate","revoke","update"]:
            with self.assertRaises(Error):
                self.ws.call(self.owner,action,dict(id=uid,team="IT",role="admin",days=0))
        self.http("PATCH",path,dict(Operations=[dict(op="Replace",path="active",value=False)]))
        self.assertNotIn(uid,self.ws.members(self.now))
        self.http("PATCH",path,dict(Operations=[dict(op="replace",value=dict(active=True))]))
        self.assertEqual(self.ws.members(self.now)[uid]["role"],"viewer")
        self.http("DELETE",path,status=204)
        self.http("GET",path,status=404)
        self.assertEqual(self.http()["totalResults"],0)

    def test_scim_removal_revokes(self):
        # Features drop what they keep for an account that SCIM deactivates or deletes, as after a revoke.
        from team.directory import issue_key
        revoked, emit = [], self.ws.extensions.emit
        def record(ws, kind, data):
            if kind == "member" and data["action"] == "revoke":
                revoked.append(data["id"])
            emit(ws, kind, data)
        self.ws.extensions.emit = record
        self.ws.call(self.owner, "unattended-policy", dict(enabled=True, mfa=False))
        computers = lambda uid: self.ws.db.execute("SELECT COUNT(*) FROM unattended_hosts WHERE owner=?",
                                                   (uid,)).fetchone()[0]
        ann, bo = (int(self.http("POST", body=dict(userName=n, externalId=n, active=True), status=201)["id"])
                   for n in ("ann", "bo"))
        for uid in (ann, bo):
            self.ws.call(self.owner, "update", dict(id=uid, role="member", team="Directory", days=0))
            session = self.ws.call(issue_key(self.ws, uid, self.now), "login", {})["session"]
            self.ws.call(session, "unattended-report", dict(installation="ab" * 16, enabled=True, name="Laptop",
                                                            groups=["Directory"], members=[], control=False))
            self.assertEqual(computers(uid), 1)
        self.http("PATCH", f"/scim/v2/Users/{ann}", dict(Operations=[dict(op="replace", path="active", value=False)]))
        self.assertEqual((computers(ann), revoked), (0, [ann]))
        # Only an active account is revoked: deactivating or deleting it again changes nothing more.
        self.http("PUT", f"/scim/v2/Users/{ann}", dict(userName="ann", externalId="ann", active=False))
        self.http("DELETE", f"/scim/v2/Users/{ann}", status=204)
        self.http("DELETE", f"/scim/v2/Users/{bo}", status=204)
        self.assertEqual((computers(bo), revoked), (0, [ann, bo]))

    def test_limits_and_stepup(self):
        users = []
        for group in ("Support","Sales","Sales","Sales"):
            item = self.ws.call(self.owner,"issue",dict(name="Test"+str(len(users)),team=group,role="member",days=0))
            users.append((item["id"],self.ws.call(item["key"],"login",{})["session"]))
        self.ws.seats=5
        self.http("POST",body=self.user,status=409)
        self.ws.step_up=True
        seed = base64.b32decode(self.ws.set_factor("Test1",True))
        key = self.ws.call(self.owner,"rotate",{"id":users[1][0]})["key"]
        code = totp(seed,self.now//30)
        viewer = self.ws.call(key,"login",dict(code=code))["session"]
        def publish(i):
            return self.ws.call(users[0][1],"publish",dict(viewer=users[i][0],flags=1,displays=1,
                                link=self.link,ttl=300,policy=DEFAULT))["id"]
        sid = publish(1)
        self.assertRaises(Error,publish,2)
        self.assertRaises(Error,self.ws.call,viewer,"claim",dict(id=sid,code=code))
        self.now += 30
        self.ws.call(viewer,"claim",dict(id=sid,code=totp(seed,self.now//30)))
        self.ws.call(users[0][1],"approve",dict(id=sid))
        self.ws.limit=1
        self.assertRaises(Error,publish,2)
        self.ws.limit=3
        self.assertRaises(Error,publish,1)
        another = publish(2)
        self.ws.call(users[0][1],"end",dict(id=another))
        self.assertEqual(self.ws.call(users[0][1],"lease",dict(id=sid))["seconds"],15)

    def test_sign_in_start_limits(self):
        # One address holds at most 32 unfinished sign-ins, so it cannot take every slot from everyone else.
        for _ in range(32):
            self.http(path="/sso/start", status=302, ip="127.0.0.2")
        self.http(path="/sso/start", status=429, ip="127.0.0.2")
        self.http(path="/sso/start", status=302, ip="127.0.0.3")
        # Expired sign-ins stop counting, and the limit of 512 for the whole service still applies.
        self.now += 301
        self.http(path="/sso/start", status=302, ip="127.0.0.2")
        for n in range(511):
            self.http(path="/sso/start", status=302, ip=f"127.0.1.{n // 32}")
        self.http(path="/sso/start", status=429, ip="127.0.0.4")
        self.assertEqual(len(self.ws.identity.pending), 512)

    @unittest.skipUnless(jwt,"optional OIDC dependencies not installed")
    def test_oidc(self):
        key = rsa.generate_private_key(public_exponent=65537,key_size=2048)
        other = rsa.generate_private_key(public_exponent=65537,key_size=2048)
        jwk = dict(json.loads(jwt.algorithms.RSAAlgorithm.to_jwk(key.public_key())),kid="one")
        identity = self.ws.identity
        def authenticate(status=200, forged=False, **changes):
            headers,_ = self.http(path="/sso/start",status=302)
            cookie = headers["Set-Cookie"].split(";")[0]
            params = parse_qs(urlsplit(headers["Location"]).query)
            query = "state="+params["state"][0]+"&code=123"
            verified = []
            def request(url, fields=None):
                if url == identity.jwks:
                    return {"keys":[jwk]}
                challenge = base64.urlsafe_b64encode(hashlib.sha256(fields["code_verifier"].encode()).digest()).decode().rstrip("=")
                verified.append(challenge)
                claims = dict(iss=identity.issuer,aud="flux",sub="123",iat=int(time.time()),
                              exp=int(time.time())+60,nonce=params["nonce"][0])
                claims.update(changes)
                return {"id_token":jwt.encode(claims,other if forged else key,algorithm="RS256",headers={"kid":"one"})}
            identity.request = request
            path = "/sso/callback"
            self.http(path=path,status=401,query=query)
            _,page = self.http(path=path,status=status,query=query,cookie=cookie)
            self.assertEqual(verified,params["code_challenge"])
            self.http(path=path,status=401,query=query,cookie=cookie)
            if status == 200:
                return re.search("value='([^']+)'",page)[1]
        authenticate(403)
        item = self.http("POST",body=self.user,status=201)
        for changes in [dict(forged=True),dict(iss="https://evil.test"),dict(nonce="x"),dict(aud="another"),dict(exp=0)]:
            authenticate(401,**changes)
        expired = authenticate()
        self.now += 91
        self.assertRaises(Error,self.ws.call,expired,"login",{})
        ticket = authenticate()
        session = self.ws.call(ticket,"login",{})["session"]
        self.assertRaises(Error,self.ws.call,ticket,"login",{})
        sid = self.ws.call(self.owner,"publish",dict(viewer=int(item["id"]),link=self.link,
                             flags=1,displays=1,ttl=300,policy=DEFAULT))["id"]
        self.ws.call(session,"claim",dict(id=sid))
        self.ws.call(self.owner,"approve",dict(id=sid))
        outstanding = authenticate()
        self.http("PATCH","/scim/v2/Users/"+item["id"],dict(Operations=[dict(op="replace",path="active",value=False)]))
        self.assertRaises(Error,self.ws.call,session,"directory",{})
        self.assertRaises(Error,self.ws.call,outstanding,"login",{})
        self.assertRaises(Error,self.ws.call,self.owner,"lease",dict(id=sid))
        self.assertNotIn(ticket,str(self.ws.call(self.owner,"audit",{})))



def request_env(method, path, body=None, token="", query="", cookie="", ip="127.0.0.1", raw=None):
    payload = raw if raw is not None else json.dumps(body).encode()
    env = dict(REQUEST_METHOD=method, PATH_INFO=path, REMOTE_ADDR=ip, HTTP_AUTHORIZATION="Bearer " + token,
               HTTP_COOKIE=cookie, CONTENT_TYPE="application/scim+json", CONTENT_LENGTH=str(len(payload)),
               QUERY_STRING=query)
    env["wsgi.input"] = io.BytesIO(payload)
    return env


class Base(unittest.TestCase):
    def call(self, path, method="GET", body=None, status=200, token="s"*43, query="", cookie="", raw=None):
        record = []
        output = b"".join(self.ws.application(request_env(method, path, body, token, query, cookie, raw=raw),
                                              lambda code, headers: record.extend([code, dict(headers)])))
        self.assertEqual(int(record[0][:3]), status, output)
        if path.startswith("/sso/"):
            return record[1], output.decode()
        self.headers = record[1]
        return json.loads(output) if output else {}


@unittest.skipUnless(jwt, "optional OIDC dependencies not installed")
class Providers(Base):
    """Several issuers in one workspace. Each fixture issuer has its own key set and token endpoint."""

    @classmethod
    def setUpClass(cls):
        cls.keys = {name: rsa.generate_private_key(public_exponent=65537, key_size=2048)
                    for name in ("default", "corp", "partner")}

    def setUp(self):
        self.now = int(time.time())
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.folder = pathlib.Path(temp.name)
        self.listed = [
            dict(id="corp", name="Corp staff", issuer="https://login.corp.test/tenant", client="desk", secretEnv="CORP_SECRET",
                 authorize="https://login.corp.test/authorize", token="https://login.corp.test/token",
                 jwks="https://login.corp.test/keys", scopes=["groups"], domains=["corp.test", "corp-mail.test"], jit=True,
                 groups={"desk-support": {"role": "member", "team": "Support"}, "desk-view": {"role": "viewer", "team": "Guests"}}),
            dict(id="partner", issuer="https://partner.test/oidc", client="flux", secretEnv="PARTNER_SECRET",
                 authorize="https://partner.test:8443/auth", token="https://partner.test/token", jwks="https://partner.test/jwks",
                 domains=["partner.test"])]
        self.config = {"FLUX_OIDC_ISSUER": "https://id.test", "FLUX_PUBLIC_ORIGIN": "https://desk.test",
                       "FLUX_OIDC_CLIENT": "flux", "FLUX_OIDC_SECRET": "private", "FLUX_OIDC_AUTHORIZE": "https://id.test/auth",
                       "FLUX_OIDC_TOKEN": "https://id.test/token", "FLUX_OIDC_JWKS": "https://id.test/keys",
                       "FLUX_OIDC_PROVIDERS": self.write(self.listed), "CORP_SECRET": "corp-secret",
                       "PARTNER_SECRET": "partner-secret", "FLUX_SEATS": "4"}
        self.ws = self.workspace(self.config)
        self.owner = self.ws.call(self.ws.initialize("Team", "Owner"), "login", {})["session"]

    def write(self, data, name="providers.json"):
        path = self.folder / name
        path.write_text(json.dumps(data))
        return str(path)

    def workspace(self, config):
        ws = Workspace(":memory:", lambda: self.now, config)
        self.addCleanup(ws.db.close)
        return ws

    def verify_domain(self, name):
        self.ws.db.execute("INSERT INTO org_domains(name,token,verified,added) VALUES (?,'t',1,0)", (name,))
        self.ws.db.commit()

    def start(self, query, status=302):
        headers, page = self.call("/sso/start", query=query, status=status)
        return headers, page

    def signin(self, provider="corp", status=200, at=None, kid=None, signer=None, query_iss=None, **claims):
        """Run one browser sign-in at a provider. The fixture signs with that issuer's key unless told otherwise."""
        headers, _ = self.start("provider=" + provider)
        cookie = headers["Set-Cookie"].split(";")[0]
        params = parse_qs(urlsplit(headers["Location"]).query)
        identity = self.ws.identity

        def request(url, fields=None):
            target = next(p for p in identity.providers.values() if url in (p.jwks, p.token))
            if url == target.jwks:
                return {"keys": [dict(json.loads(jwt.algorithms.RSAAlgorithm.to_jwk(self.keys[target.id].public_key())),
                                      kid=target.id)]}
            self.assertEqual((fields["client_id"], fields["client_secret"], fields["redirect_uri"]),
                             (target.client, target.secret, target.redirect))
            body = dict(iss=target.issuer, aud=target.client, sub="u1", iat=int(time.time()),
                        exp=int(time.time()) + 60, nonce=params["nonce"][0])
            body.update(claims)
            return {"id_token": jwt.encode(body, self.keys[signer or target.id], algorithm="RS256",
                                           headers={"kid": kid or target.id})}
        identity.request = request
        path = urlsplit(identity.providers[at or provider].redirect).path
        query = "state=" + params["state"][0] + "&code=abc" + ("&iss=" + quote(query_iss, safe="") if query_iss else "")
        _, page = self.call(path, query=query, cookie=cookie, status=status)
        if status == 200:
            return re.search("value='([^']+)'", page)[1]
        return params["state"][0]

    def me(self, key):
        session = self.ws.call(key, "login", {})["session"]
        data = self.ws.call(session, "directory", {})
        return session, next(m for m in data["members"] if m["id"] == data["me"])

    def test_chooser_and_routing(self):
        headers, page = self.start("", 200)
        for link in ("/sso/start?provider=default", "/sso/start?provider=corp", "/sso/start?provider=partner"):
            self.assertIn(link, page)
        self.assertIn("name=email", page)
        policy = headers["Content-Security-Policy"]
        self.assertIn("form-action 'self' https://id.test https://login.corp.test https://partner.test:8443", policy)
        self.assertNotIn("form-action 'none'", policy)
        self.assertIn("default-src 'none'", policy)
        headers, _ = self.start("provider=corp")
        location = urlsplit(headers["Location"])
        params = parse_qs(location.query)
        self.assertEqual(location.netloc + location.path, "login.corp.test/authorize")
        self.assertEqual((params["client_id"], params["redirect_uri"], params["scope"]),
                         (["desk"], ["https://desk.test/sso/corp/callback"], ["openid email groups"]))
        self.assertEqual(self.ws.identity.pending[params["state"][0]][4], "corp")
        self.assertEqual(parse_qs(urlsplit(self.start("provider=default")[0]["Location"]).query)["scope"], ["openid"])
        self.start("provider=nobody", 404)
        self.start("provider=corp&a=1&b=2&c=3&d=4", 400)
        # Routing by address needs a domain that the provider lists and the owner verified.
        self.assertIn("No sign-in is set up", self.start("email=ann@corp.test", 200)[1])
        self.verify_domain("corp.test")
        params = parse_qs(urlsplit(self.start("email=Ann@Corp.Test")[0]["Location"]).query)
        self.assertEqual((params["client_id"], params["login_hint"]), (["desk"], ["Ann@Corp.Test"]))
        for email in ("ann@corp-mail.test", "ann@partner.test", "nobody", "x" * 300 + "@corp.test", "a@b@corp.test"):
            self.assertIn("No sign-in is set up", self.start("email=" + quote(email), 200)[1], email)
        for path in ("/sso/default/callback", "/sso/nobody/callback", "/sso/CORP/callback", "/sso/corp/start", "/sso/x"):
            self.call(path, status=404)
        self.call("/sso/start", "POST", status=404)
        # A single provider without a chooser goes straight to its sign-in, as before.
        single = self.workspace(dict(self.config, FLUX_OIDC_PROVIDERS=self.write(self.listed[1:], "one.json"),
                                     FLUX_OIDC_ISSUER=""))
        self.ws = single
        self.assertTrue(self.start("")[0]["Location"].startswith("https://partner.test:8443/auth?"))

    def test_issuer_separation(self):
        self.verify_domain("corp.test")
        claims = dict(email="ann@corp.test", email_verified=True, groups=["desk-support"])
        # A state answered at another provider's callback fails and is spent.
        state = self.signin("corp", 403, at="partner", **claims)
        self.assertNotIn(state, self.ws.identity.pending)
        state = self.signin("corp", 403, at="default", **claims)
        self.assertNotIn(state, self.ws.identity.pending)
        # Tokens signed, issued or addressed for another issuer never verify.
        self.signin("partner", 401, signer="corp", **claims)
        self.signin("corp", 401, iss="https://partner.test/oidc", **claims)
        self.signin("corp", 401, aud="flux", **claims)
        self.signin("corp", 401, kid="partner", **claims)
        self.signin("corp", 403, query_iss="https://partner.test/oidc", **claims)
        # Subjects are scoped by issuer.
        user = self.ws.call(self.owner, "issue", dict(name="Pat", role="member", team="Sales", days=0))
        self.ws.call(self.owner, "oidc-bind", dict(member=user["id"], provider="partner", subject="p-7"))
        self.signin("corp", 403, sub="p-7")
        self.signin("default", 403, sub="p-7")
        key = self.signin("partner", sub="p-7")
        self.assertEqual(self.me(key)[1]["name"], "Pat")
        events = self.ws.call(self.owner, "audit", {})["events"]
        self.assertIn(("verified SSO", "browser · partner"), [(e["action"], e["detail"]) for e in events])
        self.assertNotIn(key, json.dumps(events))
        self.assertTrue(self.signin("corp", **claims))

    def test_accounts_from_group_claims(self):
        self.verify_domain("corp.test")
        good = dict(email="ann@corp.test", email_verified=True, groups=["other", "desk-support"])
        for bad in (dict(good, email_verified=False), dict(good, email_verified="yes"), dict(good, email_verified=1),
                    dict(good, email="ann@other.test"), dict(good, email="ann@corp-mail.test"), dict(good, groups=["x"]),
                    dict(good, groups="desk-supportx"), dict(good, groups={"desk-support": 1}), dict(good, email=None)):
            self.signin("corp", 403, **bad)
        self.signin("partner", 403, email="pat@partner.test", email_verified=True)
        session, ann = self.me(self.signin("corp", **good))
        self.assertEqual((ann["name"], ann["role"], ann["team"]), ("ann@corp.test", "member", "Support"))
        self.assertEqual(self.ws.db.execute("SELECT issuer,sub,managed FROM identities WHERE uid=?", (ann["id"],)).fetchone()[:],
                         ("https://login.corp.test/tenant", "u1", 1))
        # Later sign-ins follow the claim. Without a mapped group they fail and end the account's sign-ins.
        _, again = self.me(self.signin("corp", **dict(good, groups="desk-view")))
        self.assertEqual((again["id"], again["role"], again["team"]), (ann["id"], "viewer", "Guests"))
        self.signin("corp", 403, **dict(good, groups=[]))
        self.assertRaises(Error, self.ws.call, session, "directory", {})
        self.ws.call(self.owner, "directory-disable", {"member": ann["id"]})
        self.signin("corp", 403, **good)
        self.ws.call(self.owner, "directory-enable", {"member": ann["id"]})
        self.assertEqual(self.ws.db.execute("SELECT hash FROM members WHERE id=?", (ann["id"],)).fetchone()[0], f"oidc{ann['id']}")
        self.signin("corp", **good)
        self.assertRaises(Error, self.ws.call, self.owner, "rotate", {"id": ann["id"]})
        actions = [e["action"] for e in self.ws.call(self.owner, "audit", {})["events"]]
        for action in ("OIDC created", "OIDC updated", "directory access removed", "directory account disabled"):
            self.assertIn(action, actions)
        for n in range(2):
            self.ws.call(self.owner, "issue", dict(name=f"Seat{n}", role="viewer", team="X", days=0))
        self.signin("corp", 409, **dict(good, sub="u2", email="bo@corp.test"))

    def test_binding(self):
        user = self.ws.call(self.owner, "issue", dict(name="Pat", role="admin", team="Sales", days=0))
        admin = self.ws.call(user["key"], "login", {})["session"]
        bind = dict(member=user["id"], provider="partner", subject="p-1")
        self.assertRaises(Error, self.ws.call, admin, "oidc-bind", bind)
        for bad in (dict(bind, provider="nobody"), dict(bind, provider=["partner"]), dict(bind, subject="has space"),
                    dict(bind, subject=""), dict(bind, member=999), dict(bind, member="1")):
            self.assertRaises(Error, self.ws.call, self.owner, "oidc-bind", bad)
        self.ws.call(self.owner, "oidc-bind", bind)
        self.assertRaises(Error, self.ws.call, self.owner, "oidc-bind", bind)
        self.assertRaises(Error, self.ws.call, self.owner, "oidc-bind", dict(bind, member=1))
        key = self.signin("partner", sub="p-1")
        self.ws.call(self.owner, "oidc-unbind", {"member": user["id"]})
        self.assertRaises(Error, self.ws.call, key, "login", {})
        self.assertRaises(Error, self.ws.call, self.owner, "oidc-unbind", {"member": user["id"]})
        self.signin("partner", 403, sub="p-1")
        # Whoever had that account may be signed in for weeks. All of that ends, and the member's own key still works.
        self.assertRaises(Error, self.ws.call, admin, "directory", {})
        self.assertEqual(self.ws.call(self.ws.call(user["key"], "login", {})["session"], "directory", {})["me"], user["id"])

    def test_configuration(self):
        def broken(change=None, drop=None, **settings):
            items = [dict(self.listed[0]), dict(self.listed[1])]
            items[0].update(change or {})
            if drop:
                del items[0][drop]
            config = dict(self.config, FLUX_OIDC_PROVIDERS=self.write(items, "broken.json"), **settings)
            self.assertRaises(Error, Workspace, ":memory:", config=config)
        for change in (dict(id="default"), dict(id="Corp"), dict(id="partner"), dict(extra=1), dict(issuer="https://id.test"),
                       dict(issuer="https://partner.test/oidc"), dict(issuer="http://login.corp.test"),
                       dict(token="https://login.corp.test/token?x=1"), dict(jwks="https://user@corp.test/keys"),
                       dict(authorize="https://a;b/x"), dict(client=""), dict(client="has space"), dict(secretEnv="MISSING"),
                       dict(secretEnv="BAD-NAME"), dict(name="<b>"), dict(scopes=["a b"]), dict(scopes='groups'),
                       dict(domains=["Corp.test"]), dict(domains=["partner.test"]), dict(domains=["corp.test", "corp.test"]),
                       dict(domains="corp.test"), dict(groups={"g": {"role": "admin", "team": "X"}}),
                       dict(groups={"g": {"role": "member", "team": " X"}}), dict(groups=["g"]), dict(groupClaim=""),
                       dict(jit="yes"), dict(jit=True, domains=[]), dict(scim=True), dict(scim=1)):
            broken(change)
        broken(drop="token")
        broken(FLUX_PUBLIC_ORIGIN="")
        for content in ("{}", "[]", "not json", json.dumps([{}]), json.dumps([1]), json.dumps([self.listed[1]] * 21)):
            (self.folder / "raw.json").write_text(content)
            self.assertRaises(Error, Workspace, ":memory:", config=dict(self.config, FLUX_OIDC_PROVIDERS=str(self.folder / "raw.json")))
        self.assertRaises(Error, Workspace, ":memory:", config=dict(self.config, FLUX_OIDC_PROVIDERS=str(self.folder / "missing.json")))
        (self.folder / "big.json").write_text(" " * 65537)
        self.assertRaises(Error, Workspace, ":memory:", config=dict(self.config, FLUX_OIDC_PROVIDERS=str(self.folder / "big.json")))
        # One listed provider may own SCIM when FLUX_OIDC_ISSUER is unset.
        scim = [dict(self.listed[1], scim=True)]
        ws = self.workspace(dict(self.config, FLUX_OIDC_ISSUER="", FLUX_SCIM_TOKEN="s" * 43,
                                 FLUX_OIDC_PROVIDERS=self.write(scim, "scim.json")))
        self.assertEqual((ws.identity.issuer, sorted(ws.identity.providers)), ("https://partner.test/oidc", ["partner"]))
        self.assertRaises(Error, Workspace, ":memory:", config=dict(self.config, FLUX_OIDC_ISSUER="", FLUX_SCIM_TOKEN="s" * 43,
                          FLUX_OIDC_PROVIDERS=self.write([scim[0], dict(self.listed[0], scim=True)], "two.json")))
        self.assertRaises(Error, Workspace, ":memory:", config=dict(self.config, FLUX_SCIM_GROUPS="1"))
        pem = self.folder / "idp.pem"
        pem.write_text("-----BEGIN CERTIFICATE-----\nAA==\n-----END CERTIFICATE-----\n")
        saml = dict(FLUX_SAML_IDP_SSO_URL="https://login.corp.test/saml", FLUX_SAML_IDP_CERT=str(pem))
        self.assertRaises(Error, Workspace, ":memory:", config=dict(self.config, FLUX_SAML_IDP_ENTITY="https://login.corp.test/tenant", **saml))
        ws = self.workspace(dict(self.config, FLUX_SAML_IDP_ENTITY="https://id.test", **saml))
        self.ws = ws
        self.assertIn("/saml/start", self.start("", 200)[1])


class Groups(Base):
    def setUp(self):
        self.now = int(time.time())
        self.config = {"FLUX_OIDC_ISSUER": "https://id.test", "FLUX_PUBLIC_ORIGIN": "https://desk.test",
                       "FLUX_OIDC_CLIENT": "flux", "FLUX_OIDC_SECRET": "private", "FLUX_SCIM_TOKEN": "s" * 43,
                       "FLUX_OIDC_AUTHORIZE": "https://id.test/auth", "FLUX_OIDC_TOKEN": "https://id.test/token",
                       "FLUX_OIDC_JWKS": "https://id.test/keys", "FLUX_SCIM_GROUPS": "1"}
        self.ws = Workspace(":memory:", lambda: self.now, self.config)
        self.addCleanup(self.ws.db.close)
        self.owner = self.ws.call(self.ws.initialize("Team", "Owner"), "login", {})["session"]
        self.users = [self.call("/scim/v2/Users", "POST", dict(userName=n, externalId=n, active=True), 201)["id"]
                      for n in ("ann", "bo", "cy")]
        self.local = self.ws.call(self.owner, "issue", dict(name="Local", role="member", team="Sales", days=0))["id"]

    def teams(self):
        return [self.ws.db.execute("SELECT team FROM members WHERE id=?", (int(u),)).fetchone()[0] for u in self.users]

    def member(self, *ids):
        return [{"value": i} for i in ids]

    def test_groups(self):
        ann, bo, cy = self.users
        support = self.call("/scim/v2/Groups", "POST", dict(displayName="Support", externalId="g-1", members=self.member(ann)), 201)
        self.assertEqual(self.headers["Location"], "https://desk.test/scim/v2/Groups/" + support["id"])
        self.assertEqual((support["displayName"], support["externalId"], [m["value"] for m in support["members"]]),
                         ("Support", "g-1", [ann]))
        self.assertEqual(support["members"][0]["$ref"], "https://desk.test/scim/v2/Users/" + ann)
        self.assertEqual(self.teams(), ["Support", "Directory", "Directory"])
        path = "/scim/v2/Groups/" + support["id"]
        for bad, status in ((dict(displayName="Support"), 409), (dict(displayName="Bad/Name"), 400), (dict(displayName=" Pad"), 400),
                            (dict(displayName="X", members=self.member(str(self.local))), 400), (dict(displayName="X", members=[ann]), 400),
                            (dict(displayName="X", members={"value": ann}), 400), (dict(displayName="X", members=self.member("0")), 400),
                            (dict(displayName="X", members=[{"value": ann, "type": "Group"}]), 400), (dict(displayName=7), 400),
                            (dict(displayName="X", externalId="has space"), 400), ({}, 400)):
            self.call("/scim/v2/Groups", "POST", bad, status)
        found = self.call("/scim/v2/Groups", query='filter=displayName eq "Support"')
        self.assertEqual((found["totalResults"], found["Resources"][0]["id"]), (1, support["id"]))
        self.assertEqual(self.call("/scim/v2/Groups", query='filter=displayName eq "support"')["totalResults"], 0)
        brief = self.call(path, query="excludedAttributes=members")
        self.assertNotIn("members", brief)
        self.assertEqual(self.call("/scim/v2/Groups", query=f'filter=id eq "{support["id"]}" and members eq "{ann}"'
                                   "&excludedAttributes=members")["totalResults"], 1)
        self.assertEqual(self.call("/scim/v2/Groups", query=f'filter=members.value eq "{bo}"')["totalResults"], 0)
        self.assertEqual(self.call("/scim/v2/Groups", query='filter=externalId eq "g-1"')["totalResults"], 1)
        for query in ('filter=displayName co "S"', 'filter=displayName eq "a" or id eq "1"', "startIndex=x"):
            self.call("/scim/v2/Groups", query=query, status=400)
        # Entra and Okta forms of membership changes. A member keeps its oldest group as workspace group.
        ops = lambda *items: dict(schemas=["urn:ietf:params:scim:api:messages:2.0:PatchOp"], Operations=list(items))
        self.call(path, "PATCH", ops(dict(op="Add", path="members", value=self.member(bo, cy))))
        design = self.call("/scim/v2/Groups", "POST", dict(displayName="Design", members=self.member(ann, bo)), 201)
        self.assertEqual(self.teams(), ["Support", "Support", "Support"])
        self.call(path, "PATCH", ops(dict(op="remove", path=f'members[value eq "{ann}"]'),
                                     dict(op="Remove", path="members", value=self.member(cy))))
        self.assertEqual(self.teams(), ["Design", "Support", "Directory"])
        self.ws.active["x1"] = dict(host=1, viewer=int(bo), state="approved", until=self.now + 60)
        renamed = self.call(path, "PATCH", ops(dict(op="replace", value=dict(id=support["id"], displayName="Help"))))
        self.assertEqual((renamed["displayName"], [m["value"] for m in renamed["members"]]), ("Help", [bo]))
        self.assertEqual(self.teams(), ["Design", "Help", "Directory"])
        self.assertNotIn("x1", self.ws.active)
        for bad in (ops(dict(op="move", path="members")), ops(dict(op="replace", path="name", value="x")),
                    ops(dict(op="replace", value=dict(id="999"))), ops(dict(op="remove", path="displayName")),
                    ops(dict(op="remove")), ops(dict(op="add", path=f'members[value eq "{ann}"]')),
                    ops(dict(op="replace", path="displayName", value="Design")), dict(Operations=[]), dict(Operations="x"),
                    ops(dict(op="add", path="members", value=self.member(str(self.local))))):
            self.call(path, "PATCH", bad, 409 if "Design" in json.dumps(bad) else 400)
        self.call(path, "PATCH", ops(dict(op="replace", path="members", value=self.member(cy)), dict(op="add", path="externalId", value="g-2")))
        self.assertEqual(self.teams(), ["Design", "Design", "Help"])
        replaced = self.call("/scim/v2/Groups/" + design["id"], "PUT", dict(displayName="Design"))
        self.assertEqual((replaced["members"], "externalId" in replaced), ([], False))
        self.assertEqual(self.teams(), ["Directory", "Directory", "Help"])
        # Users leave their groups when deactivated and deleted. Reactivation restores the oldest group.
        user = "/scim/v2/Users/" + cy
        self.call(user, "PATCH", dict(Operations=[dict(op="replace", path="active", value=False)]))
        self.call(user, "PATCH", dict(Operations=[dict(op="replace", path="active", value=True)]))
        self.assertEqual(self.teams()[2], "Help")
        self.call(user, "DELETE", status=204)
        self.assertEqual(self.call(path)["members"], [])
        self.call(path, "DELETE", status=204)
        self.call(path, status=404)
        self.call(path, "PUT", dict(displayName="Again"), 404)
        self.call("/scim/v2/Groups/abc", status=404)
        self.call("/scim/v2/Groups/" + design["id"], "POST", dict(displayName="X"), 405)
        listed = self.call("/scim/v2/Groups", query="startIndex=1&count=1")
        self.assertEqual((listed["totalResults"], listed["itemsPerPage"]), (1, 1))
        self.call("/scim/v2/Groups", "POST", raw=b"x" * 262145, status=413)
        self.call("/scim/v2/Groups", "POST", raw=b"{", status=400)
        self.call("/scim/v2/Groups", token="t" * 43, status=401)
        events = self.ws.call(self.owner, "audit", {})["events"]
        actions = [e["action"] for e in events]
        for action in ("SCIM group created", "SCIM group updated", "SCIM group deleted", "SCIM group assigned"):
            self.assertIn(action, actions)
        self.assertIn(f"{support['id']} · Help · 1 added · 1 removed",
                      [e["detail"] for e in events if e["action"] == "SCIM group updated"])

    def test_limits(self):
        ann = self.users[0]
        group = self.call("/scim/v2/Groups", "POST", dict(displayName="Support"), 201)
        path = "/scim/v2/Groups/" + group["id"]
        add = dict(op="add", path="members", value=self.member(ann))
        self.call(path, "PATCH", dict(Operations=[add] * 65), status=400)
        self.call(path, "PATCH", dict(Operations=[dict(add, value=self.member(ann) * 1001)]), status=400)
        for value in ("\u0661", "1\u0661", "01", "-1", "1" * 10, 1):
            self.call("/scim/v2/Groups", "POST", dict(displayName="X", members=[{"value": value}]), 400)
        self.call(path, "PATCH", dict(Operations=[dict(op="remove", path='members[value eq "\u0661"]')]), status=400)
        self.call("/scim/v2/Groups/\u0661", status=404)
        self.call(path, "PATCH", dict(Operations=[add] * 64))
        self.assertEqual(len(self.call(path)["members"]), 1)
        self.ws.db.executemany("INSERT INTO scim_groups(name) VALUES (?)", [(f"G{n}",) for n in range(998)])
        self.ws.db.commit()
        self.call("/scim/v2/Groups", "POST", dict(displayName="Last"), 201)
        self.call("/scim/v2/Groups", "POST", dict(displayName="Overflow"), 409)
        self.assertEqual(self.call("/scim/v2/Groups", query="count=500")["itemsPerPage"], 200)

    def test_discovery(self):
        config = self.call("/scim/v2/ServiceProviderConfig")
        self.assertEqual((config["patch"], config["bulk"]["supported"], config["filter"]["maxResults"]), ({"supported": True}, False, 200))
        self.assertEqual(config["authenticationSchemes"][0]["type"], "oauthbearertoken")
        types = self.call("/scim/v2/ResourceTypes")
        self.assertEqual([t["endpoint"] for t in types["Resources"]], ["/Users", "/Groups"])
        self.assertEqual(self.call("/scim/v2/ResourceTypes/Group")["schema"], "urn:ietf:params:scim:schemas:core:2.0:Group")
        schemas = self.call("/scim/v2/Schemas")
        self.assertEqual(schemas["totalResults"], 2)
        group = self.call("/scim/v2/Schemas/urn:ietf:params:scim:schemas:core:2.0:Group")
        members = next(a for a in group["attributes"] if a["name"] == "members")
        self.assertEqual((members["multiValued"], [a["name"] for a in members["subAttributes"]]),
                         (True, ["value", "$ref", "display", "type"]))
        for path in ("/scim/v2/Schemas/urn:other", "/scim/v2/ResourceTypes/Device", "/scim/v2/ServiceProviderConfig/x", "/scim/v2/Bulk"):
            self.call(path, status=404)
        self.call("/scim/v2/ServiceProviderConfig", "POST", {}, 405)
        self.call("/scim/v2/Schemas", token="t" * 43, status=401)
        # Groups stay off unless enabled, and discovery says so.
        plain = Workspace(":memory:", lambda: self.now, dict(self.config, FLUX_SCIM_GROUPS="0"))
        self.addCleanup(plain.db.close)
        self.ws = plain
        self.call("/scim/v2/Groups", status=404)
        self.assertEqual([t["id"] for t in self.call("/scim/v2/ResourceTypes")["Resources"]], ["User"])


if __name__ == "__main__":
    unittest.main()
