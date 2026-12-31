"""A window of the test's own for screen sharing on Windows: 400x300, left half red, right half blue,
shown without taking the focus. Colours, title, size and a moving bar can be changed."""
import ctypes, os, threading, time, uuid
from ctypes import wintypes

user32 = ctypes.WinDLL("user32", use_last_error=True)
gdi32 = ctypes.WinDLL("gdi32", use_last_error=True)
LRESULT = ctypes.c_ssize_t
WNDPROC = ctypes.WINFUNCTYPE(LRESULT, wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM)
class PAINTSTRUCT(ctypes.Structure):
    _fields_ = [("hdc", wintypes.HDC), ("fErase", wintypes.BOOL), ("rcPaint", wintypes.RECT),
                ("fRestore", wintypes.BOOL), ("fIncUpdate", wintypes.BOOL), ("rgbReserved", ctypes.c_byte * 32)]

class MSG(ctypes.Structure):
    _fields_ = [("hwnd", wintypes.HWND), ("message", wintypes.UINT), ("wParam", wintypes.WPARAM), ("lParam", wintypes.LPARAM),
                ("time", wintypes.DWORD), ("pt", wintypes.POINT)]

user32.DefWindowProcW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
user32.DefWindowProcW.restype = LRESULT
user32.CreateWindowExW.argtypes = [wintypes.DWORD, wintypes.LPCWSTR, wintypes.LPCWSTR, wintypes.DWORD,
    ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, wintypes.HWND, wintypes.HMENU, wintypes.HINSTANCE, wintypes.LPVOID]
user32.CreateWindowExW.restype = wintypes.HWND
user32.ShowWindow.argtypes = [wintypes.HWND, ctypes.c_int]
user32.UpdateWindow.argtypes = [wintypes.HWND]
user32.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
user32.DestroyWindow.argtypes = [wintypes.HWND]
user32.UnregisterClassW.argtypes = [wintypes.LPCWSTR, wintypes.HINSTANCE]
user32.GetMessageW.argtypes = [ctypes.POINTER(MSG), wintypes.HWND, wintypes.UINT, wintypes.UINT]
user32.TranslateMessage.argtypes = [ctypes.POINTER(MSG)]
user32.BeginPaint.argtypes = [wintypes.HWND, ctypes.POINTER(PAINTSTRUCT)]
user32.BeginPaint.restype = wintypes.HDC
user32.EndPaint.argtypes = [wintypes.HWND, ctypes.POINTER(PAINTSTRUCT)]
user32.GetClientRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT)]
user32.FillRect.argtypes = [wintypes.HDC, ctypes.POINTER(wintypes.RECT), wintypes.HBRUSH]
user32.FillRect.restype = ctypes.c_int
user32.SetTimer.argtypes = [wintypes.HWND, ctypes.c_size_t, wintypes.UINT, ctypes.c_void_p]
user32.SetTimer.restype = ctypes.c_size_t
user32.KillTimer.argtypes = [wintypes.HWND, ctypes.c_size_t]
user32.InvalidateRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT), wintypes.BOOL]
gdi32.CreateSolidBrush.argtypes = [wintypes.DWORD]
gdi32.CreateSolidBrush.restype = wintypes.HBRUSH
gdi32.DeleteObject.argtypes = [wintypes.HGDIOBJ]
user32.PostQuitMessage.argtypes = [ctypes.c_int]
user32.DispatchMessageW.argtypes = [ctypes.POINTER(MSG)]
user32.RegisterClassExW.argtypes = [wintypes.LPVOID]
user32.RegisterClassExW.restype = wintypes.WORD
winmm = ctypes.WinDLL("winmm")
winmm.timeBeginPeriod.argtypes = [wintypes.UINT]
winmm.timeEndPeriod.argtypes = [wintypes.UINT]

WM_DESTROY, WM_CLOSE, WM_PAINT, WM_ERASEBKGND, WM_TIMER, WM_PRINTCLIENT = 0x0002, 0x0010, 0x000F, 0x0014, 0x0113, 0x0318
WS_POPUP, WS_VISIBLE = 0x80000000, 0x10000000
WS_EX_NOACTIVATE = 0x08000000
SW_SHOWNOACTIVATE = 4
RED, GREEN, BLUE, YELLOW, WHITE = 0x000000FF, 0x0000FF00, 0x00FF0000, 0x0000FFFF, 0x00FFFFFF  # COLORREF is 0x00BBGGRR
WIDTH, HEIGHT = 400, 300

class TestWindow:
    def __init__(self, left=RED, right=BLUE, title="bludcord-av test window", width=WIDTH, height=HEIGHT,
                 x=80, y=80, animate=False):
        self.left, self.right, self.title = left, right, title
        self.width, self.height, self.x, self.y = width, height, x, y
        self.animate = animate
        self.hwnd = None
        self.ready, self.done = threading.Event(), threading.Event()
        self.error = None
        self.thread = threading.Thread(target=self._run, daemon=True)
        self.thread.start()
        if not self.ready.wait(10):
            raise RuntimeError("the test window did not appear")
        if self.error:
            raise self.error

    def _run(self):
        class_name = f"bludcord-av-test-{os.getpid()}-{id(self)}"
        left_brush, right_brush = gdi32.CreateSolidBrush(self.left), gdi32.CreateSolidBrush(self.right)
        bar_brush = gdi32.CreateSolidBrush(WHITE)
        def draw(hwnd, dc):
            r = wintypes.RECT()
            user32.GetClientRect(hwnd, ctypes.byref(r))
            half = r.right // 2
            a = wintypes.RECT(0, 0, half, r.bottom)
            b = wintypes.RECT(half, 0, r.right, r.bottom)
            user32.FillRect(dc, ctypes.byref(a), left_brush)
            user32.FillRect(dc, ctypes.byref(b), right_brush)
            if self.animate and r.right > 0:
                width = max(16, r.right // 12)
                span = r.right + width
                x0 = int((int(time.monotonic() * 1000) % 4000) * span / 4000) - width
                bar = wintypes.RECT(max(0, x0), 0, min(r.right, x0 + width), r.bottom)
                if bar.right > bar.left:
                    user32.FillRect(dc, ctypes.byref(bar), bar_brush)
        def proc(hwnd, msg, wparam, lparam):
            if msg == WM_PAINT:
                ps = PAINTSTRUCT()
                dc = user32.BeginPaint(hwnd, ctypes.byref(ps))
                draw(hwnd, dc)
                user32.EndPaint(hwnd, ctypes.byref(ps))
                return 0
            if msg == WM_PRINTCLIENT:
                draw(hwnd, ctypes.c_void_p(wparam))
                return 0
            if msg == WM_TIMER:
                user32.InvalidateRect(hwnd, None, False)
                return 0
            if msg == WM_ERASEBKGND:
                return 1
            if msg == WM_CLOSE:
                user32.DestroyWindow(hwnd)
                return 0
            if msg == WM_DESTROY:
                user32.KillTimer(hwnd, 1)
                user32.PostQuitMessage(0)
                return 0
            return user32.DefWindowProcW(hwnd, msg, wparam, lparam)
        self._proc = WNDPROC(proc)
        class WNDCLASSEXW(ctypes.Structure):
            _fields_ = [("cbSize", wintypes.UINT), ("style", wintypes.UINT), ("lpfnWndProc", WNDPROC),
                        ("cbClsExtra", ctypes.c_int), ("cbWndExtra", ctypes.c_int), ("hInstance", wintypes.HINSTANCE),
                        ("hIcon", wintypes.HICON), ("hCursor", wintypes.HANDLE), ("hbrBackground", wintypes.HBRUSH),
                        ("lpszMenuName", wintypes.LPCWSTR), ("lpszClassName", wintypes.LPCWSTR), ("hIconSm", wintypes.HICON)]
        wc = WNDCLASSEXW()
        wc.cbSize = ctypes.sizeof(wc)
        wc.lpfnWndProc = self._proc
        wc.lpszClassName = class_name
        atom = user32.RegisterClassExW(ctypes.byref(wc))
        if not atom:
            self.error = ctypes.WinError(ctypes.get_last_error())
            self.ready.set()
            return
        hwnd = user32.CreateWindowExW(WS_EX_NOACTIVATE, class_name, self.title,
            WS_POPUP | WS_VISIBLE, self.x, self.y, self.width, self.height, None, None, None, None)
        if not hwnd:
            self.error = ctypes.WinError(ctypes.get_last_error())
            self.ready.set()
            return
        self.hwnd = int(hwnd)
        user32.ShowWindow(hwnd, SW_SHOWNOACTIVATE)
        user32.UpdateWindow(hwnd)
        if self.animate:
            winmm.timeBeginPeriod(1)
            user32.SetTimer(hwnd, 1, 1, None)
        self.ready.set()
        msg = MSG()
        while user32.GetMessageW(ctypes.byref(msg), None, 0, 0) > 0:
            user32.TranslateMessage(ctypes.byref(msg))
            user32.DispatchMessageW(ctypes.byref(msg))
        if self.animate:
            winmm.timeEndPeriod(1)
        user32.UnregisterClassW(class_name, None)
        gdi32.DeleteObject(left_brush)
        gdi32.DeleteObject(right_brush)
        gdi32.DeleteObject(bar_brush)
        self.done.set()

    def close(self):
        if self.hwnd and self.thread.is_alive():
            user32.PostMessageW(self.hwnd, WM_CLOSE, 0, 0)
            self.done.wait(5)
        self.thread.join(5)
        self.hwnd = None


def capture_refused():
    """Why Windows itself lets no window of ours be captured, asked without our helper; "" when it does. The servers of GitHub refuse it."""
    ole, out = ctypes.WinDLL("combase"), ctypes.c_void_p
    class GUID(ctypes.Structure):
        _fields_ = [("a", wintypes.DWORD), ("b", wintypes.WORD), ("c", wintypes.WORD), ("d", ctypes.c_ubyte * 8)]
    def guid(text): return GUID.from_buffer_copy(uuid.UUID(text).bytes_le)
    item, interop, name = guid("79c3f95b-31f7-4ec2-a464-632ef5d30760"), guid("3628e81b-3cac-4c60-b7f4-23ce0e0c3356"), "Windows.Graphics.Capture.GraphicsCaptureItem"
    ole.WindowsCreateString.argtypes, ole.RoGetActivationFactory.argtypes = [wintypes.LPCWSTR, wintypes.UINT, ctypes.POINTER(out)], [out, ctypes.POINTER(GUID), ctypes.POINTER(out)]
    ole.RoInitialize(1)
    text, factory, got = out(), out(), out()
    ole.WindowsCreateString(name, len(name), ctypes.byref(text))
    hr = ole.RoGetActivationFactory(text, ctypes.byref(interop), ctypes.byref(factory))
    if hr < 0: return f"this Windows has no capture of windows (0x{hr & 0xffffffff:08x})"
    def method(of, at, *kinds): return ctypes.WINFUNCTYPE(ctypes.c_long, out, *kinds)(ctypes.cast(ctypes.cast(of, ctypes.POINTER(out))[0], ctypes.POINTER(out))[at])
    win = TestWindow(title="bludcord-av capture asked")
    try:
        hr = method(factory, 3, wintypes.HWND, ctypes.POINTER(GUID), ctypes.POINTER(out))(factory, win.hwnd, ctypes.byref(item), ctypes.byref(got))
        if got: method(got, 2)(got)
    finally: win.close(); method(factory, 2)(factory)
    return f"this Windows refuses to capture a window (0x{hr & 0xffffffff:08x})" if hr < 0 else ""
