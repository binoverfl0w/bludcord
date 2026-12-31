#include "../os.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#include "win.hpp"

#include <fcntl.h>
#include <io.h>
#include <mswsock.h>
#include <tlhelp32.h>
#include <ws2tcpip.h>

#ifndef IPTOS_DSCP_EF
#define IPTOS_DSCP_EF 0xB8  // expedited forwarding, which older headers leave out
#endif

std::wstring wide(std::string_view text)
{
    if (text.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), out.data(), n);
    return out;
}

std::string narrow(std::wstring_view text)
{
    if (text.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), int(text.size()), out.data(), n, nullptr, nullptr);
    return out;
}

void sleep_us(int64_t us)
{
    if (us <= 0) return;
    // A high-resolution timer keeps 20 ms of sound from becoming 40 ms now and then.
    thread_local HANDLE timer = nullptr;
    if (!timer) {
        timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!timer) timer = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
    }
    if (timer) {
        LARGE_INTEGER due;
        due.QuadPart = -us * 10;  // 100 ns units, relative
        if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
            WaitForSingleObject(timer, INFINITE);
            return;
        }
    }
    Sleep(DWORD((us + 999) / 1000));
}

int process_id() { return int(GetCurrentProcessId()); }

FILE* open_file(const std::string& path, const char* mode)
{
    // The CRT has no "e": every handle is the caller's to close anyway.
    std::string m;
    for (const char* p = mode; *p; ++p)
        if (*p != 'e') m += *p;
    return _wfopen(wide(path).c_str(), wide(m).c_str());
}

namespace {

std::wstring full_path(const std::wstring& path)
{
    std::wstring out(32768, L'\0');
    DWORD got = GetFullPathNameW(path.c_str(), DWORD(out.size()), out.data(), nullptr);
    if (!got || got >= out.size()) return {};
    out.resize(got);
    return out;
}

std::wstring long_path(const std::wstring& path)
{
    std::wstring out(32768, L'\0');
    DWORD got = GetLongPathNameW(path.c_str(), out.data(), DWORD(out.size()));
    if (!got || got >= out.size()) return {};
    out.resize(got);
    return out;
}

// Without the trailing separator, except on a drive root such as C:\.
std::wstring without_tail(std::wstring path)
{
    while (path.size() > 3 && (path.back() == L'\\' || path.back() == L'/')) path.pop_back();
    return path;
}

bool reserved_name(const std::wstring& name)
{
    std::wstring stem = name.substr(0, name.find(L'.'));
    while (!stem.empty() && (stem.back() == L' ' || stem.back() == L'\t')) stem.pop_back();
    for (auto& c : stem)
        if (c >= L'a' && c <= L'z') c = wchar_t(c - L'a' + L'A');
    for (auto r : {L"CON", L"PRN", L"AUX", L"NUL", L"CLOCK$", L"CONIN$", L"CONOUT$"})
        if (stem == r) return true;
    if (stem.size() == 4 && (stem.compare(0, 3, L"COM") == 0 || stem.compare(0, 3, L"LPT") == 0)) {
        wchar_t d = stem[3];
        if ((d >= L'1' && d <= L'9') || d == 0x00B9 || d == 0x00B2 || d == 0x00B3) return true;
    }
    return false;
}

// Directly in the temporary folder, with nothing after the drive that could hide a stream.
bool in_temp_folder(const std::wstring& full)
{
    for (size_t i = full.size() >= 2 && full[1] == L':' ? 2 : 0; i < full.size(); ++i)
        if (full[i] == L':') return false;
    size_t slash = full.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return false;
    std::wstring folder = full.substr(0, slash);
    if (folder.size() == 2 && folder[1] == L':') folder += L'\\';
    folder = long_path(without_tail(folder));
    if (folder.empty()) return false;

    std::wstring temp(32768, L'\0');
    DWORD got = GetTempPathW(DWORD(temp.size()), temp.data());
    if (!got || got >= temp.size()) return false;
    temp.resize(got);
    temp = long_path(without_tail(temp));
    return !temp.empty() && _wcsicmp(folder.c_str(), temp.c_str()) == 0;
}

} // namespace

FILE* open_recording(const std::string& path)
{
    std::wstring full = full_path(wide(path));
    if (full.empty()) return nullptr;
    size_t slash = full.find_last_of(L"\\/");
    std::wstring name = slash == std::wstring::npos ? full : full.substr(slash + 1);
    if (name.size() < 4 || _wcsicmp(name.c_str() + name.size() - 4, L".ogg") != 0) return nullptr;
    if (reserved_name(name) || !in_temp_folder(full)) return nullptr;
    // CREATE_NEW: an existing file, link or device is never opened, overwritten or followed.
    HANDLE h = CreateFileW(full.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return nullptr;
    int fd = _open_osfhandle(reinterpret_cast<intptr_t>(h), _O_WRONLY | _O_BINARY);
    if (fd < 0) {
        CloseHandle(h);
        return nullptr;
    }
    FILE* f = _fdopen(fd, "wb");
    if (!f) {
        _close(fd);
        return nullptr;
    }
    return f;
}

void remove_file(const std::string& path) { DeleteFileW(wide(path).c_str()); }

int poll_sockets(Poll* items, int count, int timeout_ms)
{
    std::vector<WSAPOLLFD> asked;
    std::vector<int> where;
    for (int i = 0; i < count; ++i) {
        items[i].revents = 0;
        if (items[i].fd < 0) continue;
        WSAPOLLFD p{};
        p.fd = SOCKET(items[i].fd);
        if (items[i].events & kPollIn) p.events |= POLLIN;
        if (items[i].events & kPollOut) p.events |= POLLOUT;
        asked.push_back(p);
        where.push_back(i);
    }
    // WSAPoll fails on an invalid socket, so what is below zero never reaches it.
    if (asked.empty()) return 0;
    int n = WSAPoll(asked.data(), ULONG(asked.size()), timeout_ms);
    if (n <= 0) return n;
    int ready = 0;
    for (size_t k = 0; k < asked.size(); ++k) {
        short r = asked[k].revents;
        if (!r) continue;
        short out = 0;
        if (r & (POLLRDNORM | POLLRDBAND)) out |= kPollIn;
        if (r & (POLLWRNORM | POLLWRBAND)) out |= kPollOut;
        if (!out) out = 8;  // error, hangup or not a socket: the caller looks and closes
        items[where[k]].revents = out;
        ++ready;
    }
    return ready;
}

SocketId open_udp_socket(const std::string& ip, int port)
{
    addrinfo hint{}, *a = nullptr;
    hint.ai_family = AF_UNSPEC;
    hint.ai_socktype = SOCK_DGRAM;
    hint.ai_flags = AI_NUMERICHOST;
    if (!port || getaddrinfo(ip.c_str(), std::to_string(port).c_str(), &hint, &a) != 0) return kNoSocket;
    SOCKET s = socket(a->ai_family, SOCK_DGRAM, 0);
    bool ok = s != INVALID_SOCKET;
    if (ok) {
        u_long on = 1;
        ok = ioctlsocket(s, FIONBIO, &on) == 0;
    }
    if (ok) {
        // A server that has gone would otherwise make every receive fail with ECONNRESET.
        BOOL off = FALSE;
        DWORD used = 0;
        WSAIoctl(s, SIO_UDP_CONNRESET, &off, sizeof off, nullptr, 0, &used, nullptr, nullptr);
    }
    if (ok) ok = connect(s, a->ai_addr, int(a->ai_addrlen)) == 0;
    freeaddrinfo(a);
    if (!ok) {
        if (s != INVALID_SOCKET) closesocket(s);
        return kNoSocket;
    }
    int room = 1 << 20, tos = IPTOS_DSCP_EF;
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&room), sizeof room);
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&room), sizeof room);
    setsockopt(s, IPPROTO_IP, IP_TOS, reinterpret_cast<const char*>(&tos), sizeof tos);
    return SocketId(s);
}

void close_socket(SocketId s)
{
    if (s != kNoSocket) closesocket(SOCKET(s));
}

bool send_nowait(SocketId s, const void* data, size_t size)
{
    return send(SOCKET(s), static_cast<const char*>(data), int(size), 0) == int(size);
}

long recv_nowait(SocketId s, void* data, size_t size)
{
    return long(recv(SOCKET(s), static_cast<char*>(data), int(size), 0));
}

// A UDP socket joined to itself: sending a byte rings, receiving the bytes clears.
Wake::Wake() : fd_(kNoSocket)
{
    SOCKET s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s == INVALID_SOCKET) return;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int len = sizeof a;
    if (bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || getsockname(s, reinterpret_cast<sockaddr*>(&a), &len) != 0
        || connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
        closesocket(s);
        return;
    }
    u_long on = 1;
    ioctlsocket(s, FIONBIO, &on);
    fd_ = SocketId(s);
}

Wake::~Wake() { close_socket(fd_); }

void Wake::ring() const
{
    if (fd_ == kNoSocket) return;
    char b = 1;
    send(SOCKET(fd_), &b, 1, 0);
}

void Wake::clear() const
{
    if (fd_ == kNoSocket) return;
    char b[256];
    while (recv(SOCKET(fd_), b, sizeof b, 0) > 0) {}
}

bool write_stdout(const char* data, size_t size)
{
    for (size_t at = 0; at < size;) {
        int n = _write(1, data + at, unsigned(std::min<size_t>(size - at, 1 << 30)));
        if (n > 0) at += size_t(n);
        else if (n < 0 && errno == EINTR) continue;
        else return false;
    }
    return true;
}

void write_stderr(const char* data, size_t size)
{
    for (size_t at = 0; at < size;) {
        int n = _write(2, data + at, unsigned(std::min<size_t>(size - at, 1 << 30)));
        if (n > 0) at += size_t(n);
        else if (n < 0 && errno == EINTR) continue;
        else break;
    }
}

void name_thread(const char* name) { SetThreadDescription(GetCurrentThread(), wide(name).c_str()); }

namespace {
std::mutex in_m;
std::condition_variable in_room;
std::deque<std::string> in_chunks;
size_t in_bytes = 0;
bool in_done = false;

void input_loop()
{
    name_thread("av-in");
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    char b[65536];
    for (;;) {
        DWORD got = 0;
        if (in == INVALID_HANDLE_VALUE || in == nullptr || !ReadFile(in, b, sizeof b, &got, nullptr) || got == 0) break;
        std::unique_lock lock(in_m);
        // A parent that writes far ahead waits here for the main loop to take what it sent.
        in_room.wait(lock, [] { return in_bytes < (1 << 20); });
        in_chunks.emplace_back(b, got);
        in_bytes += got;
        lock.unlock();
        main_wake().ring();
    }
    {
        std::lock_guard lock(in_m);
        in_done = true;
    }
    main_wake().ring();
}
} // namespace

void input_start() { std::thread(input_loop).detach(); }

SocketId input_fd() { return kNoSocket; }

bool input_read(std::string& out)
{
    std::lock_guard lock(in_m);
    if (in_chunks.empty()) return false;
    out = std::move(in_chunks.front());
    in_chunks.pop_front();
    in_bytes -= out.size();
    in_room.notify_all();
    return true;
}

bool input_ended()
{
    std::lock_guard lock(in_m);
    return in_done && in_chunks.empty();
}

namespace {
std::atomic<bool> stop_requested{false};

void end_us() { TerminateProcess(GetCurrentProcess(), 1); }
} // namespace

bool setup_process()
{
    // No dialog for a lost DLL, a crashed thread or a missing drive: there is nobody to press it.
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;
    main_wake();

    // The parent is the process that started us; wait for it however long its pipe stays open.
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    DWORD ppid = 0;
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W e{};
        e.dwSize = sizeof e;
        if (Process32FirstW(snap, &e))
            do {
                if (e.th32ProcessID == GetCurrentProcessId()) {
                    ppid = e.th32ParentProcessID;
                    break;
                }
            } while (Process32NextW(snap, &e));
        CloseHandle(snap);
    }
    if (ppid) {
        HANDLE parent = OpenProcess(SYNCHRONIZE, FALSE, ppid);
        if (!parent) {
            if (GetLastError() == ERROR_INVALID_PARAMETER) return false;  // already gone
        }
        else {
            std::thread([parent] {
                name_thread("av-parent");
                WaitForSingleObject(parent, INFINITE);
                CloseHandle(parent);
                stop_requested = true;
                start_alarm();
                main_wake().ring();
            }).detach();
        }
    }
    return true;
}

bool stopping() { return stop_requested; }

void start_alarm()
{
    std::thread([] {
        Sleep(4000);
        end_us();
    }).detach();
}

void quiet_stderr()
{
    int fd = _open("NUL", _O_WRONLY);
    if (fd >= 0) {
        _dup2(fd, 2);
        _close(fd);
    }
}

void tidy() {}

void return_memory() { HeapCompact(GetProcessHeap(), 0); }

void exit_now(int code) { ExitProcess(UINT(code)); }

int64_t unix_us()
{
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    uint64_t t = (uint64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;  // 100 ns since 1601
    return int64_t(t / 10 - 11644473600000000ULL);
}

const char* ca_file() { return nullptr; }
