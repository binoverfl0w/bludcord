# bludcord-av

The program beside `bludcord` for calls, screen shares, and the videos and sounds in messages. `bludcord`
starts it when it is needed and talks to it in lines of JSON; [PROTOCOL.md](PROTOCOL.md) has them all.
On Windows it is `bludcord-av.exe`, with `libdave.dll` beside it.

## Building

On Linux:

    ./build.sh OUTDIR          # leaves OUTDIR/bludcord-av and OUTDIR/libdave.so, which belong together

It needs a C++20 compiler, curl, and these libraries with their headers: opus, libpulse, libpipewire,
FFmpeg (avformat, avcodec, swscale, swresample, avutil), libsodium, OpenSSL's libcrypto, libcurl with
WebSockets, libsystemd, webrtc-audio-processing 1, rnnoise. Discord's libdave (MIT) is fetched once,
with its checksum checked, into `third_party/`; its licences are in `third_party/libdave/licenses` and
must go along with `libdave.so`. `third_party/` and `.build/` can be deleted at any time.

On Apple Silicon, macOS 26 or newer (the minimum for Discord's prebuilt libdave):

    ./build-macos.sh OUTDIR
    python3 test/check.py OUTDIR/bludcord-av OUTDIR/av-test film_plays recording call_encrypted camera screen_share

The build needs `meson`, `ninja`, `pkgconf` and Xcode Command Line Tools. The tests use Homebrew’s
FFmpeg and OpenSSL. Run `./build.sh --app` at the repository root to put the helper and its libraries
in a signed app with the microphone and camera usage descriptions. Core Audio handles input and output,
AVFoundation the camera, and ScreenCaptureKit the picker, screen and app audio.

For Windows 10 1903 or newer, cross-built on Linux with llvm-mingw 20261215 (UCRT, x86-64):

    tools/release/windows-libs.sh        # builds the static libraries into .libs/windows/out and fetches libdave
    helpers/av/build-windows.sh OUTDIR   # leaves OUTDIR/bludcord-av.exe and OUTDIR/libdave.dll

`windows-libs.sh` needs the packages of `tools/release/windows-packages.sh` and builds llvm-mingw into
`.libs/llvm-mingw` unless `LLVM_MINGW` names one already unpacked. `build-windows.sh` takes `LLVM_MINGW`,
`AV_LIBS` and `AV_DAVE` to use other places. `bludcord-av.exe` is linked statically except for Windows'
own DLLs and `libdave.dll`; it uses FFmpeg, dav1d, OpenH264, curl with Schannel and WebSockets, opus,
libsodium, OpenSSL's libcrypto, RNNoise and WebRTC's audio processing. It needs no PulseAudio, PipeWire,
portal or systemd.

`BLUDCORD_AV_LOG=1` makes it say what it does on its error output. Tokens and keys are never in there.

## How it is put together

| `src/` | |
|---|---|
| `main`, `os` | reads commands, keeps time, ends when its input or its parent does; what differs in sockets, files and waiting |
| `call`, `rtp`, `voice`, `dave` | a call: gateway, packets, one person's voice, end-to-end encryption |
| `video`, `camera`, `screen`, `pattern`, `screens` | decoding what is watched, encoding what is shown; the made-up camera is shared; `screens` lists what can be shared and keeps the panel's small live pictures |
| `play`, `web`, `film` | the player; all its reading goes through libcurl; pictures handed to `bludcord` in a file on Linux and named shared memory on Windows |
| `sound`, `pulse`, `ogg` | microphone, mixing, chimes, recordings; `pulse` is Linux, while Windows uses WASAPI in `src/win/sound.cpp` with the same `pulse` interface |
| `sandbox` | no new privileges and (Landlock) no files but those it needs on Linux; a job object, mitigations and a fixed DLL search on Windows |

| `src/win/` | |
|---|---|
| `sound.cpp` | WASAPI, behind the same `namespace pulse` as `pulse.cpp` |
| `camera.cpp` | Media Foundation cameras |
| `screen.cpp` | Windows.Graphics.Capture for the display or window the panel listed |
| `screens.cpp` | the list of screens and windows and their small pictures; minimised windows are left out |
| `sandbox.cpp` | the Windows sandbox |
| `os.cpp`, `win.hpp` | UTF-8 and UTF-16, COM, sockets, waiting, files and the other shared parts |

FFmpeg opens nothing by itself: no files, no playlists, no other addresses. Calls are only made to
`wss://`, and to `ws://` on this machine.

## Testing

On Linux:

    test/run.sh                # everything, about half a minute
    test/run.sh camera sounds  # only these
    test/run.sh asan           # with sanitizers, and fuzzing; about a minute
    test/run.sh asan fuzz      # only the fuzzing

`test/server.py` stands in for Discord's voice servers and `test/mls.py` for its part in the
encryption groups; the real libdave is on both ends. Sound, screen and camera are made up: the tests
bring their own D-Bus, PipeWire and PulseAudio, and never reach the desktop's. They need Python 3,
the `ffmpeg` program, PipeWire with WirePlumber, `pactl`, `pacat` and `dbus-daemon`; the voice gate and
echo checks also want the sounds of `alsa-utils`, and pass with a word about it without them.

On Windows:

    python helpers/av/test/check.py bludcord-av.exe build/av-test

The checks that need Linux's own desktop (`sound_server`, `sound_choices`, `screen_and_its_sound`,
`screen_not_chosen`, `asks`, `real_cameras`) are left out there. The others use made-up sound devices; screen sharing and the panel's list use windows
of the test's own (`test/window.py`, through `BLUDCORD_AV_TEST_WINDOW`), never the desktop's. As `test/README.md` says,
they need Python 3.13, `ffmpeg` and `ffprobe` on the path, and `libdave.dll` beside `bludcord-av.exe`;
the voice checks need ffmpeg's `flite` filter, and pass with a word about it without them. The
`stream_sound` check plays sines of its own on two real outputs, at most 0.01 loud. Name them, each by a
part of its name, in `BLUDCORD_AV_TEST_OUTPUT` and `BLUDCORD_AV_TEST_OTHER_OUTPUT`; without them it is skipped.

With `BLUDCORD_AV_TEST=1` the program takes made-up devices (`tone:440`, `quiet:`, `raw:/file`, …) and
plays from `http://` too.

## Not done

- Never run against the real Discord; what it does there is from the documentation only.
- Sends H264 alone, encoded by the processor, in one size. Receives H264, H265, VP8, VP9 and AV1.
- The bitrate follows losses and the server's word, not growing delay.
- On Linux, screens that a compositor offers only as GPU memory (dmabuf) cannot be shared.
- On Windows, the helper lists screens and windows itself; the tests capture only windows they make,
  and nobody has yet shared a desktop or a window against Discord in a real call. The helper's tests use
  made-up sound devices and cameras. A window that is minimised, a tool window or hidden from capture is
  left out of the list; windows are named by their version resource's FileDescription when they have one.
- With sound on Windows, a shared window sends the sound of its program and the programs it started. A
  shared screen sends the sound of programs playing on the output bludcord uses or the default console
  and multimedia outputs; never bludcord itself, the programs that started it, or official Discord
  (`Discord.exe`, `DiscordPTB.exe`, `DiscordCanary.exe`). A program that plays on a heard output and on
  a virtual cable at once is sent whole, because process loopback cannot tell its outputs apart. A
  program tree that holds a program playing only on an output the person does not listen with is not
  taken whole: the clean smaller trees of its players are taken instead, and what cannot be separated
  is left out. On Linux only streams on the chosen output or the default sink are taken (a virtual
  sink chosen as the output counts), official Discord's streams are left out too, and there is no
  window source.
- A priority speaker does not make the others softer. One camera or screen for each call at a time.
- libdave 1.3.0 crashes on some empty fields inside encryption messages. Empty messages are kept
  from it; a member of the same call could still craft one that ends the helper.
