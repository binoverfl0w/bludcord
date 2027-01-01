# Changes

What people who use bludcord will notice, newest first.

## Not released yet

- In Glass, the server rail stays the same height and glides between whole icon rows, with a larger first step past Home, direct messages, and the separator.
- Mute and Deafen beside your name show your current state, even outside a call. The chimes play there too, and your choice carries into the next call.
- Double-click a voice channel to join it.
- On Windows, the shortcuts for calls, such as mute and deafen, work while another program is in front. The backslash key can be
  a shortcut on its own.
- The member list shows the totals for Online, Offline and role groups such as Bots.
- Glass shows every server icon that fits above the rail's rounded edge, including the last server and servers in open folders.
- Glass keeps server folders inside the rail. On Windows and macOS, where what is behind a pane is not always blurred, such panes
  and menus are denser, so that the chat no longer shows through what is written on them.
- What is behind an open server folder is of one piece in every look.
- Shortcuts are now off until you turn them on, also Ctrl+K, Ctrl+F and the others there were. Settings has a Keybinds page for
  turning them on and giving them other keys: mute, deafen, camera, sharing a screen, leaving, answering and
  declining a call, search, emoji, GIFs, stickers, pinned messages, and the lists of channels and members. Those for the camera,
  a shared screen, calls, pinned messages and members are new. Holding one down no longer repeats it.
- When Discord asks bludcord to wait, a late reply can no longer shorten the wait. This also works
  when Discord gives the delay only in the body of its reply.
- Slow mode in one channel no longer holds back messages in all others. Up to a minute is waited for and the message goes by
  itself; of a longer wait you are told at once, with how long it takes.
- A limit from Discord of an hour or more is no longer ignored.

## 0.3.3

- `bludcord --preview reply.json --shot reply.png` draws what a bot sends, without Discord or an account, for people and agents
  who write bots. It reads messages, answers to interactions, forms, and lists of the requests a bot made. The picture is as
  Discord draws it, dark or light, or with `--look bludcord` as bludcord does.
- Files and pictures that were sent as hidden are covered until you click on them.
- Bold, links and the like work in the texts of bots' forms and in the titles of embeds.
- Code that is marked as `ansi` or `diff` has its colours.
- A list in a list stands further in from one space on, as in Discord, and long names of an embed's fields are no longer cut.
- Commands of bots are told everything in the box, without a form that opens over the window: `/lend who:@Ana tool:saw days:3`.
  Each option offers its choices, people, channels, roles or what the bot suggests as you write, for the mouse and the keyboard.
  Tab goes from one option to the next. If something is missing or wrong, the caret goes there and nothing you wrote is lost.
- A picked or dropped file goes to the option of a command that asks for one.
- Open lists in bots' forms can be gone through with the arrow keys.
- Activities such as Wordle work: whether a command, a button such as **Play now** or the menu of a message begins one, it opens
  in a window of its own that shows nothing but the game, and you are signed in already. That takes Chrome, Chromium, Brave,
  Vivaldi or Edge. If one does not start, `~/.cache/bludcord/activity.txt` says how far it came.
- When an activity cannot start, bludcord says why.
- Commands of apps that you added to your own account are there, in every server and conversation.
- Commands that you may not use in a channel are no longer listed. Those that you may are all there, not only the first eight,
  with the picture and the name of their app.
- When several bots have a command of the same name, each says first whose it is, and the one you chose stays chosen while you
  write on.
- Commands with a name in your language work; before, they were sent by that name, which Discord does not know.
- A click on a command that a message names puts it into the box.
- Bots' lists of people, and options that ask for someone, find everyone in the server, not only those bludcord had seen.
- What is new in bots' messages is shown: parts that fold, and menus behind three dots. Forms can ask for files and for a colour.
  What bludcord does not know yet is said, where before it was left out without a word.
- The main button of a bot no longer has the red of the one that warns, and what is written on it and on the small tag of a bot
  can be read in every look.
- In winter, times in summer are right, and the other way round; before, they were an hour off. So are times of another season
  that you type, such as when an event starts. Dates in quotes and lists are those of your place.
- A forum shows its posts at once: those Discord has already told of, or those that were there the last time. What each begins
  with follows when Discord answers, and where Discord asks for a moment's patience, bludcord no longer waits longer than told.
- Posts in a forum that you have not opened yet stand on a ground with some of the look's accent.
- On Wayland, Ctrl+V pastes a copied image without `wl-paste` being installed, and JPEG, WebP and GIF as well as PNG. Where
  nothing can be pasted, bludcord says so.
- A pasted image is sent whole or not at all. When the program it was copied from stopped halfway, a broken file went out before,
  which not every Discord could show. Now bludcord asks for it again, and says so if that does not help.
- On Windows, Ctrl+V pastes files that were copied, and pictures from Print Screen and from programs that copy no PNG.
- Message requests from people you do not know have a line of their own above the conversations, and do not notify. You read what
  they wrote and accept or decline; until then nothing can be written.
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
- Windows: the window's title bar, taskbar and notifications show bludcord's own red drop. Closing the window keeps
  bludcord running beside the clock: click the icon to bring the window back, right-click it to open the window, mute or
  unmute, leave a call or quit. **Keep running when closed** in the settings turns that off, and starting `bludcord.exe`
  again brings the running window to the front instead of opening a second one.
- Windows: calls use the devices that Windows keeps for calls, and a headset that was unplugged is taken again when it
  comes back. A shared window no longer stands still for the others, and the sound of a shared screen leaves out other
  Discord programs such as Vesktop.
- Windows: bludcord can be started again at once after quitting, and a slow computer has a minute for the browser window
  of the sign-in.
- Windows: there is a setup file, for the person who runs it and without an administrator. Uninstalling ends a bludcord that
  still runs first.
- Windows: when bludcord already runs but does not answer, starting it again says so instead of ending without a word.

## 0.3.2

- A new look, **Glass**: the lists, the head of the page and the box for writing are panes of glass over a picture of mountains,
  and the messages go by under them. The picture takes on whatever colours you choose, and a bar in the settings fades it into
  one plain colour. So far it has been tried on Linux only.
- What floats over the page has the shape of its look everywhere: who reacted, menus, suggestions, notices and calls. Some of
  it was a sharp box in every look.
- In Vein the light on a reaction under the mouse has the shape of the reaction, and “Add a reaction” is no longer cut off
  under the last message.
- Beside a thread stand those who are in it. The list there said “Fetching people” and never got further. The thread's head
  names its channel, and a click leads there.
- The list of a channel's threads goes on as you scroll, and a name is looked for in all of them, not only in the first 25.
  Each says who began it, how much was written and whether you are in it.
- Among the channels stand only threads you are in or were mentioned in, and only those mark a server as unread.
- A new thread is begun with its first message. If Discord refuses it, what you wrote stays.
- The posts of a forum stand beside each other where there is room, with their pictures and tags, pinned ones first. The older
  ones follow below; before, only the first 25 open ones were there.

## 0.3.1

- A GIF of the search moves while the mouse is on it, and so does a sticker. The search has begun to send its GIFs as moving
  WebP pictures, of which bludcord only showed the first frame.
- Pictures you attach are seen above the box before they are sent, photos the right way up.
- On Linux the window follows the mouse while you drag its edge. On a fast screen, or beside a running game, it could stand
  still until the mouse did and be called “not responding”. A picture that could not be shown is drawn again at once.
- On Linux Ctrl+V, Ctrl+C and the others work with keyboards that write other letters, like Cyrillic or Greek, and pasting
  waits longer for programs that are slow to hand over what was copied.
- A notch of the mouse wheel goes as far as in other programs, five times as far as before on Linux, and the lists beside the
  chat glide there as the chat does.

## 0.3.0

- A new look, **Vein**, easy on the eyes and like nothing else: one thin line runs through the talk and everyone hangs on it
  as a drop, soft rose on dark, with letters made to be told apart. What is meant for you is said in a warmer bubble. Who
  installs bludcord now begins with it; who has it already keeps what they chose. The page for signing in stays as it was.
- Another new look, **Clear**, plain and made for reading: names over what people wrote, larger letters, calmer lists.
- Looks and colours are chosen each on their own, in the settings: four looks (Vein, Clear, Blood, Teams) and nine sets of
  colours, four of them new (Dusk, Ink, Slate, Paper). Any goes with any, so Teams can be dark now,
  and another look leaves the colours as they are.
- Colours of your own: the plus beside the others opens a board to pick them from, and the window wears them while you
  choose. Eight are chosen and the rest follows from them; words that could not be read on what is behind them are not
  accepted. You can keep six sets, and each can be copied as one line of text, which a friend can paste into theirs.
- Letters of your own: any font on your computer, for the text, the headings and the code, and messages from 12 to 22 points
  large. It is **Letters** in the settings, where the switch between bludcord's letters and the system's was.

## 0.2.4

- On Linux notifications show bludcord's own icon.
- In Blood's own server the last release of Blood stands over the channels, marked until you have looked; a click lists those
  before it, and each leads to its page. GitHub is asked for them while that server is open.
- A GIF you pick waits over the box: write something to go with it, or just press Enter. It also goes as the answer to the
  message you are replying to, which it did not before; so does a sticker. Shift+click sends a GIF at once.

## 0.2.3

- The others in a call are heard. bludcord told Discord that it wanted no pictures nobody looks at, and Discord took that
  for the voices as well and sent none.
- How your voice is treated can be chosen, in **Sound and camera**: **Voice isolation** takes noise and echo out and is what
  you have unless you say otherwise; **Studio** sends all as the microphone hears it; **Custom** lets you set each on your
  own, and the noise can now be taken out gently too.
- Taking the noise out makes a voice much less dull.
- A quiet microphone, or a quiet voice, is no longer taken for silence.
- In a call, the arrows beside the buttons for the microphone and for hearing (or the right button of the mouse on them) change
  the microphone, the speakers, how loud they are and how your voice is treated.
- A shared screen or a camera opens over the whole window with a click, and from there (F, or a double click) over the whole
  screen. It is fetched as sharp as it is then shown. The buttons go away while the mouse rests; faces in the corner tell who
  is speaking, unless you switch them off (S).
- **Try your microphone** in **Sound and camera**: speak, then hear yourself as others would. A call hears nothing of it.
- The bar beside a list of choices, as for how loud you hear others, can be pulled, and the list opens where the chosen one is.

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
