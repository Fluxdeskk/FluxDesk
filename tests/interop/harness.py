"""Shared pieces of the interoperability checks: a throwaway certificate
authority, server processes on loopback, a workspace served over HTTPS and a
scripted browser. Nothing here contacts a host other than 127.0.0.1."""
import contextlib
import html.parser
import http.cookiejar
import ipaddress
import os
import pathlib
import secrets
import select
import shutil
import socket
import socketserver
import ssl
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import urllib.error
import urllib.parse
import urllib.request
from datetime import datetime, timedelta, timezone

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
TOOLS = pathlib.Path(os.environ.get("FLUX_INTEROP_DIR") or ROOT / "build-tools" / "interop")
LOOPBACK = "127.0.0.1"


class Skip(Exception):
    """The server or a package that a check needs is not installed."""


def free_port():
    with socket.socket() as s:
        s.bind((LOOPBACK, 0))
        return s.getsockname()[1]


def tool(variable, *candidates):
    """An installed program from an environment variable or the interop folder."""
    for path in ([os.environ[variable]] if os.environ.get(variable) else []) + [str(c) for c in candidates]:
        found = shutil.which(path) if os.sep not in path else (path if os.access(path, os.X_OK) else None)
        if found:
            return found
    return None


class Authority:
    """A certificate authority that exists for one run, and certificates it issues."""

    def __init__(self, folder):
        try:
            from cryptography import x509
            from cryptography.hazmat.primitives import hashes, serialization
            from cryptography.hazmat.primitives.asymmetric import rsa
            from cryptography.x509.oid import ExtendedKeyUsageOID, NameOID
        except ImportError as exc:
            raise Skip("the cryptography package is missing") from exc
        self.x509, self.hashes, self.serialization, self.rsa = x509, hashes, serialization, rsa
        self.oid, self.usage = NameOID, ExtendedKeyUsageOID
        self.folder = pathlib.Path(folder)
        self.key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
        name = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, "FluxDesk interop test CA")])
        now = datetime.now(timezone.utc)
        self.cert = (x509.CertificateBuilder().subject_name(name).issuer_name(name)
                     .public_key(self.key.public_key()).serial_number(x509.random_serial_number())
                     .not_valid_before(now - timedelta(hours=1)).not_valid_after(now + timedelta(days=2))
                     .add_extension(x509.BasicConstraints(ca=True, path_length=0), critical=True)
                     .add_extension(x509.KeyUsage(False, False, False, False, False, True, True, False, False), critical=True)
                     .add_extension(x509.SubjectKeyIdentifier.from_public_key(self.key.public_key()), critical=False)
                     .sign(self.key, hashes.SHA256()))
        self.ca = self.folder / "ca.pem"
        self.ca.write_bytes(self.cert.public_bytes(serialization.Encoding.PEM))
        self.server, self.server_key = self.issue("server", ["localhost"], [LOOPBACK])

    def issue(self, label, names=(), ips=(), server=True, authority=None):
        """Writes <label>.pem and <label>.key and returns their paths. authority=(cert, key) signs
        with another CA, for example one that the workspace does not trust."""
        x509, hashes, serialization = self.x509, self.hashes, self.serialization
        issuer_cert, issuer_key = authority or (self.cert, self.key)
        key = self.rsa.generate_private_key(public_exponent=65537, key_size=2048)
        now = datetime.now(timezone.utc)
        builder = (x509.CertificateBuilder()
                   .subject_name(x509.Name([x509.NameAttribute(self.oid.COMMON_NAME, (list(names) or [label])[0])]))
                   .issuer_name(issuer_cert.subject).public_key(key.public_key())
                   .serial_number(x509.random_serial_number())
                   .not_valid_before(now - timedelta(hours=1)).not_valid_after(now + timedelta(days=2))
                   .add_extension(x509.BasicConstraints(ca=False, path_length=None), critical=True)
                   .add_extension(x509.SubjectKeyIdentifier.from_public_key(key.public_key()), critical=False)
                   .add_extension(x509.AuthorityKeyIdentifier.from_issuer_public_key(issuer_key.public_key()),
                                  critical=False))
        if server:
            sans = [x509.DNSName(n) for n in names] + [x509.IPAddress(ipaddress.ip_address(i)) for i in ips]
            builder = (builder.add_extension(x509.SubjectAlternativeName(sans), critical=False)
                       .add_extension(x509.KeyUsage(True, False, True, False, False, False, False, False, False),
                                      critical=True)
                       .add_extension(x509.ExtendedKeyUsage([self.usage.SERVER_AUTH]), critical=False))
        cert = builder.sign(issuer_key, hashes.SHA256())
        cert_path, key_path = self.folder / (label + ".pem"), self.folder / (label + ".key")
        cert_path.write_bytes(cert.public_bytes(serialization.Encoding.PEM))
        key_path.write_bytes(key.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
                                               serialization.NoEncryption()))
        key_path.chmod(0o600)
        return cert_path, key_path

    def stranger(self):
        """A separate CA that nothing trusts, for checks that certificates are verified."""
        x509, hashes = self.x509, self.hashes
        key = self.rsa.generate_private_key(public_exponent=65537, key_size=2048)
        name = x509.Name([x509.NameAttribute(self.oid.COMMON_NAME, "Untrusted interop CA")])
        now = datetime.now(timezone.utc)
        cert = (x509.CertificateBuilder().subject_name(name).issuer_name(name).public_key(key.public_key())
                .serial_number(x509.random_serial_number()).not_valid_before(now - timedelta(hours=1))
                .not_valid_after(now + timedelta(days=2))
                .add_extension(x509.BasicConstraints(ca=True, path_length=0), critical=True)
                .add_extension(x509.KeyUsage(False, False, False, False, False, True, True, False, False), critical=True)
                .add_extension(x509.SubjectKeyIdentifier.from_public_key(key.public_key()), critical=False)
                .sign(key, hashes.SHA256()))
        return cert, key

    def pkcs12(self, path, password, cert=None, key=None):
        """A keystore for Java servers, encrypted with algorithms every JDK reads."""
        from cryptography.hazmat.primitives.serialization import pkcs12, load_pem_private_key, PrivateFormat
        from cryptography.hazmat.primitives.serialization.pkcs12 import PBES
        cert = self.x509.load_pem_x509_certificate(pathlib.Path(cert or self.server).read_bytes())
        key = load_pem_private_key(pathlib.Path(key or self.server_key).read_bytes(), None)
        encryption = (PrivateFormat.PKCS12.encryption_builder().kdf_rounds(10000)
                      .key_cert_algorithm(PBES.PBESv1SHA1And3KeyTripleDESCBC).hmac_hash(self.hashes.SHA1())
                      .build(password.encode()))
        pathlib.Path(path).write_bytes(pkcs12.serialize_key_and_certificates(b"server", key, cert, [self.cert], encryption))
        return path


class Server:
    """One server process listening on loopback. Output goes to a log in the run folder."""

    def __init__(self, name, args, folder, ports, env=None, ready=None, timeout=60):
        self.name, self.args, self.folder, self.ports = name, [str(a) for a in args], pathlib.Path(folder), ports
        self.env, self.ready, self.timeout = env, ready, timeout
        self.log = self.folder / (name + ".log")
        self.process = None

    def start(self):
        handle = open(self.log, "ab")
        try:
            self.process = subprocess.Popen(self.args, cwd=self.folder, stdin=subprocess.DEVNULL, stdout=handle,
                                            stderr=subprocess.STDOUT, env=self.env, start_new_session=True)
        finally:
            handle.close()
        deadline = time.monotonic() + self.timeout
        pending = list(self.ports)
        while pending:
            if self.process.poll() is not None:
                raise AssertionError(f"{self.name} exited with {self.process.returncode}:\n{self.tail()}")
            if time.monotonic() > deadline:
                self.stop()
                raise AssertionError(f"{self.name} did not open port {pending[0]} in time:\n{self.tail()}")
            try:
                with socket.create_connection((LOOPBACK, pending[0]), timeout=1):
                    pending.pop(0)
            except OSError:
                time.sleep(0.2)
        while self.ready and not self.ready():
            if time.monotonic() > deadline:
                self.stop()
                raise AssertionError(f"{self.name} did not become ready:\n{self.tail()}")
            time.sleep(0.3)
        return self

    def stop(self):
        if self.process and self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(10)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait(10)
        self.process = None

    def restart(self):
        self.stop()
        return self.start()

    def tail(self, lines=40):
        try:
            return "\n".join(self.log.read_text(errors="replace").splitlines()[-lines:])
        except OSError:
            return ""


def owner_session(ws):
    """Sign in again after a restart, which ends every sign-in. The owner key is
    replaced offline, as --reset-owner does."""
    from team.service import digest
    token = secrets.token_urlsafe(32)
    with ws.db:
        ws.db.execute("UPDATE members SET hash=? WHERE role='owner'", (digest(token),))
    return ws.call(token, "login", {})["session"]


class Clock:
    """Wall-clock time with an adjustable offset, so a check can skip ahead."""

    def __init__(self):
        self.offset = 0

    def __call__(self):
        return time.time() + self.offset


class Run(unittest.TestCase):
    """The context of one check: a private folder, its servers and assertions."""

    def __init__(self, name, authority):
        super().__init__()
        self.name, self.authority = name, authority
        self.maxDiff = None
        self.stack = contextlib.ExitStack()
        self.folder = pathlib.Path(self.stack.enter_context(tempfile.TemporaryDirectory(prefix=f"flux-{name}-")))
        self.steps = []

    def runTest(self):  # unittest.TestCase needs a test method to exist.
        pass

    def step(self, text):
        self.steps.append(text)
        print(f"  {self.name}: {text}", flush=True)

    def server(self, name, args, ports, **options):
        process = Server(name, args, self.folder, ports, **options)
        self.stack.callback(process.stop)
        return process.start()

    def workspace(self, config, clock=None, path="workspace.sqlite"):
        from team.service import Workspace
        ws = Workspace(self.folder / path, clock or time.time, config)
        self.stack.callback(ws.db.close)
        return ws

    def serve(self, front, port):
        """A workspace's WSGI application over HTTPS on loopback, like a TLS proxy in front of it.
        front.ws can be replaced to restart the workspace behind the same origin."""
        from wsgiref.simple_server import make_server
        from team.service import LocalServer, QuietHandler

        threaded = LocalServer
        if not issubclass(LocalServer, socketserver.ThreadingMixIn):
            threaded = type("Threaded", (socketserver.ThreadingMixIn, LocalServer), {"daemon_threads": True})
        server = make_server(LOOPBACK, port, lambda env, respond: front.ws.application(env, respond), threaded,
                             QuietHandler)
        context = ssl.create_default_context(ssl.Purpose.CLIENT_AUTH)
        context.load_cert_chain(self.authority.server, self.authority.server_key)
        server.socket = context.wrap_socket(server.socket, server_side=True)
        thread = threading.Thread(target=server.serve_forever, name="workspace-https", daemon=True)
        thread.start()

        def stop():
            server.shutdown()
            server.server_close()
        self.stack.callback(stop)
        return f"https://{LOOPBACK}:{port}"

    def close(self):
        self.stack.close()


class TlsFront:
    """Terminates TLS on loopback for a server that cannot load a PEM certificate, like
    Apple's build of OpenLDAP. cut(data) can fail the network for data from the client:
    "before" drops the connection before the server sees the data, "after" before the
    server's answer reaches the client."""

    def __init__(self, run, backend_port):
        self.backend_port, self.cut = backend_port, None
        self.context = ssl.create_default_context(ssl.Purpose.CLIENT_AUTH)
        self.context.load_cert_chain(run.authority.server, run.authority.server_key)
        self.listener = socket.create_server((LOOPBACK, 0))
        self.port = self.listener.getsockname()[1]
        self.open = []
        threading.Thread(target=self.accept, name="tls-front", daemon=True).start()
        run.stack.callback(self.close)

    def accept(self):
        while True:
            try:
                raw, _ = self.listener.accept()
            except OSError:
                return
            threading.Thread(target=self.relay, args=(raw,), daemon=True).start()

    def relay(self, raw):
        try:
            client = self.context.wrap_socket(raw, server_side=True)
            backend = socket.create_connection((LOOPBACK, self.backend_port), timeout=10)
        except OSError:
            raw.close()
            return
        self.open += [client, backend]
        dropped = False
        try:
            # One thread per connection: an SSL object must not be read and written concurrently.
            while True:
                ready = [client] if client.pending() else select.select([client, backend], [], [], 120)[0]
                if not ready:
                    break
                if client in ready:
                    data = client.recv(65536)
                    if not data:
                        break
                    fault = self.cut(data) if self.cut else None
                    if fault == "before":
                        break
                    dropped = dropped or fault == "after"
                    backend.sendall(data)
                if backend in ready:
                    data = backend.recv(65536)
                    if not data or dropped:
                        break
                    client.sendall(data)
        except OSError:
            pass
        finally:
            for s in (client, backend):
                with contextlib.suppress(OSError):
                    s.close()

    def close(self):
        self.listener.close()
        for s in self.open:
            with contextlib.suppress(OSError):
                s.close()


class Form(html.parser.HTMLParser):
    """The forms of a page with their actions and fields."""

    def __init__(self):
        super().__init__()
        self.forms, self.inputs = [], {}

    def handle_starttag(self, tag, attrs):
        attrs = dict(attrs)
        if tag == "form":
            self.forms.append(dict(action=attrs.get("action") or "", method=(attrs.get("method") or "get").lower(),
                                   fields={}))
        elif tag in ("input", "button", "textarea") and self.forms and attrs.get("name"):
            self.forms[-1]["fields"][attrs["name"]] = attrs.get("value") or ""
        if tag == "input" and attrs.get("name"):
            self.inputs[attrs["name"]] = attrs.get("value") or ""
        if tag == "input" and attrs.get("aria-label") == "Single-use key":
            self.inputs["single-use key"] = attrs.get("value") or ""


def forms(page):
    parser = Form()
    parser.feed(page)
    return parser


class Browser:
    """Follows redirects and keeps cookies like a browser, and can stop before a
    redirect to a chosen address so that a check can alter it."""

    class Stop(Exception):
        def __init__(self, location):
            super().__init__(location)
            self.location = location

    def __init__(self, cafile):
        self.jar = http.cookiejar.CookieJar()
        self.stop_at = None
        browser = self

        class Redirects(urllib.request.HTTPRedirectHandler):
            def redirect_request(self, req, fp, code, msg, headers, newurl):
                if browser.stop_at and browser.stop_at(newurl):
                    raise Browser.Stop(newurl)
                return super().redirect_request(req, fp, code, msg, headers, newurl)

        context = ssl.create_default_context(cafile=str(cafile))
        self.opener = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(self.jar),
                                                  urllib.request.HTTPSHandler(context=context), Redirects())

    def open(self, url, fields=None, stop_at=None, headers=None):
        """(status, final URL, text) or, when stopped, (None, the redirect target, "")."""
        self.stop_at = stop_at
        data = urllib.parse.urlencode(fields).encode() if fields is not None else None
        request = urllib.request.Request(url, data, headers or {})
        try:
            with self.opener.open(request, timeout=20) as response:
                return response.status, response.url, response.read().decode("utf-8", "replace")
        except Browser.Stop as stop:
            return None, stop.location, ""
        except urllib.error.HTTPError as error:
            with error:
                return error.code, error.url, error.read().decode("utf-8", "replace")
        finally:
            self.stop_at = None

    def cookie(self, name):
        return next((c.value for c in self.jar if c.name == name), None)


def java():
    """A Java runtime that works. /usr/bin/java on macOS is only a stub without a JDK."""
    candidates = [os.environ.get("FLUX_INTEROP_JAVA"),
                  os.path.join(os.environ["JAVA_HOME"], "bin", "java") if os.environ.get("JAVA_HOME") else None,
                  "/opt/homebrew/opt/openjdk@21/bin/java", "/opt/homebrew/opt/openjdk@17/bin/java",
                  "/opt/homebrew/opt/openjdk/bin/java", "/usr/local/opt/openjdk/bin/java", shutil.which("java")]
    for candidate in filter(None, candidates):
        if os.access(candidate, os.X_OK):
            try:
                if subprocess.run([candidate, "-version"], capture_output=True, timeout=30).returncode == 0:
                    return candidate
            except (OSError, subprocess.TimeoutExpired):
                continue
    return None
