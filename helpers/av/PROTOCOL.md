# bludcord-av

`bludcord-av` is the program beside `bludcord` that handles sound and moving pictures: calls, screen
shares, and the videos and sounds in messages. It is separate so that `bludcord` stays small, gets its
memory back when a call ends, and does not fall over a broken video a stranger sent.

`bludcord` starts it when it is first needed, writes one JSON object per line to its standard input and
reads one per line from its standard output. It ends when its input closes, after leaving every call.
Snowflakes are strings, both ways. Unknown commands and fields are ignored.

## Commands

| `do` | fields | |
|---|---|---|
| `call` | `id`, `kind` (`voice`/`stream`), `endpoint`, `server`, `channel`, `user`, `session`, `token`, `group`, `own` | Joins. `id` is ours to choose. `group` is the number of the encryption group (the channel, or for a stream its `rtc_server_id` less one). `own` is true for the user's own stream. `endpoint` may carry `ws://` in tests; otherwise it is a host for `wss://`. The same `id` again moves the call to the new server. |
| `hang` | `id` | Leaves. |
| `mute` / `deaf` | `on` | The microphone / everything heard. |
| `volume` | `user`, `to` | 0 to 200 percent, for one person. |
| `input` | `device`, `gain`, `gate`, `noise`, `echo`, `open`, `hold` | `device` is "" for the system's own; `gain` and `gate` 0–100 (`gate` 0: automatic); `noise` is how it is taken out, `strong`, `gentle` or `off`; `echo` switches echo removal; `open` true: all is sent, and `gate` does not count; `hold` true: only while `talk` is on. |
| `output` | `device`, `gain` | |
| `talk` | `on` | For `hold`. |
| `devices` | | Answered by `devices`. |
| `camera` | `id`, `on`, `device`, `w`, `h`, `fps` | |
| `screen` | `id`, `on`, `w`, `h`, `fps`, `sound` | Asks the desktop's portal which screen or window. |
| `look` | `id`, `user`, `on`, `w`, `h` | Whether, and how large, that person's video is shown. Off by default. With the user's own number: what they show themselves. |
| `play` | `id`, `url`, `at`, `loop`, `quiet`, `film`, `w`, `h` | Plays a file from the web. `film` false: sound only. |
| `hold` | `id`, `on` | Pause. |
| `seek` | `id`, `to` | Seconds. |
| `loud` | `id`, `to` | 0–100. |
| `stop` | `id` | |
| `try` | `what` (`hear`, `play`, `stop`) | The user hears themselves as others would. `hear` takes in what is said, muted or not, and no call gets it meanwhile; `play` plays it back, which happens by itself after 10 seconds; `stop` ends it. |
| `record` | `path` | Records the microphone into an Ogg Opus file. `path` must be under `$XDG_RUNTIME_DIR`, `/tmp` or `~/.cache/bludcord`: the helper can write nowhere else. |
| `recorded` | `keep` | Ends that. |
| `sound` | `url`, `gain` | Plays a short sound once (soundboard). |
| `chime` | `what` (`join`, `leave`, `mute`, `unmute`, `ring`, `off`) | Made up on the spot, no files. `ring` goes on until `off`. |
| `seen` | `key` | The last picture of `key` has been taken; the next may be told. |

## Events

| `on` | fields | |
|---|---|---|
| `hello` | `version` | First of all. |
| `call` | `id`, `state` (`joining`, `up`, `again`, `ended`), `secure`, `why`, `code` | `secure`: end-to-end encrypted. `ended` with `why` in plain words and Discord's close code or 0. |
| `ping` | `id`, `ms` | Every few seconds. |
| `talk` | `id`, `user`, `is` | Whether that person speaks, including the user's own microphone. |
| `video` | `id`, `user`, `is`, `w`, `h` | Whether that person has a camera or stream to look at. |
| `sharing` | `id`, `what` (`camera`, `screen`), `is`, `why` | The user's own; off also when the desktop ended it. |
| `film` | `key`, `path`, `size` | Where the pictures of `key` are: `call:<id>:<user>` or `play:<id>`. Sent before the first `frame`, and again when they move. |
| `frame` | `key`, `w`, `h` | A new picture. Not sent again for this `key` before `seen`. |
| `dark` | `key` | No more pictures. |
| `time` | `id`, `at`, `of`, `held` | A player's place, four times a second and at each change. |
| `end` | `id`, `why` | A player is done; `why` is empty unless it failed. |
| `level` | `to` | The microphone's loudness 0–100, ten times a second, while recording, trying the microphone or in a call. |
| `try` | `what` (`plays`, `over`), `secs`, `heard` | `plays`: what was said is played back, so long. `over`: the microphone is the calls' again; `heard` false if nothing of it would have been sent. |
| `recorded` | `path`, `secs`, `wave` | `wave`: base64 of up to 256 bytes of loudness, as Discord wants it. |
| `devices` | `inputs`, `outputs`, `cameras` | Each a list of `{id, name}`. |
| `trouble` | `text` | Something to tell the user. |

## Pictures

`path` is a file under `$XDG_RUNTIME_DIR` (0600, removed at the end) to be mapped, little-endian:

| offset | |
|---|---|
| 0 | `u32` magic `0x46434256` ("VBCF") |
| 4 | `u32` which of the two pictures is the newest, 0 or 1 |
| 8 | `u32` w, `u32` h of picture 0; at 16 the same of picture 1 |
| 24 | `u64` where picture 0 starts; at 32 where picture 1 starts |
| 64… | RGBA, 8 bits each, opaque, rows without gaps |

The helper only writes the picture that is not the newest, and only after `seen` (or before the first
`frame`), so what `bludcord` reads never changes under it. A `film` event with a new `path` follows when
a picture outgrows the file. Pictures are scaled down to what `look`/`play` asked for, never up, with
an even width and height and the shape kept.
