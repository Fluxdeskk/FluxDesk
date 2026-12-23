"""Manually check a signed release manifest or verify an already downloaded package."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import tempfile
from urllib.parse import urlsplit
from urllib.request import build_opener, HTTPRedirectHandler


class NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, *args):
        return None


def fetch(source, suffix, limit):
    if "://" in source:
        url = urlsplit(source)
        if (url.scheme != "https" or not url.hostname or url.username is not None
                or url.password is not None or url.query or url.fragment):
            raise ValueError("Use a direct HTTPS release manifest URL without credentials, query or fragment.")
        handle = build_opener(NoRedirect()).open(source+suffix,timeout=10)
    else:
        handle = Path(source+suffix).open("rb")
    with handle:
        content = handle.read(limit+1)
    if not 0 < len(content) <= limit:
        raise ValueError("Invalid manifest or signature size.")
    return content


def version(value):
    if not isinstance(value,str) or not re.fullmatch(r"[0-9]{1,6}\.[0-9]{1,6}\.[0-9]{1,6}",value):
        raise ValueError("Invalid release version.")
    return tuple(map(int,value.split(".")))


def verify(source, public_key, current, package):
    body = fetch(source,"",65536)
    signature = fetch(source,".sig",8192)
    with tempfile.TemporaryDirectory() as folder:
        path = Path(folder)/"manifest.sig"
        path.write_bytes(signature)
        subprocess.run(["openssl","dgst","-sha256","-verify",str(public_key.resolve(strict=True)),
                        "-signature",str(path)],input=body,check=True,stdout=subprocess.DEVNULL,timeout=15)
    data = json.loads(body)
    if not isinstance(data,dict) or data.get("product")!="FluxDesk" or not isinstance(data.get("sha256"),dict):
        raise ValueError("Invalid FluxDesk release manifest.")
    latest = version(data.get("version"))
    if latest < version(current):
        raise ValueError("Refusing a release older than the supplied installed version.")
    if package:
        expected = data["sha256"].get(package.name)
        if not isinstance(expected,str) or not re.fullmatch(r"[a-fA-F0-9]{64}",expected):
            raise ValueError("Package absent from the signed manifest.")
        with package.open("rb") as stream:
            if hashlib.file_digest(stream,"sha256").hexdigest()!=expected.lower():
                raise ValueError("Package hash mismatch.")
        print("Verified package",package.name)
    print("Update available" if latest>version(current) else "Up to date",data["version"])


if __name__=="__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest",required=True,help="Local release.json or a direct HTTPS URL. Expects .sig alongside it.")
    parser.add_argument("--public-key",type=Path,required=True,help="Trusted release public key obtained independently")
    parser.add_argument("--current",required=True,help="Installed version such as 0.8.0")
    parser.add_argument("--package",type=Path,help="Verify a locally downloaded file before installing manually")
    args = parser.parse_args()
    try:
        verify(args.manifest,args.public_key,args.current,args.package)
    except (OSError,ValueError,subprocess.SubprocessError) as error:
        parser.exit(1,"Verification failed. "+str(error)+"\n")
