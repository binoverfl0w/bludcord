**Discord does not allow other programs to use a person's account, and may limit or close an account for it.** Read
“Before you sign in” in the README first. Bot accounts are allowed.

| | |
|---|---|
| `…-linux-x86_64.tar.gz` | Everything. For distributions with glibc 2.38 or newer (Ubuntu 24.04, Fedora 39, Debian 13, Arch) and a graphics driver with Vulkan. Unpack it where it may stay, then run `./install.sh` in it for the menu entry, or just `./bludcord`. |
| `…-macos-arm64.zip` | Macs with Apple's own processors, macOS 15 or newer. It is not signed with an Apple account, so macOS stops it the first time: allow it in System Settings, Privacy & Security, or run `xattr -dr com.apple.quarantine bludcord.app`. |
| `…-windows-x86_64.zip` | Windows 10 or 11. It is not signed, so SmartScreen warns the first time: More info, Run anyway. Keep the folder together. |
| `…-setup.exe` | The same for Windows, put in place for you, with an entry in the Start menu and no need of an administrator. It is not signed either. |

`SHA256SUMS.txt` has the sums of the four.

- On macOS 26+, playback is in the window. Calls, voice messages and screen sharing are experimental; allow access in Privacy & Security.
- The Linux and Windows builds need a processor with AVX2 (Intel from 2013, AMD from 2015; not every Pentium or Celeron).
- The macOS and Windows builds are new. They are built and drawn once with the demo account by a machine, but nobody has used
  them for a day yet: signing in, notifications and choosing files are the first things to try there.
- `bludcord --demo` shows it with a made-up account and no network.
