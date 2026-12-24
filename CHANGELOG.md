# Changes

What people who use bludcord will notice, newest first.

## Not released yet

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
- The main button of a bot no longer has the red of the one that warns.
- In winter, times in summer are right, and the other way round; before, they were an hour off. So are times of another season
  that you type, such as when an event starts. Dates in quotes and lists are those of your place.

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
