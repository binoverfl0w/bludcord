"""Drives one bludcord-av: writes commands, collects events, looks at pictures and sound."""
import array, json, math, mmap, os, struct, subprocess, sys, threading, time

WINDOWS = os.name == "nt"

if WINDOWS:
    import ctypes
    from ctypes import wintypes
    _k32 = ctypes.WinDLL("kernel32", use_last_error=True)
    _k32.OpenFileMappingW.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.LPCWSTR]
    _k32.OpenFileMappingW.restype = wintypes.HANDLE
    _k32.CloseHandle.argtypes = [wintypes.HANDLE]
    _k32.GetProcessTimes.argtypes = [wintypes.HANDLE] + [ctypes.POINTER(wintypes.FILETIME)] * 4
    _k32.GetProcessTimes.restype = wintypes.BOOL
    _psapi = ctypes.WinDLL("psapi", use_last_error=True)

    class _ProcessMemoryCountersEx(ctypes.Structure):
        _fields_ = [("cb", wintypes.DWORD), ("PageFaultCount", wintypes.DWORD),
                    ("PeakWorkingSetSize", ctypes.c_size_t), ("WorkingSetSize", ctypes.c_size_t),
                    ("QuotaPeakPagedPoolUsage", ctypes.c_size_t), ("QuotaPagedPoolUsage", ctypes.c_size_t),
                    ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t), ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
                    ("PagefileUsage", ctypes.c_size_t), ("PeakPagefileUsage", ctypes.c_size_t),
                    ("PrivateUsage", ctypes.c_size_t)]
    _psapi.GetProcessMemoryInfo.argtypes = [wintypes.HANDLE, ctypes.POINTER(_ProcessMemoryCountersEx), wintypes.DWORD]
    _psapi.GetProcessMemoryInfo.restype = wintypes.BOOL

def mapping_exists(name):
    """Whether a named shared memory of that name exists (Windows)."""
    h = _k32.OpenFileMappingW(0x0004, False, name)     # FILE_MAP_READ
    if not h:
        return False
    _k32.CloseHandle(h)
    return True

class Fail(Exception):
    pass

class Helper:
    def __init__(self, binary, folder, name="a", mic="quiet:", env=None, desk=None, decoy=False):
        self.name = name
        self.sound = os.path.join(folder, name + ".f32")
        open(self.sound, "wb").close()
        e = dict(os.environ, BLUDCORD_AV_TEST="1", BLUDCORD_AV_LOG="1", ASAN_OPTIONS="detect_leaks=0:abort_on_error=1")
        # Out of reach of the real sound server, portal and window, always
        for k in ("DISPLAY", "WAYLAND_DISPLAY", "PULSE_SERVER", "PIPEWIRE_REMOTE", "BLUDCORD_AV_TEST_WINDOW", "BLUDCORD_AV_TEST_SOUND",
                  "BLUDCORD_AV_TEST_SOUND_SOURCE", "BLUDCORD_AV_SOUND_COUNT", "BLUDCORD_AV_TEST_PORTAL", "BLUDCORD_AV_TEST_SINK"): e.pop(k, None)
        if desk: e.update(desk.env)
        elif not WINDOWS: e.update(XDG_RUNTIME_DIR=folder, DBUS_SESSION_BUS_ADDRESS="unix:path=/nonexistent")
        if env: e.update(env)
        self.log = open(os.path.join(folder, name + ".log"), "wb")
        # With decoy, cmd.exe is the parent instead of our python, so the helper's parent tree is only cmd.exe and itself.
        cmd = ["cmd.exe", "/d", "/c", binary] if decoy else [binary]
        self.p = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=self.log, env=e)
        self.events, self.cond, self.at = [], threading.Condition(), 0
        self.films, self.auto = {}, True
        threading.Thread(target=self._read, daemon=True).start()
        self.wait(on="hello")
        self.do("output", device="raw:" + self.sound, gain=100)
        self.do("input", device=mic, gain=100, gate=1, noise="off", echo=False, hold=False)

    def _read(self):
        for line in self.p.stdout:
            e = json.loads(line)
            e["_t"] = time.monotonic()
            with self.cond:
                if e["on"] == "film":
                    self.films[e["key"]] = self.open_film(e["path"], e["size"])
                self.events.append(e)
                self.cond.notify_all()
            if e["on"] == "frame" and self.auto:
                self.do("seen", key=e["key"])
        with self.cond:
            self.events.append({"on": "_gone", "_t": time.monotonic()})
            self.cond.notify_all()

    @staticmethod
    def open_film(path, size):
        if WINDOWS:
            return mmap.mmap(-1, size, tagname=path, access=mmap.ACCESS_READ)
        with open(path, "rb") as f:
            return mmap.mmap(f.fileno(), size, prot=mmap.PROT_READ)

    def forget_films(self):
        with self.cond:
            for m in self.films.values():
                try:
                    m.close()
                except (BufferError, OSError):
                    pass
            self.films.clear()

    def do(self, _what, **f):
        try:
            self.p.stdin.write((json.dumps({"do": _what, **f}) + "\n").encode())
            self.p.stdin.flush()
        except (BrokenPipeError, ValueError, OSError):
            pass

    def raw(self, data):
        self.p.stdin.write(data)
        self.p.stdin.flush()

    def mark(self):
        """Later wait()s look only at what comes from here on."""
        with self.cond:
            self.at = len(self.events)

    def wait(self, timeout=8, since=None, **want):
        i = self.at if since is None else since
        end = time.monotonic() + timeout
        with self.cond:
            while True:
                while i < len(self.events):
                    e = self.events[i]
                    i += 1
                    if all(e.get(k) == v if not callable(v) else (k in e and v(e[k])) for k, v in want.items()):
                        return e
                    if e["on"] == "_gone" and want.get("on") != "_gone":
                        raise Fail(f"{self.name} ended while waiting for {want}")
                left = end - time.monotonic()
                if left <= 0:
                    seen = [{k: v for k, v in x.items() if k != "_t"} for x in self.events[self.at:] if x["on"] not in ("level", "frame", "time")]
                    raise Fail(f"{self.name}: no {want} in {timeout}s; saw {seen[-12:]}")
                self.cond.wait(left)

    def none(self, seconds, **want):
        i = len(self.events)
        time.sleep(seconds)
        got = self.all(since=i, **want)
        if got:
            raise Fail(f"{self.name}: unwanted {got[0]}")

    def all(self, since=None, **want):
        with self.cond:
            return [e for e in self.events[self.at if since is None else since:]
                    if all(e.get(k) == v if not callable(v) else (k in e and v(e[k])) for k, v in want.items())]

    def picture(self, key):
        m = self.films[key]
        if struct.unpack_from("<I", m, 0)[0] != 0x46434256:
            raise Fail("not a film file")
        n = struct.unpack_from("<I", m, 4)[0]
        w, h = struct.unpack_from("<II", m, 8 + 8 * n)
        at = struct.unpack_from("<Q", m, 24 + 8 * n)[0]
        return w, h, m[at:at + w * h * 4]

    def colour(self, key, x, y):
        """The colour at a place given as parts of width and height."""
        w, h, px = self.picture(key)
        i = (int(y * (h - 1)) * w + int(x * (w - 1))) * 4
        return tuple(px[i:i + 4])

    def heard_from(self):
        return os.path.getsize(self.sound)

    def heard(self, start, seconds=None):
        """What came out of the speakers since `start`, left channel."""
        with open(self.sound, "rb") as f:
            f.seek(start // 8 * 8)
            b = f.read() if seconds is None else f.read(int(seconds * 48000) * 8)
        a = array.array("f")
        a.frombytes(b[:len(b) // 8 * 8])
        return a[::2]

    def close(self):
        if self.p.poll() is None:
            try:
                self.p.stdin.close()
            except (BrokenPipeError, OSError):
                pass
        try:
            code = self.p.wait(6)
        except subprocess.TimeoutExpired:
            self.p.kill()
            self.p.wait()
            self.forget_films()
            self.log.close()
            raise Fail(f"{self.name} did not end")
        self.forget_films()
        self.log.close()
        if code != 0:
            raise Fail(f"{self.name} ended with {code}")

    def memory(self):
        if sys.platform == "darwin":
            usage = self._usage()
            return {"Rss:": usage[6] // 1024, "Private_Dirty:": usage[7] // 1024}
        if WINDOWS:
            m = _ProcessMemoryCountersEx()
            m.cb = ctypes.sizeof(m)
            if not _psapi.GetProcessMemoryInfo(int(self.p._handle), ctypes.byref(m), m.cb):
                raise OSError(ctypes.get_last_error(), "GetProcessMemoryInfo")
            return {"Rss:": m.WorkingSetSize // 1024, "Private_Dirty:": m.PrivateUsage // 1024}
        with open(f"/proc/{self.p.pid}/smaps_rollup") as f:
            return {k: int(v) for k, v in (l.split()[:2] for l in f if l.startswith(("Pss:", "Rss:", "Private_Dirty:")))}

    def _usage(self):
        # rusage_info_v0: UUID, user/system nanoseconds, wakeups, faults, wired, resident, footprint.
        import ctypes
        data = (ctypes.c_uint64 * 12)()
        if ctypes.CDLL("/usr/lib/libproc.dylib").proc_pid_rusage(self.p.pid, 0, ctypes.byref(data)):
            raise OSError("cannot read helper usage")
        return data[2:]

    def cpu(self):
        if sys.platform == "darwin":
            return sum(self._usage()[:2]) / 1e9
        if WINDOWS:
            c, e, k, u = (wintypes.FILETIME() for _ in range(4))
            if not _k32.GetProcessTimes(int(self.p._handle), ctypes.byref(c), ctypes.byref(e), ctypes.byref(k), ctypes.byref(u)):
                raise OSError(ctypes.get_last_error(), "GetProcessTimes")
            ticks = lambda ft: (ft.dwHighDateTime << 32) | ft.dwLowDateTime
            return (ticks(k) + ticks(u)) / 1e7
        with open(f"/proc/{self.p.pid}/stat") as f:
            v = f.read().rsplit(")", 1)[1].split()
        return (int(v[11]) + int(v[12])) / os.sysconf("SC_CLK_TCK")

if WINDOWS:
    def _proc_entry(pid=None, parent=None):
        """The first process with this pid, or the child of this parent; (pid, parent, exe name) or None."""
        class PROCESSENTRY32W(ctypes.Structure):
            _fields_ = [("dwSize", wintypes.DWORD), ("cntUsage", wintypes.DWORD), ("th32ProcessID", wintypes.DWORD),
                        ("th32DefaultHeapID", ctypes.c_size_t), ("th32ModuleID", wintypes.DWORD), ("cntThreads", wintypes.DWORD),
                        ("th32ParentProcessID", wintypes.DWORD), ("pcPriClassBase", ctypes.c_long), ("dwFlags", wintypes.DWORD),
                        ("szExeFile", wintypes.WCHAR * 260)]
        _k32.CreateToolhelp32Snapshot.argtypes = [wintypes.DWORD, wintypes.DWORD]
        _k32.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
        _k32.Process32FirstW.argtypes = [wintypes.HANDLE, ctypes.POINTER(PROCESSENTRY32W)]
        _k32.Process32NextW.argtypes = [wintypes.HANDLE, ctypes.POINTER(PROCESSENTRY32W)]
        snap = _k32.CreateToolhelp32Snapshot(0x00000002, 0)
        if not snap or snap == wintypes.HANDLE(-1).value:
            return None
        out = None
        try:
            e = PROCESSENTRY32W()
            e.dwSize = ctypes.sizeof(e)
            more = _k32.Process32FirstW(snap, ctypes.byref(e))
            while more:
                if (pid is not None and e.th32ProcessID == pid) or (parent is not None and e.th32ParentProcessID == parent and e.szExeFile == "bludcord-av.exe"):
                    out = (e.th32ProcessID, e.th32ParentProcessID, e.szExeFile)
                    break
                more = _k32.Process32NextW(snap, ctypes.byref(e))
        finally:
            _k32.CloseHandle(snap)
        return out

    def helper_pid(cmd_pid):
        """The bludcord-av.exe that runs under the cmd.exe a Helper with decoy started."""
        e = _proc_entry(parent=cmd_pid)
        return e[0] if e else None

    def process_cpu(pid):
        """Seconds of processor time a process has used."""
        _k32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
        _k32.OpenProcess.restype = wintypes.HANDLE
        h = _k32.OpenProcess(0x1000, False, pid)
        if not h:
            return None
        try:
            c, e, k, u = (wintypes.FILETIME() for _ in range(4))
            if not _k32.GetProcessTimes(h, ctypes.byref(c), ctypes.byref(e), ctypes.byref(k), ctypes.byref(u)):
                raise OSError(ctypes.get_last_error(), "GetProcessTimes")
            ticks = lambda ft: (ft.dwHighDateTime << 32) | ft.dwLowDateTime
            return (ticks(k) + ticks(u)) / 1e7
        finally:
            _k32.CloseHandle(h)

    def named_threads_cpu(pid):
        """Seconds of processor time used so far by the threads of `pid` that have names: {name: seconds}."""
        class THREADENTRY32(ctypes.Structure):
            _fields_ = [("dwSize", wintypes.DWORD), ("cntUsage", wintypes.DWORD), ("th32ThreadID", wintypes.DWORD),
                        ("th32OwnerProcessID", wintypes.DWORD), ("tpBasePri", ctypes.c_long), ("tpDeltaPri", ctypes.c_long), ("dwFlags", wintypes.DWORD)]
        _k32.CreateToolhelp32Snapshot.argtypes = [wintypes.DWORD, wintypes.DWORD]
        _k32.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
        _k32.Thread32First.argtypes = [wintypes.HANDLE, ctypes.POINTER(THREADENTRY32)]
        _k32.Thread32Next.argtypes = [wintypes.HANDLE, ctypes.POINTER(THREADENTRY32)]
        _k32.OpenThread.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
        _k32.OpenThread.restype = wintypes.HANDLE
        _k32.GetThreadTimes.argtypes = [wintypes.HANDLE] + [ctypes.POINTER(wintypes.FILETIME)] * 4
        _k32.GetThreadDescription.argtypes = [wintypes.HANDLE, ctypes.POINTER(wintypes.LPWSTR)]
        snap = _k32.CreateToolhelp32Snapshot(0x00000004, 0)
        out = {}
        if not snap or snap == wintypes.HANDLE(-1).value:
            return out
        try:
            e = THREADENTRY32(); e.dwSize = ctypes.sizeof(e)
            more = _k32.Thread32First(snap, ctypes.byref(e))
            while more:
                if e.th32OwnerProcessID == pid:
                    h = _k32.OpenThread(0x0440, False, e.th32ThreadID)       # QUERY_INFORMATION | QUERY_LIMITED | GET_DESCRIPTION
                    if h:
                        try:
                            name = wintypes.LPWSTR()
                            if _k32.GetThreadDescription(h, ctypes.byref(name)) >= 0 and name.value:
                                c, ex, k, u = (wintypes.FILETIME() for _ in range(4))
                                if _k32.GetThreadTimes(h, ctypes.byref(c), ctypes.byref(ex), ctypes.byref(k), ctypes.byref(u)):
                                    ticks = lambda ft: (ft.dwHighDateTime << 32) | ft.dwLowDateTime
                                    out[name.value] = out.get(name.value, 0.0) + (ticks(k) + ticks(u)) / 1e7
                        finally:
                            _k32.CloseHandle(h)
                more = _k32.Thread32Next(snap, ctypes.byref(e))
        finally:
            _k32.CloseHandle(snap)
        return out

def tone(pcm, hz, rate=48000):
    """How much of the sound is a tone of this pitch, 0 to 1, and how loud all of it is."""
    n = len(pcm)
    if n < 480:
        return 0, 0
    k = 2 * math.cos(2 * math.pi * hz / rate)
    # In pieces, so that a small break in the tone does not count as another pitch.
    size, power, whole = 2400, 0.0, 0.0
    for at in range(0, n - size + 1, size):
        a = b = e = 0.0
        for v in pcm[at:at + size]:
            a, b = v + k * a - b, a
            e += v * v
        power += (a * a + b * b - k * a * b) * 2 / size
        whole += e
    return (power / whole if whole > 1e-9 else 0), math.sqrt(whole / n)
