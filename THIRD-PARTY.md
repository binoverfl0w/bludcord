# What is in here from others

bludcord itself is under the MIT licence ([LICENSE](LICENSE)). Each download has the full licences in `licenses/`, and those of the
letters beside the letters.

## In this repository

| | from | licence |
|---|---|---|
| `pkg/ui` | [Blood](https://github.com/anomalyco/blood) 0.0.28, changed; [pkg/README.md](pkg/README.md) says how | MIT, and [what Blood has from others](pkg/THIRD-PARTY-NOTICES.md) |
| `assets/fonts/*.ttf` | cuts of Open Mono Kinky | SIL Open Font License 1.1 |
| `assets/fonts/vein/` | Atkinson Hyperlegible Next, by the Braille Institute, cut to single weights | SIL Open Font License 1.1 |
| `assets/fonts/clear/` | IBM Plex Sans, by IBM, unchanged | SIL Open Font License 1.1 |
| `assets/fonts/teams/` | Selawik, by Microsoft, with a slanted cut under another name | SIL Open Font License 1.1 |
| `assets/fonts/discord/` | Noto Sans SemiCondensed and Noto Sans Mono, cut down and with the line moved | SIL Open Font License 1.1 |
| `assets/fonts/teams/signs.ttf` | signs of Fluent UI System Icons, by Microsoft | MIT |

## Fetched when it is built

| | in | licence |
|---|---|---|
| [ThorVG](https://github.com/thorvg/thorvg) | `bludcord-sticker` | MIT |
| [wgpu-native](https://github.com/gfx-rs/wgpu-native) | `bludcord` on Linux | MIT or Apache 2.0 |
| [libdave](https://github.com/discord/libdave), by Discord, with mlspp, BoringSSL and nlohmann/json | `libdave.so`, `libdave.dylib`, `libdave.dll` | MIT, and theirs |

## Linked into the macOS download

`tools/release/macos-libs.sh` builds FFmpeg (LGPL 2.1 or later), dav1d (BSD 2-clause), Opus,
RNNoise and WebRTC audio processing (BSD 3-clause), Abseil and OpenSSL (Apache 2.0), curl (curl licence)
and libsodium (ISC). Apple’s VideoToolbox encodes H.264. The licences are in `Contents/Resources/licenses`.
To relink with a changed FFmpeg, install it into `.libs/macos/out` and run `helpers/av/build-macos.sh build`.

## Linked into the Linux download

They are in `bludcord-av`. `tools/release/linux-libs.sh` has the exact versions, addresses and settings. Building it yourself uses
what your distribution has instead.

| | licence |
|---|---|
| [FFmpeg](https://ffmpeg.org), without its GPL parts | LGPL 2.1 or later |
| [dav1d](https://code.videolan.org/videolan/dav1d), [OpenH264](https://github.com/cisco/openh264) | BSD 2-clause |
| [Opus](https://opus-codec.org), [RNNoise](https://github.com/xiph/rnnoise), WebRTC's audio processing | BSD 3-clause |
| [curl](https://curl.se) | curl's own, like MIT |
| [libsodium](https://libsodium.org) | ISC |
| [OpenSSL](https://openssl.org), [Abseil](https://abseil.io) | Apache 2.0 |
| [zlib](https://zlib.net) | zlib |

To put another FFmpeg into `bludcord-av`, change `linux-libs.sh` and run `tools/release/linux.sh`: everything it takes is here.

OpenH264 is built from its source, so what Cisco pays for H.264's patents with its own binaries does not cover it.

## Linked into the Windows download

They are in `bludcord-av.exe`, except `libdave.dll`, which is beside it. `tools/release/windows-libs.sh` has the exact
versions, addresses and settings. The same libraries as on Linux are used, with curl taking Windows' own Schannel and
without zlib, and without PulseAudio, PipeWire or systemd: sound uses WASAPI, cameras Media Foundation and screens
Windows.Graphics.Capture. llvm-mingw 20261215 links its runtime libraries into the executable as well.

| | licence |
|---|---|
| [FFmpeg](https://ffmpeg.org), without its GPL parts | LGPL 2.1 or later |
| [dav1d](https://code.videolan.org/videolan/dav1d), [OpenH264](https://github.com/cisco/openh264) | BSD 2-clause |
| [Opus](https://opus-codec.org), [RNNoise](https://github.com/xiph/rnnoise), WebRTC's audio processing | BSD 3-clause |
| [curl](https://curl.se), with Schannel | curl's own, like MIT |
| [libsodium](https://libsodium.org) | ISC |
| [OpenSSL](https://openssl.org), libcrypto alone, [Abseil](https://abseil.io) | Apache 2.0 |
| [libdave](https://github.com/discord/libdave) 1.3.0, as `libdave.dll` | MIT, and theirs |
| [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) 20261215: libc++, libunwind, compiler-rt, mingw-w64, winpthreads | Apache 2.0 with LLVM Exceptions; MIT; Zope Public License 2.1 |

To put another FFmpeg into `bludcord-av.exe`, change `windows-libs.sh` and run `helpers/av/build-windows.sh`; the
licences that are copied into the download are in `.libs/windows/out/licenses`.

## Names

Discord is a trademark of Discord Inc.; Microsoft, Windows and Teams are Microsoft's; macOS is Apple's. None of them made,
checked or approved bludcord.
