// The screens and windows there are to share on Windows, and a small picture of each for the panel.
#include "../video.hpp"
#include "win.hpp"
#include "screens.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

extern "C" {
#include <libavutil/frame.h>
}
#include <tlhelp32.h>

#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002
#endif
#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif
#ifndef DWMWA_CLOAKED
#define DWMWA_CLOAKED 14
#endif

namespace {

// Real pixels, not stretched ones: the list's sizes and the pictures are in the screen's own pixels.
void dpi_aware()
{
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
}

struct Monitor {
    HMONITOR handle = nullptr;
    RECT rect{};
};

BOOL CALLBACK each_monitor(HMONITOR handle, HDC, LPRECT, LPARAM data)
{
    MONITORINFOEXW info{};
    info.cbSize = sizeof info;
    if (GetMonitorInfoW(handle, &info))
        static_cast<std::vector<Monitor>*>(reinterpret_cast<void*>(data))->push_back({handle, info.rcMonitor});
    return TRUE;
}

std::vector<Monitor> monitors()
{
    std::vector<Monitor> all;
    EnumDisplayMonitors(nullptr, nullptr, each_monitor, reinterpret_cast<LPARAM>(&all));
    std::sort(all.begin(), all.end(), [](const Monitor& a, const Monitor& b) {
        if (a.rect.left != b.rect.left) return a.rect.left < b.rect.left;
        return a.rect.top < b.rect.top;
    });
    return all;
}

DWORD parent_pid()
{
    static const DWORD found = [] {
        DWORD self = GetCurrentProcessId(), parent = 0;
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W e{};
            e.dwSize = sizeof e;
            if (Process32FirstW(snap, &e))
                do {
                    if (e.th32ProcessID == self) {
                        parent = e.th32ParentProcessID;
                        break;
                    }
                } while (Process32NextW(snap, &e));
            CloseHandle(snap);
        }
        return parent;
    }();
    return found;
}

bool is_cloaked(HWND hwnd)
{
    using Getter = HRESULT(WINAPI*)(HWND, DWORD, PVOID, DWORD);
    static const Getter get = [] {
        HMODULE module = LoadLibraryW(L"dwmapi.dll");
        return module ? reinterpret_cast<Getter>(reinterpret_cast<void*>(GetProcAddress(module, "DwmGetWindowAttribute"))) : nullptr;
    }();
    if (!get) return false;
    DWORD value = 0;
    return SUCCEEDED(get(hwnd, DWMWA_CLOAKED, &value, sizeof value)) && value != 0;
}

std::string version_description(const std::wstring& path)
{
    DWORD ignored = 0;
    DWORD size = GetFileVersionInfoSizeW(path.c_str(), &ignored);
    if (!size) return {};
    std::vector<uint8_t> data(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) return {};
    struct Translation {
        WORD language, code_page;
    };
    Translation* table = nullptr;
    UINT length = 0;
    if (!VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void**>(&table), &length) || !table) return {};
    for (UINT i = 0; i < length / sizeof(Translation); ++i) {
        wchar_t key[128];
        swprintf(key, sizeof key / sizeof key[0], L"\\StringFileInfo\\%04x%04x\\FileDescription", table[i].language,
                 table[i].code_page);
        wchar_t* text = nullptr;
        UINT got = 0;
        if (VerQueryValueW(data.data(), key, reinterpret_cast<void**>(&text), &got) && text && got > 1) {
            std::wstring s(text, wcsnlen(text, got));
            while (!s.empty() && (s.back() == L' ' || s.back() == L'\t')) s.pop_back();
            if (!s.empty()) return narrow(s);
        }
    }
    return {};
}

std::string exe_stem(const std::wstring& path)
{
    size_t slash = path.find_last_of(L"\\/");
    std::wstring name = slash == std::wstring::npos ? path : path.substr(slash + 1);
    if (name.size() > 4 && _wcsicmp(name.c_str() + name.size() - 4, L".exe") == 0) name.resize(name.size() - 4);
    return narrow(name);
}

std::mutex apps_m;
std::map<DWORD, std::string> apps;

std::string app_of(DWORD pid)
{
    std::lock_guard lock(apps_m);
    auto it = apps.find(pid);
    if (it != apps.end()) return it->second;
    std::string app;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (process) {
        std::wstring path(32768, L'\0');
        DWORD got = DWORD(path.size());
        if (QueryFullProcessImageNameW(process, 0, path.data(), &got)) {
            path.resize(got);
            app = version_description(path);
            if (app.empty()) app = exe_stem(path);
        }
        CloseHandle(process);
    }
    apps[pid] = app;
    return app;
}

std::mutex used_m;
std::vector<std::string> used_ids;  // most recent first

void order_used(std::vector<ScreenItem>& items)
{
    std::vector<std::string> used;
    {
        std::lock_guard lock(used_m);
        used = used_ids;
    }
    auto rank = [&](const std::string& id) {
        auto it = std::find(used.begin(), used.end(), id);
        return it == used.end() ? used.size() : size_t(it - used.begin());
    };
    std::stable_sort(items.begin(), items.end(), [&](const ScreenItem& a, const ScreenItem& b) { return rank(a.id) < rank(b.id); });
}

std::string window_title(HWND hwnd)
{
    int length = GetWindowTextLengthW(hwnd);
    if (length <= 0) return {};
    length = std::min(length, 1024);
    std::wstring title(size_t(length) + 1, L'\0');
    int got = GetWindowTextW(hwnd, title.data(), length + 1);
    if (got <= 0) return {};
    title.resize(size_t(got));
    return narrow(title);
}

bool window_size(HWND hwnd, int& w, int& h)
{
    RECT rect{};
    if (!GetWindowRect(hwnd, &rect)) return false;
    w = rect.right - rect.left;
    h = rect.bottom - rect.top;
    return w > 0 && h > 0 && w <= 16384 && h <= 16384;
}

ScreenItem window_item(HWND hwnd, const std::string& title, int w, int h)
{
    ScreenItem item;
    item.id = "w:" + std::to_string(uintptr_t(hwnd));
    item.kind = "window";
    item.name = title;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    item.app = app_of(pid);
    item.w = w;
    item.h = h;
    return item;
}

std::vector<HWND> test_windows()
{
    std::vector<HWND> out;
    const char* value = getenv("BLUDCORD_AV_TEST_WINDOW");
    if (!value || !*value) return out;
    const char* p = value;
    while (*p) {
        while (*p == ',' || *p == ' ') ++p;
        if (!*p) break;
        char* end = nullptr;
        unsigned long long number = strtoull(p, &end, 10);
        if (end != p && number) {
            HWND hwnd = reinterpret_cast<HWND>(static_cast<uintptr_t>(number));
            if (IsWindow(hwnd) && IsWindowVisible(hwnd)) out.push_back(hwnd);
        }
        p = end != p ? end : p + 1;
        while (*p && *p != ',') ++p;
    }
    return out;
}

HBITMAP make_dib(HDC dc, int w, int h, void** bits)
{
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = w;
    info.bmiHeader.biHeight = -h;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    return CreateDIBSection(dc, &info, DIB_RGB_COLORS, bits, nullptr, 0);
}

// Something to draw a whole source into, for as long as one picture takes: kept, two dozen would fill hundreds of megabytes.
struct Dib {
    HDC dc = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ old = nullptr;
    void* bits = nullptr;
    int w, h;
    Dib(int width, int height) : w(width), h(height)
    {
        dc = CreateCompatibleDC(nullptr);
        if (dc) bitmap = make_dib(dc, w, h, &bits);
        if (bitmap) old = SelectObject(dc, bitmap);
    }
    ~Dib()
    {
        if (old) SelectObject(dc, old);
        if (bitmap) DeleteObject(bitmap);
        if (dc) DeleteDC(dc);
    }
    Dib(const Dib&) = delete;
    Dib& operator=(const Dib&) = delete;
    bool good() const { return old && bits; }
};

// Each pixel is the middle of a square of the source's, the largest that leaves the picture no smaller than the box;
// Film does the rest.
AVFrame* small_frame(const Dib& dib, int box_w, int box_h)
{
    int k = std::max(1, std::max(dib.w / std::max(1, box_w), dib.h / std::max(1, box_h)));
    k = std::min({k, dib.w, dib.h, 64});
    AVFrame* out = av_frame_alloc();
    if (!out) return nullptr;
    out->format = AV_PIX_FMT_BGR0;
    out->width = dib.w / k;
    out->height = dib.h / k;
    if (av_frame_get_buffer(out, 0) < 0) {
        av_frame_free(&out);
        return nullptr;
    }
    auto from = static_cast<const uint8_t*>(dib.bits);
    const size_t line = size_t(dib.w) * 4;
    const uint32_t all = uint32_t(k) * uint32_t(k);
    for (int y = 0; y < out->height; ++y) {
        const uint8_t* top = from + size_t(y) * size_t(k) * line;
        uint8_t* to = out->data[0] + size_t(y) * size_t(out->linesize[0]);
        for (int x = 0; x < out->width; ++x, to += 4) {
            uint32_t b = 0, g = 0, r = 0;
            for (int j = 0; j < k; ++j) {
                const uint8_t* p = top + size_t(j) * line + size_t(x) * size_t(k) * 4;
                for (int i = 0; i < k; ++i, p += 4) {
                    b += p[0];
                    g += p[1];
                    r += p[2];
                }
            }
            to[0] = uint8_t(b / all);
            to[1] = uint8_t(g / all);
            to[2] = uint8_t(r / all);
            to[3] = 255;
        }
    }
    return out;
}

AVFrame* capture_screen(const ScreenItem& item, int box_w, int box_h)
{
    if (item.id.rfind("m:", 0) != 0) return nullptr;
    char* end = nullptr;
    long number = strtol(item.id.c_str() + 2, &end, 10);
    if (end == item.id.c_str() + 2 || *end || number < 1) return nullptr;
    auto all = monitors();
    if (size_t(number) > all.size()) return nullptr;
    const RECT rect = all[size_t(number - 1)].rect;
    int w = rect.right - rect.left, h = rect.bottom - rect.top;
    if (w < 1 || h < 1 || w > 16384 || h > 16384) return nullptr;
    Dib dib(w, h);
    if (!dib.good()) return nullptr;
    HDC screen = GetDC(nullptr);
    if (!screen) return nullptr;
    bool got = BitBlt(dib.dc, 0, 0, w, h, screen, rect.left, rect.top, SRCCOPY | CAPTUREBLT);
    ReleaseDC(nullptr, screen);
    if (got) GdiFlush();
    return got ? small_frame(dib, box_w, box_h) : nullptr;
}

AVFrame* capture_window(const ScreenItem& item, int box_w, int box_h)
{
    if (item.id.rfind("w:", 0) != 0) return nullptr;
    char* end = nullptr;
    unsigned long long number = strtoull(item.id.c_str() + 2, &end, 10);
    if (end == item.id.c_str() + 2 || *end || !number) return nullptr;
    HWND hwnd = reinterpret_cast<HWND>(static_cast<uintptr_t>(number));
    if (!IsWindow(hwnd) || !IsWindowVisible(hwnd) || IsIconic(hwnd)) return nullptr;
    // Another program's window is never asked to paint when it is hung, or for long.
    if (IsHungAppWindow(hwnd)) return nullptr;
    DWORD_PTR answered = 0;
    if (!SendMessageTimeoutW(hwnd, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 50, &answered)) return nullptr;
    int w = 0, h = 0;
    if (!window_size(hwnd, w, h)) return nullptr;
    Dib dib(w, h);
    if (!dib.good()) return nullptr;
    bool got = PrintWindow(hwnd, dib.dc, PW_RENDERFULLCONTENT);
    if (!got) got = PrintWindow(hwnd, dib.dc, 0);
    if (got) GdiFlush();
    return got ? small_frame(dib, box_w, box_h) : nullptr;
}

} // namespace

HMONITOR screen_monitor(int number)
{
    auto all = monitors();
    if (number < 1 || size_t(number) > all.size()) return nullptr;
    return all[size_t(number - 1)].handle;
}

bool screen_asks() { return false; }

std::vector<ScreenItem> screen_items()
{
    dpi_aware();
    std::vector<ScreenItem> out;
    if (testing()) {
        for (HWND hwnd : test_windows()) {
            int w = 0, h = 0;
            std::string title = window_title(hwnd);
            if (title.empty() || !window_size(hwnd, w, h)) continue;
            out.push_back(window_item(hwnd, title, w, h));
        }
        order_used(out);
        if (out.size() > 24) out.resize(24);
        return out;
    }
    auto all = monitors();
    for (size_t i = 0; i < all.size() && out.size() < 24; ++i) {
        int w = all[i].rect.right - all[i].rect.left, h = all[i].rect.bottom - all[i].rect.top;
        if (w < 1 || h < 1) continue;
        ScreenItem item;
        item.id = "m:" + std::to_string(i + 1);
        item.kind = "screen";
        item.name = "Screen " + std::to_string(i + 1);
        item.w = w;
        item.h = h;
        out.push_back(std::move(item));
    }
    if (out.size() >= 24) return out;
    struct Found {
        HWND hwnd;
        std::string title;
        int w, h;
        DWORD pid;
    };
    std::vector<Found> found;
    EnumWindows([](HWND hwnd, LPARAM data) -> BOOL {
        auto& list = *reinterpret_cast<std::vector<Found>*>(reinterpret_cast<void*>(data));
        if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;
        if (hwnd == GetShellWindow()) return TRUE;  // the desktop, which the screens show already
        if (GetWindow(hwnd, GW_OWNER)) return TRUE;
        if (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return TRUE;
        std::string title = window_title(hwnd);
        if (title.empty()) return TRUE;
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (!pid || pid == GetCurrentProcessId() || pid == parent_pid()) return TRUE;
        if (is_cloaked(hwnd)) return TRUE;
        DWORD affinity = 0;
        if (GetWindowDisplayAffinity(hwnd, &affinity) && affinity != 0) return TRUE;
        int w = 0, h = 0;
        if (!window_size(hwnd, w, h)) return TRUE;
        list.push_back({hwnd, std::move(title), w, h, pid});
        return TRUE;
    }, reinterpret_cast<LPARAM>(&found));
    std::vector<ScreenItem> windows;
    windows.reserve(found.size());
    for (auto& f : found) {
        ScreenItem item;
        item.id = "w:" + std::to_string(uintptr_t(f.hwnd));
        item.kind = "window";
        item.name = std::move(f.title);
        item.app = app_of(f.pid);
        item.w = f.w;
        item.h = f.h;
        windows.push_back(std::move(item));
    }
    order_used(windows);
    for (auto& item : windows) {
        if (out.size() >= 24) break;
        out.push_back(std::move(item));
    }
    return out;
}

void screen_used(const std::string& id)
{
    if (id.rfind("w:", 0) != 0) return;
    std::lock_guard lock(used_m);
    std::erase(used_ids, id);
    used_ids.insert(used_ids.begin(), id);
    if (used_ids.size() > 64) used_ids.resize(64);
}

bool screen_size(const std::string& id, int& w, int& h)
{
    for (auto& item : screen_items()) {
        if (item.id == id) {
            w = item.w;
            h = item.h;
            return true;
        }
    }
    return false;
}

AVFrame* screen_picture(const ScreenItem& item, int box_w, int box_h)
{
    dpi_aware();
    if (item.kind == "screen") return testing() ? nullptr : capture_screen(item, box_w, box_h);
    if (item.kind == "window") return capture_window(item, box_w, box_h);
    return nullptr;
}
