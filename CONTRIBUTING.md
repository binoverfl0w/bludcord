# Contributing

Bug reports, fixes and ideas are welcome. For anything large, open an issue first, so that nobody writes for nothing.

## Before you start

- **Try things with `bludcord --demo`** or the tests, not with an account you would miss. Discord does not allow other
  programs to use a person's account; the README has more on that.
- **Never put a token anywhere here**, not even an old one: not in an issue, a picture, a log or a test. Tests use the
  made-up Discord in `tools/fake_discord.py` and never touch your settings or keyring.
- bludcord is not after a copy of Discord's looks, and it does not get around captchas or other checks.

## Building and testing

The [README](README.md#building) says what it takes to build. Then:

    ./build.sh
    blood test .                              # a minute
    tools/end_to_end.py build/bludcord        # needs ffmpeg, ImageMagick, openssl and Chrome or Chromium
    tools/calls.py build/bludcord /tmp/shots  # when you touched calls, Linux only
    helpers/av/test/run.sh                    # when you touched helpers/av

`tools/end_to_end.py build/bludcord /tmp/shots names acts` runs only those two, and leaves their pictures. Its clicks are
timed: on a slow or busy machine `SLOW=2` in front of it gives everything twice the time.

`--play FILE` lets bludcord click, type and take pictures of itself, unseen; `tools/release/look.play` is a short example. It is
the quickest way to show what a change looks like.

## Where things go

The table “What is where” in the README has the folders. Three rules keep them apart:

- What differs between Linux, macOS and Windows belongs in `pkg/desk`. The program itself has no C, and asks which
  system it is on only for what it says and for what is missing there.
- What comes from the network and needs a big library to read is read in a program of its own, in `helpers/`.
- `pkg/ui` is a copy of Blood's package. Change it only when there is no other way, in a file of its own where that is
  possible, and add what you changed to [pkg/README.md](pkg/README.md).

## Changes

- One thing per pull request, with a test where one is possible. Fixes come with a test that fails without them.
- Say what changed for whoever uses it, and which systems you tried it on. macOS and Windows need this most: nobody
  uses them daily yet.
- Something people will notice gets a line in [CHANGELOG.md](CHANGELOG.md).
- What you send is under the licence of this project, MIT. New libraries, letters and pictures go into
  [THIRD-PARTY.md](THIRD-PARTY.md) with theirs.
