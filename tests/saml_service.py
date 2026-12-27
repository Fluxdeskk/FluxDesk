import base64
import io
import json
import pathlib
import re
import sys
import tempfile
import time
import unittest
import zlib
from datetime import datetime, timedelta, timezone
from urllib.parse import parse_qs, urlencode, urlsplit

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
from team.service import Workspace, Error
from team import saml

try:
    from cryptography import x509
    from cryptography.hazmat.primitives import hashes, serialization
    from cryptography.hazmat.primitives.asymmetric import rsa
    from cryptography.x509.oid import NameOID
    from lxml import etree
    from signxml import XMLSigner, methods
except ImportError:
    XMLSigner = None

IDP, SSO = "https://idp.test/entity", "https://idp.test/sso?tenant=7"
SP, ACS = "https://desk.test/saml/metadata", "https://desk.test/saml/acs"


def iso(stamp):
    return datetime.fromtimestamp(stamp, timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def provider_keys(name):
    key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
    subject = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, name)])
    now = datetime.now(timezone.utc)
    cert = (x509.CertificateBuilder().subject_name(subject).issuer_name(subject).public_key(key.public_key())
            .serial_number(x509.random_serial_number()).not_valid_before(now - timedelta(days=1))
            .not_valid_after(now + timedelta(days=3650)).sign(key, hashes.SHA256()))
    return (key.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
                              serialization.NoEncryption()), cert.public_bytes(serialization.Encoding.PEM))


@unittest.skipIf(XMLSigner is None, "Install signxml, lxml and cryptography to test SAML sign-in.")
class Saml(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.key, cls.cert = provider_keys("idp.test")
        cls.other_key, cls.other_cert = provider_keys("attacker.test")

    def setUp(self):
        self.now = int(time.time())
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        folder = pathlib.Path(temp.name)
        self.db = folder / "test.sqlite"
        (folder / "idp.pem").write_bytes(self.cert)
        self.config = dict(FLUX_PUBLIC_ORIGIN="https://desk.test", FLUX_SAML_IDP_ENTITY=IDP,
                           FLUX_SAML_IDP_SSO_URL=SSO, FLUX_SAML_IDP_CERT=str(folder / "idp.pem"))
        self.ws = self.workspace(self.config)
        self.master = self.ws.initialize("Studio", "Owner")
        self.owner = self.ws.call(self.master, "login", {})["session"]
        user = self.ws.call(self.owner, "issue", dict(name="Bob", role="member", team="Audio", days=0))
        self.bob, self.bob_session = user["id"], self.ws.call(user["key"], "login", {})["session"]
        self.ws.call(self.owner, "saml-bind", {"member": self.bob, "nameId": "user-123"})

    def workspace(self, config):
        ws = Workspace(self.db, lambda: self.now, config)
        self.addCleanup(ws.db.close)
        return ws

    def http(self, method, path, body=b"", cookie="", content_type="application/x-www-form-urlencoded", ip="127.0.0.1"):
        env = dict(REQUEST_METHOD=method, PATH_INFO=path, CONTENT_TYPE=content_type,
                   CONTENT_LENGTH=str(len(body)), HTTP_COOKIE=cookie, REMOTE_ADDR=ip)
        env["wsgi.input"] = io.BytesIO(body)
        result = []
        output = b"".join(self.ws.application(env, lambda status, headers: result.append((status, headers))))
        status, headers = result[0]
        return int(status[:3]), dict(headers), output

    def start(self):
        status, headers, _ = self.http("GET", "/saml/start")
        self.assertEqual(status, 302)
        location = headers["Location"]
        self.assertTrue(location.startswith(SSO + "&SAMLRequest="))
        request = etree.fromstring(zlib.decompress(base64.b64decode(parse_qs(urlsplit(location).query)["SAMLRequest"][0]), -15))
        cookie = headers["Set-Cookie"]
        self.assertIn("HttpOnly; Secure; SameSite=None", cookie)
        return request, cookie.split(";")[0]

    def response(self, rid, *, assertion_id="_a1", name_id="user-123", fmt=saml.PERSISTENT, audience=SP,
                 recipient=ACS, issuer=IDP, until=None, email=None, extra="", whole=False, name_child=""):
        until = iso(self.now + 300 if until is None else until)
        attributes = (f'<saml:AttributeStatement><saml:Attribute Name="email"><saml:AttributeValue>{email}'
                      f'</saml:AttributeValue></saml:Attribute></saml:AttributeStatement>') if email else ""
        placeholder = '<ds:Signature xmlns:ds="http://www.w3.org/2000/09/xmldsig#" Id="placeholder"/>'
        return (f'<samlp:Response xmlns:samlp="{saml.PROTOCOL}" xmlns:saml="{saml.ASSERTION}" ID="_r1" Version="2.0" '
                f'IssueInstant="{iso(self.now)}" Destination="{ACS}" InResponseTo="{rid}"><saml:Issuer>{issuer}</saml:Issuer>'
                + (placeholder if whole else "") +
                f'<samlp:Status><samlp:StatusCode Value="{saml.SUCCESS}"/></samlp:Status>'
                f'<saml:Assertion ID="{assertion_id}" Version="2.0" IssueInstant="{iso(self.now)}">'
                f'<saml:Issuer>{issuer}</saml:Issuer>' + ("" if whole else placeholder) +
                f'<saml:Subject><saml:NameID Format="{fmt}">{name_id}{name_child}</saml:NameID>'
                f'<saml:SubjectConfirmation Method="{saml.BEARER}"><saml:SubjectConfirmationData InResponseTo="{rid}" '
                f'Recipient="{recipient}" NotOnOrAfter="{until}"/></saml:SubjectConfirmation></saml:Subject>'
                f'<saml:Conditions NotBefore="{iso(self.now - 60)}" NotOnOrAfter="{until}"><saml:AudienceRestriction>'
                f'<saml:Audience>{audience}</saml:Audience></saml:AudienceRestriction></saml:Conditions>'
                f'<saml:AuthnStatement AuthnInstant="{iso(self.now)}"/>{attributes}</saml:Assertion>{extra}</samlp:Response>')

    def sign(self, xml, key=None, cert=None, reference="_a1"):
        signer = XMLSigner(method=methods.enveloped, signature_algorithm="rsa-sha256", digest_algorithm="sha256",
                           c14n_algorithm="http://www.w3.org/2001/10/xml-exc-c14n#")
        root = signer.sign(etree.fromstring(xml.encode()), key=key or self.key, cert=(cert or self.cert).decode(),
                           reference_uri=reference)
        return etree.tostring(root)

    def post(self, document, cookie):
        form = urlencode({"SAMLResponse": base64.encodebytes(document).decode()}).encode()
        status, headers, output = self.http("POST", "/saml/acs", form, cookie)
        found = re.search(rb"value='([A-Za-z0-9_-]{43})'", output)
        return status, found[1].decode() if found else None

    def attempt(self, **options):
        request, cookie = self.start()
        sign = options.pop("sign", True)
        xml = self.response(request.get("ID"), **options)
        reference = "_r1" if options.get("whole") else options.get("assertion_id", "_a1")
        return self.post(self.sign(xml, reference=reference) if sign else xml.encode(), cookie)

    def test_metadata_and_request(self):
        status, headers, output = self.http("GET", "/saml/metadata")
        self.assertEqual((status, headers["Content-Type"]), (200, "application/samlmetadata+xml"))
        metadata = etree.fromstring(output)
        self.assertEqual(metadata.get("entityID"), SP)
        self.assertEqual(metadata.find(".//{*}AssertionConsumerService").get("Location"), ACS)
        request, cookie = self.start()
        self.assertTrue(cookie.startswith("__Host-FluxSAML="))
        self.assertEqual((request.get("Destination"), request.get("AssertionConsumerServiceURL")), (SSO, ACS))
        self.assertEqual(request.find("{*}Issuer").text, SP)
        self.assertIn(request.get("ID"), self.ws.saml.pending)
        self.assertEqual(self.ws.call(self.owner, "directory", {})["features"]["saml"], {"start": "/saml/start"})

    def test_start_limits(self):
        # One address holds at most 32 unanswered requests, so it cannot take every slot from everyone else.
        for _ in range(32):
            self.assertEqual(self.http("GET", "/saml/start", ip="198.51.100.1")[0], 302)
        self.assertEqual(self.http("GET", "/saml/start", ip="198.51.100.1")[0], 429)
        self.assertEqual(self.http("GET", "/saml/start", ip="198.51.100.2")[0], 302)
        # Expired requests stop counting, and the limit of 512 for the whole service still applies.
        self.now += 301
        self.assertEqual(self.http("GET", "/saml/start", ip="198.51.100.1")[0], 302)
        for n in range(511):
            self.assertEqual(self.http("GET", "/saml/start", ip=f"203.0.113.{n // 32}")[0], 302)
        self.assertEqual(self.http("GET", "/saml/start", ip="192.0.2.1")[0], 429)
        self.assertEqual(len(self.ws.saml.pending), 512)

    def test_sign_in(self):
        request, cookie = self.start()
        document = self.sign(self.response(request.get("ID")))
        status, key = self.post(document, cookie)
        self.assertEqual(status, 200)
        session = self.ws.call(key, "login", {})["session"]
        self.assertEqual(self.ws.call(session, "directory", {})["me"], self.bob)
        self.assertRaises(Error, self.ws.call, key, "login", {})
        # The request is single-use, and the assertion ID stays spent for a new request.
        self.assertEqual(self.post(document, cookie)[0], 401)
        request, cookie = self.start()
        self.assertEqual(self.post(self.sign(self.response(request.get("ID"))), cookie)[0], 401)
        # A signature over the whole response is accepted as well.
        request, cookie = self.start()
        whole = self.sign(self.response(request.get("ID"), assertion_id="_a2", whole=True), reference="_r1")
        self.assertEqual(self.post(whole, cookie)[0], 200)
        actions = [e["action"] for e in self.ws.call(self.owner, "audit", {})["events"]]
        self.assertEqual(actions.count("verified SAML"), 2)

    def test_rejections(self):
        for options in (dict(sign=False), dict(audience="https://other.test/saml/metadata"),
                        dict(recipient="https://other.test/saml/acs"), dict(issuer="https://idp.test/other"),
                        dict(until=self.now - 200), dict(fmt="urn:oasis:names:tc:SAML:2.0:nameid-format:transient"),
                        dict(name_child="<saml:Extra>admin</saml:Extra>"),
                        dict(extra=f'<saml:Assertion ID="_evil" Version="2.0" IssueInstant="{iso(self.now)}">'
                                   f'<saml:Issuer>{IDP}</saml:Issuer><saml:Subject><saml:NameID>admin</saml:NameID>'
                                   '</saml:Subject></saml:Assertion>')):
            self.assertEqual(self.attempt(**options)[0], 401, options)
        request, cookie = self.start()
        xml = self.response(request.get("ID"))
        self.assertEqual(self.post(self.sign(xml, self.other_key, self.other_cert), cookie)[0], 401)
        # The legitimate assertion moved into an extension, with a forged one in its place.
        signed = etree.fromstring(self.sign(xml))
        genuine = signed.find(saml.q(saml.ASSERTION, "Assertion"))
        forged = etree.fromstring(etree.tostring(genuine))
        forged.find(".//" + saml.q(saml.ASSERTION, "NameID")).text = "admin"
        extensions = etree.SubElement(signed, saml.q(saml.PROTOCOL, "Extensions"))
        signed.replace(genuine, forged)
        extensions.append(genuine)
        self.assertEqual(self.post(etree.tostring(signed), cookie)[0], 401)
        dtd = b'<?xml version="1.0"?><!DOCTYPE r [<!ENTITY x "y">]>' + self.sign(xml)
        self.assertEqual(self.post(dtd, cookie)[0], 401)
        # Cookie and request binding.
        document = self.sign(xml)
        self.assertEqual(self.post(document, "")[0], 401)
        self.assertEqual(self.post(document, "__Host-FluxSAML=" + "x" * 43)[0], 401)
        other_request, other_cookie = self.start()
        self.assertEqual(self.post(document, other_cookie)[0], 401)
        self.assertEqual(self.post(document, cookie)[0], 200)
        self.assertEqual(self.attempt(name_id="unlinked-9", assertion_id="_a9")[0], 403)
        status, _, _ = self.http("POST", "/saml/acs", b"{}", cookie, "application/json")
        self.assertEqual(status, 415)

    def test_just_in_time_accounts(self):
        self.ws = self.workspace(dict(self.config, FLUX_SAML_JIT="1", FLUX_SAML_DOMAINS="corp.test", FLUX_SEATS="3"))
        self.owner = self.ws.call(self.master, "login", {})["session"]
        self.ws.db.execute("INSERT INTO org_domains(name,token,verified,added) VALUES ('corp.test','t',1,0)")
        self.ws.db.commit()
        self.assertEqual(self.attempt(name_id="new-1", email="new@other.test")[0], 403)
        status, key = self.attempt(name_id="new-1", assertion_id="_a3", email="new@corp.test")
        self.assertEqual(status, 200)
        session = self.ws.call(key, "login", {})["session"]
        me = self.ws.call(session, "directory", {})
        member = next(m for m in me["members"] if m["id"] == me["me"])
        self.assertEqual((member["name"], member["role"], member["team"]), ("new@corp.test", "viewer", "Directory"))
        self.assertEqual(self.ws.db.execute("SELECT managed FROM identities WHERE uid=?", (me["me"],)).fetchone()[0], 1)
        self.assertRaises(Error, self.ws.call, self.owner, "rotate", {"id": me["me"]})
        self.assertEqual(self.attempt(name_id="new-2", assertion_id="_a4", email="two@corp.test")[0], 409)
        self.ws.call(self.owner, "directory-disable", {"member": me["me"]})
        self.assertRaises(Error, self.ws.call, session, "directory", {})
        self.assertEqual(self.attempt(name_id="new-1", assertion_id="_a5", email="new@corp.test")[0], 403)

    def test_domain_ownership(self):
        # Each email domain belongs to one provider. SAML creates and signs in accounts only in the domains it lists.
        listed = [dict(id="partner", issuer="https://partner.test/oidc", client="flux", secretEnv="PARTNER_SECRET",
                       authorize="https://partner.test/auth", token="https://partner.test/token",
                       jwks="https://partner.test/jwks", domains=["partner.test"], jit=True)]
        providers = self.db.parent / "providers.json"
        providers.write_text(json.dumps(listed))
        config = dict(self.config, FLUX_SAML_JIT="1", FLUX_SAML_DOMAINS="corp.test,corp-mail.test",
                      FLUX_OIDC_PROVIDERS=str(providers), PARTNER_SECRET="partner-secret")
        self.ws = self.workspace(config)
        self.ws.db.executemany("INSERT INTO org_domains(name,token,verified,added) VALUES (?,'t',1,0)",
                               [("corp.test",), ("partner.test",), ("other.test",)])
        self.ws.db.commit()
        count = lambda: self.ws.db.execute("SELECT COUNT(*) FROM members").fetchone()[0]
        members = count()
        # Another provider's verified domain, a verified domain that SAML does not list and a listed unverified one.
        for n, email in enumerate(("eve@partner.test", "eve@other.test", "eve@corp-mail.test")):
            self.assertEqual(self.attempt(name_id="eve-1", assertion_id=f"_e{n}", email=email), (403, None), email)
        self.assertEqual(count(), members)
        self.assertEqual(self.attempt(name_id="ann-1", assertion_id="_a2", email="ann@Corp.Test")[0], 200)
        # An account it created signs in only while its domain stays verified and listed for SAML.
        self.ws.db.execute("UPDATE org_domains SET verified=0 WHERE name='corp.test'")
        self.ws.db.commit()
        self.assertEqual(self.attempt(name_id="ann-1", assertion_id="_a3", email="ann@corp.test"), (403, None))
        self.ws.db.execute("UPDATE org_domains SET verified=1 WHERE name='corp.test'")
        self.ws.db.commit()
        self.assertEqual(self.attempt(name_id="ann-1", assertion_id="_a4", email="ann@corp.test")[0], 200)
        listed[0]["domains"].append("corp.test")
        providers.write_text(json.dumps(listed))
        self.ws = self.workspace(dict(config, FLUX_SAML_DOMAINS="corp-mail.test"))
        for n, email in enumerate(("ann@corp.test", "ann@partner.test")):
            self.assertEqual(self.attempt(name_id="ann-1", assertion_id=f"_a{n + 5}", email=email), (403, None), email)
        self.assertEqual(count(), members + 1)
        # A member that the owner linked does not depend on the email attribute.
        self.assertEqual(self.attempt(assertion_id="_a7", email="bob@partner.test")[0], 200)
        self.assertRaises(Error, Workspace, ":memory:", config=dict(config, FLUX_SAML_DOMAINS="corp.test,partner.test"))

    def test_linking_rules(self):
        user = self.ws.call(self.owner, "issue", dict(name="Cy", role="member", team="Audio", days=0))
        cy = self.ws.call(user["key"], "login", {})["session"]
        self.assertRaises(Error, self.ws.call, cy, "saml-bind", {"member": user["id"], "nameId": "cy-1"})
        self.assertRaises(Error, self.ws.call, self.owner, "saml-bind", {"member": user["id"], "nameId": "user-123"})
        self.assertRaises(Error, self.ws.call, self.owner, "saml-bind", {"member": self.bob, "nameId": "other"})
        self.assertRaises(Error, self.ws.call, self.owner, "saml-bind", {"member": user["id"], "nameId": "has space"})
        bob = self.ws.call(self.attempt()[1], "login", {"remember": True})["session"]
        self.ws.call(self.owner, "saml-unbind", {"member": self.bob})
        self.assertRaises(Error, self.ws.call, bob, "directory", {})
        self.assertRaises(Error, self.ws.call, self.owner, "saml-unbind", {"member": self.bob})
        self.assertEqual(self.attempt(assertion_id="_a2")[0], 403)

    def test_configuration(self):
        for bad in (dict(FLUX_PUBLIC_ORIGIN="http://desk.test"), dict(FLUX_SAML_IDP_SSO_URL="http://idp.test/sso"),
                    dict(FLUX_SAML_IDP_CERT="/missing.pem"), dict(FLUX_SAML_IDP_SSO_URL="https://idp.test/sso#x"),
                    dict(FLUX_SAML_JIT="1"), dict(FLUX_SAML_DOMAINS="Corp.test"),
                    dict(FLUX_SAML_DOMAINS="corp.test,not a domain")):
            self.assertRaises(Error, Workspace, ":memory:", config=dict(self.config, **bad))
        plain = Workspace(":memory:", config={})
        self.addCleanup(plain.db.close)
        self.assertFalse(plain.saml.enabled)


if __name__ == "__main__":
    unittest.main()
