# Security

## Reporting

Please do not open an issue for something that puts people's accounts, messages or computers at risk. Use **Report a
vulnerability** under the Security tab of this repository instead; only the maintainer sees it. Say which version and system it is,
and how to make it happen. Leave tokens out, yours too.

This is a small project without a team behind it: you will get an answer, but not within a promised time. Only the newest
release is fixed.

## What counts

- a token, message or file that reaches somebody it should not
- something in a message, picture, film, sticker or server that makes bludcord run code, or read or write files it should not
- a request to an address other than Discord's and those of the GIF search, without a click, but for the daily one to GitHub
  described below
- a call that is said to be encrypted and is not

That Discord may limit or close an account used with another program is known, and said in the README.

## How it is meant to work

- The token is kept in the system's keyring. Without one it is in `~/.config/bludcord/token`, which only you can read. Your password
  never reaches bludcord: you type it into Discord's own page, in a browser.
- When you open an activity, the token is told to Discord's own page in a private browser window, over a pipe that only that
  browser and bludcord hold. The page of the activity itself never gets it, and the window's profile is removed when it closes.
- The last messages of the open channel are kept unencrypted in `~/.cache/bludcord`, readable only by you. **Start where you left** in the
  settings switches that off.
- Pictures are only fetched from Discord and the GIF services it uses, so an address in a message does not tell its sender
  who read it.
  `bludcord --preview` is the exception: it fetches the pictures that the file it is given names, wherever they are.
- Once a day GitHub is asked for the number of the last release, without anything of the account. Only a number is taken from the
  answer; the page that a click then opens is always this repository's. **New versions** in the settings switches it off.
- Vector stickers, films and calls are read by separate programs. On Linux the one for calls and films gives up new privileges and
  most of its access to files.
- The releases are not signed. `SHA256SUMS.txt` shows whether a download is what the release has, not who made it.
