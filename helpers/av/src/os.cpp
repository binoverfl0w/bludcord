#include "os.hpp"

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <time.h>

#include <curl/curl.h>
#include <dirent.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <malloc/malloc.h>
#include <sys/event.h>
#include <thread>
#else
#include <malloc.h>
#include <sys/eventfd.h>
#include <sys/prctl.h>
#endif

#ifndef IPTOS_DSCP_EF
#define IPTOS_DSCP_EF 0xB8  // expedited forwarding, which macOS' headers leave out
#endif

#ifdef __APPLE__
namespace {
// What Linux does in the call that makes a descriptor.
bool private_nonblocking(int fd)
{
    return fcntl(fd, F_SETFD, FD_CLOEXEC) == 0 && fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK) == 0;
}

struct Timer {
    int fd = kqueue();
    ~Timer() { if (fd >= 0) close(fd); }
};
} // namespace
#endif

void sleep_us(int64_t us)
{
    if (us <= 0) return;
#ifdef __APPLE__
    // nanosleep() lets macOS put the wake-up off by milliseconds, a good part of 20 ms of sound.
    thread_local const Timer timer;
    struct kevent64_s e;
    EV_SET64(&e, 1, EVFILT_TIMER, EV_ADD | EV_ONESHOT, NOTE_USECONDS | NOTE_CRITICAL, us, 0, 0, 0);
    int n = kevent64(timer.fd, &e, 1, &e, 1, 0, nullptr);
    while (n < 0 && errno == EINTR) n = kevent64(timer.fd, nullptr, 0, &e, 1, 0, nullptr);
    if (n == 1 && !(e.flags & EV_ERROR)) return;
#endif
    timespec want{time_t(us / 1000000), long(us % 1000000) * 1000};
    while (nanosleep(&want, &want) < 0 && errno == EINTR) {}
}

int process_id() { return int(getpid()); }

FILE* open_file(const std::string& path, const char* mode) { return fopen(path.c_str(), mode); }
FILE* open_recording(const std::string& path)
{
#ifdef __APPLE__
    // What the microphone heard is for nobody else, and never goes where a link points.
    int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return nullptr;
    FILE* f = fdopen(fd, "wb");
    if (!f) close(fd);
    return f;
#else
    return open_file(path, "wbe");
#endif
}

void remove_file(const std::string& path) { unlink(path.c_str()); }

std::string runtime_dir()
{
    const char* dir = getenv("XDG_RUNTIME_DIR");
    if (dir && *dir) return dir;
#ifdef __APPLE__
    // The user's own temporary folder, which nobody else can look into.
    char own[1024];
    size_t n = confstr(_CS_DARWIN_USER_TEMP_DIR, own, sizeof own);
    if (n > 1 && n <= sizeof own) {
        std::string path(own);
        while (path.size() > 1 && path.back() == '/') path.pop_back();
        return path;
    }
#endif
    return "/tmp";
}

static_assert(sizeof(Poll) == sizeof(pollfd));
int poll_sockets(Poll* items, int count, int timeout_ms)
{
    return poll(reinterpret_cast<pollfd*>(items), nfds_t(count), timeout_ms);
}

SocketId open_udp_socket(const std::string& ip, int port)
{
    addrinfo hint{}, *a = nullptr;
    hint.ai_family = AF_UNSPEC;
    hint.ai_socktype = SOCK_DGRAM;
    hint.ai_flags = AI_NUMERICHOST;
    if (!port || getaddrinfo(ip.c_str(), std::to_string(port).c_str(), &hint, &a) != 0) return kNoSocket;
#ifdef __APPLE__
    int fd = socket(a->ai_family, SOCK_DGRAM, 0);
    bool ok = fd >= 0 && private_nonblocking(fd) && connect(fd, a->ai_addr, a->ai_addrlen) == 0;
#else
    int fd = socket(a->ai_family, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    bool ok = fd >= 0 && connect(fd, a->ai_addr, a->ai_addrlen) == 0;
#endif
    freeaddrinfo(a);
    if (!ok) {
        if (fd >= 0) close(fd);
        return kNoSocket;
    }
    int room = 1 << 20, tos = IPTOS_DSCP_EF;
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &room, sizeof room);
    setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &room, sizeof room);
    setsockopt(fd, IPPROTO_IP, IP_TOS, &tos, sizeof tos);
#ifdef __APPLE__
    // By this macOS picks the queue on Wi-Fi, for IPv6 too.
    int kind = NET_SERVICE_TYPE_VO;
    setsockopt(fd, SOL_SOCKET, SO_NET_SERVICE_TYPE, &kind, sizeof kind);
#endif
    return fd;
}

void close_socket(SocketId s)
{
    if (s != kNoSocket) close(s);
}

bool send_nowait(SocketId s, const void* data, size_t size)
{
    return send(s, data, size, MSG_DONTWAIT) == ssize_t(size);
}

long recv_nowait(SocketId s, void* data, size_t size)
{
    return long(recv(s, data, size, MSG_DONTWAIT));
}

#ifdef __APPLE__
Wake::Wake() : fd_(kNoSocket), ring_(kNoSocket)
{
    int ends[2];
    if (pipe(ends) != 0) return;
    if (!private_nonblocking(ends[0]) || !private_nonblocking(ends[1])) {
        close(ends[0]);
        close(ends[1]);
        return;
    }
    fd_ = ends[0];
    ring_ = ends[1];
}
Wake::~Wake()
{
    close_socket(fd_);
    close_socket(ring_);
}
void Wake::ring() const
{
    // A full pipe is ringing already.
    char one = 1;
    if (write(ring_, &one, sizeof one) < 0) {}
}
void Wake::clear() const
{
    char b[256];
    while (read(fd_, b, sizeof b) == ssize_t(sizeof b)) {}
}
#else
Wake::Wake() : fd_(SocketId(eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC))) {}
Wake::~Wake() { if (fd_ != kNoSocket) close(fd_); }
void Wake::ring() const
{
    uint64_t one = 1;
    if (write(fd_, &one, sizeof one) < 0) {}
}
void Wake::clear() const
{
    uint64_t n;
    if (read(fd_, &n, sizeof n) < 0) {}
}
#endif

bool write_stdout(const char* data, size_t size)
{
    for (size_t at = 0; at < size;) {
        ssize_t n = write(1, data + at, size - at);
        if (n > 0) at += size_t(n);
        else if (n < 0 && errno == EINTR) continue;
        else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            pollfd p{1, POLLOUT, 0};
            poll(&p, 1, 1000);
        }
        else return false;
    }
    return true;
}

void write_stderr(const char* data, size_t size)
{
    for (size_t at = 0; at < size;) {
        ssize_t n = write(2, data + at, size - at);
        if (n > 0) at += size_t(n);
        else if (n < 0 && errno == EINTR) continue;
        else break;
    }
}

void name_thread(const char* name)
{
#ifdef __APPLE__
    pthread_setname_np(name);
#else
    pthread_setname_np(pthread_self(), name);
#endif
}

namespace {
bool input_over = false;
}

void input_start() { fcntl(0, F_SETFL, fcntl(0, F_GETFL) | O_NONBLOCK); }
SocketId input_fd() { return 0; }
bool input_read(std::string& out)
{
    char b[65536];
    ssize_t got = read(0, b, sizeof b);
    if (got > 0) {
        out.assign(b, size_t(got));
        return true;
    }
    if (got == 0 || (errno != EAGAIN && errno != EINTR)) input_over = true;
    return false;
}
bool input_ended() { return input_over; }

namespace {
volatile sig_atomic_t over = 0;
pid_t parent = 0;

void on_signal(int s)
{
    // The parent-died signal also comes when only the thread that started us ended.
    if (s == SIGHUP && getppid() == parent) return;
    over = 1;
    alarm(4);
    main_wake().ring();
}

#ifdef __APPLE__
// Ends us when the parent does, even if somebody else still holds our input open. False when it is gone already.
bool watch_parent()
{
    int q = kqueue();
    if (q < 0) return true;
    struct kevent e;
    EV_SET(&e, parent, EVFILT_PROC, EV_ADD | EV_ONESHOT, NOTE_EXIT, 0, nullptr);
    if (kevent(q, &e, 1, nullptr, 0, nullptr) < 0) {
        bool gone = errno == ESRCH;
        close(q);
        return !gone;
    }
    std::thread([q] {
        name_thread("av-parent");
        struct kevent got;
        int n;
        while ((n = kevent(q, nullptr, 0, &got, 1, nullptr)) < 0 && errno == EINTR) {}
        close(q);
        if (n == 1) kill(getpid(), SIGTERM);
    }).detach();
    return true;
}
#endif
} // namespace

bool setup_process()
{
    parent = getppid();
    main_wake();
    struct sigaction a{};
    a.sa_handler = on_signal;
    for (int s : {SIGHUP, SIGTERM, SIGINT}) sigaction(s, &a, nullptr);
    signal(SIGPIPE, SIG_IGN);
#ifdef __APPLE__
    return watch_parent() && getppid() == parent;
#else
    prctl(PR_SET_PDEATHSIG, SIGHUP);
    if (getppid() != parent) return false;
    // One arena for each of our many short threads would add up.
    mallopt(M_ARENA_MAX, 4);
    return true;
#endif
}

bool stopping() { return over != 0; }
void start_alarm() { alarm(4); }

void quiet_stderr()
{
    // Libraries print to stderr as they please.
    int null = open("/dev/null", O_WRONLY | O_CLOEXEC);
    if (null >= 0) {
        if (null != 2) {
            dup2(null, 2);
            close(null);
        }
    }
}

void tidy()
{
    DIR* d = opendir(runtime_dir().c_str());
    if (!d) return;
    while (auto e = readdir(d)) {
        int pid, n;
        if (sscanf(e->d_name, "bludcord-av-%d-%d.film", &pid, &n) == 2 && kill(pid, 0) < 0 && errno == ESRCH)
            unlinkat(dirfd(d), e->d_name, 0);
    }
    closedir(d);
}

void return_memory()
{
#ifdef __APPLE__
    malloc_zone_pressure_relief(nullptr, 0);
#else
    malloc_trim(0);
#endif
}
void exit_now(int code) { _exit(code); }

int64_t unix_us()
{
    timeval t;
    gettimeofday(&t, nullptr);
    return int64_t(t.tv_sec) * 1000000 + t.tv_usec;
}

const char* ca_file()
{
    static const char* const found = [] {
        auto own = curl_version_info(CURLVERSION_NOW)->cainfo;
        if (own && access(own, R_OK) == 0) return own;
        for (auto p : {"/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt", "/etc/ssl/ca-bundle.pem", "/etc/ssl/cert.pem", "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem"})
            if (access(p, R_OK) == 0) return p;
        return static_cast<const char*>(nullptr);
    }();
    return found;
}
