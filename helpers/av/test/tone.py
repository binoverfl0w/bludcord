"""A sine on one of the two outputs that stream_sound may play on, and never on any other.

They are named, each by a part of its name, in BLUDCORD_AV_TEST_OUTPUT and BLUDCORD_AV_TEST_OTHER_OUTPUT;
without those nothing is opened. It plays with waveOutOpen, at 0.01 or less. With --window it shows a
small window of its own, so that a share of that window belongs to this program. Reads lines from stdin;
"stop", the end of stdin or --seconds end it."""
import argparse, array, ctypes, json, math, os, subprocess, sys, threading, time
from ctypes import wintypes

ALLOWED = [x for x in (os.environ.get(n, "").strip() for n in ("BLUDCORD_AV_TEST_OUTPUT", "BLUDCORD_AV_TEST_OTHER_OUTPUT")) if x]
MAX_AMP = 0.01
RATE = 48000
WHDR_DONE, WHDR_PREPARED = 1, 2

winmm = ctypes.WinDLL("winmm")

class WAVEOUTCAPSW(ctypes.Structure):
    _fields_ = [("wMid", wintypes.WORD), ("wPid", wintypes.WORD), ("vDriverVersion", wintypes.UINT),
                ("szPname", wintypes.WCHAR * 32), ("dwFormats", wintypes.DWORD), ("wChannels", wintypes.WORD),
                ("wReserved1", wintypes.WORD), ("dwSupport", wintypes.DWORD)]

class WAVEFORMATEX(ctypes.Structure):
    _fields_ = [("wFormatTag", wintypes.WORD), ("nChannels", wintypes.WORD), ("nSamplesPerSec", wintypes.DWORD),
                ("nAvgBytesPerSec", wintypes.DWORD), ("nBlockAlign", wintypes.WORD), ("wBitsPerSample", wintypes.WORD),
                ("cbSize", wintypes.WORD)]

class WAVEHDR(ctypes.Structure):
    pass
WAVEHDR._fields_ = [("lpData", ctypes.c_void_p), ("dwBufferLength", wintypes.DWORD), ("dwBytesRecorded", wintypes.DWORD),
                    ("dwUser", ctypes.c_size_t), ("dwFlags", wintypes.DWORD), ("dwLoops", wintypes.DWORD),
                    ("lpNext", ctypes.POINTER(WAVEHDR)), ("reserved", ctypes.c_size_t)]

winmm.waveOutGetNumDevs.restype = wintypes.UINT
winmm.waveOutGetDevCapsW.argtypes = [ctypes.c_size_t, ctypes.c_void_p, wintypes.UINT]
winmm.waveOutGetDevCapsW.restype = wintypes.UINT
winmm.waveOutOpen.argtypes = [ctypes.POINTER(ctypes.c_void_p), wintypes.UINT, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_size_t, wintypes.DWORD]
winmm.waveOutOpen.restype = wintypes.UINT
winmm.waveOutPrepareHeader.argtypes = [ctypes.c_void_p, ctypes.c_void_p, wintypes.UINT]
winmm.waveOutPrepareHeader.restype = wintypes.UINT
winmm.waveOutWrite.argtypes = [ctypes.c_void_p, ctypes.c_void_p, wintypes.UINT]
winmm.waveOutWrite.restype = wintypes.UINT
winmm.waveOutReset.argtypes = [ctypes.c_void_p]
winmm.waveOutReset.restype = wintypes.UINT
winmm.waveOutUnprepareHeader.argtypes = [ctypes.c_void_p, ctypes.c_void_p, wintypes.UINT]
winmm.waveOutUnprepareHeader.restype = wintypes.UINT
winmm.waveOutClose.argtypes = [ctypes.c_void_p]
winmm.waveOutClose.restype = wintypes.UINT

def names():
    out = []
    for i in range(winmm.waveOutGetNumDevs()):
        caps = WAVEOUTCAPSW()
        r = winmm.waveOutGetDevCapsW(i, ctypes.byref(caps), ctypes.sizeof(caps))
        out.append({"index": i, "name": caps.szPname if r == 0 else ""})
    return out

def pick(want):
    for d in names():
        name = d["name"]
        if want.lower() not in name.lower():
            continue
        # Nothing but the two that were named, whatever the argument says.
        if not any(a.lower() in name.lower() for a in ALLOWED):
            break
        return d
    return None

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("device", nargs="?")
    ap.add_argument("hz", nargs="?", type=float, default=0)
    ap.add_argument("--amp", type=float, default=MAX_AMP)
    ap.add_argument("--window", action="store_true")
    ap.add_argument("--seconds", type=float, default=0)
    ap.add_argument("--spawn", action="append", default=[], help="DEVICE,HZ[,SECONDS]: a child of this program")
    ap.add_argument("--list", action="store_true")
    a = ap.parse_args()
    if a.list:
        print(json.dumps([d["name"] for d in names() if any(x.lower() in d["name"].lower() for x in ALLOWED)]), flush=True)
        return 0
    if not (0 < a.amp <= MAX_AMP):
        sys.exit("the amplitude must be above 0 and at most 0.01")
    if not a.device or not a.hz:
        sys.exit("usage: tone.py DEVICE HZ [--amp A] [--window] [--seconds N]")
    dev = pick(a.device)
    if not dev:
        sys.exit(f"no allowed output matches {a.device!r}")
    stop = threading.Event()
    def watch():
        for line in sys.stdin:
            if line.strip() == "stop":
                break
        stop.set()
    threading.Thread(target=watch, daemon=True).start()
    if a.seconds > 0:
        threading.Timer(a.seconds, stop.set).start()

    hwnd = 0
    window = None
    if a.window:
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        from window import TestWindow
        window = TestWindow(title="bludcord-av tone")
        hwnd = window.hwnd

    period = RATE // math.gcd(RATE, int(round(a.hz)))
    frames = period * max(1, 4800 // period)  # whole cycles, about 100 ms, so looping is seamless
    top = int(round(a.amp * 32767))
    sample = array.array("h")
    for i in range(frames):
        v = int(round(top * math.sin(2 * math.pi * a.hz * i / RATE)))
        sample.append(v)
        sample.append(v)
    held = []
    for _ in range(3):
        buf = array.array("h", sample)
        raw = (ctypes.c_char * (len(buf) * buf.itemsize)).from_buffer(buf)
        held.append((buf, raw, WAVEHDR(ctypes.cast(raw, ctypes.c_void_p), len(buf) * buf.itemsize, 0, 0, 0, 0, None, 0)))
    hw = ctypes.c_void_p()
    fmt = WAVEFORMATEX(1, 2, RATE, RATE * 4, 4, 16, 0)  # PCM, stereo, 16 bits
    r = winmm.waveOutOpen(ctypes.byref(hw), dev["index"], ctypes.byref(fmt), 0, 0, 0)
    if r != 0:
        sys.exit(f"waveOutOpen failed ({r}) on {dev['name']!r}")
    buffers = []
    for buf, raw, hdr in held:
        if winmm.waveOutPrepareHeader(hw, ctypes.byref(hdr), ctypes.sizeof(hdr)) != 0:
            winmm.waveOutClose(hw)
            sys.exit("waveOutPrepareHeader failed")
        buffers.append((buf, raw, hdr))
    for buf, raw, hdr in buffers:
        winmm.waveOutWrite(hw, ctypes.byref(hdr), ctypes.sizeof(hdr))
    children = []
    def spawn_child(spec):
        parts = spec.split(",")
        if len(parts) < 2:
            raise RuntimeError("--spawn wants DEVICE,HZ[,SECONDS]")
        # The image this very process runs as: the child is of the same program, so its tree is ours.
        image = ctypes.create_unicode_buffer(1024)
        ctypes.WinDLL("kernel32").GetModuleFileNameW(None, image, len(image))
        cmd = [image.value, os.path.abspath(__file__), parts[0], parts[1], "--amp", str(a.amp)]
        if len(parts) > 2: cmd += ["--seconds", parts[2]]
        p = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, encoding="utf-8")
        line = p.stdout.readline()
        if not line:
            raise RuntimeError(f"child {spec} did not start: {p.stderr.read()[:300]}")
        children.append((p, json.loads(line)))
    def stop_children():
        for p, _ in children:
            if p.poll() is None:
                try:
                    p.stdin.write("stop\n"); p.stdin.flush(); p.stdin.close()
                except OSError:
                    pass
        for p, _ in children:
            try:
                p.wait(timeout=3)
            except Exception:
                p.kill(); p.wait()
            for s in (p.stdin, p.stdout, p.stderr):
                try: s.close()
                except OSError: pass
    try:
        for spec in a.spawn:
            spawn_child(spec)
        print(json.dumps({"pid": os.getpid(), "hwnd": hwnd, "hz": a.hz, "device": dev["name"],
                          "children": [dict(info, pid=p.pid) for p, info in children]}), flush=True)
        while not stop.is_set():
            for buf, raw, hdr in buffers:
                if hdr.dwFlags & WHDR_DONE:
                    hdr.dwFlags &= ~WHDR_DONE
                    winmm.waveOutWrite(hw, ctypes.byref(hdr), ctypes.sizeof(hdr))
            stop.wait(0.01)
    finally:
        stop_children()
        winmm.waveOutReset(hw)
        time.sleep(0.05)
        for buf, raw, hdr in buffers:
            winmm.waveOutUnprepareHeader(hw, ctypes.byref(hdr), ctypes.sizeof(hdr))
        winmm.waveOutClose(hw)
    return 0

if __name__ == "__main__":
    sys.exit(main())
