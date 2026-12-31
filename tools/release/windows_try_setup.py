#!/usr/bin/env python3
"""Installs a setup file made with /DTry, starts what it installed, and uninstalls it while it runs.

    windows_try_setup.py bludcord-setup-test-VERSION-setup.exe

One copy has an icon beside the clock and is asked to quit; the demo has none and is ended by force. Folders and the
icon's name are the test's own, so an installed bludcord is left alone.
"""
import ctypes, os, subprocess, sys, tempfile, time

find = ctypes.WinDLL("user32").FindWindowExW
find.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_wchar_p, ctypes.c_wchar_p]
find.restype = ctypes.c_void_p
owner = ctypes.WinDLL("user32").GetWindowThreadProcessId
owner.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_ulong)]


def has_window(pid, kind):
    at = find(None, None, kind, None)
    while at:
        p = ctypes.c_ulong()
        owner(at, ctypes.byref(p))
        if p.value == pid:
            return True
        at = find(None, at, kind, None)
    return False


def until(what, seconds, why):
    end = time.monotonic() + seconds
    while not what():
        if time.monotonic() > end:
            raise SystemExit("windows_try_setup: " + why)
        time.sleep(0.1)


def main():
    setup = os.path.abspath(sys.argv[1])
    with tempfile.TemporaryDirectory(prefix="bludcord-setup-", ignore_cleanup_errors=True) as work:
        work = os.path.realpath(work)
        app = os.path.join(work, "app")
        subprocess.run([setup, "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART", "/CURRENTUSER", f"/DIR={app}"], check=True, timeout=120)
        exe = os.path.join(app, "bludcord.exe")
        env = dict(os.environ, BLUDCORD_TEST_SERVER="127.0.0.1:9", BLUDCORD_TEST_TRAY=f"setup-{os.getpid()}")
        env.pop("BLUDCORD_TOKEN", None)
        for name in ("APPDATA", "LOCALAPPDATA"):
            env[name] = os.path.join(work, name)
            os.makedirs(env[name])
        runs = []
        try:
            asked = subprocess.Popen([exe], env=env, cwd=work)
            runs.append(asked)
            until(lambda: has_window(asked.pid, "BludcordTrayWindow"), 30, "bludcord did not come up beside the clock")
            forced = subprocess.Popen([exe, "--demo"], env=env, cwd=work)
            runs.append(forced)
            until(lambda: has_window(forced.pid, "BloodUiWindowClass"), 30, "the demo did not come up")
            # The uninstaller goes on in a copy of itself, so its own end says nothing.
            subprocess.run([os.path.join(app, "unins000.exe"), "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART"], check=True, timeout=120)
            until(lambda: all(r.poll() is not None for r in runs), 60, "bludcord still runs after uninstalling")
            until(lambda: not os.path.exists(exe), 60, "bludcord.exe was left behind")
            if asked.returncode != 0:
                raise SystemExit(f"windows_try_setup: bludcord was not asked to quit, it ended with {asked.returncode}")
        finally:
            for r in runs:
                if r.poll() is None:
                    r.kill()
                    r.wait()
    print("ok    installed, started, and removed while it ran")


main()
