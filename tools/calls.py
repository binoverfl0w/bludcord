#!/usr/bin/env python3
"""Runs a built bludcord with its bludcord-av in calls, unseen and unheard, and checks what the others in the call
see and hear, and what bludcord shows.

    tools/calls.py path/to/bludcord FOLDER [ONLY THESE RUNS]

Discord is tools/fake_discord.py, its voice servers are helpers/av/test/server.py. The microphone, the speakers, the camera and
the screen are made up: nothing of this computer's is touched. FOLDER keeps the pictures.
"""
import json, os, shutil, socket, struct, subprocess, sys, tempfile, threading, time, traceback, urllib.request, zlib

here = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(here, "..", "helpers", "av", "test"))
import check as av
from files import Web, make
from helper import Helper, tone
from server import Server

WINDOWS = os.name == "nt"
if WINDOWS:
    from window import BLUE as W_BLUE, RED as W_RED, TestWindow

app, shots = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
os.makedirs(shots, exist_ok=True)
work = tempfile.TemporaryDirectory(prefix="bludcord-calls-")
helper = os.path.join(os.path.dirname(app), "bludcord-av.exe" if WINDOWS else "bludcord-av")
failed = []
ME, ANA = "1000001", "1000002"
HALL, ROOM, DM = "2000", "2004", "3001"
RED, BLUE = (255, 0, 0), (0, 0, 255)


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def pixels(path):
    """A picture bludcord took: width, height, and what gives the colour of a place."""
    data = open(path, "rb").read()
    at, idat = 8, b""
    while at < len(data):
        n, kind = struct.unpack(">I4s", data[at:at + 8])
        part = data[at + 8:at + 8 + n]
        if kind == b"IHDR":
            w, h, _, colour = struct.unpack(">IIBB", part[:10])
        if kind == b"IDAT":
            idat += part
        at += 12 + n
    k = {2: 3, 6: 4}[colour]
    raw, rows, last = zlib.decompress(idat), [], bytes(w * k)
    for y in range(h):
        f, row = raw[y * (w * k + 1)], bytearray(raw[y * (w * k + 1) + 1:(y + 1) * (w * k + 1)])
        for i in range(w * k):
            a, b, c = row[i - k] if i >= k else 0, last[i], last[i - k] if i >= k else 0
            if f == 1: row[i] = (row[i] + a) & 255
            elif f == 2: row[i] = (row[i] + b) & 255
            elif f == 3: row[i] = (row[i] + (a + b) // 2) & 255
            elif f == 4:
                p = a + b - c
                row[i] = (row[i] + min((abs(p - a), 0, a), (abs(p - b), 1, b), (abs(p - c), 2, c))[2]) & 255
        rows.append(bytes(row))
        last = rows[-1]
    return w, h, lambda x, y: tuple(rows[y][x * k:x * k + 3])


def share(path, colour, box=None):
    """How much of a picture, or of a part of it, has about this colour."""
    w, h, at = pixels(path)
    x0, y0, x1, y1 = box or (0, 0, w, h)
    spots = [at(x, y) for y in range(y0, y1, 6) for x in range(x0, x1, 6)]
    return sum(all(abs(a - b) < 60 for a, b in zip(s, colour)) for s in spots) / len(spots)


class Run:
    """One run of the program with servers of its own. `told` answers what it says to the gateway."""

    def __init__(self, name, play, told=None, media=None, ears=None, dave=1):
        self.name, self.checks = name, []
        self.port, self.log = free_port(), os.path.join(work.name, f"{name}.log")
        self.home = os.path.join(work.name, name)
        self.window = TestWindow() if WINDOWS and name in ("screens", "share") else None
        if WINDOWS and name == "wide":
            self.window = TestWindow(width=640, height=360)    # as wide as a screen, to fill bludcord's window
        self.other = TestWindow(left=W_BLUE, right=W_RED, x=520) if WINDOWS and name == "share" else None
        os.makedirs(os.path.join(self.home, "config", "bludcord"), exist_ok=True)
        self.voice, self.web = Server(dave=dave), Web(media) if media else None
        self.heard = os.path.join(self.home, "heard.f32")
        open(self.heard, "wb").close()
        prefs = {"ears": {"input": "tone:440", "output": "raw:" + self.heard, "gate": 1, "clean": False, "echo": False, **(ears or {})}}
        if WINDOWS or sys.platform == "darwin":
            prefs["notify"] = False
        json.dump(prefs, open(os.path.join(self.home, "config", "bludcord", "prefs.json"), "w"))
        open(os.path.join(self.home, "play"), "w").write("\n".join(l.strip().replace("shot ", f"shot {os.path.join(shots, name)}-") for l in play.strip().split("\n")))
        self.told, self.over, self.others = told, threading.Event(), []
        self.discord = subprocess.Popen([sys.executable, os.path.join(here, "fake_discord.py"), str(self.port), self.log, "calls"])
        for _ in range(100):
            try:
                socket.create_connection(("127.0.0.1", self.port), 0.1).close()
                break
            except OSError:
                time.sleep(0.05)
        self.lines = []
        threading.Thread(target=self.follow, daemon=True).start()

    def check(self, what, good, more=""):
        self.checks.append(("ok    " if good else "WRONG ") + f"{self.name}: {what}" + ("" if good else f"   {more}"))
        if not good:
            failed.append(what)

    def follow(self):
        f = open(self.log)
        rest = ""
        while not self.over.is_set():
            rest += f.read()
            *whole, rest = rest.split("\n")
            for l in map(json.loads, whole):
                self.lines.append(l)
                if self.told and "gateway" in l:
                    try:
                        self.told(self, l["gateway"], l["d"])
                    except Exception:
                        self.check("the answer to " + str(l), False, traceback.format_exc())
            time.sleep(0.02)

    def control(self, **order):
        req = urllib.request.Request(f"http://127.0.0.1:{self.port}/control", json.dumps(order).encode())
        urllib.request.urlopen(req, timeout=3).read()

    def event(self, kind, **d): self.control(event=kind, d=d)

    def place(self, user, channel=ROOM, guild=HALL, **k):
        """Where someone is."""
        self.event("VOICE_STATE_UPDATE", guild_id=guild, channel_id=channel, user_id=user, session_id="s" + user, self_mute=False, self_deaf=False, mute=False, deaf=False, suppress=False, **k)

    def let_in(self, d):
        """What Discord answers to someone who goes somewhere, or changes there."""
        first = not getattr(self, "inside", False)
        self.inside = d["channel_id"] is not None
        self.event("VOICE_STATE_UPDATE", guild_id=d["guild_id"], channel_id=d["channel_id"], user_id=ME, session_id="s" + ME, self_mute=d["self_mute"], self_deaf=d["self_deaf"], self_video=d["self_video"], mute=False, deaf=False, suppress=False)
        if self.inside and first:
            where = {"guild_id": d["guild_id"]} if d["guild_id"] else {"guild_id": None, "channel_id": d["channel_id"]}
            self.event("VOICE_SERVER_UPDATE", **where, token="tok-" + ME, endpoint=self.voice.endpoint)

    def shown(self):
        """What the others' own screen is made of: on Windows it has to be named."""
        return f"w:{self.window.hwnd}" if self.window else ""

    def ana(self, room=HALL, channel=ROOM, group=None, kind="voice", id="c", own=False, who=None):
        """The other one, by way of a helper of their own."""
        h = who
        if not h:
            if not os.path.isdir(self.home):
                os.makedirs(self.home)
            folder = os.path.join(self.home, f"ana{len(self.others)}")
            os.makedirs(folder)
            h = Helper(helper, folder, name="ana", mic="tone:1000", env=({"BLUDCORD_AV_TEST_WINDOW": str(self.window.hwnd)} if self.window else None))
            self.others.append(h)
        h.do("call", id=id, kind=kind, endpoint=self.voice.endpoint, server=room, channel=channel, user=ANA, session="s" + ANA, token="tok-" + ANA, group=group or channel, own=own)
        h.wait(on="call", id=id, state="up")
        return h

    def weigh(self, when):
        """Says how much memory the program and its helper take, each with its part of what they share."""
        if sys.platform == "darwin":
            kids = subprocess.run(["pgrep", "-P", str(self.p.pid)], capture_output=True, text=True).stdout.split()
            def rss(pid):
                return int(subprocess.check_output(["ps", "-o", "rss=", "-p", str(pid)])) / 1024
            self.checks.append(f"      {self.name}: {when}: bludcord {rss(self.p.pid):.0f} MB RSS, children {sum(map(rss, kids)):.0f} MB RSS")
            return
        if WINDOWS:
            self.checks.append(f"skip  {self.name}: memory {when} (Windows has no /proc; not measured)")
            return
        size = lambda pid: sum(int(l.split()[1]) for l in open(f"/proc/{pid}/smaps_rollup") if l.startswith("Pss:")) / 1024
        kids = open(f"/proc/{self.p.pid}/task/{self.p.pid}/children").read().split() or subprocess.run(["pgrep", "-P", str(self.p.pid)], capture_output=True, text=True).stdout.split()
        self.checks.append(f"      {self.name}: {when}: bludcord {size(self.p.pid):.0f} MB, bludcord-av {sum(map(size, kids)):.0f} MB")

    def said(self, op): return [l["d"] for l in self.lines if l.get("gateway") == op]
    def rest(self, verb, end): return [l for l in self.lines if l.get("rest") == verb and l["path"].endswith(end)]
    def own_sound(self, last=None):
        """What bludcord played."""
        import array
        a = array.array("f")
        data = open(self.heard, "rb").read()
        a.frombytes(data[:len(data) // 8 * 8])
        a = a[::2]
        return a[-last:] if last else a

    def go(self, during=None):
        run_dir = os.path.join(self.home, "run")
        if WINDOWS:
            config, cache, user = os.path.join(self.home, "config"), os.path.join(self.home, "cache"), os.path.join(self.home, "user")
            os.makedirs(run_dir, exist_ok=True)
            os.makedirs(config, exist_ok=True)
            os.makedirs(cache, exist_ok=True)
            os.makedirs(user, exist_ok=True)
            drop = {"BLUDCORD_TOKEN", "BLUDCORD_AV", "BLUDCORD_AV_TEST", "BLUDCORD_AV_LOG", "BLUDCORD_AV_TEST_WINDOW", "BLUDCORD_TEST_SERVER",
                    "DISPLAY", "WAYLAND_DISPLAY", "PULSE_SERVER", "PIPEWIRE_REMOTE", "BLUDCORD_AV_TEST_PORTAL", "BLUDCORD_AV_TEST_SINK"}
            env = {k: v for k, v in os.environ.items() if k.upper() not in drop}
            env.update(APPDATA=config, LOCALAPPDATA=cache, USERPROFILE=user, HOME=user, TEMP=run_dir, TMP=run_dir,
                       PROGRAMFILES=os.path.join(self.home, "no-browser"), **{"PROGRAMFILES(X86)": os.path.join(self.home, "no-browser")})
        else:
            os.makedirs(run_dir, mode=0o700, exist_ok=True)
            tools = os.path.join(self.home, "tools")
            os.makedirs(tools)
            for x in ("notify-send", "xdg-open", "zenity", "wl-paste", "secret-tool", "google-chrome-stable"):
                open(f"{tools}/{x}", "w").write(f"#!/bin/sh\necho {x} \"$@\" >> '{self.home}/called'\nexit 1\n")
                os.chmod(f"{tools}/{x}", 0o755)
            env = {k: v for k, v in os.environ.items() if k not in ("BLUDCORD_TOKEN", "DISPLAY", "WAYLAND_DISPLAY", "PULSE_SERVER", "PIPEWIRE_REMOTE")}
            env.update(PATH=f"{tools}:{env['PATH']}", XDG_RUNTIME_DIR=run_dir, DBUS_SESSION_BUS_ADDRESS="unix:path=/nonexistent",
                       XDG_CONFIG_HOME=os.path.join(self.home, "config"), XDG_CACHE_HOME=os.path.join(self.home, "cache"))
            if sys.platform == "darwin":
                env.update(HOME=self.home, TMPDIR=run_dir)
        env.update(BLUDCORD_TEST_SERVER=f"127.0.0.1:{self.port}", BLUDCORD_TOKEN="test-token", BLUDCORD_AV=helper, BLUDCORD_AV_TEST="1", BLUDCORD_AV_LOG="1", TZ="Asia/Kolkata")
        if self.window:
            env["BLUDCORD_AV_TEST_WINDOW"] = ",".join(str(w.hwnd) for w in (self.window, self.other) if w)
        out = open(os.path.join(shots, self.name + ".txt"), "w")
        p = subprocess.Popen([app, "--play", os.path.join(self.home, "play")], env=env, stdout=out, stderr=out)
        self.p = p
        try:
            if during:
                during(self)
            code = p.wait(60)
        except Exception:
            p.kill()
            code = traceback.format_exc()
            p.wait()
        self.check("ends well", code == 0, str(code) + open(os.path.join(shots, self.name + ".txt")).read()[-1500:])
        time.sleep(0.3)
        left = os.listdir(run_dir) if WINDOWS else [x for x in os.listdir(run_dir) if x.startswith("bludcord")]
        self.check("leaves nothing behind", not left, left)
        self.over.set()
        for h in self.others:
            h.close()
        self.discord.kill()
        self.discord.wait()
        for w in (self.window, self.other):
            if w:
                w.close()
        return self


def until(what, seconds=10):
    end = time.monotonic() + seconds
    while not what():
        if time.monotonic() > end:
            return False
        time.sleep(0.03)
    return True


# ---- the runs

def voice():
    """Into a voice channel with someone in it, heard, silent, with a camera, and out again."""
    def told(r, op, d):
        if op == 4:
            r.let_in(d)

    def during(r):
        until(lambda: r.said(2))
        time.sleep(0.7)
        r.place(ANA)
        a = r.ana()
        up = until(lambda: r.voice.rooms.get(HALL) and ME in r.voice.rooms[HALL].conns, 8)
        r.check("goes to the voice server", up)
        try:
            av.hears(a, 440); good = True
        except Exception as e: good = e
        r.check("is heard", good is True, good)
        r.check("the call is closed from end to end", a.all(on="call", state="up")[-1]["secure"], a.all(on="call"))
        r.check("hears", tone(r.own_sound(24000), 1000)[0] > 0.9, tone(r.own_sound(24000), 1000))
        r.weigh("talking")
        a.do("camera", id="c", on=True, device="", w=640, h=360, fps=30)
        r.place(ANA, self_video=True)
        until(lambda: len([d for d in r.said(4) if d["self_mute"]]) > 0, 15)
        time.sleep(0.5)
        try:
            av.hears(a); good = True
        except Exception as e: good = e
        r.check("is silent when told to be", good is True, good)
        r.check("the camera is announced", until(lambda: any(d["self_video"] for d in r.said(4)), 12), r.said(4))
        a.wait(on="video", user=ME, **{"is": True})
        a.do("look", id="c", user=ME, on=True, w=320, h=320)
        try:
            a.wait(on="frame", key=f"call:c:{ME}"); av.sees(a, f"call:c:{ME}"); good = True
        except Exception as e: good = e
        r.check("the camera is seen by the other", good is True, good)
        r.weigh("both cameras on")
        r.check("leaves", until(lambda: r.said(4)[-1]["channel_id"] is None, 15) and until(lambda: ME not in r.voice.rooms[HALL].conns, 3))

    r = Run("voice", """
        wait 1200
        click 40 105
        wait 1200
        shot 1.png
        right 160 180
        wait 200
        pick Join the call
        wait 5500
        shot 2.png
        key ctrl+shift+m
        wait 3500
        shot 3.png
        click 624 358
        wait 3500
        shot 4.png
        click 785 358
        wait 700
        shot 5.png
    """, told).go(during)
    return r


def good(what):
    """True, or what went wrong."""
    try:
        what()
        return True
    except Exception as e:
        return e


def screens():
    """Someone's screen is watched, then one's own is shown to them."""
    def told(r, op, d):
        if op == 4:
            r.let_in(d)
        if op in (18, 20):
            key = d["stream_key"] if op == 20 else f"guild:{HALL}:{ROOM}:{ME}"
            r.event("STREAM_CREATE", stream_key=key, rtc_server_id="900" if op == 20 else "910", rtc_channel_id=ROOM, region="here", viewer_ids=[ME], paused=False)
            r.event("STREAM_SERVER_UPDATE", stream_key=key, guild_id=None, token="tok-" + ME, endpoint=r.voice.endpoint)

    def during(r):
        r.voice.groups.update({"900": 899, "910": 909})
        until(lambda: r.said(2))
        time.sleep(0.7)
        r.place(ANA, self_stream=True)
        a = r.ana()
        r.ana("900", group="899", kind="stream", id="mine", own=True, who=a)
        a.do("screen", id="mine", on=True, source=r.shown(), w=1280, h=720, fps=30, sound=False)
        r.check("asks for the other's screen", until(lambda: r.said(20) == [{"stream_key": f"guild:{HALL}:{ROOM}:{ANA}"}], 15), r.said(20))
        r.check("and goes to it", until(lambda: ME in r.voice.rooms["900"].conns))
        r.check("lets go of it", until(lambda: r.said(19), 15) and until(lambda: ME not in r.voice.rooms["900"].conns, 3))
        r.check("shows its own", until(lambda: r.said(18) and "910" in r.voice.rooms and ME in r.voice.rooms["910"].conns, 15), r.said(18))
        r.ana("910", group="909", kind="stream", id="theirs", who=a)
        a.do("look", id="theirs", user=ME, on=True, w=640, h=640)
        def seen(): a.wait(on="frame", key=f"call:theirs:{ME}"); av.sees(a, f"call:theirs:{ME}")
        g = good(seen)
        r.check("which the other sees", g is True, g)
        r.check("ends it", until(lambda: len(r.said(19)) == 2, 15), r.said(19))
        # The voice server puts the user out of the call.
        a.mark()
        r.voice.kick(HALL, ME, 4014)
        r.event("VOICE_STATE_UPDATE", guild_id=HALL, channel_id=None, user_id=ME, session_id="s" + ME, self_mute=False, self_deaf=False, mute=False, deaf=False, suppress=False)

    return Run("screens", """
        wait 1200
        click 40 105
        wait 1200
        right 160 180
        wait 200
        pick Join the call
        wait 2500
        shot 1.png
        click 657 277
        wait 2500
        shot 2.png
        click 747 229
        wait 1200
        click 673 357
    """ + CHOOSE + """
        wait 5000
        shot 3.png
        click 673 357
        wait 2500
        shot 4.png
    """, told).go(during)


def large(path):
    """Whether what Ana shows, half red and half blue, reaches from side to side of the window."""
    return share(path, RED, (0, 100, 600, 340)) > 0.9 and share(path, BLUE, (700, 100, 1240, 340)) > 0.9


def wide():
    """Someone's screen is looked at over the whole window, until they stop showing it."""
    def told(r, op, d):
        if op == 4:
            r.let_in(d)
        if op == 20:
            r.event("STREAM_CREATE", stream_key=d["stream_key"], rtc_server_id="900", rtc_channel_id=ROOM, region="here", viewer_ids=[ME], paused=False)
            r.event("STREAM_SERVER_UPDATE", stream_key=d["stream_key"], guild_id=None, token="tok-" + ME, endpoint=r.voice.endpoint)

    shot = lambda n: f"{shots}/wide-{n}.png"
    small = lambda n: not large(shot(n)) and share(shot(n), RED, (560, 220, 640, 300)) > 0.9
    if os.path.exists(shot(6)):
        os.remove(shot(6))                     # of an earlier run; this one waits for it

    def during(r):
        r.voice.groups["900"] = 899
        until(lambda: r.said(2))
        time.sleep(0.7)
        r.place(ANA, self_stream=True)
        a = r.ana()
        r.ana("900", group="899", kind="stream", id="mine", own=True, who=a)
        a.do("screen", id="mine", on=True, source=r.shown(), w=1280, h=720, fps=30, sound=False)
        until(lambda: os.path.exists(shot(6)), 25)
        r.event("STREAM_DELETE", stream_key=f"guild:{HALL}:{ROOM}:{ANA}", reason="stream_ended")
        r.place(ANA)
        until(lambda: r.p.poll() is not None, 15)
        r.check("is small at first", small(1))
        r.check("a click opens it", large(shot(2)) and large(shot(3)))
        # The name of the button under the mouse stands above it, on a light ground, and nothing covers it.
        r.check("names its buttons", share(shot(4), (232, 224, 218), (600, 690, 744, 712)) > 0.5)
        # In the corner a face for each who speaks, unless one wants none; the buttons go when the mouse rests.
        r.check("tells who speaks", share(shot(2), RED, (18, 698, 80, 734)) < 0.5 and share(shot(4), RED, (18, 698, 80, 734)) < 0.5)
        r.check("or shows the picture alone", share(shot(3), RED, (0, 60, 600, 740)) > 0.95 and share(shot(3), BLUE, (640, 60, 1240, 740)) > 0.8)
        r.check("Escape goes back", small(5))
        r.check("ends with what it shows", large(shot(6)) and share(shot(7), RED) < 0.05 and share(shot(7), BLUE) < 0.01)

    return Run("wide", """
        wait 1200
        click 40 105
        wait 1200
        right 160 180
        wait 200
        pick Join the call
        wait 2500
        click 657 277
        wait 2500
        shot 1.png
        click 657 250
        wait 1000
        shot 2.png
        type s
        wait 3700
        shot 3.png
        type s
        move 600 300
        wait 300
        move 672 750
        wait 500
        shot 4.png
        key esc
        wait 800
        shot 5.png
        click 657 250
        wait 1000
        shot 6.png
        wait 2500
        shot 7.png
    """, told).go(during)


# Windows has a panel for what to show, where the arrows go from one to the next; on Linux the desktop asks.
CHOOSE = """
        wait 2500
        key right
        wait 300
        key enter
""" if WINDOWS else ""


def share_screen():
    """The panel on Windows: nothing is told before one goes live, and the others see the one of two windows that was chosen."""
    def told(r, op, d):
        if op == 4:
            r.let_in(d)
        if op == 18:
            r.event("STREAM_CREATE", stream_key=f"guild:{HALL}:{ROOM}:{ME}", rtc_server_id="910", rtc_channel_id=ROOM, region="here", viewer_ids=[], paused=False)
            r.event("STREAM_SERVER_UPDATE", stream_key=f"guild:{HALL}:{ROOM}:{ME}", guild_id=None, token="tok-" + ME, endpoint=r.voice.endpoint)

    def during(r):
        r.voice.groups.update({"910": 909})
        until(lambda: r.said(2))
        time.sleep(0.7)
        r.place(ANA)
        a = r.ana()
        panel = os.path.join(shots, "share-1.png")
        until(lambda: os.path.exists(panel), 20)
        r.check("tells nobody while one chooses", not r.said(18), r.said(18))
        r.check("asks for a stream once it goes live", until(lambda: len(r.said(18)) == 1, 10), r.said(18))
        r.check("and fills it", until(lambda: "910" in r.voice.rooms and ME in r.voice.rooms["910"].conns, 10))
        r.ana("910", group="909", kind="stream", id="theirs", who=a)
        a.do("look", id="theirs", user=ME, on=True, w=640, h=640)
        def seen(): a.wait(on="frame", key=f"call:theirs:{ME}"); av.sees(a, f"call:theirs:{ME}", red=(.9, .9), blue=(.1, .9))
        g = good(seen)
        r.check("the others see the second window", g is True, g)
        r.check("ends it", until(lambda: len(r.said(19)) == 1, 15), r.said(19))
        r.check("had small moving pictures to choose from", share(panel, RED) > 0.01 and share(panel, BLUE) > 0.01)

    if os.path.exists(os.path.join(shots, "share-1.png")):
        os.remove(os.path.join(shots, "share-1.png"))
    return Run("share", """
        wait 1200
        click 40 105
        wait 1200
        right 160 180
        wait 200
        pick Join the call
        wait 2500
        click 276 705
        wait 2500
        shot 1.png
        wait 800
        key right
        key right
        wait 300
        shot 2.png
        key enter
        wait 7000
        shot 3.png
        click 276 705
        wait 1500
    """, told).go(during)


def ring():
    """Someone calls; the call is taken from its card."""
    def told(r, op, d):
        if op == 4:
            r.let_in(d)

    def during(r):
        until(lambda: r.said(2))
        time.sleep(1.2)
        a = r.ana(DM, DM)
        r.event("CALL_CREATE", channel_id=DM, message_id="1", region="here", ringing=[ME], voice_states=[{"channel_id": DM, "user_id": ANA, "session_id": "s" + ANA, "self_mute": False, "self_deaf": False}])
        time.sleep(1.5)
        r.check("rings", max(map(abs, r.own_sound() or [0])) > 0.01)
        r.check("takes it", until(lambda: r.said(4), 8) and r.said(4)[0]["guild_id"] is None and r.said(4)[0]["channel_id"] == DM, r.said(4))
        g = good(lambda: av.hears(a, 440))
        r.check("is heard", g is True, g)
        r.check("asks about calls in direct chats", {"channel_id": DM} in r.said(13), r.said(13))
        r.check("rings nobody itself", not r.rest("POST", "/call/ring"))
        # The other goes, and the call with them.
        a.do("hang", id="c")
        r.event("VOICE_STATE_UPDATE", guild_id=None, channel_id=None, user_id=ANA, session_id="s" + ANA, self_mute=False, self_deaf=False, mute=False, deaf=False, suppress=False)

    return Run("ring", """
        wait 3500
        shot 1.png
        click 772 102
        wait 2600
        shot 2.png
        wait 2500
        shot 3.png
    """, told).go(during)


def trial():
    """The microphone is tried in the middle of a call, and then another one is taken from the card of the call."""
    def told(r, op, d):
        if op == 4:
            r.let_in(d)

    def during(r):
        until(lambda: r.said(2))
        time.sleep(0.7)
        r.place(ANA)
        a = r.ana()
        g = good(lambda: av.hears(a, 440))
        r.check("is heard", g is True, g)
        a.mark()
        r.check("the call does not hear the trial", until(lambda: a.all(on="talk", user=ME, **{"is": False}), 12))
        g = good(lambda: av.hears(a, seconds=0.5))
        r.check("nothing of it", g is True, g)
        back = lambda: tone(r.own_sound(24000), 440)[0]
        r.check("is played back", until(lambda: back() > 0.3, 10), back())
        r.check("not to the call", not a.all(on="talk", user=ME, **{"is": True}), a.all(on="talk"))
        r.check("the call hears one again afterwards", until(lambda: a.all(on="talk", user=ME, **{"is": True}), 10))
        g = good(lambda: av.hears(a, 440, seconds=0.5))
        r.check("as before", g is True, g)
        a.mark()
        r.check("another microphone is taken at once", until(lambda: a.all(on="talk", user=ME, **{"is": False}), 12))
        r.check("and kept", until(lambda: json.load(open(f"{r.home}/config/bludcord/prefs.json"))["ears"]["input"] == "", 10))

    return Run("trial", """
        wait 1200
        click 40 105
        wait 1200
        right 160 180
        wait 200
        pick Join the call
        wait 4500
        click 125 705
        wait 400
        shot 1.png
        pick Sound and camera
        wait 400
        click 770 402
        wait 2500
        shot 2.png
        click 770 402
        wait 1200
        shot 3.png
        wait 5000
        shot 4.png
        key esc
        wait 1500
        click 125 705
        wait 400
        pick As the system
        wait 2500
        shot 5.png
    """, told, ears={"treated": "bare"}).go(during)


def media():
    """A voice message and a film play in the window; one's own voice message is recorded and sent."""
    def during(r):
        until(lambda: r.said(2))
        time.sleep(1.6)
        url = r.web.url
        r.control(say="", **{"with": {"flags": 8192, "attachments": [{"id": "81", "filename": "voice-message.ogg", "size": 9000, "url": url + "tone.ogg", "proxy_url": url + "tone.ogg", "content_type": "audio/ogg", "duration_secs": 4.0, "waveform": "AAoYKDxVbo2tyuDw"}]}})
        r.control(say="look", **{"with": {"attachments": [{"id": "82", "filename": "film.mp4", "size": 9000, "url": url + "film.mp4", "proxy_url": url + "film.mp4", "content_type": "video/mp4", "width": 320, "height": 180}]}})
        time.sleep(0.5)
        until(lambda: len(r.web.asked) > 0, 8)
        r.check("plays a voice message", until(lambda: tone(r.own_sound(24000), 440)[0] > 0.9, 12), r.web.asked)
        r.check("sends one's own", until(lambda: r.rest("POST", f"/channels/2001/messages"), 25))
        b = (r.rest("POST", "/channels/2001/messages") or [{"body": ""}])[0]["body"]
        r.check("with its length and its look", '"flags":8192' in b and '"waveform":"' in b and '"duration_secs":' in b and "OggS" in b, b[:600])

    return Run("media", """
        wait 1200
        click 40 105
        wait 2000
        shot 1.png
        click 533 465
        wait 1500
        shot 2.png
        click 660 612
        wait 1800
        shot 3.png
        key space
        wait 300
        shot 4.png
        key esc
        wait 300
        click 814 748
        wait 1800
        shot 5.png
        click 976 748
        wait 1200
        shot 6.png
    """, media=av.MEDIA).go(during)


runs = {"voice": voice, "screens": screens, "wide": wide, "ring": ring, "trial": trial, "media": media}
if WINDOWS:
    runs["share"] = share_screen

if __name__ == "__main__":
    av.FOLDER = work.name
    av.BINARY = helper
    av.MEDIA = MEDIA = os.path.join(work.name, "media")
    os.makedirs(MEDIA)
    made = os.path.join(here, "..", "helpers", "av", ".build", "test", "plain", "media")
    if os.path.exists(f"{made}/concat.txt"):
        shutil.copytree(made, MEDIA, dirs_exist_ok=True)
    else:
        make(MEDIA)
    names = sys.argv[3:] or list(runs)
    done = {}

    def one(n):
        try:
            done[n] = runs[n]().checks
        except Exception:
            failed.append(n)
            done[n] = [f"WRONG {n}: {traceback.format_exc()}"]
    ts = [threading.Thread(target=one, args=(n,)) for n in names]
    [t.start() for t in ts]
    [t.join() for t in ts]
    for n in names:
        print("\n".join(done[n]))
    print("all well" if not failed else f"{len(failed)} wrong")
    sys.stdout.flush()
    if not failed:
        # Windows lets go of a file only some time after the program that had it is gone.
        for _ in range(40):
            try:
                work.cleanup()
                break
            except OSError:
                time.sleep(0.25)
    os._exit(bool(failed))
