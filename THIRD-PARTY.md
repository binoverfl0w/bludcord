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
| `assets/fonts/teams/signs.ttf` | signs of Fluent UI System Icons, by Microsoft | MIT |

## Fetched when it is built

| | in | licence |
|---|---|---|
| [AWS-LC](https://github.com/aws/aws-lc), by Amazon, as Blood builds it | `bludcord` | Apache 2.0, and those of OpenSSL and BoringSSL; [pkg/AWS-LC-LICENSE.txt](pkg/AWS-LC-LICENSE.txt) |
| [ThorVG](https://github.com/thorvg/thorvg) | `bludcord-sticker` | MIT |
| [wgpu-native](https://github.com/gfx-rs/wgpu-native) | `bludcord` on Linux | MIT or Apache 2.0 |
| [libdave](https://github.com/discord/libdave), by Discord, with mlspp, BoringSSL and nlohmann/json | `libdave.so` | MIT, and theirs |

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

## Names

Discord is a trademark of Discord Inc.; Microsoft, Windows and Teams are Microsoft's; macOS is Apple's. None of them made,
checked or approved bludcord.
