`desk` is this project's own. The others are Blood's packages, copied from https://github.com/anomalyco/blood at v0.0.19 (MIT, see LICENSE).

They are copied because Blood refuses inline assembly in downloaded packages, and `ui` uses it on
Linux, so a plain `source: .Blood` dependency does not build. Changes from the original:

- test files are left out, and the manifests no longer list them
- `ui` finds wgpu-native in `ui/linux/third_party/wgpu`, where `build.sh` puts it
- `ui` gives the mouse its shape on Wayland (`cursor-shape-v1`, taken from Blood's PR #303, which came after v0.0.19)
  and on X11 (`x11_set_cursor`); the original does neither
- `ui` can say what shape that should be: `Style.cursor`, `Scene.pointer_shape`, `Runner.pointer_shape` (a hand on
  what can be clicked, the text cursor on fields); and where the mouse is and whether that is inside of a
  node: `pointer_at`, `hovers_within`
- `ui` lets go of what the mouse was on when it leaves a Wayland window; the original keeps it lit
- `ui` passes on the right and the middle mouse button; the original drops them on Linux
- `ui` looks for characters its fonts lack in all installed fonts, through fontconfig (`fallback_linux.h`), and
  measures text with the same choice; the original tries one more font
- `ui` holds up to 1024 pictures at once instead of 256, on every system
- `ui` opens each font once, for drawing and measuring alike (`faces_linux.h`); the original opens it for each
- `ui` starts with a 512 pixel sheet for its letters and grows it to 2048 when it is full; the original always
  takes 2048. A letter that finds no room is drawn in the same frame, after the sheet was made larger or emptied
- `ui` asks wgpu for Vulkan alone, so a start does not wait for OpenGL to be tried as well
- a view carries a number for the program (`View.look`), by which bludcord tells its themes apart where it draws
- `ui` lets files be dragged into the window, on every system (`ui.FileDrops` and `ui.dropped_files` in `drops.blood`,
  `ui_drops.c`); the original takes no drops
- `ui.desktop` is copied with it, since its names clash with these when it comes from Blood; its services for the
  host, the vault and the notifications are `shareable`, so that they can be used from a task
- `ui`'s Windows shell gives a window the program's own icon (resource 1) as its big and small icon for the window's
  DPI, again when the DPI changes, and brings a window that is asked to show again to the front
- `ui` scrolls on Windows by as many lines a notch as are set there, 100 points at first; the original always takes 24. And it
  waits there by an exact timer: Windows' own timeouts are up to 15 ms late, and what moves stutters

`http` is copied for one change: Blood's client always sent `User-Agent: blood` in front of the caller's own, so a
request could not name itself. This copy sends the caller's instead when there is one (`client/client.blood`).

Once a released Blood builds `ui` on Linux as a dependency, delete this folder and
`workspace.blood` and use `source: .Blood` in the manifests again.
