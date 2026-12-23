"""Create stable ZIPs with normalized entry order, permissions and timestamps."""
from pathlib import Path
from shutil import copyfileobj
import sys
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo


def write_archive(path, root, files, prefix=""):
    root = root.resolve()
    with ZipFile(path, "w") as archive:
        for relative in sorted(set(files), key=lambda p:p.as_posix()):
            source = root / relative
            if source.is_symlink() or not source.resolve(strict=True).is_relative_to(root):
                raise ValueError("Unexpected source outside packaging root.")
            info = ZipInfo(prefix + relative.as_posix(), date_time=(1980,1,1,0,0,0))
            info.create_system = 3
            info.external_attr = (0o100755 if relative.suffix==".sh" else 0o100644) << 16
            info.compress_type = ZIP_DEFLATED
            with source.open("rb") as stream, archive.open(info,"w") as entry:
                copyfileobj(stream, entry, 1024*1024)
        print(path.name, len(archive.namelist()), "files")


if __name__ == "__main__":
    folder, dest = map(Path, sys.argv[1:])
    files = [p.relative_to(folder) for p in folder.rglob("*") if p.is_file()]
    write_archive(dest,folder,files,folder.name+"/")
