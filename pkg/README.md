`desk` is this project's own. `ui` is Blood's package, copied from https://github.com/anomalyco/blood at v0.0.28 (MIT, see LICENSE).

It is copied for what it lacks. Each change is a commit of its own on top of the untouched copy, so that a newer `ui` can be
put in and what it has by then left out:

| Change | In Blood |
|---|---|
| Files can be dragged into the window, on every system: `ui.FileDrops` and `ui.dropped_files` (`drops.blood`, `ui_drops.c`, and the shells) | #166, #12239 |
| Characters the fonts lack are looked for in all installed fonts, and measured with the same choice (`linux/fallback_linux.h`) | #2861 |
| A part of the window can say what shape the pointer has over it: `Style.cursor`, `pointer_shape`; and `pointer_at`, `hovers_within` (`pointing.blood`, `app/pointing.blood`) | #3251 |
| A frame that Wayland gave no picture for is painted again | #12363 |
| `ui.desktop`'s services are `shareable`, so that a task can use them | #12364 |
| `WindowHost.is_fullscreen` tells whether the window fills the screen, whoever asked for that | |
| A view carries a number for the program (`View.look`), by which bludcord tells its looks apart where it draws | |
| A shortcut bound with `View.key_once` fires once per press, so holding it does not keep toggling an action (`view.blood`, `step.blood`) | |
| Alt with an ASCII letter or digit is delivered as a shortcut on Linux (`linux/shell_linux.c`) | |
| Each font is opened once, for drawing and measuring alike (`linux/faces_linux.c`); the sheet for the letters starts at 512 pixels and grows to 2048; wgpu is asked for Vulkan alone. Less memory, and a quicker start | |

Left out are the tests, the examples, and the parts for Android, iOS, the web and terminals. The manifests take what is not
here from Blood, and wgpu-native from `ui/linux/third_party/wgpu`, where `build.sh` puts it. `ui.desktop`, `ui.tokens` and the
other small packages in it are copied along because Blood takes all of `ui.*` from one place.

When Blood has the first five, delete this folder's `ui` and use `source: .Blood` in the manifests.
