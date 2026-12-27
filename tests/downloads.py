"""Check the download history from packaging/downloads.py with made-up releases only."""
import csv
import importlib.util
import io
import json
from pathlib import Path
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("downloads", ROOT/"packaging/downloads.py")
downloads = importlib.util.module_from_spec(spec)
spec.loader.exec_module(downloads)


def release(tag, draft=False, **files):
    return {"tag_name":tag,"draft":draft,"assets":[{"name":name,"download_count":count} for name, count in files.items()]}


class Downloads(unittest.TestCase):
    def test_packages(self):
        for name, expected in {"FluxDesk-win64.zip":"Windows","FluxDesk-Lite-win-arm64.zip":"Windows","FluxDesk-Setup-win64.exe":"Windows","FluxDesk-1.0.0-win64-unsigned.msix":"Windows",
                               "FluxDesk-1.0.0-mac-arm64-local.zip":"macOS","FluxDesk-1.0.0-lite-linux-x86_64.tar.gz":"Linux",
                               "FluxDesk-1.0.0-linux-aarch64.flatpak":"Linux","FluxDesk-team-server-1.0.0.zip":"Teams server",
                               "FluxDesk-source-1.0.0.zip":None,"SHA256SUMS.txt":None,"win64-release.json":None,
                               "FluxDesk-1.0.0-mac-arm64-local.zip.sha256":None}.items():
            self.assertEqual(downloads.system(name),expected,name)

    def test_pages(self):
        pages = [[release(f"v{i}") for i in range(100)],[release("v100")]]
        asked = []
        def fetch(request, timeout):
            asked.append(request)
            return io.BytesIO(json.dumps(pages[len(asked)-1]).encode())
        self.assertEqual(len(downloads.releases("a/b","secret",fetch)),101)
        self.assertEqual([r.full_url.rsplit("=",1)[1] for r in asked],["1","2"])
        self.assertTrue(all(r.full_url.startswith("https://api.github.com/repos/a/b/") and r.get_header("Authorization")=="Bearer secret" for r in asked))

    def test_history(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder)/"downloads.csv"
            for date, count in (("2026-12-22",3),("2026-12-23",5),("2026-12-23",6)):
                found = [release("v1",**{"FluxDesk-win64.zip":count,"SHA256SUMS.txt":9}),release("v2",draft=True,**{"FluxDesk-win64.zip":1})]
                downloads.record(path,downloads.rows(found,date))
            with path.open(encoding="utf-8",newline="") as file:
                rows = list(csv.DictReader(file))
            self.assertEqual([(r["date"],r["release"],r["system"],r["downloads"]) for r in rows],
                             [("2026-12-22","v1","Windows","3"),("2026-12-23","v1","Windows","6")])
            self.assertIn("Total",downloads.summary(downloads.rows(found,date)))


if __name__ == "__main__":
    unittest.main()
