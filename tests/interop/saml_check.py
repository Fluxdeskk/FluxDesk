"""SAML 2.0 sign-in against crewjam/saml's example identity provider.

The provider (example/idp of github.com/crewjam/saml, built with go build) is
a test IdP like pysaml2's example. pysaml2 needs the xmlsec1 program, which
this check avoids. The IdP serves plain HTTP on loopback, so the harness puts
TLS in front of it. It signs with a key it generates at every start and
names users by an emailAddress NameID."""
import base64
import importlib.util
import json
import re
import ssl
import types
import urllib.error
import urllib.parse
import urllib.request
import zlib
from xml.etree import ElementTree

from harness import LOOPBACK, TOOLS, Browser, Skip, TlsFront, forms, free_port, tool

EMAIL_FORMAT = "urn:oasis:names:tc:SAML:1.1:nameid-format:emailAddress"
MAIL = "urn:oid:0.9.2342.19200300.100.1.3"  # The mail attribute as the IdP names it.
MD = "{urn:oasis:names:tc:SAML:2.0:metadata}"


class Idp:
    def __init__(self, run, binary):
        self.run, self.binary = run, binary
        self.port = free_port()
        self.front = TlsFront(run, self.port)
        self.origin = f"https://{LOOPBACK}:{self.front.port}"
        self.cert = run.folder / "idp-cert.pem"
        self.context = ssl.create_default_context(cafile=str(run.authority.ca))
        self.server = run.server("saml-idp", [binary, "-idp", self.origin, "-listen", f"{LOOPBACK}:{self.port}",
                                              "-cert-out", self.cert], [self.port], ready=self.cert.exists)

    def request(self, method, path, body=None, kind=None):
        request = urllib.request.Request(self.origin + path, body, {"Content-Type": kind} if kind else {}, method=method)
        try:
            with urllib.request.urlopen(request, timeout=10, context=self.context) as response:
                return response.status, response.read()
        except urllib.error.HTTPError as error:
            with error:
                return error.code, error.read()

    def metadata(self):
        status, data = self.request("GET", "/metadata")
        assert status == 200, status
        root = ElementTree.fromstring(data)
        sso = next(s.get("Location") for s in root.iter(MD + "SingleSignOnService")
                   if s.get("Binding").endswith("HTTP-Redirect"))
        return root.get("entityID"), sso

    def register(self, sp_metadata, users):
        status, data = self.request("PUT", "/services/fluxdesk", sp_metadata, "application/samlmetadata+xml")
        assert status in (200, 204), (status, data)
        for user in users:
            status, data = self.request("PUT", "/users/" + user["name"], json.dumps(user).encode(), "application/json")
            assert status in (200, 204), (status, data)

    def restart(self):
        self.cert.unlink()
        self.server.restart()


def check(run):
    binary = tool("FLUX_INTEROP_SAML_IDP", TOOLS / "bin" / "saml-idp")
    if not binary:
        raise Skip("the example IdP is not built (go build -o build-tools/interop/bin/saml-idp ./example/idp "
                   "in github.com/crewjam/saml)")
    if importlib.util.find_spec("signxml") is None:
        raise Skip("signxml is missing")
    idp = Idp(run, binary)
    entity, sso = idp.metadata()
    run.step(f"crewjam/saml example IdP {entity} behind TLS")
    run.assertEqual((entity, sso), (idp.origin + "/metadata", idp.origin + "/sso"))
    port = free_port()
    origin = f"https://{LOOPBACK}:{port}"
    settings = {"FLUX_PUBLIC_ORIGIN": origin, "FLUX_SAML_IDP_ENTITY": entity, "FLUX_SAML_IDP_SSO_URL": sso,
                "FLUX_SAML_IDP_CERT": str(idp.cert), "FLUX_SAML_NAMEID_FORMAT": EMAIL_FORMAT, "FLUX_SAML_JIT": "1",
                "FLUX_SAML_DOMAINS": "corp.example", "FLUX_SAML_EMAIL_ATTRIBUTE": MAIL}
    front = types.SimpleNamespace(ws=run.workspace(settings))
    owner = front.ws.call(front.ws.initialize("Studio", "Owner"), "login", {})["session"]
    run.serve(front, port)
    users = [{"name": "carol", "password": "carol-idp-password", "email": "carol@corp.example", "groups": ["Users"]},
             {"name": "dave", "password": "dave-idp-password", "email": "dave@elsewhere.example"}]
    browser = Browser(run.authority.ca)
    status, _, metadata = browser.open(origin + "/saml/metadata")
    run.assertEqual(status, 200)
    idp.register(metadata.encode(), users)

    def start(browser):
        status, location, page = browser.open(origin + "/saml/start", stop_at=lambda url: url.startswith(sso + "?"))
        run.assertIsNone(status, page)
        encoded = urllib.parse.parse_qs(urllib.parse.urlsplit(location).query)["SAMLRequest"][0]
        return location, zlib.decompress(base64.b64decode(encoded), -15).decode()

    def sign_in(browser, user, password):
        """The IdP's login form, then its self-submitting form to the assertion consumer service."""
        location, _ = start(browser)
        status, url, page = browser.open(location)
        run.assertEqual(status, 200, page)
        form = forms(page).forms[0]
        run.assertIn("SAMLRequest", form["fields"])
        status, url, page = browser.open(urllib.parse.urljoin(url, form["action"]),
                                         dict(form["fields"], user=user, password=password))
        run.assertEqual(status, 200, page)
        posted = forms(page).forms[0]
        run.assertEqual(posted["action"], origin + "/saml/acs")
        return posted

    def finish(browser, posted, fields=None):
        return browser.open(posted["action"], fields or posted["fields"])

    def key_of(page):
        found = forms(page).inputs.get("single-use key")
        run.assertTrue(found, page)
        return found

    def me(session):
        found = front.ws.call(session, "directory", {})
        return next((m["name"], m["role"], m["team"]) for m in found["members"] if m["id"] == found["me"])

    run.step("the AuthnRequest asks for the consumer URL over HTTP-Redirect; the IdP posts back a signed response")
    _, request = start(Browser(run.authority.ca))
    run.assertIn(f'AssertionConsumerServiceURL="{origin}/saml/acs"', request)
    run.assertIn(f"<saml:Issuer>{origin}/saml/metadata</saml:Issuer>", request)
    record = front.ws.call(owner, "domain-add", {"domain": "corp.example"})
    front.ws.org_domains.resolve = lambda name: [record["value"]] if name == record["record"] else []
    front.ws.call(owner, "domain-verify", {"domain": "corp.example"})
    posted = sign_in(browser, "carol", "carol-idp-password")
    document = base64.b64decode(posted["fields"]["SAMLResponse"]).decode()
    run.assertIn("Signature", document)
    run.assertIn(EMAIL_FORMAT, document)

    run.step("a verified email domain creates a viewer account at the first sign-in")
    status, _, page = finish(browser, posted)
    run.assertEqual(status, 200, page)
    carol = front.ws.call(key_of(page), "login", {})["session"]
    run.assertEqual(me(carol), ("carol@corp.example", "viewer", "Directory"))
    run.assertIsNone(browser.cookie("__Host-FluxSAML"))

    run.step("a used response, a changed response and an unverified domain are refused")
    run.assertEqual(finish(Browser(run.authority.ca), posted)[0], 401)
    again = Browser(run.authority.ca)
    start(again)  # A fresh request and cookie do not make the old response valid.
    run.assertEqual(finish(again, posted)[0], 401)
    other = Browser(run.authority.ca)
    tampered = sign_in(other, "carol", "carol-idp-password")
    changed = base64.b64decode(tampered["fields"]["SAMLResponse"]).replace(b"carol@corp.example", b"chris@corp.example")
    status, _, page = finish(other, tampered, dict(tampered["fields"], SAMLResponse=base64.b64encode(changed).decode()))
    run.assertEqual((status, json.loads(page)["error"]), (401, "Identity verification failed. Start again."))
    browser = Browser(run.authority.ca)
    status, _, page = finish(browser, sign_in(browser, "dave", "dave-idp-password"))
    run.assertEqual((status, json.loads(page)["error"]), (403, "No active workspace account for this identity."))

    run.step("saml-bind links a local member to the exact NameID")
    local = front.ws.call(owner, "issue", dict(name="Dave Local", role="member", team="Audio", days=0))
    front.ws.call(owner, "saml-bind", {"member": local["id"], "nameId": "dave@elsewhere.example"})
    browser = Browser(run.authority.ca)
    status, _, page = finish(browser, sign_in(browser, "dave", "dave-idp-password"))
    run.assertEqual(status, 200, page)
    run.assertEqual(me(front.ws.call(key_of(page), "login", {})["session"]), ("Dave Local", "member", "Audio"))

    run.step("a new IdP signing key is refused until the operator pins the new certificate")
    idp.restart()
    idp.register(metadata.encode(), users)
    browser = Browser(run.authority.ca)
    status, _, page = finish(browser, sign_in(browser, "carol", "carol-idp-password"))
    run.assertEqual(status, 401, page)
    front.ws.db.close()
    front.ws = run.workspace(settings)  # FLUX_SAML_IDP_CERT is read again at the restart.
    browser = Browser(run.authority.ca)
    status, _, page = finish(browser, sign_in(browser, "carol", "carol-idp-password"))
    run.assertEqual(status, 200, page)
    run.assertTrue(re.fullmatch(r"[\w-]{43}", key_of(page)))
