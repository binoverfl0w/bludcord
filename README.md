<p align="center"><img src="assets/icon/bludcord.svg" width="128" alt="bludcord's icon: a red drop with a face, shaped as a speech bubble"></p>
<h1 align="center">bludcord</h1>
<p align="center"><a href="https://binoverfl0w.github.io/bludcord/">binoverfl0w.github.io/bludcord</a></p>

A Discord client for Linux, macOS and Windows, written in [Blood](https://github.com/anomalyco/blood): gateway, REST and
window, one 16 MB program without a browser in it. Calls, films and voice messages are handled by a small C++ program beside it,
`bludcord-av`, which runs only while it is needed, and vector stickers are drawn by an even smaller one, `bludcord-sticker`.

![A channel, in the look called Vein](site/img/messages.webp)
![One window in its five looks: Vein, Glass, Clear, Blood and Teams](site/img/looks.webp)

The pictures show `bludcord --demo`, a made-up account that works without a network; `tools/pictures.py` takes them.
bludcord is not affiliated with Discord.

## Systems

| | Linux | macOS 15+, Apple's processors | Windows 10 1903+ |
|---|---|---|---|
| messages, servers, pictures, stickers | yes | yes | yes |
| calls, screen sharing, voice messages | yes | experimental, macOS 26+ | yes |
| films and sounds | in the window | in the window on macOS 26+, otherwise in the browser | in the window |
| the token is kept in | the keyring, through `secret-tool` | the Keychain | the Credential Manager |

Linux is where it is written and used. The other two are built and drawn once by a machine for each release, and have not
been used for a day by anyone. The Linux and Windows builds need an x86-64 processor with AVX2; Windows needs version 1903
or newer.

On macOS, the drop in the menu bar reopens the window, mutes the microphone, leaves a call or quits.
Turn off **Keep running when closed** to quit when closing the window. Allow microphone, camera and
screen access in **System Settings → Privacy & Security** for the features you use. When sharing a
window with sound, macOS includes the sound of the whole app, not just that window.

On Windows, closing the window leaves bludcord running beside the clock with the red drop. Its icon brings the window back
with a click, and a right click opens the window, mutes or unmutes, leaves a call or quits. **Keep running when closed** in
the settings turns that off, and starting `bludcord.exe` again shows the running window instead of a second one.

The [releases](https://github.com/binoverfl0w/bludcord/releases) have a build for each, and say how to start it.

## Before you sign in

**Discord does not allow other programs to use a person's account, and may limit or close an account for it.** Nobody
can promise you that it will not happen to yours. Bot accounts are allowed, and a bot says it is bludcord.

Signed in as a person, bludcord shows itself to Discord as the browser you signed in with, the way Abaddon and Discordo
do: the User-Agent, brand headers and description of itself (`X-Super-Properties`, with its build number) that
Discord's page sent in the sign-in window, kept in `~/.config/bludcord/guise.json`; new launch numbers each run; the
web client's headers on each request; the cookies Discord sets, for that run; and at the gateway the web client's
properties and capabilities. What it does not copy is the connection itself: Blood speaks HTTP/1.1 with its own TLS,
which looks nothing like Chrome's. After the first “401” it stops asking and goes back to the door.

## Signing in

- **Sign in** opens Discord's own page in a private browser window; the window closes once you are in. On Windows it is
  an ordinary window with its address bar, in your default browser when that is Chrome, Chromium, Brave, Vivaldi, Edge
  or Opera, otherwise in the first of those that is there (and it says which and why). Its profile is a throwaway folder
  that never signs in with your Windows account and never syncs. bludcord takes the account's token from what that page
  asks Discord for. Your password stays in the browser. Needs Chrome, Chromium, Brave, Vivaldi or Edge; Firefox does not
  work for this. If no browser can be opened, the error and `~/.cache/bludcord/sign-in.txt` say what happened and what
  to do; the QR code and a token are the other ways in.
  If Discord does not let you in, bludcord shows its answer; `~/.cache/bludcord/sign-in.txt` lists all of them, without
  password or token
- with a token; for a bot, `Bot ` and its token
- with the phone app: scan the code in the window (You, Settings, Scan QR code). Discord often wants a captcha solved
  here, which bludcord cannot show; then use the first way

The token goes to the system's keyring. Without one it goes to
`~/.config/bludcord/token`, which only you can read. `BLUDCORD_TOKEN` in the environment is used instead when it is set.

## Seeing what a bot sends

```
bludcord --preview reply.json --shot reply.png
```

draws a bot's message or form into a picture as tall as it is, without Discord, an account or a window. Without `--shot` it opens in a
window. `-` in place of the file reads the standard input. The file holds what the bot hands to Discord:

- a message, such as `{"content": "Hi", "embeds": [..], "components": [..]}`
- an answer to an interaction, `{"type": 4, "data": {..}}`; a form is one with type 9
- a list of these, drawn one under the other. `{"used": "/roll sides:6"}` in it says which command the next one answers, and
  `{"route": "PATCH /webhooks/1/abc/messages/@original", "body": {..}}` is a request as the bot made it, so that messages which are
  changed or deleted are drawn as they are in the end

Files named `attachment://` are looked for beside the file, or in `--files FOLDER`; pictures from the web are fetched. What is
missing, or would be refused by Discord, is said on the standard error. That is not a full check of Discord's limits. With
`--play FILE`, lines such as `pick Yes` click on what is called that before the picture is taken, and what Discord would tell the
bot of it is printed as JSON. `--wide 380` is about a phone, and `--bot NAME` says who writes.

It is drawn as Discord draws it in the dark: messages, embeds, buttons, menus and forms are where Discord has them, as big and
in its colours, to a pixel or two when measured against [discord-ui-mcp](https://github.com/jamie5w/discord-ui-mcp), to which
thanks are due. Discord's letters are not free to pass on, so others of the same width stand in for them; emoji are those of
your system, what is hidden is under a plain lid where Discord blurs it, and polls look as bludcord has them. `--look light` is
Discord's light look, and `--look bludcord` is how it looks to people who use bludcord. bludcord is not affiliated with
Discord.

## Newer versions

Once a day bludcord asks GitHub (`api.github.com`) which release is the last, and says so when it is newer than the one you
have. GitHub sees your address and that bludcord asks; nothing of your Discord account goes along. **What is new** opens the
release's page in your browser, and the rest is up to you: nothing is fetched or replaced by itself. While Blood's own server
is open, GitHub is asked in the same way, every half hour, which releases of Blood there are. **New versions** in the
settings switches all of it off, and `--demo` never asks.

## What stays on the disk

So that a start shows something at once, the open channel's last messages, the names in them and the lists beside them
are kept in `~/.cache/bludcord/past.json`, which only you can read. Signing out deletes it, and so does switching off
**Start where you left** in the settings. Pictures are kept in the same folder.

## The drop

On the page for signing in lives a drop (`pet.blood`), which hops while everything is fetched and sleeps on empty pages. It
follows the mouse with its eyes; poke it, pull it or throw it. Its body is a teardrop curve that keeps its volume and
wobbles as drops do, in Rayleigh's waves, with beads that come off and find their way back (`drop.blood`). The skin over
both is worked out in `coat.blood` and lit in `liquid.blood`. **Calm** in the settings keeps it still.

## What it does

- servers and server folders, put in order with the mouse (one server on another makes a folder),
  channels and categories, moved the same way where you may change them, threads, forums, private and group conversations, friends
- sending, answering, forwarding, editing, deleting, reactions and who gave them (rest on one for the names, right
  click for everyone), pins, files (picked, pasted or dragged in), GIFs,
  stickers, polls, voice messages, typing, unread marks, the server tags people wear
- search, narrowed with `from:` `in:` `has:` `mentions:` `before:` `after:` `during:` `pinned:`, each with suggestions
  (Up and Down choose, Tab or Enter takes)
- GIFs, stickers, emoji and voice messages one click from the box, with those used last in front; emoji and stickers
  you may not use (they need Nitro, or a role) are shown faded, with the reason
- stickers of every kind that move, Discord's own vector ones among them
- calls: voice channels, stages, private and group calls, with camera, screen sharing (with its sound) both ways,
  end-to-end encryption, the soundboard, a loudness for each person, and voice isolation, studio
  sound or your own mix of noise and echo removal for your voice, which you can try out first
- GIFs play by themselves while they are in sight; a picture is copied, saved or opened from the menu of its message
  or, once it is large, with a right click
- videos, sounds and voice messages play in the window
- bots: slash commands with suggestions for each option, commands on people and messages, buttons, lists, menus and forms;
  activities such as games open in a window of their own that shows nothing else, signed in already
- making, joining and leaving servers, invitations; running one: channels, roles and rights, members, kicking, banning
  and timeouts, emoji, stickers, events, the server's settings, the audit log
- your profile, status and name per server; notification levels and mutes
- chains: "Open chain" in the menu of a message puts only that conversation beside the chat (see below)
- a server's banner over its channels; in Blood's own server (known by its number, not its name) blood
  runs from the red letters in it, further the more channels are unread; it drips now and then, dries and starts elsewhere, and faster while the
  mouse is there; `#123` leads to that issue, code is coloured as Blood when it does not say what it is, and the last release of
  Blood stands over the channels, with those before it a click away
- Markdown, code with colours, embeds, Discord's own and the usual emoji
- what is meant for you, a mention or an answer to you, stands out from the rest
- who wrote to you in private, or in a group, stands with their face above the servers until you have read it
- spoilers, opened with a click; the preview of a hidden link is hidden with it
- notifications
- five looks: Vein, where everyone hangs as a drop on one line through the talk; Glass, panes over a picture of mountains, so
  far tried on Linux only; Clear, plain and made for reading; Blood, after [blood-lang.org](https://blood-lang.org); and one
  after Microsoft Teams. Nine sets of colours, dark and light, go with any of them, and so do up to six of your own, which can
  be sent to a friend as a line of text. The letters are its own or any font on your computer, as large as you like to read them
- it starts with the page you left, before Discord has answered

What it does not do: Nitro, the shop, quests and boosts, activities inside its own window, webhooks and AutoMod,
on Linux sharing a screen that the desktop hands out only as GPU memory, more than one camera or
screen at a time from you, changing password, e-mail or
two-factor sign-in, and anything Discord wants a captcha for.

Calls have been used with Discord's own servers on Linux, and on one computer with Windows 11. If one does not come about,
`BLUDCORD_AV_LOG=1 bludcord` says why in the terminal.

Good to know: looking for GIFs loads their previews from the services Discord uses (Tenor, Klipy), which see your
address. A click on a voice channel only opens it; you are in the call after **Join**. There is no push-to-talk.

## Chains

A chain is found from who answered whom. It begins with two people: whoever wrote the message you opened it at, and
whom they answered or who answered them; you are always in it. What those people wrote right after, without pressing
reply, belongs to it. The others who answered somewhere in it are the pale faces at the top: a click takes one in, or
leaves one out, and **Everyone** takes all of them.

What you write there goes into the channel as an ordinary answer, so nobody else needs bludcord to follow. It answers the
last thing somebody else said, or the message you click, and it goes on answering that one while you write, whoever
else speaks meanwhile. The bell says whether they are pinged. Escape closes the chain and keeps what you had not sent.

## Keys

| | |
|---|---|
| Ctrl+K | go to a server, channel or person |
| Ctrl+F | search |
| Ctrl+G, Ctrl+S, Ctrl+E | GIFs, stickers, emoji; what you looked for in one goes along to the next |
| Shift+click | in there: take one and keep it open for more; Enter then sends (a GIF or a sticker goes at once) |
| Ctrl+L | put the list of channels away, or back |
| Alt+Up, Alt+Down | next channel; with Shift, the next unread one |
| Up | edit your last message |
| Shift+Enter | new line |
| Ctrl+Shift+M, Ctrl+Shift+D | in a call: mute; hear nothing. Settings, Keybinds has another key for mute, or none |
| F, S, Left, Right | over a shared screen or a camera that was clicked: the whole screen; who is speaking; the next one |
| Space, Left, Right | in a film: pause, five seconds back or on |
| Ctrl+B, Ctrl+I, Ctrl+U | bold, italic, underlined; Ctrl+U in an empty box picks files, as does a double click on the plus |

On a Mac use Cmd instead of Ctrl and Option instead of Alt. Cmd+V attaches files copied in Finder.
The Dock icon counts unread mentions and clears when you read the last one.

## Building

    ./build.sh            # makes build/bludcord and what belongs beside it
    ./build.sh --app      # on macOS, also makes dist/bludcord.app
    ./build.sh --install  # and, on Linux, links it into ~/.local/bin and adds it to the menu

On Apple Silicon, install Xcode Command Line Tools, `meson`, `ninja` and `pkgconf`. The first build
fetches and builds the media libraries in `.libs/macos`. Run the app bundle for the Mac permission prompts.

It takes Blood 0.0.30 (any `blood` that is installed offers to get it) and `clang` 19 or newer (`BLOOD_CC=clang-20`
where it has a number); on Linux also the headers of Wayland, xkbcommon, xcb, FreeType, HarfBuzz and fontconfig. At run
time a browser signs you in. On Linux `zenity` chooses files, `wl-copy` copies pictures (under X11 `xclip` does, and
pastes them as well), `notify-send` notifies.

On Linux, `bludcord-av` needs a C++20 compiler and the headers of opus, libpulse, PipeWire, FFmpeg, libsodium, OpenSSL,
libcurl (with WebSockets), libsystemd, webrtc-audio-processing and rnnoise. `build.sh` fetches Discord's own
[libdave](https://github.com/discord/libdave) for the encryption and checks its sum. Without these bludcord still builds
and does everything but calls, films and voice messages. Sharing a screen goes through the desktop's portal
(`xdg-desktop-portal` and the one of your desktop).

On Windows, `bludcord-av.exe` is cross-built on Linux with llvm-mingw 20261215 and has everything linked in except
Discord's `libdave.dll` 1.3.0, which belongs beside it. `tools/release/windows-libs.sh` builds the libraries it links in
and `helpers/av/build-windows.sh OUTDIR` makes `bludcord-av.exe` and copies `libdave.dll`; see
[helpers/av/README.md](helpers/av/README.md). Sound uses WASAPI, cameras Media Foundation and screens
Windows.Graphics.Capture, so no PulseAudio, PipeWire, portal or systemd is needed.

`bludcord-sticker` draws Discord's own animated stickers with [ThorVG](https://github.com/thorvg/thorvg), which `build.sh`
fetches (checking its sum) and builds with `meson` and `ninja`. It is started for one sticker and gone 0.02 seconds later,
so what comes from the network is not read inside bludcord. Without it those stickers stay blank.

For Windows, Linux writes LLVM's code, and `tools/release/windows.py` compiles and links that on Windows.
The Windows download has `bludcord-av.exe` and `libdave.dll` beside `bludcord.exe`. Without `bludcord-av.exe`,
bludcord still runs and does everything but calls, films and voice messages: films and sounds open in the browser.

### Releases

`.github/workflows/build.yml` tests and builds for Linux on every push, and for macOS and Windows when asked to (Actions, Build,
Run workflow), since in a private repository their minutes count twice and ten times. To release, set `VERSION` in `apps/bludcord/errands/wire.blood`
and `version` in `apps/bludcord/package.blood`, give “Not released yet” in `CHANGELOG.md` that number as its title, merge
that into `main`, and push a tag with it from there. The page of the release begins with that part of the changelog, and
everybody's bludcord leads there within a day:

    git tag v0.2.0 && git push origin v0.2.0

The Linux build is made on Ubuntu 24.04 with everything linked in that a desktop may lack (`tools/release/linux-libs.sh`).

### What is where

| | |
|---|---|
| `apps/bludcord/` | the program: Discord's data (`discord`), signing in (`door`), what is fetched and sent (`errands`), what it knows (`state`), the window (`pages`, `over`, `talk`, `text`, `look`), the drop and the blood (`blood`), the made-up account (`demo`) |
| `pkg/desk/` | what the desktop does for it, on each system: other programs, moving pictures shared with the helper, notifications, files, secrets, emoji |
| `pkg/ui` | a changed copy of Blood's package; [pkg/README.md](pkg/README.md) says why |
| `helpers/` | `bludcord-av` and `bludcord-sticker` |
| `assets/` | letters and the icon |
| `tools/` | tests, the made-up Discord, and what makes a release |

## Memory

On Linux, 80 to 100 MB with a channel open, most of it (30 to 40 MB) the graphics driver. There `bludcord-av` adds about
13 MB in a voice call and 50 MB with cameras on, and is let go of 20 seconds after it was last needed. What bludcord keeps itself has an end:
600 messages in the open channel and 100 in the others, two minutes and 16 MB of pictures that are out of
sight, and in `~/.cache/bludcord` 200 MB of pictures no older than 30 days.

## Letters

`assets/fonts/` has cuts of Open Mono Kinky (SIL Open Font License, `OFL.txt` in it) and belongs beside `bludcord` as `fonts/`. Without it
the system's fonts are used. **Letters** in the settings has every other font that is installed on the computer; one that is
gone again gives way to the system's.

`assets/fonts/vein/` is for the look called Vein: weights cut from Atkinson Hyperlegible Next, which the Braille Institute had
made to keep letters apart that are easily mixed up (SIL Open Font License, `OFL.txt` there).

`assets/fonts/glass/` is for the look called Glass: Inter by Rasmus Andersson (SIL Open Font License, `OFL.txt` there).

`assets/fonts/clear/` is for the look called Clear: IBM Plex Sans as IBM made it (SIL Open Font License, `OFL.txt` there).

`assets/fonts/teams/` is for the Teams look only and is used there either way: Selawik, which Microsoft made to take the same
room as Segoe UI (SIL Open Font License, `OFL.txt` there), a slanted cut of it under a name of its own, and
signs from Fluent UI System Icons (MIT, `LICENSE-signs`). bludcord is not affiliated with Microsoft.

`assets/fonts/discord/` is for `--preview` only: Noto Sans SemiCondensed and Noto Sans Mono (SIL Open Font License, `OFL.txt` there),
cut down to fewer letters and with their line moved to where Discord's sits.

## Starting

`BLUDCORD_TIMES=1 bludcord` prints when each step of a start was reached. Discord is called before the window opens, and the
gateway's messages come compressed.

## Testing

    blood test .
    tools/end_to_end.py build/bludcord
    tools/calls.py build/bludcord /tmp/pictures
    helpers/av/test/run.sh

The second runs the program unseen against a small Discord of its own (`tools/fake_discord.py`) and checks what it
asked for: signing in, sending, waiting when told to, files, picking up after a lost connection. It takes a minute,
needs `openssl` and Chrome, Chromium or Edge (on Windows the sign-in runs use Edge, or Chrome when it is installed, in
an off-screen window; set `BLUDCORD_TEST_BROWSER` to the path of the one to use), and does not touch your settings or
keyring. The third puts bludcord into calls with
someone else through a voice server of its own (`helpers/av/test/server.py`): both hear and see each other. The last one
tries `bludcord-av` alone. Microphone, speakers, camera and screen are made up in all of them.

On Windows, the helper's checks run with `python helpers/av/test/check.py bludcord-av.exe build/av-test`. They need
Python 3.13 and `ffmpeg`, with `libdave.dll` beside the helper; the checks that need Linux's own desktop (PulseAudio,
PipeWire and V4L2) are left out, and screen sharing uses a window the test makes itself.

## More

[Contributing](CONTRIBUTING.md) · [Changes](CHANGELOG.md) · [Security](SECURITY.md) · [What is in here from others](THIRD-PARTY.md)

MIT, see [LICENSE](LICENSE). Not made by or connected with Discord.
