# bludcord-av tests

`run.sh` builds and checks the Linux helper. On Windows, with Python 3.13, `ffmpeg` on PATH and `libdave.dll` beside `bludcord-av.exe`, run from the repository root:

    python helpers/av/test/check.py path\to\bludcord-av.exe out
    python helpers/av/test/check.py path\to\bludcord-av.exe out camera window_share

`out` gets the media files, logs and sound of the run. On Windows the checks that need Linux's desktop (`sound_server`, `screen_and_its_sound`, `real_cameras`) are skipped and said so; `window_share` and `screen_refused` use a window the test makes itself.
