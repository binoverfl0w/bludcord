# Changes

What people who use bludcord will notice, newest first.

## Not released yet

- Signing in on Windows: the browser window is an ordinary window with its address bar, in the default browser when it
  can be steered (Chrome, Chromium, Brave, Vivaldi, Edge or Opera), otherwise in another that is there, with a sentence
  saying why. The private browser profile refuses account sign-in and sync from its first start; a profile left by a
  crash is removed at the next start; errors say what happened and name the QR code and token as other ways.
- A browser that leaves at once, because it has an update waiting or because bludcord was started as an administrator, no longer
  ends signing in: it is started again, and then the next browser there is. When Discord drops the phone's code after a captcha,
  the page asks for a new one by itself.
- Windows: calls with camera, screen sharing (with its sound) and end-to-end encryption, the soundboard, voice messages,
  and films and sounds in the window, through `bludcord-av.exe` beside `bludcord.exe`. It needs Windows 10 1903 or newer,
  x86-64 and AVX2. It is cross-built on Linux with llvm-mingw. Calls have been used with Discord's own servers on one computer
  with Windows 11 so far.
- Windows: what to show in a call is chosen in bludcord, among small moving pictures of the screens and windows, with sharpness,
  frames a second and sound below, as far as the account or the server's boosts go. Nobody is told anything before **Go live**.
- Windows: a notch of the wheel goes as far as in browsers, as many lines as are set in Windows; before, it was a quarter of that.
  What moves is drawn evenly.
- Windows: the window's title bar, taskbar and notifications show bludcord's own red drop. Closing the window keeps
  bludcord running beside the clock: click the icon to bring the window back, right-click it to open the window, mute or
  unmute, leave a call or quit. **Keep running when closed** in the settings turns that off, and starting `bludcord.exe`
  again brings the running window to the front instead of opening a second one.

## 0.2.2

- On Linux the desktop no longer refuses to share the screen with "The desktop has no way to share the screen". Closing the
  desktop's question without choosing anything does not say so either, and stopping while it is open holds nothing up.

## 0.2.1

- Older messages show what people are called in the server, and their colour there. 0.2.0 was meant to do that, but did so only
  for what was written while it ran.
- The card of a person opens beside the face or name that was clicked, no longer always at the same height.

## 0.2.0

- Servers and folders can be dragged in the bar at the left: between others, onto a server to make a folder, into a folder and
  out of it. Escape, or letting go beside the bar, leaves all as it was.
- Channels and categories can be dragged too, in servers where you may change them. A channel that comes into a category with
  other rights keeps its own, unless you say that it should take over those.
- Whoever may change a server's channels sees its empty categories.
- The emoji in the name of the open channel or conversation is black like the name.
- Unread private and group conversations show up with their faces above the servers.
- Hidden words (spoilers) are drawn as bars that open with a click; before, there was only a gap. The preview of a hidden link is hidden too.
- **Copy link** in a message's menu copies the link in the message, the one under the mouse if there are several. The link to
  the message itself is now **Copy message link**.
- Notifications from a group say which group it is.
- Channels that take a role no longer go missing after bludcord has connected again.
- People are called what they are called in the server, in older messages too, and have their colour there; before, that was
  only so for those who had written or were in the list at the right.
- bludcord says when a newer version is out, and opens the page that tells what is new. For that it asks GitHub once a day;
  **New versions** in the settings switches it off. It does not install anything by itself.

## 0.1.0

The first release, for Linux, macOS (Apple's processors) and Windows.

- Servers, channels, threads, forums, private and group conversations, friends, search, reactions, pins, polls, files,
  GIFs, stickers and emoji; making and running servers; slash commands, buttons and forms of bots.
- Chains: one conversation of a busy channel, beside it.
- Linux: calls with camera, screen sharing and end-to-end encryption, films in the window, voice messages. Calls have been
  tried against made-up voice servers, not yet against Discord's own.
- macOS and Windows: no calls or voice messages yet, and films open in the browser. Both have been built and drawn by a machine,
  but not used by anyone yet.
