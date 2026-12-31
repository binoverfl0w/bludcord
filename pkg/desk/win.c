// Windows: programs that are spoken to, its emoji, its vault for secrets, and its notifications.
#include "desk.h"
#include <windows.h>
#include <d2d1.h>
#include <malloc.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wincodec.h>
#include <wincred.h>

/// UTF-16 with a 0 at its end, to be freed.
static wchar_t *wide(const uint8_t *text, uint64_t len) {
    const int n = len == 0 || len > INT_MAX ? 0 : MultiByteToWideChar(CP_UTF8, 0, (const char *)text, (int)len, NULL, 0);
    wchar_t  *w = calloc((size_t)n + 1, sizeof *w);
    if (w && n) MultiByteToWideChar(CP_UTF8, 0, (const char *)text, (int)len, w, n);
    return w;
}

uint64_t desk_huge(uint64_t on) { (void)on; return 0; }
uint64_t desk_trim(void) { return _heapmin() == 0; }

uint64_t desk_font(const uint8_t *name, uint64_t len, uint8_t *out, uint64_t cap) {
    (void)name; (void)len; (void)out; (void)cap;
    return 0;
}

uint64_t desk_program(uint8_t *out, uint64_t cap) {
    wchar_t     w[2048];
    const DWORD n = GetModuleFileNameW(NULL, w, 2048);
    if (n == 0 || n >= 2048) return 0;
    const int got = WideCharToMultiByte(CP_UTF8, 0, w, (int)n, (char *)out, (int)cap, NULL, NULL);
    return got > 0 ? (uint64_t)got : 0;
}

// Calls, films and voice messages are Linux's for now: no program shares pictures here.
uint64_t desk_film_open(uint64_t slot, const uint8_t *name, uint64_t len) { (void)slot; (void)name; (void)len; return 0; }
uint64_t desk_film_close(uint64_t slot) { (void)slot; return 0; }
uint64_t desk_film_frame(uint64_t slot, uint8_t *out, uint64_t cap) { (void)slot; (void)out; (void)cap; return 0; }

// ---- programs ----

static struct { bool used; HANDLE in, out, process, job; } kids[DESK_CHILDREN];
static SRWLOCK kids_mu = SRWLOCK_INIT;

/// One word of a command line, quoted as the C runtime of the program reads it again. Answers how long it was.
static size_t quote(wchar_t *out, const wchar_t *word) {
    size_t n = 0, slashes = 0;
    out[n++] = L'"';
    for (; *word; word++) {
        if (*word == L'\\') { slashes++; out[n++] = L'\\'; continue; }
        if (*word == L'"') { for (; slashes; slashes--) out[n++] = L'\\'; out[n++] = L'\\'; }
        slashes = 0;
        out[n++] = *word;
    }
    for (; slashes; slashes--) out[n++] = L'\\';
    out[n++] = L'"';
    return n;
}

static void shut(HANDLE *h) {
    if (*h) CloseHandle(*h);
    *h = NULL;
}

uint64_t desk_child_start(const uint8_t *words, uint64_t len, uint64_t at) {
    wchar_t *all = wide(words, len);
    // Every letter could need a slash before it.
    wchar_t *line = all ? calloc(2 * (size_t)len + 512, sizeof *line) : NULL;
    if (!line) { free(all); return 0; }
    const int count = MultiByteToWideChar(CP_UTF8, 0, (const char *)words, (int)len, NULL, 0);
    size_t    n = 0;
    for (int i = 0; i < count; i += (int)wcslen(all + i) + 1) {
        if (n) line[n++] = L' ';
        n += quote(line + n, all + i);
    }

    uint64_t slot = 0;
    AcquireSRWLockExclusive(&kids_mu);
    while (slot < DESK_CHILDREN && kids[slot].used) slot++;
    if (slot < DESK_CHILDREN) kids[slot].used = true;
    ReleaseSRWLockExclusive(&kids_mu);

    SECURITY_ATTRIBUTES pass = { sizeof pass, NULL, TRUE };
    HANDLE              in[2] = {0}, out[2] = {0}, none = NULL;
    PROCESS_INFORMATION got = {0};
    bool                good = slot < DESK_CHILDREN && CreatePipe(&in[1], &in[0], &pass, 1 << 16) && CreatePipe(&out[0], &out[1], &pass, 1 << 16);
    if (good) {
        SetHandleInformation(in[0], HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(out[0], HANDLE_FLAG_INHERIT, 0);
        none = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &pass, OPEN_EXISTING, 0, NULL);
        // There are no numbers for files here, so a browser is told where its pipes are.
        if (at == DESK_AT_PIPES) swprintf(line + n, 128, L" --remote-debugging-io-pipes=%llu,%llu", (unsigned long long)(uintptr_t)in[1], (unsigned long long)(uintptr_t)out[1]);
        // Only these are handed on, whatever else the program has open.
        HANDLE         mine[3] = { in[1], out[1], none };
        STARTUPINFOEXW how = {0};
        SIZE_T         room = 0;
        InitializeProcThreadAttributeList(NULL, 1, 0, &room);
        how.lpAttributeList = malloc(room);
        how.StartupInfo.cb = sizeof how;
        how.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        how.StartupInfo.hStdInput = at == DESK_AT_PIPES ? none : in[1];
        how.StartupInfo.hStdOutput = at == DESK_AT_PIPES ? none : out[1];
        how.StartupInfo.hStdError = none;
        good = how.lpAttributeList && InitializeProcThreadAttributeList(how.lpAttributeList, 1, 0, &room);
        // Without the system's own folder not even its libraries are found.
        wchar_t   around[300] = L"SystemRoot=";
        const int root = (int)wcslen(around);
        GetEnvironmentVariableW(L"SystemRoot", around + root, 300 - root - 2);
        if (good) {
            good = UpdateProcThreadAttribute(how.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, mine, sizeof mine, NULL, NULL) &&
                   CreateProcessW(NULL, line, NULL, NULL, TRUE, EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT, at == DESK_ALONE ? around : NULL, NULL, &how.StartupInfo, &got);
            DeleteProcThreadAttributeList(how.lpAttributeList);
        }
        free(how.lpAttributeList);
    }
    shut(&in[1]);
    shut(&out[1]);
    if (none && none != INVALID_HANDLE_VALUE) CloseHandle(none);
    free(line);
    free(all);
    if (!good) {
        shut(&in[0]);
        shut(&out[0]);
        if (slot < DESK_CHILDREN) kids[slot].used = false;
        return 0;
    }
    // What it starts ends with it, and it with this program.
    HANDLE job = CreateJobObjectW(NULL, NULL);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION rule = {0};
        rule.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        // One that is left alone is given something from a stranger to read: it gets no endless time or memory.
        if (at == DESK_ALONE) {
            rule.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_PROCESS_MEMORY | JOB_OBJECT_LIMIT_PROCESS_TIME;
            rule.BasicLimitInformation.PerProcessUserTimeLimit.QuadPart = 10LL * 10000000;
            rule.ProcessMemoryLimit = (SIZE_T)512 << 20;
        }
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &rule, sizeof rule);
        AssignProcessToJobObject(job, got.hProcess);
    }
    ResumeThread(got.hThread);
    CloseHandle(got.hThread);
    kids[slot].in = in[0];
    kids[slot].out = out[0];
    kids[slot].process = got.hProcess;
    kids[slot].job = job;
    return slot + 1;
}

uint64_t desk_child_say(uint64_t id, const uint8_t *text, uint64_t len) {
    if (id == 0 || id > DESK_CHILDREN) return 0;
    for (uint64_t at = 0; at < len;) {
        DWORD       n = 0;
        const DWORD most = len - at > (1 << 20) ? 1 << 20 : (DWORD)(len - at);
        if (!kids[id - 1].in || !WriteFile(kids[id - 1].in, text + at, most, &n, NULL)) return 0;
        at += n;
    }
    return 1;
}

uint64_t desk_child_hush(uint64_t id) {
    if (id == 0 || id > DESK_CHILDREN) return 0;
    shut(&kids[id - 1].in);
    return 1;
}

uint64_t desk_child_hear(uint64_t id, uint8_t *out, uint64_t cap, uint64_t ms) {
    if (id == 0 || id > DESK_CHILDREN) return 0;
    if (ms != DESK_QUIET) {
        // A pipe can not be waited for with a limit, so it is looked at now and then.
        DWORD there = 0;
        for (uint64_t gone = 0;; gone += 10) {
            if (!PeekNamedPipe(kids[id - 1].out, NULL, 0, NULL, &there, NULL)) return 0;
            if (there) break;
            if (gone >= ms) return DESK_QUIET;
            Sleep(10);
        }
    }
    DWORD n = 0;
    return ReadFile(kids[id - 1].out, out, cap > (1 << 20) ? 1 << 20 : (DWORD)cap, &n, NULL) ? n : 0;
}

uint64_t desk_child_end(uint64_t id, uint64_t ms) {
    if (id == 0 || id > DESK_CHILDREN) return 0;
    desk_child_hush(id);
    DWORD      code = 1;
    const bool gone = WaitForSingleObject(kids[id - 1].process, ms > 60000 ? 60000 : (DWORD)ms) == WAIT_OBJECT_0;
    if (gone) GetExitCodeProcess(kids[id - 1].process, &code);
    else TerminateProcess(kids[id - 1].process, 1);
    shut(&kids[id - 1].job);
    WaitForSingleObject(kids[id - 1].process, 5000);
    shut(&kids[id - 1].process);
    shut(&kids[id - 1].out);
    AcquireSRWLockExclusive(&kids_mu);
    kids[id - 1].used = false;
    ReleaseSRWLockExclusive(&kids_mu);
    return gone && code == 0;
}

// ---- secrets ----

uint64_t desk_secret_keep(const uint8_t *name, uint64_t len, const uint8_t *secret, uint64_t n) {
    wchar_t *w = wide(name, len);
    if (!w || n > CRED_MAX_CREDENTIAL_BLOB_SIZE) { free(w); return 0; }
    CREDENTIALW c = { .Type = CRED_TYPE_GENERIC, .TargetName = w, .UserName = w, .CredentialBlob = (LPBYTE)secret, .CredentialBlobSize = (DWORD)n, .Persist = CRED_PERSIST_LOCAL_MACHINE };
    const bool  good = CredWriteW(&c, 0);
    free(w);
    return good;
}

uint64_t desk_secret_read(const uint8_t *name, uint64_t len, uint8_t *out, uint64_t cap) {
    wchar_t     *w = wide(name, len);
    CREDENTIALW *c = NULL;
    uint64_t     n = 0;
    if (w && CredReadW(w, CRED_TYPE_GENERIC, 0, &c)) {
        if (c->CredentialBlobSize <= cap) { n = c->CredentialBlobSize; memcpy(out, c->CredentialBlob, n); }
        SecureZeroMemory(c->CredentialBlob, c->CredentialBlobSize);
        CredFree(c);
    }
    free(w);
    return n;
}

uint64_t desk_secret_forget(const uint8_t *name, uint64_t len) {
    wchar_t   *w = wide(name, len);
    const bool good = w && CredDeleteW(w, CRED_TYPE_GENERIC, 0);
    free(w);
    return good;
}

// ---- notifications ----

typedef struct { wchar_t title[64], body[256]; } Note;

/// One belongs to a sign beside the clock, so there is one for as long as the note is shown.
static DWORD WINAPI show_note(void *arg) {
    Note *note = arg;
    HWND  w = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, GetModuleHandleW(NULL), NULL);
    if (w) {
        NOTIFYICONDATAW d = { .cbSize = sizeof d, .hWnd = w, .uID = 1, .uFlags = NIF_ICON | NIF_TIP | NIF_INFO, .hIcon = LoadIconW(NULL, IDI_APPLICATION), .dwInfoFlags = NIIF_NONE | NIIF_RESPECT_QUIET_TIME };
        wcscpy(d.szTip, L"bludcord");
        wcscpy(d.szInfoTitle, note->title);
        wcscpy(d.szInfo, note->body);
        Shell_NotifyIconW(NIM_ADD, &d);
        const ULONGLONG by = GetTickCount64() + 8000;
        for (ULONGLONG now; (now = GetTickCount64()) < by;) {
            MSG m;
            MsgWaitForMultipleObjects(0, NULL, FALSE, (DWORD)(by - now), QS_ALLINPUT);
            while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
        }
        Shell_NotifyIconW(NIM_DELETE, &d);
        DestroyWindow(w);
    }
    free(note);
    return 0;
}

uint64_t desk_notify(const uint8_t *title, uint64_t title_len, const uint8_t *body, uint64_t body_len) {
    wchar_t *t = wide(title, title_len), *b = wide(body, body_len);
    Note    *note = calloc(1, sizeof *note);
    HANDLE   thread = NULL;
    if (t && b && note) {
        wcsncpy(note->title, t, 63);
        // Without words there is no note.
        wcsncpy(note->body, *b ? b : L" ", 255);
        thread = CreateThread(NULL, 0, show_note, note, 0, NULL);
    }
    free(t);
    free(b);
    if (!thread) { free(note); return 0; }
    CloseHandle(thread);
    return 1;
}

// ---- emoji ----

// Microsoft has Direct2D and DirectWrite for C++ alone. This is all that is needed of them: places in the
// tables of their objects.
extern HRESULT WINAPI DWriteCreateFactory(int kind, const IID *what, IUnknown **out);
#define CALL(p, place, back, ...) ((back(STDMETHODCALLTYPE *)(void *, __VA_ARGS__))(*(void ***)(p))[place])
#define CALL0(p, place, back) ((back(STDMETHODCALLTYPE *)(void *))(*(void ***)(p))[place])
enum {
    WRITE_TEXT_FORMAT = 15,
    DRAW_ON_PICTURE = 13,
    TARGET_BRUSH = 8, TARGET_TEXT = 27, TARGET_CLEAR = 47, TARGET_BEGIN = 48, TARGET_END = 49,
};

// ---- fonts ----

enum {
    WRITE_ALL_FONTS = 3,
    FONTS_COUNT = 3, FONTS_FAMILY = 4,
    FAMILY_NAMES = 6, FAMILY_FONT = 7,
    NAMES_FIND = 4, NAMES_TEXT = 8,
    FONT_IS_SIGNS = 7, FONT_HAS = 12, FONT_FACE = 13,
    FACE_METRICS = 10, FACE_GLYPHS = 11,
};
/// What DirectWrite tells of a glyph.
typedef struct { INT32 left; UINT32 wide; INT32 right, top; UINT32 high; INT32 bottom, origin; } GlyphSize;

/// Whether an `i` takes as much room as an `M`.
static bool all_as_wide(void *font) {
    void *face = NULL;
    if (FAILED(CALL(font, FONT_FACE, HRESULT, void **)(font, &face)) || !face) return false;
    static const UINT32 two[2] = { 'i', 'M' };
    UINT16              glyphs[2] = { 0 };
    GlyphSize           size[2] = { 0 };
    const bool good = SUCCEEDED(CALL(face, FACE_GLYPHS, HRESULT, const UINT32 *, UINT32, UINT16 *)(face, two, 2, glyphs)) &&
        SUCCEEDED(CALL(face, FACE_METRICS, HRESULT, const UINT16 *, UINT32, GlyphSize *, BOOL)(face, glyphs, 2, size, FALSE));
    IUnknown_Release((IUnknown *)face);
    return good && size[0].wide != 0 && size[0].wide == size[1].wide;
}

uint64_t desk_families(uint8_t *out, uint64_t cap) {
    static const GUID write_id = { 0xb859ee5a, 0xd838, 0x4b5b, { 0xa2, 0xe8, 0x1a, 0xdc, 0x7d, 0x93, 0xdb, 0x48 } };
    IUnknown *write = NULL;
    void     *all = NULL;
    uint64_t  n = 0;
    if (!out || FAILED(DWriteCreateFactory(0, &write_id, &write)) || !write) return 0;
    if (FAILED(CALL(write, WRITE_ALL_FONTS, HRESULT, void **, BOOL)(write, &all, FALSE))) all = NULL;
    const UINT32 count = all ? CALL0(all, FONTS_COUNT, UINT32)(all) : 0;
    for (UINT32 i = 0; i < count; i++) {
        void *family = NULL, *names = NULL, *font = NULL;
        if (FAILED(CALL(all, FONTS_FAMILY, HRESULT, UINT32, void **)(all, i, &family)) || !family) continue;
        wchar_t text[256] = { 0 };
        UINT32  at = 0;
        BOOL    there = FALSE, latin = FALSE;
        if (SUCCEEDED(CALL(family, FAMILY_NAMES, HRESULT, void **)(family, &names)) && names) {
            if (FAILED(CALL(names, NAMES_FIND, HRESULT, const wchar_t *, UINT32 *, BOOL *)(names, L"en-us", &at, &there)) || !there) at = 0;
            if (FAILED(CALL(names, NAMES_TEXT, HRESULT, UINT32, wchar_t *, UINT32)(names, at, text, 256))) text[0] = 0;
            IUnknown_Release((IUnknown *)names);
        }
        if (text[0] && SUCCEEDED(CALL(family, FAMILY_FONT, HRESULT, int, int, int, void **)(family, 400, 5, 0, &font)) && font) {
            const bool signs = CALL0(font, FONT_IS_SIGNS, BOOL)(font);
            if (FAILED(CALL(font, FONT_HAS, HRESULT, UINT32, BOOL *)(font, 'a', &latin))) latin = FALSE;
            char      name[768];
            const int len = WideCharToMultiByte(CP_UTF8, 0, text, -1, name, sizeof name, NULL, NULL) - 1;
            if (!signs && latin && len > 0 && n + (uint64_t)len + 2 <= cap) {
                out[n++] = all_as_wide(font) ? '=' : ' ';
                memcpy(out + n, name, (size_t)len);
                n += (uint64_t)len;
                out[n++] = '\n';
            }
            IUnknown_Release((IUnknown *)font);
        }
        IUnknown_Release((IUnknown *)family);
    }
    if (all) IUnknown_Release((IUnknown *)all);
    IUnknown_Release(write);
    return n;
}

/// The windows here load a font by its family alone, which gives the upright one.
uint64_t desk_slanted(const uint8_t *name, uint64_t len, uint64_t bold, uint8_t *out, uint64_t cap) {
    (void)name; (void)len; (void)bold; (void)out; (void)cap;
    return 0;
}

// ---- drawing an emoji ----

enum { WIDE = 256 };
/// What emoji are drawn with. It is made once: making it takes far longer than drawing with it.
static struct {
    IWICBitmap *board;
    void       *how, *target, *ink;
} brushes;
static SRWLOCK   brushes_lock = SRWLOCK_INIT;
static INIT_ONCE brushes_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK make_brushes(INIT_ONCE *once, void *arg, void **out) {
    (void)once; (void)arg; (void)out;
    static const GUID write_id = { 0xb859ee5a, 0xd838, 0x4b5b, { 0xa2, 0xe8, 0x1a, 0xdc, 0x7d, 0x93, 0xdb, 0x48 } };
    static const GUID draw_id = { 0x06152247, 0x6f50, 0x465a, { 0x92, 0x45, 0x11, 0x8b, 0xfd, 0x3b, 0x60, 0x07 } };
    static const D2D1_RENDER_TARGET_PROPERTIES props = {
        .type = D2D1_RENDER_TARGET_TYPE_SOFTWARE, .pixelFormat = { DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED }, .dpiX = 96, .dpiY = 96,
    };
    static const D2D1_COLOR_F grey = { 0.5f, 0.5f, 0.5f, 1 };
    // Every thread that has not chosen otherwise can use COM from here on, until the program ends.
    CO_MTA_USAGE_COOKIE keep;
    if (FAILED(CoIncrementMTAUsage(&keep))) return TRUE;
    IUnknown           *write = NULL;
    IWICImagingFactory *wic = NULL;
    void               *draw = NULL;
    if (SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &draw_id, NULL, &draw)) &&
        SUCCEEDED(DWriteCreateFactory(0, &write_id, &write)) &&
        SUCCEEDED(CALL(write, WRITE_TEXT_FORMAT, HRESULT, const wchar_t *, void *, int, int, int, float, const wchar_t *, void **)(write, L"Segoe UI Emoji", NULL, 400, 0, 5, 144.0f, L"en-us", &brushes.how)) &&
        SUCCEEDED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&wic)) &&
        SUCCEEDED(IWICImagingFactory_CreateBitmap(wic, WIDE, WIDE, &GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnDemand, &brushes.board)) &&
        SUCCEEDED(CALL(draw, DRAW_ON_PICTURE, HRESULT, IWICBitmap *, const D2D1_RENDER_TARGET_PROPERTIES *, void **)(draw, brushes.board, &props, &brushes.target)))
        CALL(brushes.target, TARGET_BRUSH, HRESULT, const D2D1_COLOR_F *, const void *, void **)(brushes.target, &grey, NULL, &brushes.ink);
    // What was made holds on to these itself.
    if (wic) IUnknown_Release((IUnknown *)wic);
    if (write) IUnknown_Release(write);
    if (draw) IUnknown_Release((IUnknown *)draw);
    return TRUE;
}

uint64_t desk_emoji(const uint8_t *text, uint64_t len, uint64_t size, uint8_t *out, uint64_t cap) {
    if (!text || len == 0 || len > 128 || size == 0 || size > 512 || !out || cap < size * size * 4) return 0;
    InitOnceExecuteOnce(&brushes_once, make_brushes, NULL, NULL);
    if (!brushes.ink) return 0;
    uint64_t           ok = 0;
    wchar_t           *w = wide(text, len);
    uint8_t           *px = malloc(WIDE * WIDE * 4);
    const D2D1_RECT_F  all = { 8, 8, 4096, WIDE };
    const D2D1_COLOR_F clear = { 0, 0, 0, 0 };
    if (w && px) {
        AcquireSRWLockExclusive(&brushes_lock);
        void *const on = brushes.target;
        CALL0(on, TARGET_BEGIN, void)(on);
        CALL(on, TARGET_CLEAR, void, const D2D1_COLOR_F *)(on, &clear);
        // 4: in colour.
        CALL(on, TARGET_TEXT, void, const wchar_t *, UINT32, void *, const D2D1_RECT_F *, void *, int, int)(on, w, (UINT32)wcslen(w), brushes.how, &all, brushes.ink, 4, 0);
        const bool drawn = SUCCEEDED(CALL(on, TARGET_END, HRESULT, UINT64 *, UINT64 *)(on, NULL, NULL)) && SUCCEEDED(IWICBitmap_CopyPixels(brushes.board, NULL, WIDE * 4, WIDE * WIDE * 4, px));
        ReleaseSRWLockExclusive(&brushes_lock);
        ok = drawn && desk_fit(px, WIDE, WIDE, WIDE * 4, true, (uint32_t)size, out);
    }
    free(px);
    free(w);
    return ok;
}

// ---- a copied picture ----

/// The PNG that was made last, until it is taken. Its memory can be longer than it is.
static HGLOBAL  picture;
static uint64_t picture_len;

/// Writes `from` as a PNG into memory of its own and says how long it is. NULL when that does not work.
static HGLOBAL png_of(IWICImagingFactory *wic, IWICBitmap *from, uint64_t *len) {
    IStream               *s = NULL;
    IWICBitmapEncoder     *png = NULL;
    IWICBitmapFrameEncode *page = NULL;
    HGLOBAL                out = NULL;
    STATSTG                size;
    bool                   good = false;
    // What is behind the stream has to outlive it.
    if (SUCCEEDED(CreateStreamOnHGlobal(NULL, FALSE, &s)) &&
        SUCCEEDED(IWICImagingFactory_CreateEncoder(wic, &GUID_ContainerFormatPng, NULL, &png)) &&
        SUCCEEDED(IWICBitmapEncoder_Initialize(png, s, WICBitmapEncoderNoCache)) &&
        SUCCEEDED(IWICBitmapEncoder_CreateNewFrame(png, &page, NULL)) &&
        SUCCEEDED(IWICBitmapFrameEncode_Initialize(page, NULL)) &&
        SUCCEEDED(IWICBitmapFrameEncode_WriteSource(page, (IWICBitmapSource *)from, NULL)) &&
        SUCCEEDED(IWICBitmapFrameEncode_Commit(page)) &&
        SUCCEEDED(IWICBitmapEncoder_Commit(png)) &&
        SUCCEEDED(IStream_Stat(s, &size, STATFLAG_NONAME))) {
        *len = size.cbSize.QuadPart;
        good = true;
    }
    if (page) IWICBitmapFrameEncode_Release(page);
    if (png) IWICBitmapEncoder_Release(png);
    if (s) { (void)GetHGlobalFromStream(s, &out); IStream_Release(s); }
    if (out && !good) { GlobalFree(out); out = NULL; }
    return out;
}

uint64_t desk_picture_make(void) {
    if (picture) { GlobalFree(picture); picture = NULL; }
    const HRESULT       com = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    IWICImagingFactory *wic = NULL;
    IWICBitmap         *map = NULL;
    if (SUCCEEDED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&wic))) {
        // Another program may just be looking at the clipboard.
        bool open = false;
        for (int i = 0; i < 20 && !(open = OpenClipboard(NULL)); i++) Sleep(10);
        if (open) {
            // Windows makes this one out of every other kind of bitmap. Most leave its fourth byte at 0 and mean solid.
            const HBITMAP held = (HBITMAP)GetClipboardData(CF_BITMAP);
            if (held && FAILED(IWICImagingFactory_CreateBitmapFromHBITMAP(wic, held, NULL, WICBitmapIgnoreAlpha, &map))) map = NULL;
            CloseClipboard();
        }
        if (map) { picture = png_of(wic, map, &picture_len); IWICBitmap_Release(map); }
        IWICImagingFactory_Release(wic);
    }
    if (SUCCEEDED(com)) CoUninitialize();
    return picture ? picture_len : 0;
}

uint64_t desk_picture_take(uint8_t *out, uint64_t cap) {
    if (!picture) return 0;
    const uint64_t n = picture_len;
    const void    *from = n <= cap ? GlobalLock(picture) : NULL;
    if (from) { memcpy(out, from, (size_t)n); GlobalUnlock(picture); }
    GlobalFree(picture);
    picture = NULL;
    return from ? n : 0;
}
