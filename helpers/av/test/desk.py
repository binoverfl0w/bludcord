"""A desktop of the test's own: a D-Bus that can start nothing, PipeWire, WirePlumber without any
hardware, PulseAudio's side of it with null sinks, and a made-up portal. The real one is out of reach."""
import os, shutil, signal, subprocess, tempfile, time

class Desk:
    def __init__(self, portal=None, sinks=()):
        self.dir = tempfile.mkdtemp(prefix="bludcord-av-desk-", dir="/tmp")      # short, for the sockets' names
        d = self.dir
        for x in ("home", "pulse"): os.mkdir(f"{d}/{x}", 0o700)
        keep = {k: v for k, v in os.environ.items() if k in ("PATH", "LANG", "SLOW") or k.startswith(("ASAN", "UBSAN"))}
        self.env = dict(keep, HOME=f"{d}/home", XDG_RUNTIME_DIR=d, XDG_CONFIG_HOME=f"{d}/home", XDG_STATE_HOME=f"{d}/home", XDG_CACHE_HOME=f"{d}/home",
                        DBUS_SESSION_BUS_ADDRESS=f"unix:path={d}/bus", DBUS_SYSTEM_BUS_ADDRESS=f"unix:path={d}/none",
                        PIPEWIRE_RUNTIME_DIR=d, PULSE_RUNTIME_PATH=f"{d}/pulse", PULSE_SERVER=f"unix:{d}/pulse/native")
        with open(f"{d}/bus.conf", "w") as f:
            f.write(f'<busconfig><type>session</type><listen>unix:path={d}/bus</listen><auth>EXTERNAL</auth>'
                    '<policy context="default"><allow send_destination="*" eavesdrop="true"/><allow eavesdrop="true"/><allow own="*"/></policy></busconfig>')
        self.log, self.ps = open(f"{d}/log", "wb"), []
        self.run("dbus-daemon", f"--config-file={d}/bus.conf", "--nofork"); self.until(f"{d}/bus")
        self.run("pipewire"); self.until(f"{d}/pipewire-0")
        # The profile "policy" leaves this computer's own sound cards alone. WirePlumber 0.4 knows no profiles.
        profiles = "--profile" in subprocess.run(["wireplumber", "--help"], env=self.env, capture_output=True, text=True, timeout=10).stdout
        self.run("wireplumber", *(["-p", "policy"] if profiles else []))
        self.run("pipewire", "-c", "pipewire-pulse.conf"); self.until(f"{d}/pulse/native")
        for s in sinks: self.ctl("load-module", "module-null-sink", f"sink_name={s}", "rate=48000", "channels=2")
        # WirePlumber takes a moment before it follows a stream's chosen sink; a stream started at once
        # can land on any sink. Wait until the default sink is known, and a little longer.
        for _ in range(100):
            if "@DEFAULT_SINK@" not in self.ctl("info"): break
            time.sleep(0.05)
        time.sleep(0.4)
        if portal:
            self.portal = self.run(*portal, stdout=subprocess.PIPE)
            if self.portal.stdout.readline().strip() != b"ready": raise RuntimeError("no portal: " + open(f"{d}/log").read()[-2000:])

    def run(self, *what, **f):
        p = subprocess.Popen(what, env=self.env, stdin=subprocess.DEVNULL, stderr=self.log, **{"stdout": self.log, **f})
        self.ps.append(p)
        return p

    def until(self, path):
        for _ in range(200):
            if os.path.exists(path): return time.sleep(0.1)
            time.sleep(0.02)
        raise RuntimeError(f"no {path}: " + open(f"{self.dir}/log").read()[-2000:])

    def ctl(self, *what):
        return subprocess.run(["pactl", *what], env=self.env, capture_output=True, text=True, check=True, timeout=10).stdout

    def sink(self, name):
        return next(l.split()[0] for l in self.ctl("list", "short", "sinks").splitlines() if l.split()[1] == name)

    def close(self):
        for p in reversed(self.ps):
            p.send_signal(signal.SIGTERM)
        for p in self.ps:
            try: p.wait(3)
            except subprocess.TimeoutExpired: p.kill(); p.wait()
        self.log.close()
        shutil.rmtree(self.dir)
