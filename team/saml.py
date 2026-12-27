"""SAML 2.0 single sign-on for one identity provider.

The identity provider signs an assertion for this workspace. Only the signed
XML returned by the verifier is read. A successful sign-in shows the same
90-second single-use key as OpenID Connect.
"""
import base64
import hmac
import html
import re
import secrets
import sqlite3
import zlib
from datetime import datetime, timezone
from http.cookies import CookieError, SimpleCookie
from pathlib import Path
from urllib.parse import parse_qs, urlencode, urlsplit
from xml.sax.saxutils import escape, quoteattr

if __package__:
    from .identity import Error, domain_of, https, require
    from . import directory as accounts
    from .operations import integer
else:
    from identity import Error, domain_of, https, require
    import directory as accounts
    from operations import integer

PROTOCOL = "urn:oasis:names:tc:SAML:2.0:protocol"
ASSERTION = "urn:oasis:names:tc:SAML:2.0:assertion"
DSIG = "http://www.w3.org/2000/09/xmldsig#"
PERSISTENT = "urn:oasis:names:tc:SAML:2.0:nameid-format:persistent"
UNSPECIFIED = "urn:oasis:names:tc:SAML:1.1:nameid-format:unspecified"
BEARER = "urn:oasis:names:tc:SAML:2.0:cm:bearer"
SUCCESS = "urn:oasis:names:tc:SAML:2.0:status:Success"
POST = "urn:oasis:names:tc:SAML:2.0:bindings:HTTP-POST"
COOKIE = "__Host-FluxSAML"
FAILED = "Identity verification failed. Start again."
EXPIRED = "Invalid or expired browser sign-in. Start again."
SKEW = 120


def q(namespace, tag):
    return "{" + namespace + "}" + tag


def instant(value):
    """xs:dateTime in UTC. Some providers send seven fractional digits."""
    require(isinstance(value, str) and len(value) <= 40, FAILED, 401)
    value = re.sub(r"(\.\d{6})\d+", r"\1", value.replace("Z", "+00:00"))
    try:
        stamp = datetime.fromisoformat(value)
    except ValueError as exc:
        raise Error(FAILED, 401) from exc
    require(stamp.tzinfo is not None, FAILED, 401)
    return stamp.timestamp()


def iso(stamp):
    return datetime.fromtimestamp(stamp, timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def text_of(element):
    """Element text without child nodes. Splitting a value with a comment or an
    element is the classic way to make two readers see different identities."""
    require(element is not None and len(element) == 0 and element.text and element.text.strip(), FAILED, 401)
    return element.text.strip()


class Settings:
    def __init__(self, config):
        self.entity_id = config.get("FLUX_SAML_IDP_ENTITY", "")
        self.enabled = bool(self.entity_id)
        self.pending, self.seen = {}, {}
        if not self.enabled:
            return
        origin = config.get("FLUX_PUBLIC_ORIGIN", "").rstrip("/")
        require(https(origin, True), "Set FLUX_PUBLIC_ORIGIN to the workspace's HTTPS origin for SAML.")
        self.sso = config.get("FLUX_SAML_IDP_SSO_URL", "")
        u = urlsplit(self.sso)
        # Some providers identify the tenant in the query, so only the fragment and credentials are refused.
        require(u.scheme == "https" and u.hostname and not u.username and not u.password and not u.fragment
                and all(32 < ord(c) < 127 for c in self.sso), "Set FLUX_SAML_IDP_SSO_URL to an HTTPS sign-in URL.")
        require(len(self.entity_id) <= 1024 and all(32 < ord(c) < 127 for c in self.entity_id),
                "Set FLUX_SAML_IDP_ENTITY to the provider's entity ID.")
        try:
            self.cert = Path(config.get("FLUX_SAML_IDP_CERT", "")).read_text(encoding="ascii")
        except (OSError, UnicodeError) as exc:
            raise Error("Set FLUX_SAML_IDP_CERT to the provider's PEM signing certificate.") from exc
        require(self.cert.count("-----BEGIN CERTIFICATE-----") == 1 and len(self.cert) < 65536,
                "FLUX_SAML_IDP_CERT must contain exactly one PEM certificate.")
        self.sp, self.acs = origin + "/saml/metadata", origin + "/saml/acs"
        nameid = config.get("FLUX_SAML_NAMEID_FORMAT", "")
        self.formats = {PERSISTENT} | ({nameid} if nameid else set())
        self.jit = config.get("FLUX_SAML_JIT", "0") == "1"
        self.domains = frozenset(d.strip() for d in config.get("FLUX_SAML_DOMAINS", "").split(",") if d.strip())
        require(len(self.domains) <= 50 and all(accounts.DOMAIN.fullmatch(d) for d in self.domains),
                "Set FLUX_SAML_DOMAINS to up to 50 lowercase email domains, separated by commas.")
        require(self.domains or not self.jit, "FLUX_SAML_JIT needs FLUX_SAML_DOMAINS.")
        self.email = config.get("FLUX_SAML_EMAIL_ATTRIBUTE", "email")

    def metadata(self):
        return ("<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
                "<md:EntityDescriptor xmlns:md=\"urn:oasis:names:tc:SAML:2.0:metadata\" entityID=" + quoteattr(self.sp) + ">"
                "<md:SPSSODescriptor AuthnRequestsSigned=\"false\" WantAssertionsSigned=\"true\" "
                "protocolSupportEnumeration=\"" + PROTOCOL + "\">"
                "<md:NameIDFormat>" + PERSISTENT + "</md:NameIDFormat>"
                "<md:AssertionConsumerService Binding=\"" + POST + "\" Location=" + quoteattr(self.acs)
                + " index=\"0\" isDefault=\"true\"/></md:SPSSODescriptor></md:EntityDescriptor>").encode()

    def request(self, rid, now):
        return ("<samlp:AuthnRequest xmlns:samlp=\"" + PROTOCOL + "\" xmlns:saml=\"" + ASSERTION + "\" ID=\"" + rid
                + "\" Version=\"2.0\" IssueInstant=\"" + iso(now) + "\" Destination=" + quoteattr(self.sso)
                + " AssertionConsumerServiceURL=" + quoteattr(self.acs) + " ProtocolBinding=\"" + POST + "\">"
                "<saml:Issuer>" + escape(self.sp) + "</saml:Issuer>"
                "<samlp:NameIDPolicy Format=\"" + PERSISTENT + "\" AllowCreate=\"true\"/></samlp:AuthnRequest>").encode()

    def verify(self, document, now):
        """Check the signature with the pinned certificate, then read only the signed XML."""
        try:
            from lxml import etree
            from signxml import SignatureConfiguration, XMLVerifier
        except ImportError as exc:
            raise Error("Install the server's SAML dependencies.", 503) from exc
        lowered = document.lower()
        require(b"<!doctype" not in lowered and b"<!entity" not in lowered, FAILED, 401)
        parser = etree.XMLParser(resolve_entities=False, no_network=True, load_dtd=False, huge_tree=False)
        try:
            root = etree.fromstring(document, parser)
        except etree.XMLSyntaxError as exc:
            raise Error(FAILED, 401) from exc
        require(root.tag == q(PROTOCOL, "Response") and root.get("Destination") in (None, self.acs), FAILED, 401)
        code = root.find(q(PROTOCOL, "Status") + "/" + q(PROTOCOL, "StatusCode"))
        require(code is not None and code.get("Value") == SUCCESS, FAILED, 401)
        # One assertion in the whole document leaves no room for a wrapped substitute.
        everywhere = root.findall(".//" + q(ASSERTION, "Assertion"))
        require(len(everywhere) == 1 and root.find(".//" + q(ASSERTION, "EncryptedAssertion")) is None, FAILED, 401)
        whole = root.find(q(DSIG, "Signature")) is not None
        location = "./" if whole else "./" + q(ASSERTION, "Assertion") + "/"
        try:
            result = XMLVerifier().verify(document, x509_cert=self.cert, id_attribute="ID",
                                          expect_config=SignatureConfiguration(location=location, expect_references=1))
        except Exception as exc:  # Any failure in signature processing is a failed sign-in.
            raise Error(FAILED, 401) from exc
        signed = result.signed_xml
        require(signed is not None, FAILED, 401)
        if whole:
            require(signed.tag == q(PROTOCOL, "Response") and signed.get("ID") == root.get("ID"), FAILED, 401)
            inner = signed.findall(q(ASSERTION, "Assertion"))
            require(len(inner) == 1, FAILED, 401)
            assertion, answered = inner[0], signed.get("InResponseTo")
        else:
            require(signed.tag == q(ASSERTION, "Assertion"), FAILED, 401)
            assertion, answered = signed, None
        require(assertion.get("ID") == everywhere[0].get("ID") and assertion.get("Version") == "2.0", FAILED, 401)
        require(text_of(assertion.find(q(ASSERTION, "Issuer"))) == self.entity_id, FAILED, 401)
        require(instant(assertion.get("IssueInstant")) <= now + SKEW, FAILED, 401)
        conditions = assertion.find(q(ASSERTION, "Conditions"))
        require(conditions is not None, FAILED, 401)
        limit = None
        if conditions.get("NotBefore"):
            require(instant(conditions.get("NotBefore")) <= now + SKEW, FAILED, 401)
        if conditions.get("NotOnOrAfter"):
            limit = instant(conditions.get("NotOnOrAfter"))
            require(now - SKEW < limit, FAILED, 401)
        audiences = conditions.findall(q(ASSERTION, "AudienceRestriction"))
        require(audiences and all(self.sp in [text_of(a) for a in r.findall(q(ASSERTION, "Audience"))]
                                  for r in audiences), FAILED, 401)
        subject = assertion.find(q(ASSERTION, "Subject"))
        require(subject is not None, FAILED, 401)
        name = subject.find(q(ASSERTION, "NameID"))
        name_id = text_of(name)
        require(name.get("Format", UNSPECIFIED) in self.formats and accounts.SUBJECT.fullmatch(name_id), FAILED, 401)
        confirmed = None
        for confirmation in subject.findall(q(ASSERTION, "SubjectConfirmation")):
            data = confirmation.find(q(ASSERTION, "SubjectConfirmationData"))
            if confirmation.get("Method") != BEARER or data is None or not data.get("NotOnOrAfter"):
                continue
            until = instant(data.get("NotOnOrAfter"))
            if (data.get("Recipient") == self.acs and data.get("InResponseTo") and now - SKEW < until
                    and (not data.get("NotBefore") or instant(data.get("NotBefore")) <= now + SKEW)):
                confirmed = data.get("InResponseTo"), until
                break
        require(confirmed and answered in (None, confirmed[0]), FAILED, 401)
        email = None
        for attribute in assertion.iter(q(ASSERTION, "Attribute")):
            if attribute.get("Name") == self.email:
                values = attribute.findall(q(ASSERTION, "AttributeValue"))
                email = text_of(values[0]) if values else None
                break
        return dict(id=assertion.get("ID"), name_id=name_id, request=confirmed[0],
                    until=max(confirmed[1], limit or 0) + SKEW, email=email)


def start(ws, env):
    s = ws.saml
    require(s.enabled, "SAML sign-in unavailable.", 404)
    rid, session = "_" + secrets.token_hex(20), secrets.token_urlsafe(32)
    client = env.get("REMOTE_ADDR") or "unknown"
    with ws.lock:
        now = int(ws.clock())
        s.pending = {k: v for k, v in s.pending.items() if v[0] > now}
        # Anyone may start a sign-in, so one address gets a small share and cannot lock everyone else out.
        require(len(s.pending) < 512 and sum(v[-1] == client for v in s.pending.values()) < 32, "Try later.", 429)
        s.pending[rid] = (now + 300, session, client)
    deflate = zlib.compressobj(9, zlib.DEFLATED, -15)  # Raw DEFLATE for the HTTP-Redirect binding.
    encoded = base64.b64encode(deflate.compress(s.request(rid, now)) + deflate.flush()).decode()
    location = s.sso + ("&" if urlsplit(s.sso).query else "?") + urlencode({"SAMLRequest": encoded})
    # The provider answers with a cross-site POST, which a SameSite=Lax cookie would not accompany.
    return 302, [("Location", location), ("Content-Type", "text/plain"),
                 ("Set-Cookie", f"{COOKIE}={session}; Path=/; HttpOnly; Secure; SameSite=None; Max-Age=300")], b""


def metadata(ws, env):
    require(ws.saml.enabled, "SAML sign-in unavailable.", 404)
    return 200, [("Content-Type", "application/samlmetadata+xml")], ws.saml.metadata()


def account(ws, s, claims, now):
    """The active member linked to this NameID, created on first use in an email domain of this provider."""
    db = ws.db
    row = db.execute("""SELECT m.id,m.name,m.hash,m.expires,i.managed FROM identities i JOIN members m ON m.id=i.uid
        WHERE i.issuer=? AND i.sub=?""", (s.entity_id, claims["name_id"])).fetchone()
    # As for OpenID Connect, a provider vouches only for addresses in domains that it lists and the owner verified,
    # so it cannot create or keep accounts for another provider's people. A member the owner linked is exempt.
    domain = domain_of(claims["email"])
    owned = domain in s.domains and accounts.verified(ws, domain)
    if row:
        require(row["hash"] is not None and (row["expires"] == 0 or row["expires"] > now)
                and (owned or not row["managed"]), "No active workspace account for this identity.")
        return row["id"], row["name"]
    require(s.jit and owned, "No active workspace account for this identity.")
    ws.check_capacity()
    name = accounts.free_name(db, claims["email"])
    uid = accounts.create_member(ws, name, "viewer", "Directory", "saml", s.entity_id, claims["name_id"])
    ws.log(uid, "SAML created", "viewer · Directory")
    return uid, name


def acs(ws, env):
    s = ws.saml
    require(s.enabled, "SAML sign-in unavailable.", 404)
    require(env.get("CONTENT_TYPE", "").split(";")[0].strip() == "application/x-www-form-urlencoded",
            "Form data required.", 415)
    length = env.get("CONTENT_LENGTH", "")
    require(length.isdigit() and len(length) < 8 and int(length) <= 524288, "Request too large.", 413)
    try:
        form = parse_qs(env["wsgi.input"].read(int(length)).decode("ascii"), max_num_fields=4)
        encoded, = form["SAMLResponse"]
        document = base64.b64decode(re.sub(r"\s+", "", encoded), validate=True)
        session = SimpleCookie(env.get("HTTP_COOKIE", ""))[COOKIE].value
    except (ValueError, KeyError, CookieError, UnicodeError) as exc:
        raise Error(EXPIRED, 401) from exc
    require(0 < len(document) <= 262144, "Response too large.", 413)
    claims = s.verify(document, int(ws.clock()))
    with ws.lock, ws.db:
        now = int(ws.clock())
        expires, expected, _ = s.pending.get(claims["request"], (0, "", None))
        require(expires > now and hmac.compare_digest(session, expected), EXPIRED, 401)
        del s.pending[claims["request"]]
        s.seen = {k: v for k, v in s.seen.items() if v > now}
        require(claims["id"] not in s.seen, FAILED, 401)
        require(len(s.seen) < 10000, "Try later.", 429)
        s.seen[claims["id"]] = claims["until"]
        uid, name = account(ws, s, claims, now)
        key = accounts.issue_key(ws, uid, now)
        ws.log(uid, "verified SAML", "browser")
    page = ("<!doctype html><meta charset=utf-8><title>FluxDesk sign-in</title>"
            "<main><h1>FluxDesk</h1><p>Verified as <strong>" + html.escape(name) +
            "</strong>. Paste this single-use key into the workspace key field within 90 seconds.</p>"
            "<input readonly size=46 aria-label='Single-use key' value='" + key + "'>"
            "<p>Never share this key. Close this tab after signing in.</p></main>")
    return 200, [("Content-Type", "text/html; charset=utf-8"),
                 ("Set-Cookie", f"{COOKIE}=; Path=/; HttpOnly; Secure; SameSite=None; Max-Age=0")], page.encode()


def bind(ctx):
    s = ctx.ws.saml
    require(s.enabled, "SAML sign-in unavailable.", 404)
    require(ctx.owner)
    uid = integer(ctx.body.get("member"))
    name_id = ctx.body.get("nameId")
    require(uid in ctx.members, "Member not found.", 404)
    require(isinstance(name_id, str) and accounts.SUBJECT.fullmatch(name_id),
            "Enter the exact persistent NameID from the identity provider.", 400)
    require(not ctx.db.execute("SELECT 1 FROM identities WHERE uid=?", (uid,)).fetchone(),
            "This member already has a linked identity.", 409)
    try:
        ctx.db.execute("INSERT INTO identities VALUES (?,?,?,0)", (uid, s.entity_id, name_id))
    except sqlite3.IntegrityError as exc:
        raise Error("This identity is linked to another member.", 409) from exc
    ctx.log("SAML linked", str(uid))
    return {}


def unbind(ctx):
    s = ctx.ws.saml
    require(s.enabled and ctx.owner)
    uid = integer(ctx.body.get("member"))
    require(ctx.db.execute("DELETE FROM identities WHERE uid=? AND issuer=? AND managed=0",
                           (uid, s.entity_id)).rowcount, "No linked local account.", 404)
    ctx.ws.invalidate(uid)
    ctx.log("SAML removed", str(uid))
    return {}


def configure(ws, config):
    ws.saml = Settings(config)
    # Identities are keyed by issuer and subject, so a listed OIDC provider needs its own issuer.
    listed = {p.issuer for p in ws.identity.providers.values() if p.id != "default"}
    require(not ws.saml.enabled or ws.saml.entity_id not in listed,
            "Use different issuers for SAML and the OpenID Connect providers.")
    taken = {d for p in ws.identity.providers.values() for d in p.domains}
    require(not ws.saml.enabled or not ws.saml.domains & taken,
            "List each email domain for one provider only, SAML or OpenID Connect.")


def directory(ctx):
    return {"start": "/saml/start"} if ctx.ws.saml.enabled else None


ACTIONS = {"saml-bind": bind, "saml-unbind": unbind}
ROUTES = {("GET", "/saml/start"): start, ("GET", "/saml/metadata"): metadata, ("POST", "/saml/acs"): acs}
