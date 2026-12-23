"""Interoperability checks of optional Teams features against real servers.

Opt-in. Each check starts its server on 127.0.0.1 with throwaway data in a
temporary folder, configures a workspace as guides/teams.md describes, drives
it through the same code paths as a deployment and stops the server again.
A check whose server is not installed is skipped.

    python -B tests/interop/run.py [caldav] [mail] [oidc] [ldap] [saml]

Exit status 0 means every selected check passed, 77 that all of them were
skipped and 1 that one failed. Servers are found in build-tools/interop, or
FLUX_INTEROP_DIR, unless a variable names them:

    caldav  Radicale importable from this Python (pip install radicale).
    mail    GreenMail standalone: greenmail/greenmail-standalone-*.jar or
            FLUX_INTEROP_GREENMAIL, and a Java 17 runtime (FLUX_INTEROP_JAVA,
            JAVA_HOME or Homebrew openjdk).
    oidc    Dex built from source: bin/dex or FLUX_INTEROP_DEX
            (go build ./cmd/dex in a release checkout).
    ldap    GLAuth built from source: bin/glauth or FLUX_INTEROP_GLAUTH, and
            an upstream OpenLDAP slapd for password changes: openldap/libexec/slapd
            (configure --prefix=build-tools/interop/openldap --with-tls=openssl),
            FLUX_INTEROP_SLAPD or /usr/sbin/slapd. The slapd of macOS does not work:
            it passes every simple bind to Apple's password server.
    saml    The example identity provider of github.com/crewjam/saml:
            bin/saml-idp or FLUX_INTEROP_SAML_IDP (go build ./example/idp).

Every check needs the packages of the optional features: cryptography,
PyJWT, ldap3, signxml and lxml. Certificates come from a certificate
authority made for the run, which SSL_CERT_FILE makes the only one trusted.
"""
import importlib
import os
import sys
import tempfile
import time
import traceback

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from harness import Authority, Run, Skip  # noqa: E402

CHECKS = ("caldav", "mail", "oidc", "ldap", "saml")


def main(argv):
    names = argv or list(CHECKS)
    unknown = [n for n in names if n not in CHECKS]
    if unknown:
        print("Unknown checks:", ", ".join(unknown), "- choose from", ", ".join(CHECKS))
        return 2
    results = {}
    with tempfile.TemporaryDirectory(prefix="flux-interop-") as folder:
        try:
            authority = Authority(folder)
        except Skip as exc:
            print("Skipped:", exc)
            return 77
        # Only the run's own authority is trusted, by every client in this process and its servers.
        os.environ["SSL_CERT_FILE"] = str(authority.ca)
        os.environ["SSL_CERT_DIR"] = folder
        for name in names:
            started = time.monotonic()
            print(f"{name}:", flush=True)
            run = Run(name, authority)
            try:
                importlib.import_module(name + "_check").check(run)
                results[name] = "passed"
            except Skip as exc:
                results[name] = f"skipped ({exc})"
            except Exception:  # Report every failure and go on with the other checks.
                traceback.print_exc()
                results[name] = "FAILED after: " + (run.steps[-1] if run.steps else "setup")
            finally:
                run.close()
            print(f"{name}: {results[name]} in {time.monotonic() - started:.0f} s", flush=True)
    print()
    for name, result in results.items():
        print(f"{name:8} {result}")
    if any(r.startswith("FAILED") for r in results.values()):
        return 1
    return 77 if all(r.startswith("skipped") for r in results.values()) else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
