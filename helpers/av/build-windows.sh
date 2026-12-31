#!/bin/sh
# Cross-builds bludcord-av for Windows: ./build-windows.sh OUTDIR
# Leaves OUTDIR/bludcord-av.exe and OUTDIR/libdave.dll, which belong side by side.
# Needs llvm-mingw in LLVM_MINGW, the static libraries in AV_LIBS and libdave in AV_DAVE.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
[ $# -ge 1 ] || { echo "usage: $0 OUTDIR" >&2; exit 1; }
mkdir -p "$1"
out=$(cd "$1" && pwd)
top=$(cd "$here/../.." && pwd)

LLVM_MINGW=${LLVM_MINGW:-$top/.libs/llvm-mingw}
LIBS=${AV_LIBS:-$top/.libs/windows/out}
DAVE=${AV_DAVE:-$top/.libs/windows/libdave}
CXX="$LLVM_MINGW/bin/x86_64-w64-mingw32-clang++"
WRC="$LLVM_MINGW/bin/x86_64-w64-mingw32-windres"
OBJDUMP="$LLVM_MINGW/bin/x86_64-w64-mingw32-objdump"
[ -x "$CXX" ] || { echo "bludcord-av needs llvm-mingw in LLVM_MINGW (now $LLVM_MINGW)" >&2; exit 1; }
for f in "$LIBS/whole" "$DAVE/include/dave/dave.h" "$DAVE/lib/libdave.lib" "$DAVE/bin/libdave.dll"; do
    [ -e "$f" ] || { echo "bludcord-av for Windows needs $f (AV_LIBS, AV_DAVE)" >&2; exit 1; }
done

export PKG_CONFIG_PATH="$LIBS/lib/pkgconfig" PKG_CONFIG_LIBDIR="$LIBS/lib/pkgconfig"
need="opus libavformat libavcodec libswscale libswresample libavutil libsodium libcrypto libcurl rnnoise webrtc-audio-processing-1"
missing=
for p in $need; do pkg-config --exists "$p" 2>/dev/null || missing="$missing $p"; done
if [ -n "$missing" ]; then
    echo "bludcord-av for Windows needs these libraries in $LIBS:$missing" >&2
    exit 1
fi

flags="-std=c++20 -Wall -Wextra -Wno-missing-field-initializers -O2 -fstack-protector-strong -mguard=cf -D_WIN32_WINNT=0x0A00 -DNTDDI_VERSION=0x0A000007"
# System headers of others are not ours to warn about.
inc="-I$here/src -isystem $DAVE/include $(pkg-config --cflags $need | tr ' ' '\n' | grep -vxE -e '-I/usr/include/?' | sed 's/^-I/-isystem /' | tr '\n' ' ')"
libs=$(pkg-config --static --libs $need)
# Windows' own: the sound, camera and screen code ask them for their interfaces.
winlibs="-lavrt -lmmdevapi -luuid -ld3d11 -ldxgi -lruntimeobject -lwindowscodecs -lpropsys -lshlwapi -loleaut32 -ladvapi32 -lversion -luserenv"
link="-O2 -static -s -mguard=cf -Wl,--high-entropy-va -Wl,--dynamicbase -Wl,--nxcompat"

obj=$here/.build/windows
mkdir -p "$obj"
stamp="$CXX $flags $inc"
anew=
[ "$(cat "$obj/flags" 2>/dev/null)" = "$stamp" ] || { anew=1; echo "$stamp" > "$obj/flags"; }

# Version resource, from the program's one version.
version=$(sed -n 's/^pub const VERSION: str = "\(.*\)"/\1/p' "$top/apps/bludcord/errands/wire.blood")
[ -n "$version" ] || { echo "bludcord-av: no version in apps/bludcord/errands/wire.blood" >&2; exit 1; }
v1=$(printf '%s' "$version" | cut -d. -f1); v2=$(printf '%s' "$version" | cut -d. -f2); v3=$(printf '%s' "$version" | cut -d. -f3 | sed 's/[^0-9].*//')
v1=${v1:-0}; v2=${v2:-0}; v3=${v3:-0}
rc_new=$obj/version.rc.new
cat > "$rc_new" <<EOF
#include <winver.h>
VS_VERSION_INFO VERSIONINFO
 FILEVERSION $v1,$v2,$v3,0
 PRODUCTVERSION $v1,$v2,$v3,0
 FILEFLAGSMASK 0x3fL
 FILEFLAGS 0
 FILEOS 0x40004L
 FILETYPE 0x1L
 FILESUBTYPE 0
BEGIN
    BLOCK "StringFileInfo"
    BEGIN
        BLOCK "040904b0"
        BEGIN
            VALUE "CompanyName", "bludcord"
            VALUE "FileDescription", "bludcord-av"
            VALUE "FileVersion", "$version"
            VALUE "InternalName", "bludcord-av"
            VALUE "OriginalFilename", "bludcord-av.exe"
            VALUE "ProductName", "bludcord"
            VALUE "ProductVersion", "$version"
        END
    END
    BLOCK "VarFileInfo"
    BEGIN
        VALUE "Translation", 0x409, 1200
    END
END
EOF
rc=$obj/version.rc
res=$obj/version.res
if ! cmp -s "$rc_new" "$rc" 2>/dev/null; then mv -f "$rc_new" "$rc"; else rm -f "$rc_new"; fi
if [ -n "$anew" ] || [ ! -f "$res" ] || [ "$rc" -nt "$res" ]; then
    "$WRC" -I "$LLVM_MINGW/include" "$rc" -O coff -o "$res.$$" && mv -f "$res.$$" "$res" || { rm -f "$res.$$"; exit 1; }
fi

pids=
objects=
compile() {
    src=$1
    case "$src" in
        "$here"/src/win/*) o=$obj/win-$(basename "$src" .cpp).o ;;
        *) o=$obj/$(basename "$src" .cpp).o ;;
    esac
    objects="$objects $o"
    # Compiled anew when the source or any header is newer.
    if [ -z "$anew" ] && [ -f "$o" ] && [ -z "$(find "$src" "$here"/src/*.hpp "$here"/src/win/*.hpp -newer "$o" -print -quit)" ]; then return; fi
    ($CXX $flags $inc -c "$src" -o "$o.$$" && mv "$o.$$" "$o") &
    pids="$pids $!"
}
for src in "$here"/src/*.cpp; do
    case $(basename "$src") in
        pulse.cpp|camera.cpp|screen.cpp|sandbox.cpp|os.cpp) continue ;;
    esac
    compile "$src"
done
for src in "$here"/src/win/*.cpp; do compile "$src"; done
bad=0
for p in $pids; do wait "$p" || bad=1; done
if [ $bad != 0 ]; then echo again > "$obj/flags"; exit 1; fi

exe=$out/bludcord-av.exe.$$
$CXX $link $objects "$res" -o "$exe" "$DAVE/lib/libdave.lib" $libs $winlibs || { rm -f "$exe"; exit 1; }

# Only Windows' own DLLs and libdave.dll may be asked for beside the program.
allowed='^(libdave\.dll|(api|ext)-ms-win-[a-z0-9.-]+\.dll|(advapi32|avrt|bcrypt|bcryptprimitives|cfgmgr32|combase|crypt32|d3d9|d3d11|dbghelp|dnsapi|dwmapi|dxgi|dxva2|evr|gdi32|imm32|iphlpapi|kernel32|kernelbase|mf|mfcore|mferror|mfksproxy|mfmp4srcsnk|mfplat|mfreadwrite|mfuuid|mmdevapi|msvcrt|ncrypt|normaliz|ntdll|ole32|oleaut32|opengl32|powrprof|propsys|psapi|rpcrt4|sechost|secur32|setupapi|shell32|shlwapi|strmiids|ucrtbase|user32|userenv|uuid|version|wldap32|winmm|wintrust|wmcodecdspuuid|ws2_32)\.dll)$'
bad=$("$OBJDUMP" -p "$exe" | sed -n 's/^[[:space:]]*DLL Name: //p' | grep -ivE "$allowed" || true)
if [ -n "$bad" ]; then
    rm -f "$exe"
    echo "bludcord-av.exe would need DLLs that are neither Windows' own nor libdave.dll:" >&2
    echo "$bad" >&2
    exit 1
fi

cp -f "$DAVE/bin/libdave.dll" "$out/libdave.dll.$$"
mv -f "$out/libdave.dll.$$" "$out/libdave.dll"
mv -f "$exe" "$out/bludcord-av.exe"
