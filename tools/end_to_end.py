#!/usr/bin/env python3
"""Runs a built bludcord, unseen, against tools/fake_discord.py and checks what it asked for.

    tools/end_to_end.py path/to/bludcord [FOLDER FOR PICTURES [ONLY THESE RUNS]]

Its settings, cache and saved files go to a temporary folder. SLOW=2 gives it twice the time for everything, for
machines without a graphics card.
"""
from concurrent.futures import ThreadPoolExecutor
from pixels import pixels

import base64, json, os, random, re, shutil, signal, socket, struct, subprocess, sys, tempfile, threading, time, urllib.request

here = os.path.dirname(os.path.abspath(__file__))
WINDOWS = os.name == "nt"
# On Windows a file belongs to its user by the folder it lies in, and has no such mode.
for_one = lambda mode: WINDOWS or mode == 0o600
app = os.path.abspath(sys.argv[1])
shots = os.path.abspath(sys.argv[2]) if len(sys.argv) > 2 else tempfile.mkdtemp(prefix="bludcord-shots-")
os.makedirs(shots, exist_ok=True)


def commands():
    """What runs on this Windows, as numbers and command lines; none at all when Windows does not tell."""
    ps = ("$ProgressPreference='SilentlyContinue';"
          "[Console]::OutputEncoding=[Text.Encoding]::UTF8;"
          "Get-CimInstance Win32_Process | Where-Object { $_.CommandLine } | ForEach-Object {"
          " $s = $_.CommandLine -replace \"`r\",\" \" -replace \"`n\",\" \";"
          " Write-Output (\"{0}`t{1}\" -f $_.ProcessId, $s) }")
    enc = base64.b64encode(ps.encode("utf-16-le")).decode()
    out = subprocess.run(["powershell", "-NoProfile", "-NonInteractive", "-EncodedCommand", enc],
                         capture_output=True, text=True, encoding="utf-8", errors="replace").stdout
    lines = [line.partition("\t") for line in out.splitlines()]
    return [(int(pid), cmd.replace("\\", "/").lower()) for pid, _, cmd in lines if pid.isdigit()]


def sweep(top, running, now):
    """Removes what a run of this test left in `top` when it was stopped: over an hour old, and named by nothing that runs."""
    gone = []
    for name in os.listdir(top):
        path = os.path.join(top, name)
        if not name.startswith("bludcord-test-") or os.path.islink(path) or not os.path.isdir(path):
            continue
        if now - os.path.getmtime(path) < 3600 or any(name.lower() in cmd for _, cmd in running):
            continue
        shutil.rmtree(path, ignore_errors=True)
        gone.append(name)
    return gone


if WINDOWS and (running := commands()):
    sweep(tempfile.gettempdir(), running, time.time())
work = tempfile.TemporaryDirectory(prefix="bludcord-test-")
failed, skipped = [], []
SLOW = float(os.environ.get("SLOW", "1"))
if WINDOWS:
    def find_browser():
        # The same places desk.browsers looks, in the order it takes them.
        for exe in ("Google\\Chrome\\Application\\chrome.exe", "Chromium\\Application\\chrome.exe",
                    "BraveSoftware\\Brave-Browser\\Application\\brave.exe", "Vivaldi\\Application\\vivaldi.exe",
                    "Microsoft\\Edge\\Application\\msedge.exe"):
            for top in ("PROGRAMFILES", "PROGRAMFILES(X86)", "LOCALAPPDATA"):
                base = os.environ.get(top)
                if base:
                    path = os.path.join(base, exe)
                    if os.path.exists(path):
                        return path
        return None
    CHROME = find_browser()
else:
    CHROME = next(filter(None, map(shutil.which, ("google-chrome-stable", "chromium", "google-chrome", "brave"))), None)
if WINDOWS and os.environ.get("BLUDCORD_TEST_BROWSER"):
    CHROME = os.environ["BLUDCORD_TEST_BROWSER"]
helper = os.path.join(os.path.dirname(app), "bludcord-av.exe" if WINDOWS else "bludcord-av")
DOT = "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg=="


def check(what, good, more=""):
    print(("ok    " if good else "WRONG ") + what + ("" if good else f"   {more}"))
    if not good:
        failed.append(what)


def skip(what, why):
    print(f"skip  {what}   {why}")
    skipped.append(what)


def moved(a, b, where):
    """ImageMagick's normalized RMSE between two crops, or Pillow on Windows."""
    one, two = os.path.join(shots, f"pictures-{a}.png"), os.path.join(shots, f"pictures-{b}.png")
    if WINDOWS:
        from PIL import Image, ImageChops, ImageStat    # pip install pillow
        m = re.fullmatch(r"(\d+)x(\d+)\+(\d+)\+(\d+)", where)
        width, height, x, y = map(int, m.groups())
        box = (x, y, x + width, y + height)
        first, second = Image.open(one).convert("RGB").crop(box), Image.open(two).convert("RGB").crop(box)
        parts = ImageStat.Stat(ImageChops.difference(first, second)).rms
        return (sum(v * v for v in parts) / len(parts)) ** 0.5 / 255.0
    out = subprocess.run(["magick", "compare", "-metric", "RMSE", "-extract", where, one, two, "null:"], capture_output=True, text=True).stderr
    return float(out.split("(")[-1].rstrip(") \n") or 0)


# Below the numbers that the system hands out by itself, so that nothing takes one before its server does; each only once.
ports = iter(range(random.randrange(12000, 28000), 32000))
port_lock = threading.Lock()


def free_port():
    with port_lock:
        for port in ports:
            with socket.socket() as s:
                try:
                    s.bind(("127.0.0.1", port))
                    return port
                except OSError:
                    pass


def dark_share(path):
    """How much of the middle of a picture is bare ground."""
    out = subprocess.run(["magick", path, "-gravity", "center", "-crop", "50%x60%+0+0", "+repage", "-colorspace", "Gray", "-threshold", "30%", "-format", "%[fx:1-mean]", "info:"], capture_output=True, text=True).stdout
    return float(out or 1)


def browsers(name):
    """The processes of the browser that a run opened."""
    found = []
    if WINDOWS:
        want = f"--user-data-dir={work.name}/{name}/".replace("\\", "/").lower()
        return [pid for pid, cmd in commands() if want in cmd]
    for p in filter(str.isdigit, os.listdir("/proc")):
        try:
            if f"--user-data-dir={work.name}/{name}/" in open(f"/proc/{p}/cmdline").read():
                found.append(int(p))
        except OSError:
            pass
    return found


def script(play, name, slow=SLOW, controls=()):
    """What `--play` reads, of what a run says it plays. Where the server has something to do, it says the number of that:
    then both keep in step, however slow the machine is."""
    out, now, due = [], 0.15, sorted((at, i) for i, (at, _) in enumerate(controls))
    for line in map(str.strip, play.strip().split("\n")):
        verb, _, rest = line.partition(" ")
        if verb == "shot":
            line = f"shot {shots}/{name}-{rest}"
        if verb != "wait":
            out.append(line)
            now += 0.06
            continue
        end = now + int(rest) / 1000
        while due and due[0][0] < end:
            at, i = due.pop(0)
            out += [f"wait {int(max(at - now, 0) * 1000 * slow)}", f"say {i}"]
            now = max(at, now)
        out.append(f"wait {int((end - now) * 1000 * slow)}")
        now = end
    assert not due, f"{name} ends before the server is done"
    return "\n".join(out)


class Run:
    """One run of the program with a server of its own."""

    def __init__(self, name, play, token=None, controls=(), before=None, again=None, slow=SLOW, demo=False):
        """`controls` has what the server does (or a function) and when, in seconds from the start of `play`; `again` is played in
        a second start, when Discord is out of reach; `demo` shows the made-up servers that bludcord brings along."""
        self.port, self.log = free_port(), os.path.join(work.name, f"{name}.log")
        self.home = os.path.join(work.name, name)
        os.makedirs(self.home)
        if before:
            before(self.home)
        if "key ctrl+k" in play or "key ctrl+f" in play:
            # Shortcuts are off until they are turned on.
            path = os.path.join(self.home, "config", "bludcord", "prefs.json")
            os.makedirs(os.path.dirname(path), exist_ok=True)
            prefs = json.load(open(path)) if os.path.exists(path) else {}
            prefs["keys"] = {"quick": {"key": ord("k"), "mods": 8}, "search": {"key": ord("f"), "mods": 8}}
            json.dump(prefs, open(path, "w"))
        extra = {"page": ["lose-script"], "bot": ["bot"], "keeper": ["keeper"], "voice": ["voice-messages"], "fresh": ["newer"], "asks": ["asks"], "voice-keys": ["calls"]}.get(name, [])
        server = subprocess.Popen([sys.executable, os.path.join(here, "fake_discord.py"), str(self.port), self.log] + extra)
        try:
            for _ in range(100):
                try:
                    socket.create_connection(("127.0.0.1", self.port), 0.1).close()
                    break
                except OSError:
                    time.sleep(0.05)
            open(os.path.join(self.home, "play"), "w").write(script(play, name, slow, controls))
            drop = {"BLUDCORD_TOKEN", "BLUDCORD_AV", "BLUDCORD_AV_TEST", "BLUDCORD_AV_LOG", "BLUDCORD_AV_TEST_WINDOW", "BLUDCORD_TEST_SERVER", "DBUS_SESSION_BUS_ADDRESS"}
            if WINDOWS:
                config, cache, user = os.path.join(self.home, "config"), os.path.join(self.home, "cache"), os.path.join(self.home, "home")
                run_dir = os.path.join(self.home, "run")
                for folder in (config, cache, user, run_dir):
                    os.makedirs(folder, exist_ok=True)
                # Edge looks up the local app data folder under the user profile; without these it
                # sometimes refuses remote debugging as if this were the default data directory.
                for folder in ("AppData/Local", "AppData/Roaming"):
                    os.makedirs(os.path.join(user, folder), exist_ok=True)
                drop |= {"DISPLAY", "WAYLAND_DISPLAY", "PULSE_SERVER", "PIPEWIRE_REMOTE", "BLUDCORD_AV_TEST_PORTAL", "BLUDCORD_AV_TEST_SINK",
                         "APPDATA", "LOCALAPPDATA", "USERPROFILE", "HOME", "TEMP", "TMP", "XDG_RUNTIME_DIR", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_DOWNLOAD_DIR"}
                # Only the page runs need a browser; the others are shown that there is none.
                page = name in ("page", "left", "quits")
                if not page:
                    drop |= {"PROGRAMFILES", "PROGRAMFILES(X86)"}
                env = {k: v for k, v in os.environ.items() if k.upper() not in drop}
                env.update(APPDATA=config, LOCALAPPDATA=cache, USERPROFILE=user, HOME=user, TEMP=run_dir, TMP=run_dir)
                if not page:
                    env.update(PROGRAMFILES=os.path.join(self.home, "no-browser"), **{"PROGRAMFILES(X86)": os.path.join(self.home, "no-browser")})
                env.update(BLUDCORD_AV=helper, BLUDCORD_AV_TEST="1", BLUDCORD_AV_LOG="1")
                if page:
                    env["BLUDCORD_TEST_OFFSCREEN"] = "1"
                if name == "quits" and CHROME:
                    # A program that leaves at once, as a browser does that starts itself anew.
                    env["BLUDCORD_TEST_BROWSER"] = os.path.join(os.environ["SystemRoot"], "System32", "whoami.exe") + "|" + CHROME
            else:
                env = {k: v for k, v in os.environ.items() if k.upper() not in drop}
                # What would show up on the desktop only writes down that it was called.
                tools = os.path.join(self.home, "tools")
                os.makedirs(tools)
                self.photo = os.path.join(self.home, "a photo.png")
                open(self.photo, "wb").write(base64.b64decode(DOT))
                if name == "acts":
                    subprocess.run(["magick", "-size", "300x200", "gradient:#ff2020-#ffe020", self.photo], check=True)
                for name_, more in (("notify-send", ""), ("xdg-open", ""), ("zenity", f"echo '{self.photo}'"), ("wl-paste", "exit 1"), ("wl-copy", f"cat > '{self.home}/clipboard'; sleep 20 &"), ("secret-tool", "exit 1"),
                                    ("google-chrome-stable", f"'{CHROME}' --headless=new \"$@\" 4>&1 | tee -a '{self.home}/heard' >&4" if CHROME else "exit 1")):
                    open(f"{tools}/{name_}", "w").write(f"#!/bin/sh\nfor x in {name_} \"$@\"; do printf '%s|' \"$x\"; done >> '{self.home}/called'\necho >> '{self.home}/called'\n{more}\n")
                    os.chmod(f"{tools}/{name_}", 0o755)
                if name == "quits" and CHROME:
                    # The first time it leaves at once, as a browser does that has an update waiting.
                    at = f"{tools}/google-chrome-stable"
                    real = open(at).read().replace("#!/bin/sh\n", f"#!/bin/sh\nif [ ! -e '{self.home}/left once' ]; then touch '{self.home}/left once'; exit 0; fi\n", 1)
                    open(at, "w").write(real)
                env.pop("XDG_RUNTIME_DIR", None)
                run_dir = os.path.join(self.home, "run")
                if name in ("pictures", "voice"):
                    # The helper takes made-up devices and plays from this machine only when told that it is a test.
                    os.makedirs(run_dir, mode=0o700, exist_ok=True)
                    env.update(XDG_RUNTIME_DIR=run_dir, BLUDCORD_AV_TEST="1")
                env.update(PATH=f"{tools}:{env['PATH']}", XDG_CONFIG_HOME=os.path.join(self.home, "config"), XDG_CACHE_HOME=os.path.join(self.home, "cache"), XDG_DOWNLOAD_DIR=os.path.join(self.home, "saved"))
            env.update(BLUDCORD_TEST_SERVER=f"127.0.0.1:{self.port}", TZ="Asia/Kolkata")
            if token:
                env["BLUDCORD_TOKEN"] = token
            self.profile = {"saw": False, "account": False, "sizes": {"Login Data": -1, "Bookmarks": -1, "History": -1}}
            watch_stop = threading.Event()
            watcher = None
            if name == "page":
                watcher = threading.Thread(target=self.watch_profile, args=(watch_stop,), daemon=True)
                watcher.start()
            start = time.time()
            try:
                p = subprocess.Popen([app, *(["--demo"] if demo else []), "--play", os.path.join(self.home, "play")], env=env, stdout=subprocess.PIPE, stderr=open(os.path.join(self.home, "said"), "wb"), text=True)
                late = threading.Timer(60 * SLOW, p.kill)
                late.start()
                for line in p.stdout:
                    if line.strip().isdigit():
                        order = controls[int(line)][1]
                        order() if callable(order) else self.control(order)
                p.wait()
                late.cancel()
            finally:
                watch_stop.set()
                if watcher:
                    watcher.join(timeout=1)
            check(f"{name}: ends well after {time.time() - start:.1f} s", p.returncode == 0, open(f"{self.home}/said").read()[-1500:])
            if again:
                self.past = f"{self.home}/cache/bludcord/past.json"
                self.kept = (open(self.past).read(), os.stat(self.past).st_mode & 0o777) if os.path.exists(self.past) else ("", 0)
                server.kill()
                server.wait()
                env.pop("BLUDCORD_TOKEN", None)  # with the token it kept
                open(f"{self.home}/play", "w").write(script(again, name, slow))
                p = subprocess.run([app, "--play", f"{self.home}/play"], env=env, capture_output=True, text=True, timeout=60 * SLOW)
                check(f"{name}: starts again with nobody there", p.returncode == 0, p.stdout[-600:] + p.stderr[-1500:])
        finally:
            server.kill()
            server.wait()
        self.lines = [json.loads(l) for l in open(self.log)]
        self.called = open(f"{self.home}/called").read().split("\n")[:-1] if os.path.exists(f"{self.home}/called") else []

    def watch_profile(self, stop):
        """Looks only at whether the browser's temporary profile has an account, and at sizes of its files."""
        base = os.path.join(self.home, "cache", "bludcord", "sign-in")
        while not stop.is_set():
            prefs = os.path.join(base, "Default", "Preferences")
            if os.path.exists(prefs):
                try:
                    data = json.load(open(prefs, encoding="utf-8"))
                    self.profile["saw"] = True
                    value = data.get("account_info")
                    if (isinstance(value, (list, dict)) and len(value) > 0) or (not isinstance(value, (list, dict)) and value):
                        self.profile["account"] = True
                except (ValueError, OSError):
                    pass
            for name in ("Login Data", "Bookmarks", "History"):
                p = os.path.join(base, "Default", name)
                try:
                    if os.path.exists(p):
                        self.profile["sizes"][name] = max(self.profile["sizes"][name], os.path.getsize(p))
                except OSError:
                    pass
            stop.wait(0.05)

    def control(self, order):
        req = urllib.request.Request(f"http://127.0.0.1:{self.port}/control", json.dumps(order).replace("BASE", f"http://127.0.0.1:{self.port}").encode())
        urllib.request.urlopen(req, timeout=3).read()

    def rest(self, verb, end):
        return [l for l in self.lines if l.get("rest") == verb and l["path"].endswith(end)]


def main():
    out = {}

    def day():
        # Comes in at the bottom, writes, is told to wait, edits, reacts, scrolls up, loses the line.
        out["day"] = Run("day", """
            wait 1500
            click 40 105
            wait 1200
            shot 1.png
            type hello from *bludcord*
            key enter
            wait 700
            type wait for it
            key enter
            wait 1800
            type no
            key enter
            wait 700
            shot 2.png
            key up
            wait 200
            type  indeed
            key enter
            wait 600
            wheel 600 400 -6000
            wait 1000
            wheel 600 400 -6000
            wait 1200
            shot 3.png
            wait 3500
            key ctrl+f
            wait 200
            type number 77
            key enter
            wait 700
            shot 4.png
            key esc
            wait 100
            key ctrl+k
            wait 300
            type pict
            wait 200
            key enter
            wait 900
            shot 5.png
            key ctrl+k
            wait 300
            type quest
            wait 200
            key enter
            wait 900
            shot 6.png
        """, token="test-token", controls=[(4.0, {"say": "a new one <@1000001>"}), (5.0, {"do": "typing"}), (10.5, {"do": "drop"}), (13.5, {"say": "after the drop"})])

    def acts():
        # Everything that is done to a message, a file, and the places besides servers.
        play = """
            wait 1500
            click 40 105
            wait 1000
            type mine
            key enter
            wait 600
            right 420 690
            wait 400
            shot 1.png
            pick Reply
            wait 300
            type an answer
            shot 2.png
            key enter
            wait 700
            right 420 690
            wait 300
            pick Edit
            wait 300
            type  of mine
            key enter
            wait 600
            move 420 690
            wait 200
            shot 7.png
            right 420 690
            wait 300
            pick Delete
            wait 400
            shot 8.png
            key enter
            wait 700
            shot 9.png
            click 362 748
            wait 200
            pick File
            wait 900
            shot photo.png
            type with a photo
            key enter
            wait 1500
            shot 3.png
            key ctrl+k
            wait 300
            type ana
            wait 200
            key enter
            wait 800
            type psst
            key enter
            wait 600
            shot 4.png
            key ctrl+k
            wait 300
            type quest
            wait 200
            key enter
            wait 900
            shot 5.png
            click 600 115
            wait 900
            shot 6.png
            key ctrl+k
            wait 300
            type quest
            wait 200
            key enter
            wait 700
            type A new *post*
            key shift+enter
            type with more to it
            wait 100
            shot 10.png
            key enter
            wait 900
            shot 11.png
        """
        # There it would be the system's own dialog and notification, on the desktop of whoever runs this.
        if WINDOWS:
            play = play.replace("            pick File\n", "")
        out["acts"] = Run("acts", play, token="test-token", controls=[] if WINDOWS else [(7.6, {"say": "a word in private", "in": "3001"})])

    def files():
        # Saves a file that is no picture, twice; what was kept on disk long ago is cleared out meanwhile.
        def old(home):
            os.makedirs(f"{home}/cache/bludcord/pasted")
            for name, days in (("0" * 32, 40), ("1" * 32, 2), ("notes.txt", 400), ("pasted/picture-1.png", 9), ("pasted/picture-2.png", 1)):
                open(f"{home}/cache/bludcord/{name}", "w").write("x")
                os.utime(f"{home}/cache/bludcord/{name}", (time.time() - days * 86400,) * 2)
        out["files"] = Run("files", """
            wait 1500
            click 40 105
            wait 2000
            shot 1.png
            click 560 675
            wait 900
            click 560 675
            wait 900
            shot 2.png
        """, token="test-token", before=old, controls=[(2.6, {"say": "a paper", "with": {"attachments": [
            {"id": "77", "filename": "paper.txt", "size": 2_700_000, "url": "BASE/cdn/attachments/1/9/paper.txt", "proxy_url": "BASE/cdn/attachments/1/9/paper.txt", "content_type": "text/plain"}]}})])

    def phone():
        out["phone"] = Run("phone", """
            wait 800
            click 795 467
            wait 8300
            shot 1.png
            wait 2200
            shot 2.png
            wait 3000
            shot 3.png
        """, controls=[(10.8, {"do": "scan"})])

    def page():
        out["page"] = Run("page", """
            wait 800
            click 620 379
            wait 900
            shot 1.png
            wait 2400
            shot 3.png
            wait 6000
            shot 2.png
            click 40 105
            wait 1300
            shot 4.png
        """)

    def quits():
        out["quits"] = Run("quits", """
            wait 800
            click 620 379
            wait 14000
            shot 1.png
        """)

    def left():
        # Goes back while the page is open; then the window is closed from outside.
        def shut():
            for p in browsers("left"):
                try: os.kill(p, signal.SIGTERM if WINDOWS else signal.SIGKILL)
                except (ProcessLookupError, PermissionError, OSError): pass
        out["left"] = Run("left", """
            wait 800
            click 620 379
            wait 1500
            click 620 609
            wait 2500
            shot 1.png
            click 620 379
            wait 4000
            shot 2.png
        """, controls=[(6.8, shut)])

    def bot():
        # Comes in with a bot's token typed at the door, and is first refused what its owner has not allowed.
        out["bot"] = Run("bot", """
            wait 800
            click 560 467
            type Bot test-token
            wait 200
            shot 1.png
            key enter
            wait 2500
            shot 2.png
            click 36 105
            wait 1500
            shot 3.png
            type hello from a bot
            key enter
            wait 1000
            shot 4.png
        """)

    def gone():
        # Discord ends the account's sign-in while bludcord is open; the next request is told 401.
        out["gone"] = Run("gone", """
            wait 1500
            click 40 105
            wait 1300
            shot 1.png
            key ctrl+k
            wait 300
            type pict
            wait 200
            key enter
            wait 1800
            shot 2.png
        """, token="test-token", controls=[(3.0, {"do": "revoke"})])

    def plays():
        # What goes along with words: a poll, a GIF, a sticker, a forward; a mute; a search with filters.
        out["plays"] = Run("plays", """
            wait 1500
            click 40 105
            wait 1000
            click 362 748
            wait 200
            pick Poll
            wait 300
            type Tea or coffee?
            key tab
            type Tea
            key tab
            type Coffee
            wait 100
            shot 1.png
            pick Send
            wait 700
            shot 2.png
            more message number 119
            wait 300
            pick Reply
            wait 300
            click 850 748
            wait 500
            type cat
            wait 900
            shot 3.png
            move 560 360
            wait 1500
            shot 3x.png
            wait 700
            shot 3y.png
            move 700 200
            wait 400
            pick a cat
            wait 400
            type look at this
            wait 200
            shot 3b.png
            key enter
            wait 700
            shot 3c.png
            click 886 748
            wait 600
            pick Wave
            wait 700
            shot 4.png
            more message number 119
            wait 300
            pick Forward
            wait 400
            type ana
            wait 200
            pick Ana
            wait 200
            shot 5.png
            pick Send
            wait 700
            right 150 80
            wait 300
            pick Mute
            wait 300
            pick For an hour
            wait 500
            key ctrl+f
            wait 200
            type from:ana before:2030-01-01 number
            key enter
            wait 700
            shot 6.png
        """, token="test-token")

    def voice():
        # A voice message is recorded from the made-up microphone, sent, and its temporary file removed.
        def before(home):
            os.makedirs(os.path.join(home, "config", "bludcord"), exist_ok=True)
            heard = os.path.join(home, "heard.f32")
            open(heard, "wb").close()
            json.dump({"notify": False, "ears": {"input": "tone:440", "output": "raw:" + heard, "gate": 1, "clean": False, "echo": False}},
                      open(os.path.join(home, "config", "bludcord", "prefs.json"), "w"))
        out["voice"] = Run("voice", """
            wait 1500
            click 40 105
            wait 2000
            shot 1.png
            click 814 748
            wait 1900
            shot 2.png
            click 976 748
            wait 1900
            shot 3.png
        """, token="test-token", before=before)

    def pictures():
        # A GIF of the search, one sent as a file, and a picture: they play, open, and can be copied and saved.
        cat = {"type": "gifv", "url": "https://tenor.com/view/a-cat-1", "provider": {"name": "Tenor"}, "thumbnail": {"url": "BASE/cdn/attachments/cat.png", "proxy_url": "BASE/cdn/attachments/cat.png", "width": 320, "height": 200},
               "video": {"url": "BASE/cdn/clips/cat.mp4", "proxy_url": "BASE/cdn/clips/cat.mp4", "width": 320, "height": 200}}
        gif = {"id": "78", "filename": "long.gif", "size": 1234, "width": 320, "height": 200, "content_type": "image/gif", "url": "BASE/cdn/attachments/1/78/long.gif?ex=1", "proxy_url": "BASE/cdn/attachments/1/78/long.gif?ex=1"}
        play = """
            wait 1500
            click 40 105
            wait 1000
            click 160 111
            wait 3500
            shot 1.png
            wait 1000
            shot 2.png
            right 620 600
            wait 300
            shot 3.png
            pick Copy image
            wait 700
            click 620 390
            wait 1500
            shot 4.png
            right 620 380
            wait 300
            shot 5.png
            pick Copy image
            wait 700
            shot 6.png
            right 620 380
            wait 200
            pick Save
            wait 700
            right 620 380
            wait 200
            key esc
            wait 200
            shot 7.png
            key esc
            wait 300
            shot 8.png
        """
        if WINDOWS:
            # Leave the owner's clipboard alone: close the menus instead of copying.
            play = play.replace("pick Copy image", "key esc")
        out["pictures"] = Run("pictures", play, token="test-token", controls=[(1.8, {"say": "https://tenor.com/view/a-cat-1", "in": "2002", "with": {"embeds": [cat]}}), (2.1, {"say": "", "in": "2002", "with": {"attachments": [gif]}})])

    def bots():
        # A bot's command, told what with a suggestion of its own; its button, form and list.
        out["bots"] = Run("bots", """
            wait 1500
            click 40 105
            wait 900
            type /
            wait 700
            type as
            wait 300
            shot 1.png
            key enter
            wait 400
            type dril
            wait 900
            shot 2.png
            pick who has
            wait 200
            key tab
            type 3
            wait 100
            shot 8.png
            key enter
            wait 900
            shot 3.png
            pick Say more
            wait 700
            type a good one
            wait 100
            shot 4.png
            pick Send
            wait 700
            pick Which one
            wait 400
            pick Hammer
            pick Drill
            wait 100
            shot 5.png
            pick Choose
            wait 900
            shot 6.png
            pick Fail
            wait 600
            shot 7.png
        """, token="test-token")

    def apps():
        # Everything said in one line; what a newer bot builds messages and forms of; and an app that opens a window of its own.
        out["apps"] = Run("apps", """
            wait 1500
            click 40 105
            wait 900
            type /
            wait 800
            shot 1.png
            type leihen who:@an
            wait 300
            shot 2.png
            key enter
            wait 100
            shot 10.png
            type saw
            key tab
            type 3
            wait 200
            shot 3.png
            key enter
            wait 900
            shot 4.png
            pick House rules
            wait 300
            shot 5.png
            click 720 599
            wait 300
            shot 6.png
            pick Keep it at
            wait 300
            pick Yes
            wait 300
            pick Give back
            wait 600
            pick A picture
            wait 700
            pick In a few
            type rusty
            pick How was it
            wait 200
            key down
            wait 100
            shot 7.png
            key enter
            wait 100
            shot 11.png
            pick Send
            wait 900
            click 600 748
            type /leihen who:nobody days:20
            wait 200
            key enter
            wait 300
            shot 8.png
            key ctrl+a
            type /let
            wait 300
            key enter
            wait 400
            shot 9.png
            wait 8000
        """, token="test-token")

    def keeper():
        # Running a server: a channel, a role, an invitation, a ban with a reason; then a server of one's own.
        out["keeper"] = Run("keeper", """
            wait 1500
            click 40 105
            wait 900
            click 130 30
            wait 300
            pick New channel
            wait 400
            type workshop
            pick Create
            wait 900
            shot 1.png
            click 130 30
            wait 300
            pick Server
            wait 300
            pick Roles
            wait 300
            pick Hosts
            wait 400
            pick Manage channels
            wait 200
            shot 2.png
            pick Save
            wait 700
            key esc
            wait 200
            right 1100 256
            wait 300
            shot 3.png
            pick Ban
            wait 400
            pick Reason
            type too loud
            pick Ban
            wait 600
            click 130 30
            wait 300
            pick Invite
            wait 400
            pick Make a link
            wait 700
            shot 4.png
            key esc
            wait 200
            click 36 160
            wait 300
            pick Make a server
            wait 400
            key ctrl+a
            type Shed
            pick Create
            wait 1000
            shot 5.png
        """, token="test-token")

    def names():
        # Rests on a reaction, adds one's own, lists everyone; a second start without Discord shows the page as it was, and signing out leaves nothing.
        # On Windows the settings have a row more, so this stands lower.
        out_at = 575 if WINDOWS else 547
        out["names"] = Run("names", """
            wait 1500
            click 40 105
            wait 1800
            move 400 688
            wait 900
            shot 1.png
            right 400 688
            wait 600
            shot 2.png
            key esc
            wait 1800
        """, token="test-token", controls=[(2.4, {"say": "<@1000001> look at this", "with": {"reactions": [{"count": 2, "me": False, "emoji": {"id": None, "name": "\U0001f44d"}}]}})], again=f"""
            wait 300
            shot 3.png
            key ctrl+,
            wait 400
            click 858 {out_at}
            wait 700
            shot 4.png
        """)

    def shaky():
        # Discord ends every connection right away.
        out["shaky"] = Run("shaky", "wait 14000", token="test-token", controls=[(1.5 + i / 2, {"do": "drop"}) for i in range(24)], slow=1)

    def wrong():
        def stale(home):
            os.makedirs(f"{home}/cache/bludcord/sign-in/Default", exist_ok=True)
            open(f"{home}/cache/bludcord/sign-in/Default/Preferences", "w").write("{}")
        out["wrong"] = Run("wrong", "wait 2000\nshot 1.png", token="not-a-token", before=stale)

    only = sys.argv[3:]
    def stickers():
        # The three kinds: a vector animation, a moving PNG and a still one; then the mouse goes for a message's tools.
        kinds = os.environ.get("FAKE_KINDS") or "803:3,802:2,801:1"
        items = [{"id": k.split(":")[0], "name": "Wave", "format_type": int(k.split(":")[1])} for k in kinds.split(",")]
        out["stickers"] = Run("stickers", """
            wait 1500
            click 40 105
            wait 4000
            shot 1.png
            wait 700
            shot 2.png
            move 700 690
            move 890 688
            move 900 300
            click 886 748
            wait 900
            shot 3.png
        """, token="test-token", controls=[(4.0, {"event": "MESSAGE_CREATE", "d": {
            "id": str(int((time.time() * 1000 - 1420070400000)) << 22), "channel_id": "2001", "guild_id": "2000", "type": 0, "content": "", "author": {"id": "12", "username": "ben", "global_name": "Ben"},
            "attachments": [], "embeds": [], "mentions": [], "mention_roles": [], "mention_everyone": False, "pinned": False, "timestamp": "2026-12-23T12:00:00.000000+00:00", "edited_timestamp": None,
            "sticker_items": items}})])

    def chain():
        # Ana answers something old; the chain fetches it, two answers go out from beside the chat, the second without a ping. Then the server of the language itself.
        role = lambda g: {"id": g, "name": "@everyone", "permissions": str(1 << 10 | 1 << 11 | 1 << 16), "position": 0, "color": 0, "hoist": False, "mentionable": False}
        out["chain"] = Run("chain", """
            wait 1500
            click 40 105
            wait 2200
            more is that so
            wait 300
            pick Open chain
            wait 1300
            shot 1.png
            type it is
            key enter
            wait 700
            click 1200 705
            wait 200
            type quietly now
            key enter
            wait 700
            shot 2.png
            key esc
            wait 400
            shot 3.png
            click 40 105
            wait 900
            shot 4.png
        """, token="test-token", controls=[
            (2.2, {"event": "GUILD_UPDATE", "d": {"id": "2000", "name": "Test Hall", "icon": "i1", "banner": "hall1", "owner_id": "1000002", "roles": [role("2000")]}}),
            (2.4, {"say": "is that so", "to_old": "the moon is far away"}),
            (2.6, {"event": "GUILD_CREATE", "d": {"id": "1585068616708128942", "name": "Blood", "icon": None, "banner": "red1", "owner_id": "1000002", "member_count": 2, "roles": [role("1585068616708128942")],
                                                  "channels": [{"id": "5001", "type": 0, "name": "compiler", "position": 0, "permission_overwrites": [], "last_message_id": None}],
                                                  "members": [{"user": {"id": "1000001", "username": "me", "global_name": "Me", "discriminator": "0", "avatar": None}, "roles": []}], "emojis": [], "presences": [], "voice_states": [], "threads": []}})])

    def rail():
        # Ana writes in private and her face comes up over the servers; the first server is pulled under the second; then her face
        # is clicked.
        out["rail"] = Run("rail", """
            wait 1500
            click 40 105
            wait 2600
            shot 1.png
            down 36 155
            move 38 175
            move 40 233
            wait 300
            shot 2.png
            up 40 233
            wait 600
            click 36 90
            wait 1500
            shot 3.png
        """, token="test-token", controls=[
            (2.2, {"event": "GUILD_CREATE", "d": {"id": "6000", "name": "Side Hall", "icon": None, "owner_id": "1000002", "member_count": 1,
                                                  "roles": [{"id": "6000", "name": "@everyone", "permissions": str(1 << 10 | 1 << 11 | 1 << 16), "position": 0, "color": 0, "hoist": False, "mentionable": False}],
                                                  "channels": [{"id": "6001", "type": 0, "name": "corner", "position": 0, "permission_overwrites": [], "last_message_id": None}],
                                                  "members": [{"user": {"id": "1000001", "username": "me", "global_name": "Me", "discriminator": "0", "avatar": None}, "roles": []}], "emojis": [], "presences": [], "voice_states": [], "threads": []}}),
            (2.8, {"say": "are you there", "in": "3001"})])

    def queue():
        # Slow mode of three seconds: what has to wait goes by itself, in order, and holds nothing else back. Then one of two
        # hours, which is said at once, and is over as soon as somebody ends it.
        out["queue"] = Run("queue", """
            wait 1500
            click 40 105
            wait 1000
            type one
            key enter
            wait 300
            type two
            key enter
            wait 200
            type three
            key enter
            wait 300
            key ctrl+k
            wait 300
            type pict
            wait 200
            key enter
            wait 700
            type elsewhere
            key enter
            wait 9000
            type four
            key enter
            wait 400
            type five
            key enter
            wait 700
            shot 1.png
            wait 400
            type six
            key enter
            wait 700
        """, token="test-token", controls=[(2.0, {"do": "slow", "in": "2001", "for": 3 * SLOW}), (11.5, {"do": "slow", "in": "2002", "for": 7200}), (15.95, {"do": "slow", "in": "2002", "for": 0})])

    def glass():
        # The demo has a folder with two servers. The smaller window lets its rail scroll.
        # Each picture waits for the rail to stop, however slowly it is drawn.
        Run("glass", """
            wait 1000
            key ctrl+,
            wait 550
            click 420 230
            wait 450
            key esc
            wait 500
            click 36 208
            wait 500
            size 760 468
            wait 500
            shot open.png
            size 760 300
            move 400 55
            wait 700
            rest
            shot top.png
            wheel 36 287 350
            move 400 55
            wait 700
            rest
            shot first.png
            wheel 36 287 350
            wait 400
            rest
            shot second.png
            wheel 36 287 350
            wait 400
            rest
            shot last.png
            wheel 36 287 350
            wait 400
            rest
            shot limit.png
            wheel 36 287 -350
            wait 400
            rest
            shot back.png
            wheel 36 287 -350
            wait 200
            wheel 36 287 -350
            move 400 55
            wait 700
            rest
            shot home.png
        """, demo=True)
        names = ("open", "top", "first", "second", "last", "limit", "back", "home")
        there = all(os.path.exists(f"{shots}/glass-{n}.png") for n in names)
        check("glass: opens and scrolls the demo folder", there)
        if not there:
            return
        opened, top, first, second, last, limit, back, home = (pixels(f"{shots}/glass-{n}.png")[2] for n in names)

        def blood_icon(pixel, y):
            red, green, blue = pixel(36, y)
            return red > 160 and green < 65 and blue < 105

        # Compare the icon's opaque center across Glass blur and compositing differences.
        def icon_center(pixel, y, matches):
            return sum(matches(*pixel(x, row))
                       for x in range(28, 45) for row in range(y - 7, y + 8)) >= 204

        def aqua(red, green, blue):
            return red < 150 and green - red >= 35 and blue - red >= 45

        def pink(red, green, blue):
            return red - green >= 45 and red - blue >= 40

        # The final server fits just above the rim, even though the gap below its icon does not.
        check("glass: the bottommost server is visible before scrolling", blood_icon(opened, 426), opened(36, 426))
        check("glass: the first step clears Home, the DM and the separator",
              icon_center(top, 35, pink) and icon_center(top, 155, aqua) and icon_center(first, 35, aqua),
              (top(36, 35), top(36, 155), first(36, 35)))
        check("glass: subsequent steps are exactly one row",
              blood_icon(second, 251) and blood_icon(last, 197), (second(36, 251), last(36, 197)))
        check("glass: the bottom stop stays aligned and one step back restores the previous row",
              blood_icon(limit, 197) and blood_icon(back, 251))
        check("glass: scrolling back restores Home and the first server",
              icon_center(home, 35, pink) and icon_center(home, 155, aqua), (home(36, 35), home(36, 155)))
        check("glass: the bottom rim stays at the same height on every page",
              all(min(page(36, 291)) > 145 for page in (top, first, second, last, limit, back, home)))
        check("glass: scrolling does not paint over the upper rail rim",
              all(top(x, y) == first(x, y) for x in range(13, 59) for y in range(0, 8)))

    def folders():
        # The same folder in every other look, and Settings in a small window.
        # Teams comes last: its Settings sit elsewhere, so nothing is clicked there.
        looks = {"vein": 353, "blood": 551, "clear": 485, "teams": 617}
        Run("folders", "wait 1000\nclick 36 208\nwait 500\n" + "".join(f"""
            key ctrl+,
            wait 500
            click {x} 230
            wait 400
            key esc
            wait 500
            shot {name}.png
        """ + ("""
            size 640 480
            wait 500
            key ctrl+,
            wait 700
            shot small.png
            key esc
            size 1240 800
            wait 500
        """ if name == "clear" else "") for name, x in looks.items()), demo=True)
        there = all(os.path.exists(f"{shots}/folders-{n}.png") for n in (*looks, "small"))
        check("folders: opens the demo folder in every look", there)
        if not there:
            return
        check("folders: and no two of them are alike", len({open(f"{shots}/folders-{n}.png", "rb").read() for n in looks}) == len(looks))
        for name in looks:
            _, _, at = pixels(f"{shots}/folders-{name}.png")
            # Down the left edge of what is behind the folder, where one row meets the next. Teams has nothing behind the folder itself.
            x, first = (12, 290) if name == "teams" else (11, 236)
            check(f"folders: what is behind an open one is of one piece ({name})", len({at(x, y) for y in range(first - 3, first + 4)}) == 1)
        _, _, at = pixels(f"{shots}/folders-small.png")
        def inked(top, bottom):
            return len({at(x, y) for x in range(44, 200) for y in range(top, bottom)}) > 4
        # The sheet ends 20 above the window's edge, and the buttons begin at 346.
        check("folders: a small window has both lines at the foot of Settings", inked(412, 426) and inked(429, 443))
        check("folders: and nothing of them under the buttons", len({at(x, y) for x in range(339, 344) for y in range(412, 443)}) == 1)

    def keybinds():
        kept, keys = [], []
        def remember():
            # Nothing is written before the first change, and that is wrong here, not the end of the run.
            path = os.path.join(work.name, "keybinds", "config", "bludcord", "prefs.json")
            prefs = json.load(open(path)) if os.path.exists(path) else {"ears": {"muted": None}}
            kept.append((prefs.get("keys", {}).get("mute"), bool(prefs["ears"]["muted"])))
            keys.append((prefs.get("keys"), prefs["ears"].get("deaf")))

        footer = 630 if WINDOWS else 602
        Run("keybinds", f"""
            wait 1600
            click 40 105
            wait 1000
            key ctrl+shift+m
            wait 650
            key ctrl+,
            wait 500
            click 710 {footer}
            wait 450
            click 503 269
            wait 300
            click 330 320
            wait 250
            key ctrl+shift+j
            wait 550
            key esc
            wait 350
            key esc
            wait 350
            click 500 742
            type still typing
            wait 300
            key ctrl+shift+m
            wait 550
            key ctrl+shift+j
            wait 550
        """, token="test-token", controls=[(3.4, remember), (5.76, remember), (7.61, remember), (8.22, remember)], again=f"""
            wait 1500
            key ctrl+shift+j
            wait 650
            key ctrl+,
            wait 500
            click 710 {footer}
            wait 450
            click 599 349
            wait 300
            click 503 309
            wait 300
            key ctrl+shift+j
            wait 400
            shot page.png
            type \\
            wait 400
            key esc
            wait 350
            hold \\
            wait 650
        """)
        remember()
        default = None
        custom = {"key": ord("j"), "mods": 9}
        check("keybinds: off at first, records without toggling, also after a click beside the button, works in the composer and after restart",
              kept == [(default, False), (custom, False), (custom, False), (custom, True), (custom, False)], kept)
        check("keybinds: a switch turns one on, deafen refuses the keys of mute, takes others, and a held one works once",
              keys[-1] == ({"mute": custom, "camera": {"key": ord("o"), "mods": 9}, "deafen": {"key": ord("\\"), "mods": 0}}, True), keys[-1])

    def voice_keys():
        def joins(lines):
            return [l["d"] for l in lines if l.get("gateway") == 4 and l["d"]["channel_id"] == "2004"]

        before_join = []
        def remember():
            path = os.path.join(work.name, "voice-keys", "config", "bludcord", "prefs.json")
            ears = json.load(open(path))["ears"] if os.path.exists(path) else {}
            log = os.path.join(work.name, "voice-keys.log")
            lines = [json.loads(l) for l in open(log)]
            before_join.append((ears.get("muted"), ears.get("deaf"), len(joins(lines))))

        def key_on(home):
            folder = os.path.join(home, "config", "bludcord")
            os.makedirs(folder)
            with open(os.path.join(folder, "prefs.json"), "w") as f:
                json.dump({"keys": {"deafen": {"key": ord("d"), "mods": 9}}}, f)

        r = Run("voice-keys", """
            wait 1600
            click 40 105
            wait 950
            shot before.png
            click 212 765
            wait 700
            key ctrl+shift+d
            wait 700
            move 400 680
            shot deafened.png
            click 160 180
            wait 950
            click 160 180
            wait 100
            click 160 180
            wait 1000
            shot joined.png
        """, token="test-token", before=key_on, controls=[(3.25, remember), (5.1, remember)])
        check("voice keys: the account mute button works before joining, and the deafen key also works there",
              before_join == [(True, False, 0), (True, True, 0)], before_join)
        calls = joins(r.lines)
        if sys.platform == "darwin":
            check("voice keys: macOS keeps unsupported voice calls disconnected", not calls, calls)
        else:
            check("voice keys: a single click previews and a double click joins once, muted and deafened",
                  len(calls) == 1 and calls[0]["self_mute"] and calls[0]["self_deaf"], calls)

    def shift():
        # In a server of one's own a channel goes under another category, where the rights are others, and takes them over. Then the
        # category goes over the first; and the channel is opened, with its emoji in black,
        # which is so where the open one lies on red: in the look called Blood.
        def blood(home):
            os.makedirs(f"{home}/config/bludcord")
            open(f"{home}/config/bludcord/prefs.json", "w").write('{"look": 0, "colours": 0}')

        out["shift"] = Run("shift", """
            wait 3200
            click 36 105
            wait 1200
            shot 1.png
            down 150 153
            move 152 170
            move 160 260
            wait 300
            shot 2.png
            up 160 260
            wait 700
            shot 3.png
            key enter
            wait 1000
            shot 4.png
            down 120 188
            move 122 170
            move 124 110
            wait 300
            shot 5.png
            up 124 110
            wait 900
            shot 6.png
            click 150 183
            wait 700
            shot 7.png
        """, token="test-token", before=blood, controls=[
            (2.2, {"event": "GUILD_CREATE", "d": {"id": "6000", "name": "Own Hall", "icon": None, "owner_id": "1000001", "member_count": 1,
                                                  "roles": [{"id": "6000", "name": "@everyone", "permissions": str(1 << 10 | 1 << 11 | 1 << 16), "position": 0, "color": 0, "hoist": False, "mentionable": False}],
                                                  "channels": [{"id": i, "type": t, "name": n, "position": p, "parent_id": u, "permission_overwrites": o, "last_message_id": None} for i, t, n, p, u, o in (
                                                      ("6001", 0, "corner", 0, None, []), ("6010", 4, "Rooms", 0, None, []), ("6011", 0, "\U0001F600-smile", 1, "6010", []), ("6012", 0, "plain", 2, "6010", []),
                                                      ("6020", 4, "Quiet", 1, None, [{"id": "6000", "type": 0, "allow": "0", "deny": "1024"}]), ("6021", 0, "attic", 3, "6020", []))],
                                                  "members": [{"user": {"id": "1000001", "username": "me", "global_name": "Me", "discriminator": "0", "avatar": None}, "roles": []}], "emojis": [], "presences": [], "voice_states": [], "threads": []}})])

    def fresh():
        # A newer bludcord is out: the word of it stands over the messages until its page is opened, and the settings keep it.
        if WINDOWS:
            return skip("fresh", "the page would open in the browser of whoever runs this")
        out["fresh"] = Run("fresh", """
            wait 2000
            shot 1.png
            click 700 36
            wait 500
            shot 2.png
            key ctrl+,
            wait 500
            shot 3.png
            key esc
            wait 300
            key ctrl+k
            wait 300
            type Blood
            wait 300
            key enter
            wait 2500
            shot 5.png
            click 180 85
            wait 400
            shot 6.png
            click 180 165
            wait 500
        """, token="test-token", again="wait 1500\nshot 4.png")

    def preview():
        """What a bot sends, drawn without Discord."""
        home = f"{work.name}/preview"
        os.makedirs(f"{home}/run")
        open(f"{home}/dot.png", "wb").write(base64.b64decode(DOT))
        sent = [{"used": "/give"}, {"route": "POST /interactions/1/a/callback", "body": json.dumps({"type": 5})},
                {"route": "PATCH /webhooks/1/a/messages/@original", "body": {"content": "Sure, <@5>?", "embeds": [{"title": "A dot", "thumbnail": {"url": "attachment://dot.png"}, "image": {"url": "attachment://gone.png"}}],
                 "components": [{"type": 1, "components": [{"type": 2, "style": 3, "label": "Yes", "custom_id": "yes"}]}]}}]
        open(f"{home}/sent.json", "w").write(json.dumps(sent))
        open(f"{home}/play", "w").write("pick Yes\nwait 200\n")
        env = {**os.environ, "XDG_CONFIG_HOME": f"{home}/config", "XDG_CACHE_HOME": f"{home}/cache", "XDG_RUNTIME_DIR": f"{home}/run"}
        run = lambda *more, **kw: subprocess.run([app, "--preview", *more], env=env, capture_output=True, text=True, timeout=60 * SLOW, **kw)
        if os.path.exists(f"{shots}/preview-3.png"):
            os.remove(f"{shots}/preview-3.png")
        out["preview"] = (run(f"{home}/sent.json", "--wide", "500", "--shot", f"{shots}/preview-1.png"),
                          run("-", "--files", home, "--play", f"{home}/play", "--shot", f"{shots}/preview-2.png", input=json.dumps(sent)),
                          run("-", "--shot", f"{shots}/preview-3.png", input="nope"),
                          run(f"{home}/sent.json", "--wide", "500", "--look", "bludcord", "--shot", f"{shots}/preview-4.png"),
                          run(f"{home}/sent.json", "--look", "teams", "--shot", f"{shots}/preview-3.png"))

    def dress():
        # Colours that a friend sent as a line are put on and are there again after the next start; and a font that the settings
        # name but the computer has not leaves nothing unwritten.
        def odd(home):
            os.makedirs(f"{home}/config/bludcord")
            open(f"{home}/config/bludcord/prefs.json", "w").write('{"look": 2, "colours": 5, "font": {"words": "No Such Font", "code": "Nor This"}}')

        # On Windows the settings have a row more, so they begin higher up.
        plus = 269 if WINDOWS else 297
        out["dress"] = Run("dress", f"""
            wait 2000
            shot 1.png
            key ctrl+,
            wait 500
            click 890 {plus}
            wait 600
            wheel 990 550 900
            wait 400
            click 990 667
            wait 200
            key ctrl+a
            type Moss: 10180f 0b110a e4efe0 8fd06a e5484d e3b341 5fcf8f 7fb7ff
            wait 400
            shot 2.png
            key enter
            wait 700
            shot 3.png
        """, token="test-token", before=odd, again="wait 1500\nshot 4.png")

    def asks():
        # Two strangers ask for a conversation. Nothing pops up for them, nothing can be written before the answer; one is accepted
        # and then written to, the other declined.
        out["asks"] = Run("asks", """
            wait 1500
            click 36 36
            wait 600
            shot 1.png
            click 180 127
            wait 500
            shot 2.png
            click 180 174
            wait 1200
            type too early
            key enter
            wait 400
            shot 3.png
            click 1162 743
            wait 700
            shot 4.png
            click 700 743
            type welcome
            key enter
            wait 500
            click 180 174
            wait 800
            click 1062 743
            wait 700
            shot 5.png
        """, token="test-token", controls=[(1.2, {"say": "please answer", "in": "3101", "with": {"author": {"id": "1000003", "username": "ben"}}})])

    all_ = (shaky, day, acts, files, phone, page, left, quits, wrong, bot, gone, plays, pictures, bots, apps, keeper, stickers, names, chain, rail, glass, folders, keybinds, voice_keys, queue, shift, fresh, dress, preview, asks)
    if only:
        cases = locals()
        all_ = [cases[name] for name in only]
    # A slow machine is not given everything at once.
    few = len(all_) if SLOW == 1 else 2
    with ThreadPoolExecutor(max_workers=few) as pool:
        for i in range(0, len(all_), few):
            list(pool.map(lambda run: run(), all_[i:i + few]))

    if "day" in out:
        d = out["day"]
        ops = [l["gateway"] for l in d.lines if "gateway" in l]
        first = next((l["d"] for l in d.lines if l.get("gateway") == 2), {})
        pr = first.get("properties", {})
        check("comes to the gateway as the web client", pr.get("browser") == "Chrome" and pr.get("client_build_number") == 700444 and first.get("capabilities") == 4605
              and "launch_signature" not in pr and pr.get("is_fast_connect") is True and first.get("presence", {}).get("status") == "unknown", first)
        calls = [l for l in d.lines if "call" in l]
        check("opens the gateway as the page does", calls and all(l["call"] == [calls[0]["call"][0]] and l["call"][0].startswith("Mozilla/5.0") and l["origin"] == "https://discord.com"
              and l["query"] == "encoding=json&v=9&compress=zlib-stream" for l in calls), calls)
        asked = [l for l in d.lines if "rest" in l]
        def browser_like(l):
            p = l["props"] or {}
            return (len(l["agents"]) == 1 and l["agents"][0].startswith("Mozilla/5.0") and "blood" not in l["agents"][0] and p.get("client_build_number") == 700444
                    and p.get("client_app_state") == "focused" and p.get("launch_signature") and "Sec-Fetch-Mode" in l["heads"] and (l["origin"] == "https://discord.com") == (l["rest"] != "GET"))
        check("asks as Discord's page does", asked and all(map(browser_like, asked)), [l for l in asked if not browser_like(l)][:2])
        check("sends back the cookies Discord set", asked[0]["cookie"] is None and all(l["cookie"] == "__dcfduid=d1" for l in asked[3:]), [l["cookie"] for l in asked][:6])
        check("one launch, one set of numbers", len({l["props"]["client_launch_id"] for l in asked}) == 1, {l["props"]["client_launch_id"] for l in asked})
        check("takes the token Discord gives in place of the old one", asked[-1]["auth"] == "test-token-2" and [l["d"]["token"] for l in d.lines if l.get("gateway") == 6] == ["test-token-2"]
              and open(f"{d.home}/config/bludcord/token").read() == "test-token-2", [l["auth"] for l in asked][-3:])
        check("keeps the line alive", ops.count(1) >= 5, ops)
        check("picks the session up after a drop", ops.count(2) == 1 and ops.count(6) == 1, ops)
        check("asks for the people of the server", 14 in ops, ops)
        check("and again after a drop", 6 in ops and 14 in ops[ops.index(6):], ops)
        sent = [l["body"] for l in d.rest("POST", "/channels/2001/messages")]
        texts = [b["content"] for b in sent]
        check("sends", texts[:1] == ["hello from *bludcord*"], texts)
        check("every message carries a mark of its own", all(b.get("nonce") for b in sent), sent)
        check("waits for retry_after in the response body and retries once", texts.count("wait for it") == 2, texts)
        check("does not repeat what was refused", texts.count("no") == 1, texts)
        edits = [l["body"]["content"] for l in d.rest("PATCH", "") if "/messages/" in l["path"]]
        check("changes the last own message", edits == ["wait for it indeed"], edits)
        pages = [l["query"] for l in d.rest("GET", "/channels/2001/messages")]
        check("fetches older messages by scrolling", sum("before=" in q for q in pages) >= 2, pages)
        check("asks for no page twice", len(pages) == len(set(pages)) or pages.count("limit=50") <= 2 and len(set(pages)) >= len(pages) - 1, pages)
        check("tells what was read", len([l for l in d.lines if l.get("path", "").endswith("/ack")]) >= 1)
        check("tells that it is typing, but seldom", 1 <= len(d.rest("POST", "/typing")) <= 4, len(d.rest("POST", "/typing")))
        found = [l["query"] for l in d.lines if l.get("path", "").endswith("/messages/search")]
        check("searches, again while Discord is still sorting", len(found) == 2 and found[0] == found[1] and "content=number%2077" in found[0], found)
        art = [l for l in d.lines if "cdn" in l]
        check("fetches pictures without the token", art and all(l["auth"] is None for l in art), art[:3])
        check("fetches the picture of a server's tag", [l["cdn"] for l in art if "badge" in l["cdn"]] == ["/cdn/guild-tag-badges/2000/b1.png"], sorted(l["cdn"] for l in art))
        check("fetches each picture once", len({(l["cdn"], l["query"]) for l in art}) == len(art), sorted(l["cdn"] for l in art))
        check("lists a forum", any("threads" in l.get("path", "") for l in d.lines))
        keep = f"{d.home}/config/bludcord/prefs.json"
        check("remembers where it was", os.path.exists(keep) and json.load(open(keep))["place"] == "2000", os.path.exists(keep) and open(keep).read())
        # Blood's HTTP client puts its own name first unless told another (pkg/http).
        agents = {tuple(l["agents"]) for l in d.lines if "agents" in l}
        check("sends one User-Agent, never Blood's", agents and all(len(a) == 1 and "blood" not in a[0].lower() for a in agents), agents)

    moved = lambda run, a, b, where: float(subprocess.run(["magick", "compare", "-metric", "RMSE", "-extract", where, f"{shots}/{run}-{a}.png", f"{shots}/{run}-{b}.png", "null:"], capture_output=True, text=True).stderr.split("(")[-1].rstrip(") \n") or 0)

    if "acts" in out:
        c = out["acts"]
        if not WINDOWS:                        # there the dialog is the system's own
            inks = subprocess.run(["magick", f"{shots}/acts-photo.png", "-crop", "1x1+400+650", "-format", "%[fx:u.r>.8&&u.g<.4&&u.b<.3]", "info:"], capture_output=True, text=True).stdout
            check("shows a picture before it is sent", inks == "1", inks)
        sent = [l["body"] for l in c.rest("POST", "/channels/2001/messages")]
        check("answers a message", len(sent) > 1 and "message_reference" in sent[1], sent[1:2])
        check("edits from the menu", [l["body"] for l in c.lines if l.get("rest") == "PATCH"] == [{"content": "an answer of mine"}])
        check("deletes, once asked", len([l for l in c.lines if l.get("rest") == "DELETE"]) == 1)
        whole = [x for x in sent if isinstance(x, str)]
        if WINDOWS:
            skip("sends a file; tells of a private message elsewhere", "the dialog and the notification are the system's own here")
        else:
            check("sends a file", len(whole) == 1 and 'filename="a photo.png"' in whole[0] and '"attachments":[{"id":0,"filename":"a photo.png"}]' in whole[0] and "PNG" in whole[0], whole)
        check("writes in private", [l["body"]["content"] for l in c.rest("POST", "/channels/3001/messages")] == ["psst"])
        if not WINDOWS:
            check("tells of a private message elsewhere", any(x.startswith("notify-send|") and "a word in private" in x for x in c.called), c.called)
            icon = os.path.join(os.path.dirname(os.path.realpath(app)), "bludcord.png")
            check("and with its own icon", os.path.exists(icon) and any(x.startswith("notify-send|") and f"|--icon={icon}|" in x for x in c.called), c.called)
        posts = [l["body"] for l in c.rest("POST", "/channels/2003/threads")]
        check("starts a forum's post", len(posts) == 1 and posts[0]["name"] == "A new *post*" and posts[0]["message"]["content"] == "with more to it", posts)

    if "plays" in out:
        c = out["plays"]
        sent = [l["body"] for l in c.rest("POST", "/channels/2001/messages")]
        polls = [b["poll"] for b in sent if b.get("poll")]
        check("plays: asks a poll", len(polls) == 1 and polls[0]["question"]["text"] == "Tea or coffee?" and [a["poll_media"]["text"] for a in polls[0]["answers"]] == ["Tea", "Coffee"], sent)
        check("plays: finds a GIF and sends it with words, as an answer", any(b.get("content") == "look at this\nhttps://tenor.com/view/a-cat-1" and b.get("message_reference") for b in sent) and any("q=cat" in l["query"] for l in c.rest("GET", "/gifs/search")), sent)
        tile = "150x112+484+312"
        check("plays: a GIF of the search moves under the mouse", moved("plays", "3x", "3y", tile) > 0.03 and moved("plays", "3", "3x", tile) > 0.03, (moved("plays", "3x", "3y", tile), moved("plays", "3", "3x", tile)))
        check("plays: sends a sticker", any(b.get("sticker_ids") == ["801"] for b in sent), sent)
        on = [l["body"] for l in c.rest("POST", "/channels/3001/messages")]
        check("plays: forwards", len(on) == 1 and on[0]["message_reference"]["type"] == 1 and on[0]["message_reference"]["channel_id"] == "2001", on)
        quiet = [l["body"] for l in c.lines if l.get("rest") == "PATCH" and "/settings" in l["path"]]
        check("plays: mutes for an hour", any("mute_config" in json.dumps(b) and '"selected_time_window": 3600' in json.dumps(b) for b in quiet), quiet)
        found = [l["query"] for l in c.lines if l.get("path", "").endswith("/messages/search")]
        check("plays: searches by who and when", len(found) >= 1 and "author_id=1000002" in found[0] and "max_id=" in found[0] and "content=number" in found[0], found)

    if "pictures" in out:
        c = out["pictures"]
        check("pictures: a GIF of the search plays by itself", moved("pictures", 1, 2, "320x200+505+290") > 0.03, moved("pictures", 1, 2, "320x200+505+290"))
        check("pictures: so does a long one sent as a file", moved("pictures", 1, 2, "320x200+505+502") > 0.03, moved("pictures", 1, 2, "320x200+505+502"))
        # Once each for where it stands, and once more for the viewer; none is asked for over and over.
        asked = [l["cdn"] for l in c.lines if l.get("cdn", "").endswith(".mp4")]
        check("pictures: the film is fetched as often as it is shown anew", 2 <= len(asked) <= 3, asked)
        if WINDOWS:
            skip("pictures: goes to the clipboard as a PNG, both times", "Windows uses the system clipboard, not wl-copy or xclip; not checked here")
        else:
            check("pictures: goes to the clipboard as a PNG, both times", len([x for x in c.called if x == "wl-copy|--type|image/png|"]) == 2 and open(f"{c.home}/clipboard", "rb").read(8) == b"\x89PNG\r\n\x1a\n", c.called)
        saved = os.path.join(c.home, "home", "Downloads", "cat.mp4") if WINDOWS else os.path.join(c.home, "saved", "cat.mp4")
        check("pictures: is saved", os.path.exists(saved) and b"ftyp" in open(saved, "rb").read(12), os.listdir(c.home))
        check("pictures: escape goes from the menu to the picture, and then to the messages", moved("pictures", 7, 8, "200x60+330+710") > 0.02, moved("pictures", 7, 8, "200x60+330+710"))

    if "voice" in out:
        c = out["voice"]
        sent = [l["body"] for l in c.rest("POST", "/channels/2001/messages") if isinstance(l["body"], str)]
        body = sent[0] if len(sent) == 1 else ""
        wave = re.search(r'"waveform":"([^"]*)"', body)
        length = re.search(r'"duration_secs":([0-9.]+)', body)
        try:
            wave_bytes = len(base64.b64decode(wave.group(1))) if wave else 0
        except Exception:
            wave_bytes = 0
        check("voice: records one voice message", len(sent) == 1, [b[:300] for b in sent])
        check("voice: as an Ogg Opus file with its waveform and length",
              '"flags":8192' in body and ".ogg" in body and "OggS" in body and "OpusHead" in body and 8 <= wave_bytes <= 256 and length is not None and float(length.group(1)) >= 0.3,
              body[:1500])
        left = [x for x in os.listdir(os.path.join(c.home, "run")) if x.lower().startswith("voice-message")]
        check("voice: leaves no temporary file behind", not left, left)

    if "bots" in out:
        c = out["bots"]
        did = [l["body"] for l in c.rest("POST", "/interactions")]
        kinds = [b["type"] for b in did]
        check("bots: asks once for the commands, and once for the user's own", sorted(l["path"].split("/")[-3] for l in c.rest("GET", "/application-command-index")) == ["guilds", "users"], c.rest("GET", "/application-command-index"))
        check("bots: asks for suggestions, runs, presses, answers and chooses", kinds == [4, 4, 2, 3, 5, 3, 3], did)
        run = next((b for b in did if b["type"] == 2), {"data": {}})
        check("bots: tells the command what was chosen", run["data"].get("id") == "901" and run["data"].get("options") == [{"type": 3, "name": "what", "value": "drill"}, {"type": 4, "name": "times", "value": 3}]
              and run.get("application_id") == "900" and run.get("session_id") == "s1" and run.get("guild_id") == "2000", run)
        form = next((b for b in did if b["type"] == 5), {"data": {}})
        check("bots: fills in its form", form["data"].get("custom_id") == "form" and form["data"].get("components", [{}])[0].get("components", [{}])[0].get("value") == "a good one", form)
        chose = [b["data"].get("values") for b in did if b["data"].get("custom_id") == "list"]
        check("bots: chooses from its list", chose == [["h", "d"]], chose)

    if "preview" in out:
        drawn, clicked, bad, own, odd = out["preview"]
        size = lambda name: struct.unpack(">II", open(f"{shots}/{name}", "rb").read()[16:24]) if os.path.exists(f"{shots}/{name}") else None
        tall = size("preview-1.png")
        check("preview: a picture as tall as the message, and no more", drawn.returncode == 0 and tall and tall[0] == 500 and 150 < tall[1] < 600 and drawn.stdout.strip().endswith(f"500 x {tall[1]}"), [drawn, tall])
        check("preview: says what is not as Discord would show it", drawn.stderr.splitlines() == ["note: gone.png is not in " + f"{work.name}/preview, so its place stays empty"], drawn.stderr)
        told = [json.loads(l) for l in clicked.stdout.splitlines() if l.startswith("{")]
        check("preview: a click tells what Discord would get", clicked.returncode == 0 and [t["data"] for t in told] == [{"component_type": 2, "custom_id": "yes"}] and size("preview-2.png")[1] >= 700, clicked)
        check("preview: what is no message ends with an error, without a picture", bad.returncode == 2 and "not JSON" in bad.stderr and not os.path.exists(f"{shots}/preview-3.png"), bad)
        same = lambda a, b: open(f"{shots}/{a}", "rb").read() == open(f"{shots}/{b}", "rb").read()
        check("preview: as Discord draws it, or in bludcord's own look", own.returncode == 0 and size("preview-4.png")[0] == 500 and not same("preview-1.png", "preview-4.png"), own)
        check("preview: a look there is not ends with an error", odd.returncode == 2 and "discord, light and bludcord" in odd.stderr, odd)
        check("preview: leaves nothing behind", not os.listdir(f"{work.name}/preview/run") and not os.path.exists(f"{work.name}/preview/config"), os.listdir(f"{work.name}/preview"))

    if "apps" in out:
        c = out["apps"]
        did = [l["body"] for l in c.rest("POST", "/interactions") if isinstance(l["body"], dict)] + [l["interaction"] for l in c.lines if "interaction" in l]
        run = [b for b in did if b["type"] == 2]
        check("apps: runs what was said in one line, by the command's own name", [b["data"]["name"] for b in run] == ["lend", "letters"] and run[1]["data"]["type"] == 4 and run[0]["data"]["name"] == "lend" and run[0]["data"]["options"] == [
              {"type": 6, "name": "who", "value": "1000002"}, {"type": 3, "name": "tool", "value": "s"}, {"type": 4, "name": "days", "value": 3}], run)
        check("apps: a fold opens, and its button is pressed", [b["data"]["custom_id"] for b in did if b["type"] == 3] == ["pin", "read", "back"], did)
        sent = [l for l in c.lines if "handed" in l]
        check("apps: hands in a file and a colour, and chooses by keyboard", len(sent) == 1 and sent[0]["handed"] == 1 and [x["component"].get("values", x["component"].get("value")) for x in sent[0]["interaction"]["data"]["components"]] == [["0"], 0x57F287, "rusty", ["bad"]]
              and sent[0]["interaction"]["data"]["attachments"] == [{"id": "0", "filename": "a photo.png"}], sent)
        if CHROME:
            seated = [l["seated"] for l in c.lines if "seated" in l]
            check("apps: an activity opens in a window of its own, in its channel, signed in already", seated == [["/channels/2000/2001", "test-token-2"]] and not [x for x in c.called if x.startswith("xdg-open")], [seated, c.called])
            into, out_of = c.rest("POST", "/activities/2001/910"), c.rest("POST", "/leave")
            check("apps: the window plays along, and bludcord itself no more", [l["body"] for l in into] == [{"session_id": "w1", "guild_id": "2000"}] and [l["body"] for l in out_of] == [{"session_id": "s1"}], [into, out_of])
            looked = [l["looked"] for l in c.lines if "looked" in l]
            check("apps: only the game is seen there, over the whole window, and what Discord asks before", [{k: v for k, v in x.items() if k != "title"} for x in looked] == [{"page": "hidden", "step": "before"}, {"page": "hidden", "step": "asked", "front": "BUTTON"},
                  {"page": "hidden", "step": "game", "front": "IFRAME", "whole": True}] and len({x["title"] for x in looked}) == 1 and looked[0]["title"] != "Channel", looked)
            steps = open(f"{c.home}/cache/bludcord/activity.txt").read()
            check("apps: the game shows up there, and nothing secret is written down", [l.split("  ")[1] for l in steps.strip().split("\n")] in (["the browser is started", "in", "channel", "game", "closed"], ["the browser is started", "in", "page", "channel", "game", "closed"]) and "token" not in steps, steps)
            check("apps: the token is not on the browser's command line, and the window ends with the program", not [x for x in c.called if "test-token" in x] and not browsers("apps") and not os.path.exists(f"{c.home}/cache/bludcord/activity"), [c.called, browsers("apps")])

    if "keeper" in out:
        c = out["keeper"]
        made = [l["body"] for l in c.rest("POST", "/guilds/2000/channels")]
        check("keeper: makes a channel and goes there", len(made) == 1 and made[0]["name"] == "workshop" and made[0]["type"] == 0 and c.rest("GET", "/channels/2050/messages"), made)
        role = [l["body"] for l in c.rest("PATCH", "/guilds/2000/roles/2100")]
        check("keeper: gives a role a right", len(role) == 1 and int(role[0]["permissions"]) == 16 and role[0]["name"] == "Hosts", role)
        check("keeper: bans, and says why", len(c.rest("PUT", "/bans/1000003")) == 1 and any(l.get("ruled") == "PUT" and l["why"] == "too loud" for l in c.lines), [l for l in c.lines if "ruled" in l])
        check("keeper: makes an invitation", len(c.rest("POST", "/channels/2050/invites")) + len(c.rest("POST", "/channels/2001/invites")) == 1)
        check("keeper: makes a server and goes there", [l["body"]["name"] for l in c.rest("POST", "/guilds")] == ["Shed"] and c.rest("GET", "/channels/4001/messages"), [l.get("path") for l in c.lines][-6:])

    if "phone" in out:
        p = out["phone"]
        check("phone: proves the key", any(l.get("qr_proof") for l in p.lines), p.lines[:6])
        try:
            code = subprocess.run(["zbarimg", "-q", "--raw", f"{shots}/phone-1.png"], capture_output=True, text=True).stdout.strip()
            check("phone: the code on the screen can be scanned", code.startswith("https://discord.com/ra/"), repr(code))
        except FileNotFoundError:
            print("skip  phone: zbarimg is not here to scan the code")
        check("phone: signs in with the token", any(l.get("gateway") == 2 and l["d"]["token"] == "test-token" for l in p.lines))
        kept = f"{p.home}/config/bludcord/token"
        check("phone: keeps the token where only the user can read it", os.path.exists(kept) and open(kept).read() == "test-token-2" and for_one(os.stat(kept).st_mode & 0o777),
              [os.path.join(a, x) for a, _, c in os.walk(p.home) for x in c] + [open(kept).read() if os.path.exists(kept) else ""])

    if "page" in out and "left" in out and CHROME:
        p = out["page"]
        check("page: the sign-in profile had no account", p.profile["saw"] and not p.profile["account"], p.profile)
        ids = [l["d"]["token"] for l in p.lines if l.get("gateway") == 2]
        check("page: signs in with the token the page uses for Discord", ids == ["test-token"], ids)
        # What the page asks for itself comes first; bludcord's own requests follow its sign-in.
        signed = next((i for i, l in enumerate(p.lines) if l.get("gateway") == 2), len(p.lines))
        took = [l["props"] for l in p.lines[signed:] if "rest" in l]
        first = next((l["d"] for l in p.lines if l.get("gateway") == 2), {})
        kept_private = os.path.exists(f"{p.home}/config/bludcord/guise.json") and (WINDOWS or os.stat(f"{p.home}/config/bludcord/guise.json").st_mode & 0o777 == 0o600)
        check("page: then looks like the browser it signed in with", took and all(t and t.get("client_build_number") == 123456 and t.get("system_locale") == "en-GB" and t.get("client_launch_id") != "11111111-1111-4111-8111-111111111111" for t in took)
              and first.get("properties", {}).get("client_build_number") == 123456 and kept_private, took[:1])
        check("page: leaves no browser and no profile behind", not browsers("page") and not os.path.exists(f"{p.home}/cache/bludcord/sign-in"), browsers("page"))
        pages = len([l for l in p.lines if "page" in l])
        scripts = len([l for l in p.lines if "script" in l])
        check("page: loads it again when a script was lost", pages == 2 and scripts >= 2, [l for l in p.lines if "page" in l or "script" in l])
        notes = open(f"{p.home}/cache/bludcord/sign-in.txt").read()
        check("page: writes down what Discord answered, and no secret", [l.split()[-1] for l in notes.split("\n") if "/auth/login" in l] == ["400", "400", "200"] and "(invalid-response)" in notes and "test-token" not in notes and "secret" not in notes, notes)
        if WINDOWS:
            skip("page: the browser tells the token, but not the password", "Windows starts the browser directly, so its pipe is not copied to a file")
        else:
            heard = open(f"{p.home}/heard", "rb").read()
            check("page: the browser tells the token, but not the password", b"test-token" in heard and b"/auth/login" in heard and b"a-secret-word" not in heard and base64.b64encode(b'{"password":"a-secret-word"}') not in heard)
        q = out["left"]
        check("left: opened the page twice, signed in never", len([l for l in q.lines if "page" in l]) == 2 and not [l for l in q.lines if "gateway" in l], q.lines)
        qnotes = open(f"{q.home}/cache/bludcord/sign-in.txt").read() if os.path.exists(f"{q.home}/cache/bludcord/sign-in.txt") else ""
        check("left: says the browser window was closed", "browser window was closed before anyone signed in" in qnotes.lower(), qnotes)
        check("left: leaves no browser and no profile behind", not browsers("left") and not os.path.exists(f"{q.home}/cache/bludcord/sign-in"), browsers("left"))

    if "quits" in out and CHROME:
        p = out["quits"]
        ids = [l["d"]["token"] for l in p.lines if l.get("gateway") == 2]
        qnotes = open(f"{p.home}/cache/bludcord/sign-in.txt").read() if os.path.exists(f"{p.home}/cache/bludcord/sign-in.txt") else ""
        check("quits: signs in although the browser left at first", ids == ["test-token"], (ids, qnotes))
        check("quits: writes down which one left", qnotes.count("showed no page") == (2 if WINDOWS else 1) and "test-token" not in qnotes, qnotes)
        check("quits: leaves no browser and no profile behind", not browsers("quits") and not os.path.exists(f"{p.home}/cache/bludcord/sign-in"), browsers("quits"))

    if "bot" in out:
        b = out["bot"]
        first = [l["d"] for l in b.lines if l.get("gateway") == 2]
        check("bot: signs in, asking for less when refused", len(first) == 2 and first[1]["intents"] & 258 == 0 and first[1]["intents"] & 32768 and first[1]["token"] == "test-token", first)
        check("bot: reads and writes", len(b.rest("GET", "/channels/2001/messages")) >= 1 and [l["body"]["content"] for l in b.rest("POST", "/channels/2001/messages")] == ["hello from a bot"], b.lines[-8:])
        bots = [l for l in b.lines if "rest" in l]
        check("bot: says it is a bot", bots and all(l["agents"][0].startswith("DiscordBot (bludcord") and l["props"] is None and l["cookie"] is None for l in bots) and all(l["call"][0].startswith("DiscordBot") for l in b.lines if "call" in l), bots[:1])
        check("bot: asks for nothing that bots may not", 14 not in [l.get("gateway") for l in b.lines] and not [l for l in b.lines if l.get("path", "").endswith(("/ack", "/settings", "/profile", "/search"))], [l.get("path") for l in b.lines])

    if "names" in out:
        n = out["names"]
        asked = [l for l in n.lines if l.get("rest") == "GET" and "/reactions/" in l["path"]]
        check("asks who reacted once the mouse rests there, and for the full list", len(asked) == 2 and asked[0]["query"] == "limit=12&type=0" and asked[0]["path"].endswith("/reactions/%F0%9F%91%8D"), asked)
        check("keeps the last page for its owner alone", for_one(n.kept[1]) and "look at this" in n.kept[0] and "test-token" not in n.kept[0], (n.kept[0][:300], oct(n.kept[1])))
        check("and shows it before Discord answers", dark_share(f"{shots}/names-3.png") < 0.97, dark_share(f"{shots}/names-3.png") if os.path.exists(f"{shots}/names-3.png") else "no picture")
        check("signing out takes it away", not os.path.exists(n.past), n.past)

    if "queue" in out:
        posts = [(l["path"].split("/")[-2], l["body"]["content"]) for l in out["queue"].rest("POST", "/messages")]
        first = lambda what: next((i for i, x in enumerate(posts) if x[1] == what), 99)
        last = lambda what: max((i for i, x in enumerate(posts) if x[1] == what), default=99)
        check("queue: slow mode in one channel holds back no message in another", first("elsewhere") < last("two"), posts)
        check("queue: what waits for slow mode goes by itself, in the order it was written",
              last("one") < last("two") < last("three") and posts.count(("2001", "two")) == 2 and posts.count(("2001", "three")) == 2, posts)
        check("queue: a long slow mode is asked about once, and holds nothing back when it has ended",
              posts.count(("2002", "five")) == 1 and posts.count(("2002", "six")) == 1, posts)
    if "chain" in out:
        c = out["chain"]
        sent = [l["body"] for l in c.rest("POST", "/channels/2001/messages")]
        asked = [l["query"] for l in c.rest("GET", "/channels/2001/messages")]
        check("fetches what a chain began with", len([q for q in asked if "around=" in q]) == 1, asked)
        check("what is written beside the chat answers her", [b["content"] for b in sent] == ["it is", "quietly now"] and len({b["message_reference"]["message_id"] for b in sent}) == 1, sent)
        check("with a ping, unless the bell is off", [b.get("allowed_mentions", {}).get("replied_user", True) for b in sent] == [True, False], sent)
        banners = [l["cdn"] for l in c.lines if l.get("cdn", "").startswith("/cdn/banners/")]
        check("shows the banners of servers", banners == ["/cdn/banners/2000/hall1.png", "/cdn/banners/1585068616708128942/red1.png"], banners)

    if "files" in out:
        f = out["files"]
        where = f"{f.home}/home/Downloads" if WINDOWS else f"{f.home}/saved"
        saved = {n: os.path.getsize(f"{where}/{n}") for n in (os.listdir(where) if os.path.isdir(where) else [])}
        check("saves a file whole, and never over another", saved == {"paper.txt": 2_700_000, "1-paper.txt": 2_700_000}, saved)
        kept = [n for n in ("0" * 32, "1" * 32, "notes.txt", "pasted/picture-1.png", "pasted/picture-2.png") if os.path.exists(f"{f.home}/cache/bludcord/{n}")]
        check("clears out old pictures and nothing else", kept == ["1" * 32, "notes.txt", "pasted/picture-2.png"], kept)

    if "gone" in out:
        g = out["gone"]
        late = [l for l in g.lines if "rest" in l and l["path"].startswith("/api/v9/channels/2002")]
        after = g.lines[g.lines.index(late[0]):] if late else []
        check("gone: asks nothing more once the sign-in is refused", late and len([l for l in after if "rest" in l]) <= 3 and len([l for l in g.lines if "call" in l]) == 1, [l.get("path") for l in after])
        check("gone: lets go of the token", not os.path.exists(f"{g.home}/config/bludcord/token"))

    if "shaky" in out:
        ops = [l["gateway"] for l in out["shaky"].lines if "gateway" in l]
        check("waits longer each time it loses the line", 2 <= ops.count(6) <= 4 and ops.count(2) == 1, ops)

    if "stickers" in out:
        t = out["stickers"]
        got = [l["cdn"] for l in t.lines if "cdn" in l and "/stickers/" in l["cdn"]]
        check("stickers: fetches each kind as what it is", bool(os.environ.get("FAKE_KINDS")) or {"/cdn/stickers/803.json", "/cdn/stickers/802.png", "/cdn/stickers/801.png"} <= set(got), got)
        if not os.environ.get("FAKE_KINDS"):
            for n in (1, 2):
                w, h, at = pixels(f"{shots}/stickers-{n}.png")
                seen = {at(x, y)[:3] for x in range(320, 1000, 5) for y in range(100, 720, 5)}
                check(f"stickers: draws the vector one and the moving PNG in picture {n}", {(255, 0, 0), (0, 200, 0)} <= seen, sorted(seen)[:9])

    if "rail" in out:
        c = out["rail"]
        put = [base64.b64decode(l["body"]["settings"]) for l in c.rest("PATCH", "/users/@me/settings-proto/1")]
        at = lambda b, g: b.find(g.to_bytes(8, "little"))
        # The server that came last stood first.
        check("rail: a server that is pulled under the next is put there at Discord, once", len(put) == 1 and 0 <= at(put[0], 2000) < at(put[0], 6000), put)
        check("rail: a click on the face opens the conversation, which is read then", any("/channels/3001/messages/" in l["path"] and l["path"].endswith("/ack") for l in c.lines if l.get("rest") == "POST"), [l for l in c.lines if l.get("rest") == "POST"])

    if "shift" in out:
        c = out["shift"]
        sent = [l["body"] for l in c.rest("PATCH", "/guilds/6000/channels")]
        check("shift: a channel that is pulled under another category goes there, and takes over the rights only once that is said",
              sent[:2] == [[{"id": "6011", "position": 4, "parent_id": "6020"}], [{"id": "6011", "position": 4, "parent_id": "6020", "lock_permissions": True}]], sent)
        check("shift: a category moves as a whole", sent[2:] == [[{"id": "6020", "position": 0}, {"id": "6010", "position": 1}]], sent)
        # The smile is yellow until its channel is the open one.
        yellow = []
        for n in (6, 7):
            w, h, at = pixels(f"{shots}/shift-{n}.png")
            yellow.append(sum(1 for x in range(80, 300) for y in range(170, 196) for r, g, b in [at(x, y)[:3]] if r > 180 and g > 130 and b < 120))
        check("shift: the emoji of the open channel is as black as its name", yellow[0] > 40 and yellow[1] == 0, yellow)

    if "dress" in out:
        kept = json.load(open(f"{out['dress'].home}/config/bludcord/prefs.json"))
        check("dress: the colours are kept, and the letters stay as they were", kept["colours"] == 100 and [(o["name"], o["inks"].split()[0]) for o in kept["own"]] == [("Moss", "#10180f")] and kept["font"]["words"] == "No Such Font", kept)
        seen = []
        for n in range(1, 5):
            w, h, at = pixels(f"{shots}/dress-{n}.png")
            spots = [at(x, y)[:3] for x in range(330, 990, 2) for y in range(80, 700, 2)]
            seen.append((sum(max(abs(a - b) for a, b in zip(p, (0x10, 0x18, 0x0f))) < 2 for p in spots) / len(spots), sum(min(at(x, y)[:3]) > 170 for x in range(360, 430) for y in range(22, 46))))
        check("dress: they are worn while they are chosen, afterwards, and from the next start on", seen[0][0] == 0 and all(s[0] > 0.3 for s in seen[1:]), seen)
        check("dress: a font that is not there gives way to another", min(s[1] for s in seen) > 100, seen)

    if "fresh" in out:
        c = out["fresh"]
        page = "https://github.com/binoverfl0w/bludcord/releases/tag/v99.0.0"
        asked = [l["release"] for l in c.lines if "release" in l]
        check("fresh: the last release is asked for once", len(asked) == 1, asked)
        check("fresh: nothing of the account goes along", all(not {"authorization", "cookie", "x-super-properties", "referer"} & {k.lower() for k in h} and h.get("User-Agent") == "bludcord" for h in asked), asked)
        check("fresh: the page of the newer one opens in the browser", [l for l in c.called if "bludcord/releases" in l] == [f"xdg-open|{page}|"], c.called)
        asked = [l["versions"] for l in c.lines if "versions" in l]
        check("fresh: Blood's releases are asked for in its server, with nothing of the account", len(asked) == 1 and all(not {"authorization", "cookie", "x-super-properties", "referer"} & {k.lower() for k in h} and h.get("User-Agent") == "bludcord" for h in asked), asked)
        check("fresh: and one before the last opens in the browser", [l for l in c.called if "blood/releases" in l] == ["xdg-open|https://github.com/anomalyco/blood/releases/tag/v0.0.23|"], c.called)
        kept = json.load(open(f"{c.home}/config/bludcord/prefs.json"))
        check("fresh: it is remembered as told", (kept["newest"], kept["passed"]) == ("99.0.0", "99.0.0") and kept["asked"] > 0, kept)

    if "asks" in out:
        c = out["asks"]
        does = [(l["rest"], l["path"].split("/", 3)[-1], (l["body"] or {}).get("content") or (l["body"] or {}).get("consent_status")) for l in c.lines
                if l.get("rest") in ("PUT", "DELETE") or l.get("rest") == "POST" and l["path"].endswith("/messages")]
        check("asks: nothing is written before the answer, one is accepted and the other declined",
              does == [("PUT", "channels/3101/recipients/@me", 2), ("POST", "channels/3101/messages", "welcome"), ("DELETE", "channels/3102/recipients/@me", None)], does)
        check("asks: who asks does not pop up on the desktop", not any("please answer" in x for x in c.called), c.called)

    if "wrong" in out:
        w = out["wrong"]
        check("a wrong token is tried once", [l["gateway"] for l in w.lines if "gateway" in l] == [2], w.lines[:5])
        check("removes a browser profile left by a crash at the next start", not os.path.exists(f"{w.home}/cache/bludcord/sign-in"), os.path.exists(f"{w.home}/cache/bludcord/sign-in"))

    print(f"\n{'all well' if not failed else str(len(failed)) + ' wrong'}" + (f"; {len(skipped)} skipped" if skipped else "") + f"; pictures in {shots}")
    return 1 if failed else 0


code = 1
try:
    code = main()
finally:
    work.cleanup()
sys.exit(code)
