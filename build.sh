#!/bin/sh
# Builds bludcord for this machine into build/, with everything that belongs beside it: the program for
# calls, films and voice messages, the one for stickers, the letters and the licences.
# With --fetch, only gets what `blood test .` needs. With --install, also links it into ~/.local/bin and adds it to the desktop's menu.
set -eu
cd "$(dirname "$0")"
PATH="$HOME/.blood/bin:$PATH"
out=build
os=$(uname -s)

wgpu=pkg/ui/linux/third_party/wgpu
if [ "$os" = Linux ] && [ ! -f "$wgpu/lib/libwgpu_native.a" ]; then
    tmp=$(mktemp -d)
    trap 'rm -rf "$tmp"' EXIT
    curl -fsSL -o "$tmp/wgpu.zip" \
        https://github.com/gfx-rs/wgpu-native/releases/download/v29.0.1.1/wgpu-linux-x86_64-release.zip
    echo "95a4d90c071005a98d03eab348beaa6b07e16eb00d1dcdb9f8348f75eb97ec5a  $tmp/wgpu.zip" | sha256sum -c --quiet
    mkdir -p "$wgpu/lib"
    unzip -qo "$tmp/wgpu.zip" 'include/*' lib/libwgpu_native.a -d "$wgpu"
fi

blood pkg fetch
[ "${1:-}" != --fetch ] || exit 0
mkdir -p "$out/licenses"
# Built aside and moved in, so a running copy is not disturbed.
blood build --release bludcord.main -o "$out/.bludcord.new" && mv -f "$out/.bludcord.new" "$out/bludcord"
rm -rf "$out/fonts" && cp -R assets/fonts "$out/fonts"

if [ "$os" = Darwin ]; then
    helpers/av/build-macos.sh "$out"
elif [ "$os" != Linux ]; then :
elif helpers/av/build.sh "$out"; then
    cp -f helpers/av/third_party/libdave/licenses/* "$out/licenses/"
else
    echo "bludcord-av was not built: no calls, films or voice messages until it is" >&2
fi

if helpers/sticker/build.sh "$out"; then
    cp -f helpers/sticker/third_party/thorvg-1.1.4/LICENSE "$out/licenses/thorvg"
else
    echo "bludcord-sticker was not built: Discord's own animated stickers stay blank until it is" >&2
fi

cp -f LICENSE "$out/licenses/bludcord"
cp -f pkg/LICENSE "$out/licenses/blood"
cp -f pkg/THIRD-PARTY-NOTICES.md "$out/licenses/blood-third-party.md"
cp -f pkg/UNICODE-LICENSE.txt "$out/licenses/"
if [ "$os" = Linux ]; then
    cp -f tools/install.sh assets/icon/bludcord.png "$out/"
    cp -f pkg/ui/linux/third_party/WGPU-LICENSE "$out/licenses/wgpu-native"
    [ "${1:-}" != --install ] || "$out/install.sh"
elif [ "$os" = Darwin ] && [ "${1:-}" = --app ]; then
    tools/release/macos.sh "$("$out/bludcord" --version | awk '{print $NF}')"
fi
