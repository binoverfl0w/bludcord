#!/bin/bash
# Private static dependencies for the Apple Silicon helper. No Homebrew paths in the app.
set -eu
cd "$(dirname "$0")/../.."
base=$PWD/.libs/macos
out=$base/out
mkdir -p "$base"/{got,src} "$out/licenses"
export MACOSX_DEPLOYMENT_TARGET=15.0 CC=clang CXX=clang++
export PKG_CONFIG_PATH="$out/lib/pkgconfig" PKG_CONFIG_LIBDIR="$out/lib/pkgconfig"
export CFLAGS=-O2 CXXFLAGS=-O2
jobs=${JOBS:-$(sysctl -n hw.ncpu)}
n=$((jobs / 4 + 1))
fetch() {
    local file=$base/got/$1
    if ! echo "$2  $file" | shasum -a 256 -c - >/dev/null 2>&1; then
        curl -fsSL --retry 3 --proto '=https' --proto-redir '=https' -o "$file.part" "$3"
        echo "$2  $file.part" | shasum -a 256 -c -
        mv "$file.part" "$file"
    fi
}
take() {
    fetch "$1.tar" "$2" "$3"
    rm -rf "$base/src/$1"
    mkdir -p "$base/src/$1"
    cd "$base/src/$1"
    tar xf "$base/got/$1.tar" --strip-components=1
    cp "$4" "$out/licenses/$1"
}
configure() {
    ./configure --prefix="$out" --disable-shared --enable-static "$@"
    make -j"$n"
    make install
}
meson_static() {
    meson setup b --prefix="$out" --libdir=lib --buildtype=release -Ddefault_library=static "$@"
    ninja -C b -j"$n" install
}
dave() {
    fetch libdave.zip 111e46c61f2fa7ef23c7a2f7840330e59bcdb75e77728d2244536a031e601e02 https://github.com/discord/libdave/releases/download/v1.3.0/cpp/libdave-macOS-ARM64-boringssl.zip
    unzip -qo "$base/got/libdave.zip" -d "$base/libdave"
    cp "$base/libdave/licenses/"* "$out/licenses/"
}
ssl() {
    take openssl cb6a1080edd2f71fd0cf785d57df479fe67998aa166151f407cb50e50db8fc62 https://www.openssl.org/source/openssl-4.1.1.tar.gz LICENSE.txt
    ./Configure darwin64-arm64-cc no-shared no-tests no-apps no-docs no-engine no-module --prefix="$out" --libdir=lib
    make -j"$n"
    make install_sw
}
http() {
    take curl fc2186817a3966cc99567da5d7284bcd5ed0538d654a634f666ebeeeebe4b174 https://curl.se/download/curl-8.24.0.tar.xz COPYING
    configure --with-openssl="$out" --with-ca-bundle=/etc/ssl/cert.pem --without-ca-path --enable-websockets \
        --without-zlib --without-libpsl --without-brotli --without-zstd --without-nghttp2 --without-libidn2 --without-libssh2 \
        --disable-ldap --disable-manual --disable-docs --disable-ftp --disable-file --disable-dict --disable-telnet --disable-tftp \
        --disable-pop3 --disable-imap --disable-smtp --disable-smb --disable-gopher --disable-mqtt --disable-rtsp
}
sodium() {
    take libsodium 7a43b97568d3a6b6dbfe1ccef8f13a7a0a04d8ec06499c0353014d5bfe47adf4 https://download.libsodium.org/libsodium/releases/libsodium-1.0.23.tar.gz LICENSE
    configure
}
opus() {
    take opus 6ffcb593207be92584df15b32466ed64bbec99109f007c82205f0194572411a1 https://downloads.xiph.org/releases/opus/opus-1.6.1.tar.gz COPYING
    configure --disable-doc --disable-extra-programs
}
noise() {
    take rnnoise 90fce4b00b9ff24c08dbfe31b82ffd43bae383d85c5535676d28b0a2b11c0d37 https://github.com/xiph/rnnoise/releases/download/v0.2/rnnoise-0.2.tar.gz COPYING
    # RNNoise 0.2's NEON code includes this Opus header but its archive omits it.
    export CPPFLAGS="-I$base/src/opus/celt -I$out/include/opus"
    configure --disable-examples --disable-doc
}
webrtc() {
    take webrtc-audio-processing 95552fc17faa0202133707bbb3727e8c2cf64d4266fe31bfdb2298d769c1db75 https://freedesktop.org/software/pulseaudio/webrtc-audio-processing/webrtc-audio-processing-1.3.tar.gz COPYING
    export CXXFLAGS='-O2 -include cstdint'
    meson_static --wrap-mode=forcefallback
    cp b/subprojects/abseil-cpp-*/libabsl_*.a "$out/lib/"
    cp subprojects/abseil-cpp-*/LICENSE "$out/licenses/abseil"
}
dav1d() {
    take dav1d 76ad07ab121d68407b64a6f50f540c90ca0b066d178bdc9adbea14acf4ce25a9 https://code.videolan.org/videolan/dav1d/-/archive/1.5.5/dav1d-1.5.5.tar.gz COPYING
    meson_static -Denable_tools=false -Denable_tests=false
}
ffmpeg() {
    take ffmpeg 1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433 https://ffmpeg.org/releases/ffmpeg-9.1.tar.xz COPYING.LGPLv2.1
    configure --disable-programs --disable-doc --disable-autodetect --disable-network --disable-avdevice --disable-avfilter \
        --disable-everything --enable-libdav1d --enable-videotoolbox --pkg-config-flags=--static \
        --enable-decoder=h264,hevc,vp8,vp9,mpeg4,mjpeg,gif,opus,vorbis,aac,mp3,mp3float,flac,alac,ac3,pcm_s16le,pcm_s24le,pcm_s32le,pcm_f32le,pcm_u8,pcm_s16be,libdav1d \
        --enable-encoder=h264_videotoolbox --enable-demuxer=mov,matroska,ogg,mp3,wav,flac,aac,gif --enable-parsers --enable-bsfs
}
build() {
    local stamp="$out/.$1" recipe
    recipe=$(declare -f "$1" configure take meson_static | shasum -a 256)
    if [ "$(cat "$stamp" 2>/dev/null || true)" != "$recipe" ]; then
        echo "Building $1"
        ("$1") >"$base/$1.log" 2>&1
        echo "$recipe" > "$stamp"
    fi
}
trap 'for log in "$base"/*.log; do if grep -qiE "error:|failed:|fatal:" "$log"; then tail -20 "$log"; fi; done' ERR
build dave
(build ssl; build http) & net=$!
(build dav1d; build ffmpeg) & video=$!
(build opus; build noise; build sodium) & audio=$!
build webrtc & speech=$!
bad=0
for pid in "$net" "$video" "$audio" "$speech"; do wait "$pid" || bad=1; done
if [ "$bad" != 0 ]; then echo "See $base/*.log for failed libraries" >&2; exit 1; fi
