"""Exercise the desktop client against a loopback workspace requiring mutual TLS."""
import hashlib
import os
from pathlib import Path
import ssl
import subprocess
import sys
import tempfile
import threading
from wsgiref.simple_server import make_server, WSGIRequestHandler

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from team.service import Workspace


class VerifiedClient(WSGIRequestHandler):
    def get_environ(self):
        env = super().get_environ()
        leaf = self.connection.getpeercert(binary_form=True)
        env.update({"wsgi.url_scheme": "https", "HTTPS": "on", "SSL_CLIENT_VERIFY": "SUCCESS",
                    "SSL_CLIENT_CERT": ssl.DER_cert_to_PEM_cert(leaf)})
        return env


def run(binary, root):
    config = root/"test.cnf"
    config.write_text("[req]\ndistinguished_name=dn\n[dn]\n", encoding="ascii")
    def openssl(*args):
        subprocess.run(["openssl", *args], cwd=root, env={**os.environ, "OPENSSL_CONF": str(config)}, check=True)

    key = ["-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1", "-nodes"]
    openssl("req", "-new", "-x509", *key, "-days", "1", "-subj", "/CN=FluxTestCA",
            "-keyout", "ca.key", "-out", "ca.pem", "-addext", "basicConstraints=critical,CA:TRUE")
    for name in ("server", "client"):
        openssl("req", "-new", *key, "-subj", "/CN=" + name, "-keyout", name+".key", "-out", name+".csr")
        usage = "serverAuth\nsubjectAltName=IP:127.0.0.1" if name == "server" else "clientAuth"
        (root/"ext").write_text("basicConstraints=critical,CA:FALSE\nextendedKeyUsage="+usage+"\n", encoding="ascii")
        openssl("x509", "-req", "-in", name+".csr", "-CA", "ca.pem", "-CAkey", "ca.key", "-CAcreateserial",
                "-days", "1", "-out", name+".pem", "-extfile", "ext")
    openssl("pkcs12", "-export", "-inkey", "client.key", "-in", "client.pem", "-passout", "pass:fixture",
            "-out", "client.p12")
    leaf = ssl.PEM_cert_to_DER_cert((root/"client.pem").read_text())
    pin = hashlib.sha256(leaf).hexdigest()
    ws = Workspace(root/"db.sqlite", config={"FLUX_DEVICE_CERTS": '{"1":["'+pin+'"]}'})
    try:
        token = ws.initialize("Test", "Owner")
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(root/"server.pem", root/"server.key")
        context.load_verify_locations(root/"ca.pem")
        context.verify_mode = ssl.CERT_REQUIRED
        with make_server("127.0.0.1", 0, ws.application, handler_class=VerifiedClient) as server:
            server.socket = context.wrap_socket(server.socket, server_side=True)
            worker = threading.Thread(target=server.serve_forever, daemon=True)
            worker.start()
            try:
                subprocess.run([binary, "--tls-session", f"https://127.0.0.1:{server.server_port}",
                                root/"ca.pem", root/"client.p12"], input=token+"\n", text=True, check=True,
                               env={**os.environ, "QT_QPA_PLATFORM":"offscreen"}, timeout=18)
            finally:
                server.shutdown()
                worker.join()
    finally:
        ws.db.close()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as temp:
        run(Path(sys.argv[1]).resolve(), Path(temp))
