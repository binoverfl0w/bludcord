#!/bin/sh
# Builds what bludcord-av needs on Windows, cross-built on Ubuntu 24.04 with llvm-mingw, into
# .libs/windows/out, to be linked in: FFmpeg with no more than is played here, dav1d, OpenH264, curl
# with WebSockets and Schannel, RNNoise, WebRTC's audio processing, opus, libsodium and OpenSSL's
# libcrypto. For the release; who builds for themselves uses what is installed.
set -eu
cd "$(dirname "$0")/../.."
top=$PWD/.libs
win=$top/windows
out=$win/out
jobs=6
[ ! -f "$out/whole" ] || exit 0
rm -rf "$win/src" "$out"
mkdir -p "$win/src" "$win/got" "$out/lib/pkgconfig" "$out/licenses"

# The cross compiler: llvm-mingw 20261215, unless LLVM_MINGW names one already unpacked.
if [ -z "${LLVM_MINGW:-}" ]; then
    LLVM_MINGW=$top/llvm-mingw
    if [ ! -x "$LLVM_MINGW/bin/x86_64-w64-mingw32-clang" ]; then
        tool=$win/got/llvm-mingw.tar.xz
        sum=7f4e94c4c3a22644d55d161c15c3c0cb4aae2373a83af87e460bb8c0af7058be
        if ! echo "$sum  $tool" | sha256sum -c --status 2>/dev/null; then
            curl -fsSL --retry 3 --proto '=https' --proto-redir '=https' -o "$tool" \
                https://github.com/mstorsjo/llvm-mingw/releases/download/20261215/llvm-mingw-20261215-ucrt-ubuntu-22.04-x86_64.tar.xz
            echo "$sum  $tool" | sha256sum -c --status || { echo "llvm-mingw: wrong checksum" >&2; exit 1; }
        fi
        mkdir -p "$LLVM_MINGW"
        tar --no-same-owner -xJf "$tool" -C "$LLVM_MINGW" --strip-components=1
    fi
fi
[ -x "$LLVM_MINGW/bin/x86_64-w64-mingw32-clang" ] || { echo "LLVM_MINGW=$LLVM_MINGW has no x86_64-w64-mingw32-clang" >&2; exit 1; }
export PATH="$LLVM_MINGW/bin:$PATH"
export CC=x86_64-w64-mingw32-clang CXX=x86_64-w64-mingw32-clang++ AR=x86_64-w64-mingw32-ar RANLIB=x86_64-w64-mingw32-ranlib STRIP=x86_64-w64-mingw32-strip
export CFLAGS="-O2" CXXFLAGS="-O2"
export PKG_CONFIG_PATH="$out/lib/pkgconfig" PKG_CONFIG_LIBDIR="$out/lib/pkgconfig"

cat > "$win/cross.txt" <<'EOF'
[binaries]
c = 'x86_64-w64-mingw32-clang'
cpp = 'x86_64-w64-mingw32-clang++'
ar = 'x86_64-w64-mingw32-ar'
strip = 'x86_64-w64-mingw32-strip'
windres = 'x86_64-w64-mingw32-windres'
nasm = 'nasm'
pkgconfig = 'pkg-config'

[host_machine]
system = 'windows'
cpu_family = 'x86_64'
cpu = 'x86_64'
endian = 'little'

[properties]
needs_exe_wrapper = true
EOF

# take NAME SUM URL LICENCE: unpacked into src/NAME.
take() {
    file=$win/got/$1.tar
    if ! echo "$2  $file" | sha256sum -c --status 2>/dev/null; then
        curl -fsSL --retry 3 --proto '=https' --proto-redir '=https' -o "$file" "$3"
        echo "$2  $file" | sha256sum -c --status || { echo "$1: wrong checksum" >&2; exit 1; }
    fi
    mkdir "$win/src/$1"
    tar --no-same-owner -xf "$file" -C "$win/src/$1" --strip-components=1
    cp "$win/src/$1/$4" "$out/licenses/$1"
}
# taken NAME SUM URL: one file, kept with the other downloads and checked; ends up in got/NAME.
taken() {
    got=$win/got/$1
    if ! echo "$2  $got" | sha256sum -c --status 2>/dev/null; then
        curl -fsSL --retry 3 --proto '=https' --proto-redir '=https' -o "$got" "$3"
        echo "$2  $got" | sha256sum -c --status || { echo "$1: wrong checksum" >&2; exit 1; }
    fi
}
# quiet NAME COMMAND...: what it says is shown only when it fails.
quiet() {
    log=$win/$1.log; shift
    "$@" >> "$log" 2>&1 || { tail -40 "$log" >&2; exit 1; }
}
# Libraries that are linked in bring their own needs along.
open_up() {
    for pc in "$out"/lib/pkgconfig/*.pc; do
        sed -i -e 's/^Requires\.private:/Requires:/' -e 's/^Libs\.private:/Libs:/' "$pc"
        for key in Requires Libs; do
            [ "$(grep -c "^$key:" "$pc")" -lt 2 ] || { all=$(sed -n "s/^$key: *//p" "$pc" | tr '\n' ' '); sed -i "/^$key:/d" "$pc"; echo "$key: $all" >> "$pc"; }
        done
    done
}
# Independent libraries build side by side, two jobs each; failed ones are reported once all have ended.
pids=
wait_all() {
    bad=0
    for p in $pids; do wait "$p" || bad=1; done
    pids=
    [ $bad = 0 ] || { echo "a build failed; its log is in .libs/windows" >&2; exit 1; }
}

# What the toolchain links in brings its own licences: LLVM's LICENSE.TXT covers libc++, libunwind and
# compiler-rt. mingw-w64's and winpthreads' texts are not in the archive, so they come from the mingw-w64
# commit llvm-mingw 20261215 names (MINGW_W64_VERSION in its build-mingw-w64.sh).
[ -f "$LLVM_MINGW/LICENSE.TXT" ] || { echo "$LLVM_MINGW has no LICENSE.TXT" >&2; exit 1; }
for l in libc++ libunwind compiler-rt; do cp "$LLVM_MINGW/LICENSE.TXT" "$out/licenses/$l"; done
mw=https://raw.githubusercontent.com/mingw-w64/mingw-w64/6bbf64ca2c67b4571e8bd46024f6cdfe2f9c4875
taken mingw-w64 99a69660981156c21336fdb5661f89341b013c94e4bf9e1c7467b4745718397f "$mw/COPYING"
taken mingw-w64-runtime 1db8da07b436c68833c0673ffee3d9fcb2526047f3820b81661865dfedc79a1f "$mw/COPYING.MinGW-w64-runtime/COPYING.MinGW-w64-runtime.txt"
taken mingw-w64-licensing f38e6194bd3bfa1b654f118e5acefe0aead437bbe669eee43957ccc65a7127f1 "$mw/COPYING.MinGW-w64/COPYING.MinGW-w64.txt"
taken winpthreads 63263614cdd29f2f93cba85e992f041b31f9fc7b4033692f31269489a8a1b177 "$mw/mingw-w64-libraries/winpthreads/COPYING"
cp "$win/got/mingw-w64" "$win/got/mingw-w64-runtime" "$win/got/mingw-w64-licensing" "$win/got/winpthreads" "$out/licenses/"

build_dav1d() {
    take dav1d 76ad07ab121d68407b64a6f50f540c90ca0b066d178bdc9adbea14acf4ce25a9 https://code.videolan.org/videolan/dav1d/-/archive/1.5.5/dav1d-1.5.5.tar.gz COPYING
    cd "$win/src/dav1d"
    quiet dav1d meson setup b --cross-file "$win/cross.txt" --prefix="$out" --libdir=lib --buildtype=release -Ddefault_library=static -Denable_tools=false -Denable_tests=false
    quiet dav1d ninja -C b -j2 install
}
build_openh264() {
    take openh264 5178775c8b440073e70920e97d195efff721c0e56d0a78cc82c919e95d54924d https://github.com/cisco/openh264/archive/refs/tags/v2.7.0.tar.gz LICENSE
    cd "$win/src/openh264"
    quiet openh264 make -j2 OS=mingw_nt ARCH=x86_64 CC="$CC" CXX="$CXX" AR="$AR" RANLIB="$RANLIB" STRIP="$STRIP" PREFIX="$out" STATIC_LDFLAGS=-lc++ install-static
}
build_rnnoise() {
    take rnnoise 90fce4b00b9ff24c08dbfe31b82ffd43bae383d85c5535676d28b0a2b11c0d37 https://github.com/xiph/rnnoise/releases/download/v0.2/rnnoise-0.2.tar.gz COPYING
    cd "$win/src/rnnoise"
    quiet rnnoise ./configure --prefix="$out" --host=x86_64-w64-mingw32 --disable-shared --enable-static --with-pic --disable-examples --disable-doc --enable-x86-rtcd
    quiet rnnoise make -j2
    quiet rnnoise make install
}
build_openssl() {
    take openssl cb6a1080edd2f71fd0cf785d57df479fe67998aa166151f407cb50e50db8fc62 https://www.openssl.org/source/openssl-4.1.1.tar.gz LICENSE.txt
    cd "$win/src/openssl"
    # Configure adds the cross prefix to CC when CC is set; unset, the prefix names the compiler.
    unset CC CXX AR RANLIB STRIP
    quiet openssl ./Configure mingw64 no-shared no-tests no-apps no-docs no-engine --prefix="$out" --libdir=lib --cross-compile-prefix=x86_64-w64-mingw32-
    quiet openssl make -j2
    quiet openssl make install_sw
    # Only libcrypto is linked in; libssl and the pieces for loading modules would only sit there.
    rm -f "$out/lib/libssl.a" "$out/lib/pkgconfig/libssl.pc" "$out/lib/pkgconfig/openssl.pc"
    rm -rf "$out/lib/cmake" "$out/lib/ossl-modules"
}
build_opus() {
    take opus 6ffcb593207be92584df15b32466ed64bbec99109f007c82205f0194572411a1 https://downloads.xiph.org/releases/opus/opus-1.6.1.tar.gz COPYING
    cd "$win/src/opus"
    quiet opus ./configure --prefix="$out" --host=x86_64-w64-mingw32 --disable-shared --enable-static --disable-doc --disable-extra-programs
    quiet opus make -j2
    quiet opus make install
}
build_libsodium() {
    take libsodium 7a43b97568d3a6b6dbfe1ccef8f13a7a0a04d8ec06499c0353014d5bfe47adf4 https://download.libsodium.org/libsodium/releases/libsodium-1.0.23.tar.gz LICENSE
    cd "$win/src/libsodium"
    quiet libsodium ./configure --prefix="$out" --host=x86_64-w64-mingw32 --disable-shared --enable-static
    quiet libsodium make -j2
    quiet libsodium make install
}
build_curl() {
    take curl fc2186817a3966cc99567da5d7284bcd5ed0538d654a634f666ebeeeebe4b174 https://curl.se/download/curl-8.24.0.tar.xz COPYING
    cd "$win/src/curl"
    # --without-ssl means no TLS at all and curl refuses it beside --with-schannel; --without-openssl is the one that turns OpenSSL off.
    quiet curl ./configure --prefix="$out" --host=x86_64-w64-mingw32 --build=x86_64-pc-linux-gnu --disable-shared --enable-static --with-schannel --without-openssl \
        --without-zlib --without-libpsl --without-brotli --without-zstd --without-nghttp2 --without-libidn2 --without-libssh2 --disable-ldap --disable-manual --disable-docs \
        --disable-ftp --disable-file --disable-dict --disable-telnet --disable-tftp --disable-pop3 --disable-imap --disable-smtp --disable-smb --disable-gopher --disable-mqtt --disable-rtsp --enable-websockets
    quiet curl make -j2
    quiet curl make install
}
build_webrtc() {
    take webrtc-audio-processing 95552fc17faa0202133707bbb3727e8c2cf64d4266fe31bfdb2298d769c1db75 https://freedesktop.org/software/pulseaudio/webrtc-audio-processing/webrtc-audio-processing-1.3.tar.gz COPYING
    cd "$win/src/webrtc-audio-processing"
    export CXXFLAGS="$CXXFLAGS -include cstdint"
    quiet webrtc meson setup b --cross-file "$win/cross.txt" --prefix="$out" --libdir=lib --buildtype=release -Ddefault_library=static
    quiet webrtc ninja -C b -j2 install
    # Its wrap builds abseil as a subproject: meson installs the headers, but neither its archives nor its name in the .pc.
    # The archives come after what needs them, in an order that lets one pass of the linker resolve them.
    cp b/subprojects/abseil-cpp-*/libabsl_*.a "$out/lib/"
    cp subprojects/abseil-cpp-*/LICENSE "$out/licenses/abseil"
    echo "Libs.private: -labsl_log -labsl_flags -labsl_container -labsl_status -labsl_synchronization -labsl_debugging -labsl_random -labsl_time -labsl_crc -labsl_strings -labsl_hash -labsl_profiling -labsl_numeric -labsl_types -labsl_base" >> "$out/lib/pkgconfig/webrtc-audio-processing-1.pc"
}
build_ffmpeg() {
    take ffmpeg 1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433 https://ffmpeg.org/releases/ffmpeg-9.1.tar.xz COPYING.LGPLv2.1
    cd "$win/src/ffmpeg"
    quiet ffmpeg ./configure --prefix="$out" --enable-static --disable-shared --disable-programs --disable-doc --disable-autodetect \
        --target-os=mingw32 --arch=x86_64 --cross-prefix=x86_64-w64-mingw32- --pkg-config=pkg-config \
        --disable-network --disable-avdevice --disable-avfilter --disable-everything --enable-libdav1d --enable-libopenh264 --pkg-config-flags=--static \
        --enable-decoder=h264,hevc,vp8,vp9,mpeg4,mjpeg,gif,opus,vorbis,aac,mp3,mp3float,flac,alac,ac3,pcm_s16le,pcm_s24le,pcm_s32le,pcm_f32le,pcm_u8,pcm_s16be,libdav1d \
        --enable-encoder=libopenh264 --enable-demuxer=mov,matroska,ogg,mp3,wav,flac,aac,gif --enable-parsers --enable-bsfs
    quiet ffmpeg make -j"$jobs"
    quiet ffmpeg make install
}

# Discord's libdave for Windows, beside the output; the helper's build links its import library.
if [ ! -f "$win/libdave/lib/libdave.lib" ]; then
    file=$win/got/libdave.zip
    sum=82993c4a9e5836f1dca01b4f7afeba72454321034dc41fda74bc239f620be6a2
    if ! echo "$sum  $file" | sha256sum -c --status 2>/dev/null; then
        curl -fsSL --retry 3 --proto '=https' --proto-redir '=https' -o "$file" https://github.com/discord/libdave/releases/download/v1.3.0/cpp/libdave-Windows-X64-boringssl.zip
        echo "$sum  $file" | sha256sum -c --status || { echo "libdave: wrong checksum" >&2; exit 1; }
    fi
    mkdir -p "$win/libdave"
    if command -v unzip >/dev/null; then unzip -qo "$file" -d "$win/libdave"
    else python3 -I -m zipfile -e "$file" "$win/libdave"; fi
fi
# Its licence and those of what is inside it: BoringSSL, mlspp and nlohmann/json.
cp "$win/libdave/licenses/"* "$out/licenses/"

echo "dav1d, OpenH264, RNNoise; OpenSSL, opus, libsodium; curl, WebRTC's audio processing"
(build_openh264 && build_rnnoise) &
pids="$pids $!"
(build_openssl && build_opus && build_libsodium) &
pids="$pids $!"
(build_dav1d && build_curl && build_webrtc) &
pids="$pids $!"
wait_all

echo "FFmpeg"
build_ffmpeg

# The output may be moved as a whole: pkg-config files find their prefix from where they are.
for pc in "$out"/lib/pkgconfig/*.pc; do
    sed -i -e "s|$out|\${prefix}|g" -e 's|^prefix=.*|prefix=${pcfiledir}/../..|' "$pc"
done
open_up
touch "$out/whole"
