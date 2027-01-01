#!/bin/bash
# Intel Homebrew builds the entire FFmpeg dependency tree from source,
# including another Python. Build only the libraries used by FluxDesk.
set -euo pipefail
prefix="${RUNNER_TEMP:?}/flux-media"
mkdir -p "$prefix/src"
cd "$prefix/src"
export MACOSX_DEPLOYMENT_TARGET=13.0
fetch() {
    local archive=${1##*/}
    if [[ ! -f "$archive" ]]; then
        curl -fLsS --retry 6 --retry-all-errors --max-time 300 "$1" -o "$archive"
    fi
    echo "$2  $archive" | shasum -a 256 -c -
    tar -xf "$archive"
}
fetch https://downloads.xiph.org/releases/opus/opus-1.5.2.tar.gz \
    65c1d2f78b9f2fb20082c38cbe47c951ad5839345876e46941612ee87f9a7ce1
fetch https://ffmpeg.org/releases/ffmpeg-8.1.4.tar.xz \
    8155bdaf6640bfcec206d543a152832d1737a225eb64edf7d9e4f912f0f04bac
cmake -S opus-1.5.2 -B opus-build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$prefix" \
    -DOPUS_INSTALL_PKG_CONFIG_MODULE=ON -DBUILD_SHARED_LIBS=OFF
cmake --build opus-build --target install --parallel 4
export PKG_CONFIG_PATH="$prefix/lib/pkgconfig:${PKG_CONFIG_PATH:-}"
pkg-config --modversion opus
cd ffmpeg-8.1.4
./configure --prefix="$prefix" --enable-shared --disable-static --disable-programs --disable-doc \
    --disable-avdevice --disable-avfilter --disable-swresample \
    --disable-everything --disable-autodetect --disable-x86asm --enable-videotoolbox --enable-libopus \
    --enable-encoder=h264_videotoolbox,hevc_videotoolbox,libopus,aac --enable-decoder=h264,hevc,vp9,libopus \
    --enable-hwaccel=h264_videotoolbox,hevc_videotoolbox,vp9_videotoolbox \
    --enable-protocol=file --enable-muxer=mp4 --enable-bsf=extract_extradata
make -j4 install
# What packaging/mac-bundle.py puts into the app about these, in the form in which Homebrew keeps it.
cp LICENSE.md COPYING.LGPLv2.1 "$prefix/"
cp ../opus-1.5.2/COPYING "$prefix/COPYING-opus"
mkdir -p "$prefix/.brew"
cat > "$prefix/.brew/ffmpeg.rb" <<'EOF'
  url "https://ffmpeg.org/releases/ffmpeg-8.1.4.tar.xz",
      opus: "https://downloads.xiph.org/releases/opus/opus-1.5.2.tar.gz"
  version "8.1.4 with Opus 1.5.2 inside"
  license all_of: ["LGPL-2.1-or-later", "BSD-3-Clause"]

EOF
echo "FFMPEG_ROOT=$prefix" >> "$GITHUB_ENV"
