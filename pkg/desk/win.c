// Windows: programs that are spoken to, its emoji, its vault for secrets, and its notifications.
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef COBJMACROS
#define COBJMACROS
#endif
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
#include <winreg.h>

uint64_t desk_wake(void);

// Raw input keeps a single-key binding available while the foreground app still gets its keystrokes.
#define SHORTCUT_LIMIT 32u
#define SHORTCUT_F1 0x100u
#define SHORTCUT_CONTROL 1u
#define SHORTCUT_SHIFT 2u
#define SHORTCUT_ALT 4u
#define SHORTCUT_WIN 8u
static HWND shortcut_window;
static uint64_t shortcut_chords[SHORTCUT_LIMIT];
static bool shortcut_down[256];
static uint8_t shortcut_queue[SHORTCUT_LIMIT];
static unsigned shortcut_read, shortcut_count;

static UINT shortcut_vk(RAWKEYBOARD key) {
    if (key.VKey == VK_SHIFT) return key.MakeCode == 0x36 ? VK_RSHIFT : VK_LSHIFT;
    if (key.VKey == VK_CONTROL) return key.Flags & RI_KEY_E0 ? VK_RCONTROL : VK_LCONTROL;
    if (key.VKey == VK_MENU) return key.Flags & RI_KEY_E0 ? VK_RMENU : VK_LMENU;
    return key.VKey;
}

static bool shortcut_backslash(UINT vk, HKL layout) {
    return vk >= VK_OEM_1 && MapVirtualKeyExW(vk, MAPVK_VK_TO_CHAR, layout) == '\\';
}

uint64_t desk_backslash_bindable(void) {
    HKL layout = GetKeyboardLayout(0);
    for (UINT vk = VK_OEM_1; vk < 255; vk++) {
        if (shortcut_backslash(vk, layout)) return 1;
    }
    return 0;
}

static uint32_t shortcut_key(UINT vk) {
    if (vk >= 'A' && vk <= 'Z') return vk + ('a' - 'A');
    if (vk >= '0' && vk <= '9') return vk;
    if (vk >= VK_F1 && vk <= VK_F12) return SHORTCUT_F1 + vk - VK_F1;
    if (vk >= VK_OEM_1) {
        DWORD thread = GetWindowThreadProcessId(GetForegroundWindow(), NULL);
        if (shortcut_backslash(vk, GetKeyboardLayout(thread))) return '\\';
    }
    return 0;
}

static void shortcut_input(LPARAM lp) {
    RAWINPUT input;
    UINT size = sizeof(input);
    if (GetRawInputData((HRAWINPUT)lp, RID_INPUT, &input, &size, sizeof(input.header)) == (UINT)-1
        || input.header.dwType != RIM_TYPEKEYBOARD) return;

    UINT vk = shortcut_vk(input.data.keyboard);
    if (vk >= 255) return;
    bool was_down = shortcut_down[vk];
    bool down = (input.data.keyboard.Flags & RI_KEY_BREAK) == 0;
    shortcut_down[vk] = down;
    if (!down || was_down) return;

    uint32_t key = shortcut_key(vk);
    if (!key) return;
    bool ctrl = shortcut_down[VK_LCONTROL] || shortcut_down[VK_RCONTROL];
    if (ctrl && shortcut_down[VK_RMENU]) return; // AltGr produces text.
    uint32_t mods = 0;
    if (ctrl) mods |= SHORTCUT_CONTROL;
    if (shortcut_down[VK_LSHIFT] || shortcut_down[VK_RSHIFT]) mods |= SHORTCUT_SHIFT;
    if (shortcut_down[VK_LMENU] || shortcut_down[VK_RMENU]) mods |= SHORTCUT_ALT;
    if (shortcut_down[VK_LWIN] || shortcut_down[VK_RWIN]) mods |= SHORTCUT_WIN;
    uint64_t chord = key | ((uint64_t)mods << 32);
    for (unsigned i = 0; i < SHORTCUT_LIMIT; i++) {
        if (shortcut_chords[i] != chord) continue;
        if (shortcut_count == SHORTCUT_LIMIT) return;
        shortcut_queue[(shortcut_read + shortcut_count++) % SHORTCUT_LIMIT] = (uint8_t)(i + 1);
        desk_wake();
        return;
    }
}

static LRESULT CALLBACK shortcut_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_INPUT) shortcut_input(lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

uint64_t desk_shortcuts_set(const uint64_t *chords, uint64_t count) {
    bool any = false;
    memset(shortcut_chords, 0, sizeof(shortcut_chords));
    shortcut_count = shortcut_read = 0;
    if (count > SHORTCUT_LIMIT) count = SHORTCUT_LIMIT;
    for (unsigned i = 0; i < count; i++) {
        shortcut_chords[i] = chords[i];
        any |= chords[i] != 0;
    }
    // Generic Desktop / Keyboard.
    if (!any) {
        if (shortcut_window) {
            RAWINPUTDEVICE input = {1, 6, RIDEV_REMOVE, NULL};
            RegisterRawInputDevices(&input, 1, sizeof(input));
            DestroyWindow(shortcut_window);
            shortcut_window = NULL;
        }
        return 0;
    }
    if (shortcut_window) return 1;

    const wchar_t *name = L"BludcordShortcutWindow";
    HINSTANCE instance = GetModuleHandleW(NULL);
    WNDCLASSW cls = { .lpfnWndProc = shortcut_proc, .hInstance = instance, .lpszClassName = name };
    if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return 0;
    shortcut_window = CreateWindowExW(0, name, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, instance, NULL);
    if (!shortcut_window) return 0;
    for (unsigned vk = 0; vk < 256; vk++) shortcut_down[vk] = (GetAsyncKeyState((int)vk) & 0x8000) != 0;
    RAWINPUTDEVICE input = {1, 6, RIDEV_INPUTSINK, shortcut_window};
    if (RegisterRawInputDevices(&input, 1, sizeof(input))) return 1;
    DestroyWindow(shortcut_window);
    shortcut_window = NULL;
    return 0;
}

uint64_t desk_shortcut_take(void) {
    if (!shortcut_count) return 0;
    uint8_t id = shortcut_queue[shortcut_read];
    shortcut_read = (shortcut_read + 1) % SHORTCUT_LIMIT;
    shortcut_count--;
    return id;
}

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

// The user's chosen browser for https addresses: the ProgId under UserChoice and the program that
// its open command names. Only read, never written.
uint64_t desk_browser_default(uint8_t *out, uint64_t cap) {
    HKEY  key = NULL;
    wchar_t prog[256];
    DWORD   kind = 0, size = (DWORD)sizeof prog;
    LONG    r = RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\Shell\\Associations\\UrlAssociations\\https\\UserChoice", 0, KEY_READ, &key);
    if (r != ERROR_SUCCESS) return 0;
    r = RegQueryValueExW(key, L"ProgId", NULL, &kind, (BYTE *)prog, &size);
    RegCloseKey(key);
    if (r != ERROR_SUCCESS || kind != REG_SZ || size < 2 || size > (DWORD)sizeof prog) return 0;
    prog[size / sizeof(wchar_t) - 1] = 0;

    wchar_t command[512] = L"";
    swprintf(command, 512, L"%ls\\shell\\open\\command", prog);
    command[511] = 0;
    key = NULL;
    r = RegOpenKeyExW(HKEY_CLASSES_ROOT, command, 0, KEY_READ, &key);
    if (r != ERROR_SUCCESS) return 0;
    wchar_t cmd[2048];
    kind = 0;
    size = (DWORD)sizeof cmd;
    r = RegQueryValueExW(key, NULL, NULL, &kind, (BYTE *)cmd, &size);
    RegCloseKey(key);
    if (r != ERROR_SUCCESS || kind != REG_SZ || size < 2 || size > (DWORD)sizeof cmd) return 0;
    cmd[size / sizeof(wchar_t) - 1] = 0;

    wchar_t expanded[2048];
    if (wcsstr(cmd, L"%")) {
        const DWORD n = ExpandEnvironmentStringsW(cmd, expanded, 2048);
        if (n == 0 || n > (DWORD)2048) return 0;
    } else {
        wcscpy(expanded, cmd);
    }
    const wchar_t *p = expanded;
    while (*p == L' ' || *p == L'\t') p++;
    wchar_t exe[2048];
    size_t  n = 0;
    if (*p == L'"') {
        p++;
        while (*p && *p != L'"' && n < 2047) exe[n++] = *p++;
    } else {
        while (*p && *p != L' ' && *p != L'\t' && n < 2047) exe[n++] = *p++;
    }
    exe[n] = 0;
    if (n == 0) return 0;
    const int got = WideCharToMultiByte(CP_UTF8, 0, exe, (int)n, (char *)out, (int)cap, NULL, NULL);
    return got > 0 ? (uint64_t)got : 0;
}

// ---- moving pictures ----

// Named memory of each that both programs have mapped. `helpers/av/PROTOCOL.md` has the layout.
#define FILMS 32
static struct { const uint8_t *at; uint64_t size; } film[FILMS];

uint64_t desk_film_close(uint64_t slot) {
    if (slot < FILMS && film[slot].at) {
        UnmapViewOfFile(film[slot].at);
        film[slot].at = NULL;
        film[slot].size = 0;
    }
    return 0;
}

uint64_t desk_film_open(uint64_t slot, const uint8_t *name, uint64_t len) {
    static const char ours[] = "Local\\bludcord-av-";
    const uint64_t head = sizeof ours - 1;
    if (slot >= FILMS || !name || len <= head || len >= 4096 || memcmp(name, ours, (size_t)head) != 0) return 0;
    // Only one name of this program's own, and nothing that could lead out of its folder.
    if (memchr(name, 0, (size_t)len) || memchr(name + head, '\\', (size_t)(len - head))) return 0;
    wchar_t *w = wide(name, len);
    if (!w) return 0;
    desk_film_close(slot);
    HANDLE map = OpenFileMappingW(FILE_MAP_READ, FALSE, w);
    free(w);
    if (!map) return 0;
    void *at = MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0);
    CloseHandle(map);
    if (!at) return 0;
    MEMORY_BASIC_INFORMATION where;
    const SIZE_T got = VirtualQuery(at, &where, sizeof where);
    if (got != sizeof where || where.State != MEM_COMMIT || where.RegionSize < 64) {
        UnmapViewOfFile(at);
        return 0;
    }
    film[slot].at = at;
    film[slot].size = (uint64_t)where.RegionSize;
    return 1;
}

uint64_t desk_film_frame(uint64_t slot, uint8_t *out, uint64_t cap) {
    if (slot >= FILMS || !film[slot].at) return 0;
    return desk_film_picture(film[slot].at, film[slot].size, out, cap);
}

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

/// Ends every process of a job and waits for them to be gone, so that their files can be removed.
static void end_job(HANDLE *job) {
    if (!*job) return;
    TerminateJobObject(*job, 1);
    for (int i = 0; i < 200; i++) {
        JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info;
        if (!QueryInformationJobObject(*job, JobObjectBasicAccountingInformation, &info, sizeof info, NULL) || info.ActiveProcesses == 0) break;
        Sleep(10);
    }
    CloseHandle(*job);
    *job = NULL;
}

uint64_t desk_child_start(const uint8_t *words, uint64_t len, uint64_t at) {
    wchar_t *all = wide(words, len);
    if (!all) return 0;
    const int count = MultiByteToWideChar(CP_UTF8, 0, (const char *)words, (int)len, NULL, 0);
    // Every letter could need a slash before it, every word has two quotes and a space, and the pipes stand after the first.
    size_t many = 0;
    for (int i = 0; i < count; i += (int)wcslen(all + i) + 1) many++;
    const size_t room = 2 * (size_t)count + 3 * many + 128 + 1;
    wchar_t     *line = calloc(room, sizeof *line);
    if (!line) { free(all); return 0; }
    size_t    n = 0, after_program = 0;
    for (int i = 0; i < count; i += (int)wcslen(all + i) + 1) {
        if (n) line[n++] = L' ';
        n += quote(line + n, all + i);
        if (i == 0) after_program = n;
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
        // There are no numbers for files here, so a browser is told where its pipes are. Right after
        // the program, before every other word, so that a URL never hides this switch.
        if (at == DESK_AT_PIPES) {
            wchar_t    pipes[128];
            const int  added = swprintf(pipes, 128, L" --remote-debugging-io-pipes=%llu,%llu", (unsigned long long)(uintptr_t)in[1], (unsigned long long)(uintptr_t)out[1]);
            if (added > 0 && after_program > 0 && n + (size_t)added < room) {
                memmove(line + after_program + added, line + after_program, (n - after_program + 1) * sizeof(wchar_t));
                memcpy(line + after_program, pipes, (size_t)added * sizeof(wchar_t));
                n += (size_t)added;
            }
        }
        // Only these are handed on, whatever else the program has open.
        HANDLE         mine[3] = { in[1], out[1], none };
        STARTUPINFOEXW how = {0};
        SIZE_T         need = 0;
        InitializeProcThreadAttributeList(NULL, 1, 0, &need);
        how.lpAttributeList = malloc(need);
        how.StartupInfo.cb = sizeof how;
        how.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        how.StartupInfo.hStdInput = at == DESK_AT_PIPES ? none : in[1];
        how.StartupInfo.hStdOutput = at == DESK_AT_PIPES ? none : out[1];
        how.StartupInfo.hStdError = none;
        good = how.lpAttributeList && InitializeProcThreadAttributeList(how.lpAttributeList, 1, 0, &need);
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
    end_job(&kids[id - 1].job);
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

/// The program's own icon, which is resource 1 of the exe. Without one, the system's sign.
static HICON app_icon(int cx, int cy, bool *owned) {
    HICON ic = (HICON)LoadImageW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1), IMAGE_ICON, cx, cy, LR_DEFAULTCOLOR);
    if (ic) {
        if (owned) *owned = true;
        return ic;
    }
    if (owned) *owned = false;
    return LoadIconW(NULL, IDI_APPLICATION);
}

/// The size of an icon beside the clock, at the system's DPI.
static void icon_size(int *cx, int *cy) {
    UINT dpi = GetDpiForSystem();
    if (dpi < 48) dpi = 96;
    *cx = GetSystemMetricsForDpi(SM_CXSMICON, dpi);
    *cy = GetSystemMetricsForDpi(SM_CYSMICON, dpi);
    if (*cx < 1) *cx = 16;
    if (*cy < 1) *cy = 16;
}

typedef struct { wchar_t title[64], body[256]; } Note;

/// As much of a text as there is room for, never half of a sign that takes two places.
static void fit_text(wchar_t *out, size_t room, const wchar_t *from) {
    size_t n = wcslen(from);
    if (n >= room) {
        n = room - 2;
        if (from[n - 1] >= 0xD800 && from[n - 1] < 0xDC00) n--;
        out[n] = 0x2026;
        out[n + 1] = 0;
    } else out[n] = 0;
    memcpy(out, from, n * sizeof *out);
}

/// One belongs to a sign beside the clock, so there is one for as long as the note is shown.
static DWORD WINAPI show_note(void *arg) {
    Note *note = arg;
    int   cx = 16, cy = 16;
    icon_size(&cx, &cy);
    bool  owned = false;
    HICON icon = app_icon(cx, cy, &owned);
    HWND  w = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, GetModuleHandleW(NULL), NULL);
    if (w) {
        NOTIFYICONDATAW d = { .cbSize = sizeof d, .hWnd = w, .uID = 1, .uFlags = NIF_ICON | NIF_TIP | NIF_INFO, .hIcon = icon, .dwInfoFlags = NIIF_NONE | NIIF_RESPECT_QUIET_TIME };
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
    if (owned && icon) DestroyIcon(icon);
    free(note);
    return 0;
}

uint64_t desk_notify(const uint8_t *title, uint64_t title_len, const uint8_t *body, uint64_t body_len) {
    wchar_t *t = wide(title, title_len), *b = wide(body, body_len);
    Note    *note = calloc(1, sizeof *note);
    HANDLE   thread = NULL;
    if (t && b && note) {
        fit_text(note->title, 64, t);
        // Without words there is no note.
        fit_text(note->body, 256, *b ? b : L" ");
        thread = CreateThread(NULL, 0, show_note, note, 0, NULL);
    }
    free(t);
    free(b);
    if (!thread) { free(note); return 0; }
    CloseHandle(thread);
    return 1;
}

// ---- the notification area ----

// A hidden top-level window of the UI thread for the icon's clicks and the desktop's broadcasts.
// Its messages are pumped by the thread that made it, the one that runs the program's window.
#define TRAY_CLASS L"BludcordTrayWindow"
#define TRAY_CALL (WM_APP + 0x60)
#define TRAY_LINES 4
#define TRAY_LINE_MAX 64
static struct {
    HWND    hwnd;
    HICON   icon;
    bool    icon_owned;
    bool    added;
    UINT    taskbar;
    UINT    show;
    wchar_t key[256];
    wchar_t tip[128];
    wchar_t lines[TRAY_LINES][TRAY_LINE_MAX];
    int     count;
} tray;
static volatile LONG tray_pending;

/// What this user's copy of the program is called, apart for each test tray that is asked for.
static void instance_key(wchar_t *out, size_t cap) {
    wchar_t user[128] = L"user";
    DWORD   n = 128;
    if (!GetUserNameW(user, &n) || user[0] == 0) wcscpy(user, L"user");
    wchar_t tag[64] = L"";
    DWORD   got = GetEnvironmentVariableW(L"BLUDCORD_TEST_TRAY", tag, 64);
    size_t  w = 0;
    if (got > 0 && got < 64 && !(got == 1 && tag[0] == L'0')) {
        for (DWORD i = 0; i < got && w < 40; i++) {
            wchar_t c = tag[i];
            if ((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') || c == L'-') tag[w++] = c;
        }
        if (w == 0) { tag[0] = L't'; tag[1] = L'e'; tag[2] = L's'; tag[3] = L't'; w = 4; }
    }
    tag[w] = 0;
    wchar_t all[256];
    wcscpy(all, L"bludcord");
    if (w > 0) { wcscat(all, L"-test-"); wcscat(all, tag); }
    wcscat(all, L"-");
    wcscat(all, user);
    wcsncpy(out, all, cap - 1);
    out[cap - 1] = 0;
}

static void tray_request(uint64_t what) {
    InterlockedExchange(&tray_pending, (LONG)what);
    desk_wake();
}

/// For the tests: Explorer does not answer in the first four seconds.
static bool tray_late(void) {
    static ULONGLONG first = 0;
    if (first == 0) first = GetTickCount64();
    return GetTickCount64() - first < 4000 && GetEnvironmentVariableW(L"BLUDCORD_TEST_TRAY_LATE", NULL, 0) > 0;
}

/// The timer that tries again as long as the icon is not there.
#define TRAY_AGAIN 1

static bool tray_add(void) {
    if (!tray.hwnd) return false;
    NOTIFYICONDATAW d;
    memset(&d, 0, sizeof d);
    d.cbSize = sizeof d;
    d.hWnd = tray.hwnd;
    d.uID = 1;
    d.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    d.uCallbackMessage = TRAY_CALL;
    d.hIcon = tray.icon;
    wcsncpy(d.szTip, tray.tip, sizeof d.szTip / sizeof d.szTip[0] - 1);
    d.szTip[sizeof d.szTip / sizeof d.szTip[0] - 1] = 0;
    // Explorer may be too busy to answer, above all right after signing in to Windows. It may have taken the icon all the same.
    tray.added = !tray_late() && (Shell_NotifyIconW(NIM_ADD, &d) || Shell_NotifyIconW(NIM_MODIFY, &d));
    if (tray.added) KillTimer(tray.hwnd, TRAY_AGAIN); else SetTimer(tray.hwnd, TRAY_AGAIN, 2000, NULL);
    return tray.added;
}

static void tray_refresh(void) {
    if (!tray.hwnd) return;
    if (!tray.added) { (void)tray_add(); return; }
    NOTIFYICONDATAW d;
    memset(&d, 0, sizeof d);
    d.cbSize = sizeof d;
    d.hWnd = tray.hwnd;
    d.uID = 1;
    d.uFlags = NIF_TIP;
    wcsncpy(d.szTip, tray.tip, sizeof d.szTip / sizeof d.szTip[0] - 1);
    d.szTip[sizeof d.szTip / sizeof d.szTip[0] - 1] = 0;
    if (!Shell_NotifyIconW(NIM_MODIFY, &d)) (void)tray_add();
}

static void tray_words(const uint8_t *tip, uint64_t tip_len, const uint8_t *menu, uint64_t menu_len) {
    wchar_t *t = tip && tip_len ? wide(tip, tip_len) : NULL;
    if (t) {
        wcsncpy(tray.tip, t, sizeof tray.tip / sizeof tray.tip[0] - 1);
        tray.tip[sizeof tray.tip / sizeof tray.tip[0] - 1] = 0;
        free(t);
    }
    tray.count = 0;
    wchar_t *m = menu && menu_len ? wide(menu, menu_len) : NULL;
    if (m) {
        wchar_t *p = m;
        while (*p && tray.count < TRAY_LINES) {
            wchar_t *e = p;
            while (*e && *e != L'\n') e++;
            size_t n = (size_t)(e - p);
            if (n >= TRAY_LINE_MAX) n = TRAY_LINE_MAX - 1;
            if (n > 0) {
                wmemcpy(tray.lines[tray.count], p, n);
                tray.lines[tray.count][n] = 0;
                tray.count++;
            }
            p = *e ? e + 1 : e;
        }
        free(m);
    }
}

static LRESULT CALLBACK tray_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (tray.taskbar != 0 && msg == tray.taskbar) {
        // Explorer began anew: the old icon went with it.
        tray.added = false;
        (void)tray_add();
        return 0;
    }
    if (msg == WM_TIMER && wp == TRAY_AGAIN) {
        if (tray.added) KillTimer(hwnd, TRAY_AGAIN); else (void)tray_add();
        return 0;
    }
    if (tray.show != 0 && msg == tray.show) {
        tray_request(1);
        return 0;
    }
    if (msg == TRAY_CALL) {
        UINT ev = LOWORD((DWORD_PTR)lp);
        if (ev == WM_LBUTTONUP) { tray_request(1); return 0; }
        if (ev == WM_RBUTTONUP || ev == WM_CONTEXTMENU) {
            HMENU m = CreatePopupMenu();
            if (!m) return 0;
            int n = tray.count;
            for (int i = 0; i < n; i++) {
                // The first line shows the window, the last quits; in between are the call's.
                UINT id = i == 0 ? 1u : (i == n - 1 ? 4u : (i == 1 ? 2u : 3u));
                if (i == n - 1 && i > 0) AppendMenuW(m, MF_SEPARATOR, 0, NULL);
                AppendMenuW(m, MF_STRING, id, tray.lines[i]);
            }
            POINT pt;
            GetCursorPos(&pt);
            SetForegroundWindow(hwnd);
            (void)TrackPopupMenu(m, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, NULL);
            DestroyMenu(m);
            PostMessageW(hwnd, WM_NULL, 0, 0);
            return 0;
        }
        return 0;
    }
    if (msg == WM_COMMAND) {
        UINT id = LOWORD(wp);
        if (id >= 1 && id <= 4) tray_request(id);
        return 0;
    }
    if (msg == WM_QUERYENDSESSION) return TRUE;
    if (msg == WM_ENDSESSION) {
        if (wp) tray_request(4);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

uint64_t desk_tray_start(const uint8_t *tip, uint64_t tip_len, const uint8_t *menu, uint64_t menu_len) {
    if (tray.hwnd) {
        tray_words(tip, tip_len, menu, menu_len);
        tray_refresh();
        return 1;
    }
    instance_key(tray.key, sizeof tray.key / sizeof tray.key[0]);
    HINSTANCE    inst = GetModuleHandleW(NULL);
    static bool  class_ready = false;
    if (!class_ready) {
        WNDCLASSEXW wc;
        memset(&wc, 0, sizeof wc);
        wc.cbSize = sizeof wc;
        wc.lpfnWndProc = tray_proc;
        wc.hInstance = inst;
        wc.lpszClassName = TRAY_CLASS;
        ATOM a = RegisterClassExW(&wc);
        class_ready = (a != 0) || (GetLastError() == ERROR_CLASS_ALREADY_EXISTS);
    }
    if (!class_ready) return 0;
    tray.taskbar = RegisterWindowMessageW(L"TaskbarCreated");
    tray.show = RegisterWindowMessageW(L"BludcordTrayShow");
    int cx = 16, cy = 16;
    icon_size(&cx, &cy);
    tray.icon = app_icon(cx, cy, &tray.icon_owned);
    tray.hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, TRAY_CLASS, tray.key, WS_POPUP, 0, 0, 0, 0, NULL, NULL, inst, NULL);
    if (!tray.hwnd) {
        if (tray.icon_owned && tray.icon) DestroyIcon(tray.icon);
        tray.icon = NULL;
        tray.icon_owned = false;
        return 0;
    }
    tray_words(tip, tip_len, menu, menu_len);
    tray.added = false;
    (void)tray_add();
    return 1;
}

uint64_t desk_tray_set(const uint8_t *tip, uint64_t tip_len, const uint8_t *menu, uint64_t menu_len) {
    if (!tray.hwnd) return 0;
    tray_words(tip, tip_len, menu, menu_len);
    tray_refresh();
    return 1;
}

uint64_t desk_tray_take(void) { return (uint64_t)(ULONG)InterlockedExchange(&tray_pending, 0); }

uint64_t desk_tray_stop(void) {
    if (tray.hwnd) {
        NOTIFYICONDATAW d;
        memset(&d, 0, sizeof d);
        d.cbSize = sizeof d;
        d.hWnd = tray.hwnd;
        d.uID = 1;
        (void)Shell_NotifyIconW(NIM_DELETE, &d);
        DestroyWindow(tray.hwnd);
        tray.hwnd = NULL;
    }
    if (tray.icon_owned && tray.icon) DestroyIcon(tray.icon);
    tray.icon = NULL;
    tray.icon_owned = false;
    tray.added = false;
    tray.count = 0;
    InterlockedExchange(&tray_pending, 0);
    return 1;
}

// ---- one copy for each user ----

uint64_t desk_one_start(void) {
    wchar_t key[256], name[280];
    instance_key(key, sizeof key / sizeof key[0]);
    wcscpy(name, L"Local\\");
    wcscat(name, key);
    // A copy that is just leaving has no window any more but still holds the name. It is waited for, and its place taken.
    for (int i = 0; i < 1000; i++) {
        HANDLE m = CreateMutexW(NULL, TRUE, name);
        DWORD  err = GetLastError();
        // The handle stays open for as long as the program, which is the name's life.
        if (!m || err != ERROR_ALREADY_EXISTS) return 1;
        CloseHandle(m);
        HWND w = FindWindowW(TRAY_CLASS, key);
        if (w) {
            // Windows lets the copy that was just started come to the front, not the one that runs: hand that on.
            DWORD pid = 0;
            GetWindowThreadProcessId(w, &pid);
            (void)AllowSetForegroundWindow(pid);
            PostMessageW(w, RegisterWindowMessageW(L"BludcordTrayShow"), 0, 0);
            return 0;
        }
        Sleep(10);
    }
    // One without its icon cannot be asked to show itself.
    (void)MessageBoxW(NULL, L"bludcord is already running, but it does not answer. Look for its window, or end it in the Task Manager, "
        L"then start it again.", L"bludcord", MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND);
    return 0;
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
