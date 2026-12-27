"""Collect the licenses of the libraries inside the FFmpeg that packaging/windows.ps1 pins.

    python packaging/ffmpeg-notices.py <bin folder of that FFmpeg>

Its build scripts, at the tag of the same release, name the source of each library. This
writes packaging/licenses/FFmpeg-libraries.txt and needs the network. Run it again
whenever the pinned FFmpeg changes. It stops when that has a library which is not below.
The Mac app and the AppImage have the FFmpeg of Homebrew and Ubuntu, see notices.py."""
import base64
from pathlib import Path
import io
import re
import subprocess
import sys
import tarfile
import tomllib

root = Path(__file__).resolve().parents[1]
dlls = {'avcodec-62': 'avcodec', 'avformat-62': 'avformat', 'avutil-60': 'avutil', 'swresample-6': 'swresample', 'swscale-9': 'swscale'}
# Name, build script (with the number of the source if it has several), license, the DLLs that contain it, and the files with its license.
LIBRARIES = """
AMF headers|50-amf|MIT|avcodec avutil|LICENSE.txt
aribb24|50-libaribb24|LGPL-3.0|avcodec|
Brotli|45-brotli|MIT|avcodec avformat|LICENSE
cairo|20-cairo|LGPL-2.1|avcodec|COPYING
Chromaprint|50-chromaprint|MIT AND LGPL-2.1|avformat|LICENSE.md
dav1d|50-dav1d|BSD-2-Clause|avcodec|COPYING
Fontconfig|35-fontconfig|MIT|avcodec avformat|COPYING
FreeType|50-freetype|FTL|avcodec avformat|docs/FTL.TXT
FriBidi|25-fribidi|LGPL-2.1|avcodec|
Game Music Emu|50-gme|LGPL-2.1|avformat|
GLib|10-glib|LGPL-2.1|avcodec|
GMP|25-gmp|LGPL-3.0|avformat|
HarfBuzz|45-harfbuzz|MIT|avcodec avformat|COPYING
Kvazaar|50-kvazaar|BSD-3-Clause|avcodec|LICENSE
LAME|50-libmp3lame|LGPL-2.0|avcodec|
LCEVCdec|50-lcevcdec|BSD-3-Clause-Clear|avcodec|COPYING LICENSE.md
libaom|50-aom|BSD-2-Clause AND AOM-Patent-1.0|avcodec|LICENSE PATENTS
libaribcaption|50-libaribcaption|MIT|avcodec|LICENSE
libbluray|50-libbluray|LGPL-2.1|avformat|
libffi|45-libffi|MIT|avcodec|LICENSE
libiconv|20-libiconv|LGPL-2.1|avcodec avformat|
libjxl, with Highway (Apache-2.0) and skcms|50-libjxl|BSD-3-Clause|avcodec|LICENSE PATENTS
libogg|25-libogg|BSD-3-Clause|avcodec avformat|COPYING
libopenmpt|50-openmpt|BSD-3-Clause|avformat|LICENSE
libpng|25-libpng|libpng-2.0|avcodec|LICENSE.md
librist, with Mbed TLS (Apache-2.0)|50-librist|BSD-2-Clause|avformat|COPYING
librsvg|99-librsvg|LGPL-2.1|avcodec|
libssh|50-libssh|LGPL-2.1|avformat|
libtheora|50-libtheora|BSD-3-Clause|avcodec|COPYING LICENSE
libudfread|45-libudfread|LGPL-2.1|avformat|
libva|50-libva|MIT|avcodec avutil|COPYING
libvorbis|45-libvorbis|BSD-3-Clause|avcodec avformat|COPYING
libvpl|50-onevpl|MIT|avcodec avutil|LICENSE
libvpx|50-libvpx|BSD-3-Clause|avcodec|LICENSE PATENTS
libwebp|50-libwebp|BSD-3-Clause|avcodec|COPYING PATENTS
libxml2|25-libxml2|MIT|avcodec avformat|Copyright
Little CMS|45-lcms2|MIT|avcodec|LICENSE
MinGW-w64 runtime and winpthreads|10-mingw|MIT AND BSD-3-Clause AND others|all|COPYING.MinGW-w64-runtime/COPYING.MinGW-w64-runtime.txt mingw-w64-libraries/winpthreads/COPYING
OpenAPV|50-openapv|BSD-3-Clause|avcodec|LICENSE
OpenCL ICD Loader|45-opencl:2|Apache-2.0|avutil|
opencore-amr|50-opencore-amr|Apache-2.0|avcodec|
OpenH264|50-openh264|BSD-2-Clause|avcodec|LICENSE
OpenJPEG|50-openjpeg|BSD-2-Clause|avcodec|LICENSE
OpenSSL|25-openssl|Apache-2.0|avformat|
Opus|50-libopus|BSD-3-Clause|avcodec|COPYING
Pango|30-pango|LGPL-2.0|avcodec|
PCRE2|45-pcre2|BSD-3-Clause|avcodec|LICENCE.md
pixman|45-pixman|MIT|avcodec|COPYING
rav1e|50-rav1e|BSD-2-Clause AND AOM-Patent-1.0|avcodec|LICENSE PATENTS
shaderc, with glslang and SPIRV-Tools|50-shaderc|Apache-2.0|swscale|
Snappy|50-snappy|BSD-3-Clause|avcodec|COPYING
SoXR|50-soxr|LGPL-2.1|swresample|LICENCE
SRT|50-srt|MPL-2.0|avformat|
SVT-AV1|50-svtav1|BSD-3-Clause-Clear AND AOM-Patent-1.0|avcodec|LICENSE.md LICENSE-BSD2.md PATENTS.md
TwoLAME|50-twolame|LGPL-2.1|avcodec|
uavs3d|50-uavs3d|BSD-3-Clause|avcodec|COPYING
VMAF|45-vmaf|BSD-2-Clause-Patent|avcodec|LICENSE
Vulkan Shim Loader|45-vulkan-loader|MIT|avutil|LICENSE
VVenC|50-vvenc|BSD-3-Clause-Clear|avcodec|LICENSE.txt
XZ Utils|25-xz|0BSD|avcodec|COPYING COPYING.0BSD
ZeroMQ|50-libzmq|MPL-2.0|avformat|
zlib|20-zlib|Zlib|avcodec avformat|LICENSE
Zstandard|45-zstd|BSD-3-Clause|avformat|LICENSE
"""
# Parts of those without a build script of their own, and the texts that many share.
EXTRA = {'glslang, in shaderc': 'https://raw.githubusercontent.com/KhronosGroup/glslang/main/LICENSE.txt',
         'skcms, in libjxl': 'https://skia.googlesource.com/skcms/+/refs/heads/main/LICENSE?format=TEXT',

         'cJSON, in librist': 'https://raw.githubusercontent.com/DaveGamble/cJSON/master/LICENSE',
         'NVIDIA codec headers, in avcodec and avutil': 'https://raw.githubusercontent.com/FFmpeg/nv-codec-headers/master/include/ffnvcodec/dynlink_loader.h',
         'GCC runtime libraries, in all of them. GPL-3.0 (see GPL-3.0.txt) with this exception': 'https://raw.githubusercontent.com/gcc-mirror/gcc/master/COPYING.RUNTIME',
         'LGPL-2.1': 'https://raw.githubusercontent.com/GNOME/glib/main/LICENSES/LGPL-2.1-or-later.txt',
         'LGPL-2.0': 'https://raw.githubusercontent.com/GNOME/pango/main/COPYING',
         'MPL-2.0': 'https://raw.githubusercontent.com/zeromq/libzmq/master/LICENSE'}
# What its options turn on beside these: parts of Windows, headers, and what only avfilter, avdevice or ffplay have, which FluxDesk leaves out.
OTHER = 'libass lv2 openal libzimg sdl2 vapoursynth schannel cuda-llvm ffnvcodec vaapi vulkan libplacebo version3 shared pthreads'.split()



def fetch(url):
    done = subprocess.run(['curl', '-sL', '--fail', '--retry', '3', '--max-time', '60', '-A', 'license-inventory', url], capture_output=True)
    if done.returncode or b'<html' in done.stdout[:500].lower():
        raise SystemExit(f'Could not get {url}')
    return base64.b64decode(done.stdout) if url.endswith('format=TEXT') else done.stdout


def raw(repo, commit, path):
    repo = repo.removesuffix('.git')
    if 'github.com' in repo:
        return f"https://raw.githubusercontent.com/{repo.split('github.com/')[1]}/{commit}/{path}"
    if 'googlesource' in repo:
        return f'{repo}/+/{commit}/{path}?format=TEXT'
    if 'sf.net' in repo:
        return f"https://sourceforge.net/p/{repo.split('/p/')[1]}/ci/{commit}/tree/{path}?format=raw"
    return f'{repo}/-/raw/{commit}/{path}'


def crate(name, version):
    """License and texts of a Rust crate."""
    texts, about = [], {}
    with tarfile.open(fileobj=io.BytesIO(fetch(f'https://static.crates.io/crates/{name}/{name}-{version}.crate')), mode='r:gz') as archive:
        for member in archive.getmembers():
            path = member.name.split('/')
            if len(path) != 2 or not member.isfile():
                continue
            if path[1] == 'Cargo.toml':
                about = tomllib.loads(archive.extractfile(member).read().decode('utf8'))['package']
            elif path[1].upper().startswith(('LICENSE', 'COPYING', 'NOTICE', 'COPYRIGHT')) and 'APACHE' not in path[1].upper():
                texts.append(archive.extractfile(member).read().decode('utf8', 'replace'))
    return about.get('license', 'see upstream license'), texts


if len(sys.argv) != 2:
    raise SystemExit(__doc__)
content = b''.join((Path(sys.argv[1])/(name+'.dll')).read_bytes() for name in dlls)
release = re.search(r'releases/download/(autobuild-[0-9-]+)/', (root/'packaging/windows.ps1').read_text(encoding='utf8'))[1]
scripts = {}
with tarfile.open(fileobj=io.BytesIO(fetch(f'https://codeload.github.com/FFmpeg-Builds/FFmpeg-Builds/tar.gz/refs/tags/{release}')), mode='r:gz') as archive:
    for member in archive.getmembers():
        if '/scripts.d/' in member.name and member.name.endswith('.sh') and member.isfile():
            scripts.setdefault(Path(member.name).stem, archive.extractfile(member).read().decode('utf8'))
libraries = [line.split('|') for line in LIBRARIES.strip().splitlines()]
known = ' '.join(name+' '+script for name, script, *_ in libraries).lower().replace('-', '')
short = {'libaribb24': 'aribb24', 'liblcevcdec': 'lcevcdec', 'liboapv': 'openapv', 'libopencoreamrnb': 'opencoreamr', 'libopencoreamrwb': 'opencoreamr',
         'libmp3lame': 'lame', 'libzmq': 'zeromq', 'lzma': 'xz', 'libharfbuzz': 'harfbuzz', 'iconv': 'libiconv'}
configuration = re.search(rb'--prefix=[^\0]*--enable-version3[^\0]*', content)[0]
for option in sorted(set(re.findall(rb'--enable-([a-z0-9_-]+)', configuration))):
    name = option.decode().replace('-', '')
    if option.decode() not in OTHER and name not in known and short.get(name, name.removeprefix('lib')) not in known:
        raise SystemExit(f'This FFmpeg has {option.decode()}, which this script does not know.')
lines = ['Libraries inside the FFmpeg of the Windows Full edition', '',
         f'FFmpeg-Builds {release} links these into the five DLLs that FluxDesk ships. FluxDesk itself uses Opus, libvpx,',
         'dav1d, SVT-AV1 and OpenH264. Its build scripts have the exact source of each, with changes if there are any:',
         f'https://github.com/FFmpeg-Builds/FFmpeg-Builds/tree/{release}/scripts.d',
         'Apache-2.0 is in OpenSSL.txt, LGPL-3.0 in LGPL-3.0.txt and GPL-3.0 in GPL-3.0.txt. All other licenses follow. Identical notices are grouped.', '']
texts = {}


def add(text, label):
    text = '\n'.join(line.rstrip() for line in text.replace('\r', '').strip().split('\n'))
    if text:
        texts.setdefault(re.sub(r'\s', '', text), (text, []))[1].append(label)


for name, script, license, where, files in libraries:
    script, _, part = script.partition(':')
    source = scripts[script]
    repo = re.search(rf'^SCRIPT_REPO{part}="?([^"\n]+)', source, re.M)[1]
    commit = re.search(rf'^SCRIPT_(?:COMMIT|REV){part}="?([^"\n]+)', source, re.M)[1]
    lines.append(f"{name}    {license}    {repo.removesuffix('.git')} {commit}    in {'all five' if where == 'all' else where.replace(' ', ', ')}")
    for file in files.split():
        add(fetch(raw(repo, commit, file)).decode('utf8', 'replace'), name)
lines += ['', 'Rust crates inside librsvg and rav1e. Those with a choice are used under Apache-2.0.', '']
for name, version in sorted({(n.decode(), v.decode()) for n, v in re.findall(rb'(?:vendor|registry/src/[^/]{1,80})/([A-Za-z0-9_-]+?)-(\d+\.\d+\.\d+[A-Za-z0-9.+-]*)/', content)}):
    license, found = crate(name, version)
    lines.append(f'{name} {version}    {license}    https://crates.io/crates/{name}/{version}')
    if 'Apache-2.0' not in license or ' AND ' in license:
        for text in found:
            add(text, f'{name} {version}')
for name, url in EXTRA.items():
    text = fetch(url).decode('utf8', 'replace')
    if url.endswith('.h'):
        text = re.sub(r'^ \* ?', '', text[text.index('/*')+2:text.index('*/')], flags=re.M)
    add(text, name)
for text, names in texts.values():
    lines += ['', '-'*70, ', '.join(dict.fromkeys(names)), '', text]
(root/'packaging/licenses/FFmpeg-libraries.txt').write_text('\n'.join(lines)+'\n', encoding='utf8')
print(f'{len(libraries)} libraries and {len(texts)} distinct texts collected.')
