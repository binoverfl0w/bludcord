#!/bin/bash
# Discord's libdave 1.3.0 binary targets macOS 26. The chat app still targets 15.
set -eu
[ $# = 1 ] || { echo 'usage: build-macos.sh OUTDIR' >&2; exit 1; }
mkdir -p "$1/licenses"
out=$(cd "$1" && pwd)
cd "$(dirname "$0")/../.."
tools/release/macos-libs.sh
base=$PWD/.libs/macos
libs=$base/out
export PKG_CONFIG_PATH="$libs/lib/pkgconfig" PKG_CONFIG_LIBDIR="$libs/lib/pkgconfig"
export MACOSX_DEPLOYMENT_TARGET=26.0
need='opus libavformat libavcodec libswscale libswresample libavutil libsodium libcrypto libcurl rnnoise webrtc-audio-processing-1'
pkg-config --exists --print-errors $need
obj=$PWD/helpers/av/.build/mac
mkdir -p "$obj"
flags=(-std=c++20 -O2 -Wall -Wextra -Wno-missing-field-initializers -fstack-protector-strong -Isrc -isystem "$libs/include" -isystem "$libs/include/webrtc-audio-processing-1" -isystem "$base/libdave/include" -DWEBRTC_LIBRARY_IMPL -DWEBRTC_POSIX)
cd helpers/av
objects=()
pids=()
for src in src/*.cpp src/mac/*.cpp src/mac/*.mm; do
    case $src in src/camera.cpp|src/screen.cpp|src/sandbox.cpp|src/pulse.cpp) continue;; esac
    o=$obj/${src//\//-}.o
    objects+=("$o")
    if [ -f "$o" ] && [ -z "$(find "$src" src/*.hpp src/mac/*.hpp build-macos.sh ../../tools/release/macos-libs.sh -newer "$o" -print -quit)" ]; then continue; fi
    extra=()
    case $src in *.mm) extra=(-fobjc-arc);; esac
    (clang++ "${flags[@]}" ${extra[@]+"${extra[@]}"} -c "$src" -o "$o.$$" && mv "$o.$$" "$o") &
    pids+=("$!")
done
bad=0
for pid in ${pids[@]+"${pids[@]}"}; do wait "$pid" || bad=1; done
[ "$bad" = 0 ] || exit 1
clang++ -Wl,-dead_strip -Wl,-rpath,@executable_path -Wl,-rpath,@executable_path/../Frameworks \
    "${objects[@]}" "$base/libdave/lib/libdave.dylib" "$libs/lib/"*.a \
    -framework Foundation -framework CoreFoundation -framework CoreServices -framework CoreGraphics -framework SystemConfiguration \
    -framework AVFoundation -framework CoreAudio -framework AudioToolbox -framework CoreMedia -framework CoreVideo \
    -framework ScreenCaptureKit -framework VideoToolbox -framework Security -o "$out/.bludcord-av.new"
cp -f "$libs/licenses/"* "$out/licenses/"
cp "$base/libdave/lib/libdave.dylib" "$out/.libdave.new"
mv -f "$out/.libdave.new" "$out/libdave.dylib"
mv -f "$out/.bludcord-av.new" "$out/bludcord-av"
