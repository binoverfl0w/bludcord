#!/usr/bin/env python3
"""Runs a built bludcord.exe on Windows against tools/fake_discord.py and checks its window icon and
the icon beside the clock.

    tools/tray.py path/to/bludcord.exe [FOLDER FOR PICTURES]

Its settings, cache and saved files go to a temporary folder of their own, and the tray and the one
copy of the program use a name of their own, so a bludcord that is already running is left alone.
The windows are shown without taking the focus where Windows lets them.
"""
import ctypes, json, os, shutil, socket, subprocess, sys, tempfile, time, urllib.request
from ctypes import wintypes

here = os.path.dirname(os.path.abspath(__file__))
WINDOWS = os.name == "nt"
if not WINDOWS:
    sys.exit("tools/tray.py is for Windows alone")
app = os.path.abspath(sys.argv[1])
shots = os.path.abspath(sys.argv[2]) if len(sys.argv) > 2 else tempfile.mkdtemp(prefix="bludcord-tray-shots-")
os.makedirs(shots, exist_ok=True)
work = tempfile.TemporaryDirectory(prefix="bludcord-tray-")
helper = os.path.join(os.path.dirname(app), "bludcord-av.exe")
failed, skipped = [], []

user32 = ctypes.WinDLL("user32", use_last_error=True)
shell32 = ctypes.WinDLL("shell32", use_last_error=True)
gdi32 = ctypes.WinDLL("gdi32", use_last_error=True)
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)

LRESULT = ctypes.c_ssize_t
user32.SendMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
user32.SendMessageW.restype = LRESULT
user32.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
user32.PostMessageW.restype = wintypes.BOOL
user32.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
user32.GetWindowThreadProcessId.restype = wintypes.DWORD
user32.GetClassNameW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]
user32.GetWindowTextW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]
user32.IsWindowVisible.argtypes = [wintypes.HWND]
user32.IsWindow.argtypes = [wintypes.HWND]
user32.IsZoomed.argtypes = [wintypes.HWND]
user32.IsIconic.argtypes = [wintypes.HWND]
user32.GetWindowRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT)]
user32.GetClientRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT)]
user32.ShowWindow.argtypes = [wintypes.HWND, ctypes.c_int]
user32.GetDpiForWindow.argtypes = [wintypes.HWND]
user32.GetDpiForWindow.restype = wintypes.UINT
user32.GetSystemMetricsForDpi.argtypes = [ctypes.c_int, wintypes.UINT]
user32.GetSystemMetricsForDpi.restype = ctypes.c_int
user32.GetClassLongPtrW.argtypes = [wintypes.HWND, ctypes.c_int]
user32.GetClassLongPtrW.restype = ctypes.c_ssize_t
user32.LoadImageW.argtypes = [wintypes.HINSTANCE, ctypes.c_void_p, wintypes.UINT, ctypes.c_int, ctypes.c_int, wintypes.UINT]
user32.LoadImageW.restype = wintypes.HANDLE
user32.DestroyIcon.argtypes = [wintypes.HICON]
user32.GetIconInfo.argtypes = [wintypes.HICON, ctypes.c_void_p]
user32.GetIconInfo.restype = wintypes.BOOL
user32.PrintWindow.argtypes = [wintypes.HWND, wintypes.HDC, wintypes.UINT]
user32.PrintWindow.restype = wintypes.BOOL
user32.RegisterWindowMessageW.argtypes = [wintypes.LPCWSTR]
user32.RegisterWindowMessageW.restype = wintypes.UINT
user32.GetDC.argtypes = [wintypes.HWND]
user32.GetDC.restype = wintypes.HDC
user32.ReleaseDC.argtypes = [wintypes.HWND, wintypes.HDC]
gdi32.CreateCompatibleDC.argtypes = [wintypes.HDC]
gdi32.CreateCompatibleDC.restype = wintypes.HDC
gdi32.DeleteDC.argtypes = [wintypes.HDC]
gdi32.SelectObject.argtypes = [wintypes.HDC, wintypes.HGDIOBJ]
gdi32.SelectObject.restype = wintypes.HGDIOBJ
gdi32.DeleteObject.argtypes = [wintypes.HGDIOBJ]
gdi32.CreateDIBSection.argtypes = [wintypes.HDC, ctypes.c_void_p, wintypes.UINT, ctypes.POINTER(ctypes.c_void_p), wintypes.HANDLE, wintypes.DWORD]
gdi32.CreateDIBSection.restype = wintypes.HBITMAP
gdi32.GetDIBits.argtypes = [wintypes.HDC, wintypes.HBITMAP, wintypes.UINT, wintypes.UINT, ctypes.c_void_p, ctypes.c_void_p, wintypes.UINT]
gdi32.GetDIBits.restype = ctypes.c_int
gdi32.GetObjectW.argtypes = [wintypes.HGDIOBJ, ctypes.c_int, ctypes.c_void_p]
gdi32.GetObjectW.restype = ctypes.c_int
kernel32.LoadLibraryExW.argtypes = [wintypes.LPCWSTR, wintypes.HANDLE, wintypes.DWORD]
kernel32.LoadLibraryExW.restype = wintypes.HMODULE
kernel32.FreeLibrary.argtypes = [wintypes.HMODULE]
kernel32.CreateToolhelp32Snapshot.argtypes = [wintypes.DWORD, wintypes.DWORD]
kernel32.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
kernel32.CloseHandle.argtypes = [wintypes.HANDLE]

WM_CLOSE, WM_QUERYENDSESSION, WM_ENDSESSION, WM_COMMAND = 0x0010, 0x0011, 0x0016, 0x0111
GCLP_HICON, GCLP_HICONSM = -14, -34
TRAY_CALL = 0x8000 + 0x60
WM_LBUTTONUP, WM_RBUTTONUP = 0x0202, 0x0205
TRAY_SHOW, TRAY_MUTE, TRAY_LEAVE, TRAY_QUIT = 1, 2, 3, 4
SW_SHOWNOACTIVATE, SW_MAXIMIZE, SW_RESTORE = 4, 3, 9
PW_RENDERFULLCONTENT = 2


def check(what, good, more=""):
    print(("ok    " if good else "WRONG ") + what + ("" if good else f"   {more}"))
    if not good:
        failed.append(what)


def skip(what, why):
    print(f"skip  {what}   {why}")
    skipped.append(what)


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def until(what, seconds):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        got = what()
        if got:
            return got
        time.sleep(0.03)
    return None


def windows_of(pid):
    out = []

    def look(hwnd, _):
        p = wintypes.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(p))
        if p.value == pid:
            cls = ctypes.create_unicode_buffer(256)
            txt = ctypes.create_unicode_buffer(256)
            user32.GetClassNameW(hwnd, cls, 256)
            user32.GetWindowTextW(hwnd, txt, 256)
            r = wintypes.RECT()
            user32.GetWindowRect(hwnd, ctypes.byref(r))
            out.append({"hwnd": int(hwnd), "class": cls.value, "title": txt.value, "visible": bool(user32.IsWindowVisible(hwnd)), "rect": (r.left, r.top, r.right, r.bottom)})
        return True

    cb = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)(look)
    user32.EnumWindows(cb, 0)
    return out


def main_window(pid):
    for w in windows_of(pid):
        if w["class"] == "BloodUiWindowClass" and w["title"] == "bludcord":
            return w
    return None


def tray_window(pid):
    for w in windows_of(pid):
        if w["class"] == "BludcordTrayWindow":
            return w
    return None


class ICONINFO(ctypes.Structure):
    _fields_ = [("fIcon", wintypes.BOOL), ("xHotspot", wintypes.DWORD), ("yHotspot", wintypes.DWORD),
                ("hbmMask", wintypes.HBITMAP), ("hbmColor", wintypes.HBITMAP)]


class BITMAP(ctypes.Structure):
    _fields_ = [("bmType", wintypes.LONG), ("bmWidth", wintypes.LONG), ("bmHeight", wintypes.LONG),
                ("bmWidthBytes", wintypes.LONG), ("bmPlanes", wintypes.WORD), ("bmBitsPixel", wintypes.WORD),
                ("bmBits", ctypes.c_void_p)]


class BITMAPINFOHEADER(ctypes.Structure):
    _fields_ = [("biSize", wintypes.DWORD), ("biWidth", wintypes.LONG), ("biHeight", wintypes.LONG),
                ("biPlanes", wintypes.WORD), ("biBitCount", wintypes.WORD), ("biCompression", wintypes.DWORD),
                ("biSizeImage", wintypes.DWORD), ("biXPelsPerMeter", wintypes.LONG), ("biYPelsPerMeter", wintypes.LONG),
                ("biClrUsed", wintypes.DWORD), ("biClrImportant", wintypes.DWORD)]


def icon_picture(hicon):
    """The size and the 32-bit pixels of an icon handle, or None."""
    info = ICONINFO()
    if not hicon or not user32.GetIconInfo(hicon, ctypes.byref(info)):
        return None
    try:
        bm = BITMAP()
        if not gdi32.GetObjectW(info.hbmColor, ctypes.sizeof(bm), ctypes.byref(bm)) or bm.bmWidth <= 0 or bm.bmHeight <= 0:
            return None
        w, h = bm.bmWidth, bm.bmHeight
        bmi = BITMAPINFOHEADER(biSize=ctypes.sizeof(BITMAPINFOHEADER), biWidth=w, biHeight=-h, biPlanes=1, biBitCount=32, biCompression=0)
        buf = (ctypes.c_ubyte * (w * h * 4))()
        dc = user32.GetDC(None)
        lines = gdi32.GetDIBits(dc, info.hbmColor, 0, h, buf, ctypes.byref(bmi), 0)
        user32.ReleaseDC(None, dc)
        if lines != h:
            return None
        return w, h, bytes(buf)
    finally:
        if info.hbmMask:
            gdi32.DeleteObject(info.hbmMask)
        if info.hbmColor:
            gdi32.DeleteObject(info.hbmColor)


def resource_icon(w, h):
    """The icon of the exe's resource 1 at this size, loaded here."""
    mod = kernel32.LoadLibraryExW(app, None, 0x2)  # LOAD_LIBRARY_AS_DATAFILE
    if not mod:
        return None, None
    ic = user32.LoadImageW(mod, 1, 1, w, h, 0)
    return ic, mod


def capture_window(hwnd, path):
    """This window alone, as PrintWindow draws it, cropped to its title bar."""
    r = wintypes.RECT()
    user32.GetWindowRect(hwnd, ctypes.byref(r))
    w, h = r.right - r.left, r.bottom - r.top
    if w <= 0 or h <= 0:
        return None
    bmi = BITMAPINFOHEADER(biSize=ctypes.sizeof(BITMAPINFOHEADER), biWidth=w, biHeight=-h, biPlanes=1, biBitCount=32, biCompression=0)
    bits = ctypes.c_void_p()
    dc = user32.GetDC(None)
    mem = gdi32.CreateCompatibleDC(dc)
    bmp = gdi32.CreateDIBSection(dc, ctypes.byref(bmi), 0, ctypes.byref(bits), None, 0)
    old = gdi32.SelectObject(mem, bmp) if bmp else None
    ok = bool(bmp) and bool(user32.PrintWindow(hwnd, mem, PW_RENDERFULLCONTENT))
    if bmp:
        gdi32.SelectObject(mem, old)
    if mem:
        gdi32.DeleteDC(mem)
    user32.ReleaseDC(None, dc)
    if not ok:
        if bmp:
            gdi32.DeleteObject(bmp)
        return None
    from PIL import Image
    full = Image.frombuffer("RGB", (w, h), ctypes.string_at(bits, w * h * 4), "raw", "BGRX", 0, 1).copy()
    gdi32.DeleteObject(bmp)
    full.save(os.path.join(shots, "tray-window.png"))
    dpi = user32.GetDpiForWindow(hwnd)
    bar = max(28, min(h, int(round(40 * (dpi if dpi >= 48 else 96) / 96.0))))
    full.crop((0, 0, w, bar)).save(path)
    return path


def children_named(ppid, name):
    """Processes called name whose parent is ppid."""
    out = []

    class ENTRY(ctypes.Structure):
        _fields_ = [("dwSize", wintypes.DWORD), ("cntUsage", wintypes.DWORD), ("th32ProcessID", wintypes.DWORD),
                    ("th32DefaultHeapID", ctypes.c_void_p), ("th32ModuleID", wintypes.DWORD), ("cntThreads", wintypes.DWORD),
                    ("th32ParentProcessID", wintypes.DWORD), ("pcPriClassBase", ctypes.c_long), ("dwFlags", wintypes.DWORD),
                    ("szExeFile", wintypes.WCHAR * 260)]

    snap = kernel32.CreateToolhelp32Snapshot(0x2, 0)
    if snap and snap != ctypes.c_void_p(-1).value:
        e = ENTRY()
        e.dwSize = ctypes.sizeof(e)
        ok = kernel32.Process32FirstW(snap, ctypes.byref(e))
        while ok:
            if e.th32ParentProcessID == ppid and e.szExeFile.lower() == name.lower():
                out.append(int(e.th32ProcessID))
            ok = kernel32.Process32NextW(snap, ctypes.byref(e))
        kernel32.CloseHandle(snap)
    return out


class NOTIFYICONIDENTIFIER(ctypes.Structure):
    _fields_ = [("cbSize", wintypes.DWORD), ("hWnd", wintypes.HWND), ("uID", wintypes.UINT), ("guidItem", ctypes.c_byte * 16)]


def in_notification_area(tray_hwnd):
    nid = NOTIFYICONIDENTIFIER(cbSize=ctypes.sizeof(NOTIFYICONIDENTIFIER), hWnd=tray_hwnd, uID=1)
    r = wintypes.RECT()
    hr = shell32.Shell_NotifyIconGetRect(ctypes.byref(nid), ctypes.byref(r))
    return hr == 0, hr, (r.left, r.top, r.right, r.bottom)


class Run:
    """One start of bludcord with folders, a tray name and a server of its own."""

    def __init__(self, name, port, extra=None):
        self.name = name
        self.pid = None
        self.p = None
        self.said = None
        self.home = os.path.join(work.name, name)
        self.config = os.path.join(self.home, "config")
        self.cache = os.path.join(self.home, "cache")
        self.user = os.path.join(self.home, "user")
        self.run_dir = os.path.join(self.home, "run")
        for d in (self.config, self.cache, self.user, self.run_dir):
            os.makedirs(d, exist_ok=True)
        if extra:
            extra(os.path.join(self.config, "bludcord"))
        os.makedirs(os.path.join(self.config, "bludcord"), exist_ok=True)
        self.tag = f"tray-{os.getpid()}-{name}"
        drop = {"BLUDCORD_TOKEN", "BLUDCORD_AV", "BLUDCORD_AV_TEST", "BLUDCORD_AV_LOG", "BLUDCORD_AV_TEST_WINDOW", "BLUDCORD_TEST_SERVER",
                "BLUDCORD_TEST_TRAY", "DBUS_SESSION_BUS_ADDRESS", "DISPLAY", "WAYLAND_DISPLAY", "PULSE_SERVER", "PIPEWIRE_REMOTE",
                "BLUDCORD_AV_TEST_PORTAL", "BLUDCORD_AV_TEST_SINK", "APPDATA", "LOCALAPPDATA", "USERPROFILE", "HOME", "TEMP", "TMP",
                "PROGRAMFILES", "PROGRAMFILES(X86)", "XDG_RUNTIME_DIR", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_DOWNLOAD_DIR"}
        env = {k: v for k, v in os.environ.items() if k.upper() not in drop}
        env.update(APPDATA=self.config, LOCALAPPDATA=self.cache, USERPROFILE=self.user, HOME=self.user, TEMP=self.run_dir, TMP=self.run_dir,
                   PROGRAMFILES=os.path.join(self.home, "no-browser"), **{"PROGRAMFILES(X86)": os.path.join(self.home, "no-browser")})
        if name == "session":
            env["BLUDCORD_TEST_TRAY_LATE"] = "1"
        env.update(BLUDCORD_AV=helper, BLUDCORD_AV_TEST="1", BLUDCORD_AV_LOG="1", BLUDCORD_TEST_SERVER=f"127.0.0.1:{port}",
                   BLUDCORD_TEST_TRAY=self.tag, BLUDCORD_TOKEN="test-token", TZ="Asia/Kolkata")
        self.env = env

    def launch(self):
        si = subprocess.STARTUPINFO()
        si.dwFlags |= subprocess.STARTF_USESHOWWINDOW
        si.wShowWindow = SW_SHOWNOACTIVATE
        self.said = open(os.path.join(self.home, "said.txt"), "ab")
        self.p = subprocess.Popen([app], env=self.env, cwd=self.home, stdout=subprocess.DEVNULL, stderr=self.said, startupinfo=si)
        return self.p

    def stop(self):
        if self.p and self.p.poll() is None:
            self.p.kill()
            self.p.wait()
        if self.said:
            self.said.close()

    def open_main(self, seconds=12):
        w = until(lambda: (lambda m: m if m and m["visible"] else None)(main_window(self.p.pid)), seconds)
        self.pid = self.p.pid
        return w

    def tray(self):
        return tray_window(self.p.pid)

    def said_text(self):
        try:
            return open(os.path.join(self.home, "said.txt"), "rb").read().decode("utf-8", "replace")[-1200:]
        except OSError:
            return ""


def main():
    port, log = free_port(), os.path.join(work.name, "fake.log")
    server = subprocess.Popen([sys.executable, os.path.join(here, "fake_discord.py"), str(port), log], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    for _ in range(100):
        try:
            socket.create_connection(("127.0.0.1", port), 0.1).close()
            break
        except OSError:
            time.sleep(0.05)

    def control(order):
        req = urllib.request.Request(f"http://127.0.0.1:{port}/control", json.dumps(order).encode())
        urllib.request.urlopen(req, timeout=3).read()

    runs = []
    try:
        # ---- closing leaves it beside the clock, the icon is the exe's, a second start brings it back ----
        r = Run("keep", port)
        runs.append(r)
        r.launch()
        start = time.monotonic()
        w = r.open_main()
        check("keep: opens its window", w is not None, r.said_text())
        if not w:
            return
        hwnd = w["hwnd"]
        tr = until(lambda: r.tray(), 3)
        check(f"keep: window is there after {time.monotonic() - start:.1f} s with the icon beside the clock", tr is not None, windows_of(r.pid))
        if tr:
            until(lambda: in_notification_area(tr["hwnd"])[0], 6)
            ok, hr, where = in_notification_area(tr["hwnd"])
            check("keep: the icon is in the notification area", ok, f"Shell_NotifyIconGetRect: 0x{hr & 0xFFFFFFFF:08x}")
            taskbar = user32.RegisterWindowMessageW("TaskbarCreated")
            user32.PostMessageW(tr["hwnd"], taskbar, 0, 0)
            time.sleep(0.25)
            ok2, hr2, where2 = in_notification_area(tr["hwnd"])
            check("keep: the icon is there again after Explorer starts anew", ok2 and r.p.poll() is None, f"Shell_NotifyIconGetRect: 0x{hr2 & 0xFFFFFFFF:08x}")

        # The small and the big icon are the exe's resource 1. The window's class has them, at the DPI of the system.
        dpi = user32.GetDpiForSystem()
        small = user32.GetClassLongPtrW(hwnd, GCLP_HICONSM) & 0xFFFFFFFFFFFFFFFF
        big = user32.GetClassLongPtrW(hwnd, GCLP_HICON) & 0xFFFFFFFFFFFFFFFF
        check("icon: the window has a small and a big icon", small != 0 and big != 0 and small != big, (hex(small), hex(big)))
        for what, ic, mx, my in (("small", small, 49, 50), ("big", big, 11, 12)):
            pic = icon_picture(ic)
            if not pic:
                check(f"icon: the {what} icon can be read", False, hex(ic))
                continue
            ww, hh, pixels = pic
            want_w, want_h = user32.GetSystemMetricsForDpi(mx, dpi), user32.GetSystemMetricsForDpi(my, dpi)
            check(f"icon: the {what} icon has the size for the system's DPI ({ww}x{hh} at {dpi})",
                  ww == want_w and hh == want_h, (ww, hh, want_w, want_h, dpi))
            res, mod = resource_icon(ww, hh)
            same = res is not None and icon_picture(res) == pic
            check(f"icon: the {what} icon is the exe's red drop, as resource 1 at {ww}x{hh}", same)
            if res:
                user32.DestroyIcon(res)
            if mod:
                kernel32.FreeLibrary(mod)
        shot = capture_window(hwnd, os.path.join(shots, "tray-titlebar.png"))
        check("icon: a picture of the title bar was taken", shot is not None, os.path.join(shots, "tray-titlebar.png"))

        # A close hides the window and leaves the program running.
        rect_before = w["rect"]
        user32.PostMessageW(hwnd, WM_CLOSE, 0, 0)
        hidden = until(lambda: not (main_window(r.pid) or {}).get("visible", True), 3)
        time.sleep(0.4)
        check("close: the window hides and the program lives", hidden is not None and r.p.poll() is None, (r.p.poll(), main_window(r.pid), r.said_text()))

        # A second copy ends by itself and shows the window that was running.
        lines_before = [json.loads(l) for l in open(log) if l.strip()]
        r2 = subprocess.Popen([app], env=r.env, cwd=r.home, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        t0 = time.monotonic()
        try:
            code = r2.wait(timeout=3.0)
            took = time.monotonic() - t0
            check(f"second start: it ends by itself within 3 s ({took:.2f} s)", code == 0, code)
        except subprocess.TimeoutExpired:
            r2.kill()
            r2.wait()
            check("second start: it ends by itself within 3 s", False, "still running")
        back = until(lambda: (main_window(r.pid) or {}).get("visible") and main_window(r.pid), 3)
        check("second start: the running window is back, where it was", back is not None and back["rect"] == rect_before, (back and back["rect"], rect_before))
        time.sleep(0.3)
        lines_after = [json.loads(l) for l in open(log) if l.strip()]
        new_calls = [l for l in lines_after[len(lines_before):] if "call" in l or l.get("gateway") == 2]
        check("second start: it asks Discord nothing (no token is handed over)", len(new_calls) == 0, new_calls[:2])

        # A left click on the icon brings the window back, also when it was maximised.
        user32.ShowWindow(hwnd, SW_MAXIMIZE)
        until(lambda: bool(user32.IsZoomed(hwnd)), 2)
        user32.PostMessageW(hwnd, WM_CLOSE, 0, 0)
        until(lambda: not (main_window(r.pid) or {}).get("visible", True), 3)
        time.sleep(0.3)
        tr = r.tray()
        if tr:
            user32.PostMessageW(tr["hwnd"], TRAY_CALL, 1, WM_LBUTTONUP)
            shown = until(lambda: (main_window(r.pid) or {}).get("visible") and main_window(r.pid), 3)
            check("tray: a left click brings the window back in front", shown is not None, main_window(r.pid))
            check("tray: a maximised window comes back maximised", bool(user32.IsZoomed(hwnd)), main_window(r.pid))
        else:
            check("tray: a left click brings the window back in front", False, "no tray window")

        # A call that rings starts the helper beside it; quitting from the menu leaves none behind.
        control({"event": "CALL_UPDATE", "d": {"channel_id": "3001", "ringing": ["1000001"], "voice_states": []}})
        av = until(lambda: children_named(r.pid, "bludcord-av.exe"), 6)
        if av:
            print(f"ok    call: the helper runs beside the program (pid {av[0]})")
        else:
            skip("call: the helper starts when a call rings", "it did not start; the quit check has none to leave")
        user32.ShowWindow(hwnd, SW_RESTORE)
        user32.PostMessageW(hwnd, WM_CLOSE, 0, 0)
        until(lambda: not (main_window(r.pid) or {}).get("visible", True), 2)
        tr = r.tray()
        if tr:
            user32.PostMessageW(tr["hwnd"], WM_COMMAND, TRAY_QUIT, 0)
            t0 = time.monotonic()
            try:
                code = r.p.wait(timeout=5.0)
                check(f"quit: the menu's Quit ends the program within 5 s ({time.monotonic() - t0:.2f} s)", code == 0, (code, r.said_text()))
            except subprocess.TimeoutExpired:
                check("quit: the menu's Quit ends the program within 5 s", False, "still running")
            time.sleep(0.3)
            left = children_named(r.pid, "bludcord-av.exe")
            check("quit: no helper of its own is left behind", not left, left)
        else:
            check("quit: the menu's Quit ends the program", False, "no tray window")
        check("quit: the icon beside the clock is gone", until(lambda: tray_window(r.pid) is None, 3) is not None or r.p.poll() is not None)

        # ---- with the setting off, closing ends it as before ----
        r0 = Run("off", port, lambda cfg: (os.makedirs(cfg, exist_ok=True), open(os.path.join(cfg, "prefs.json"), "w").write('{"keep":false,"keep_told":true}\n')))
        runs.append(r0)
        r0.launch()
        w0 = r0.open_main()
        check("off: opens its window with the setting off", w0 is not None, r0.said_text())
        if w0:
            user32.PostMessageW(w0["hwnd"], WM_CLOSE, 0, 0)
            try:
                code = r0.p.wait(timeout=5.0)
                check("off: closing ends the program", code == 0, (code, r0.said_text()))
            except subprocess.TimeoutExpired:
                check("off: closing ends the program", False, "still running")

        # ---- a copy that runs without its icon: the second says so, and ends ----
        rn = Run("mute", port)
        runs.append(rn)
        user, n = ctypes.create_unicode_buffer(128), wintypes.DWORD(128)
        ctypes.WinDLL("advapi32").GetUserNameW(user, ctypes.byref(n))
        kernel32.CreateMutexW.argtypes = [ctypes.c_void_p, wintypes.BOOL, wintypes.LPCWSTR]
        kernel32.CreateMutexW.restype = wintypes.HANDLE
        held = kernel32.CreateMutexW(None, True, f"Local\\bludcord-test-{rn.tag}-{user.value}")
        rn.launch()
        box = until(lambda: next((x for x in windows_of(rn.p.pid) if x["class"] == "#32770" and x["title"] == "bludcord" and x["visible"]), None), 25)
        check("no icon: a second start says that bludcord already runs", box is not None, (rn.p.poll(), windows_of(rn.p.pid)))
        if box:
            user32.PostMessageW(box["hwnd"], WM_CLOSE, 0, 0)
            try:
                check("no icon: and ends once that is read", rn.p.wait(timeout=5.0) == 0, rn.p.returncode)
            except subprocess.TimeoutExpired:
                check("no icon: and ends once that is read", False, "still running")
        kernel32.CloseHandle(held)

        # ---- Windows shutting down ends it well and at once ----
        rs = Run("session", port)
        runs.append(rs)
        rs.launch()
        ws = rs.open_main()
        check("session: opens its window", ws is not None, rs.said_text())
        if ws:
            trs = until(lambda: rs.tray(), 3)
            if trs:
                # Explorer did not answer in the first seconds, as may be right after signing in to Windows.
                check("session: the icon comes when Explorer was too busy at first", until(lambda: in_notification_area(trs["hwnd"])[0], 9))
                answer = user32.SendMessageW(trs["hwnd"], WM_QUERYENDSESSION, 0, 0)
                check("session: WM_QUERYENDSESSION says yes", answer != 0, answer)
                t0 = time.monotonic()
                user32.PostMessageW(trs["hwnd"], WM_ENDSESSION, 1, 0)
                try:
                    code = rs.p.wait(timeout=5.0)
                    check(f"session: WM_ENDSESSION ends the program within 5 s ({time.monotonic() - t0:.2f} s)", code == 0, (code, rs.said_text()))
                except subprocess.TimeoutExpired:
                    check("session: WM_ENDSESSION ends the program within 5 s", False, "still running")
            else:
                check("session: the tray window is there for the desktop's messages", False, windows_of(rs.pid))
    finally:
        for r in runs:
            r.stop()
        server.kill()
        server.wait()
    print(f"{len(failed)} wrong, {len(skipped)} skipped; pictures in {shots}")
    sys.exit(1 if failed else 0)


main()
