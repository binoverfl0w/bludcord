#include "os.hpp"

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <time.h>

#include <curl/curl.h>
#include <dirent.h>
#include <fcntl.h>
#include <malloc.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <poll.h>
#include <pthread.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/eventfd.h>
#include <sys/time.h>
#include <unistd.h>

void sleep_us(int64_t us)
{
    if (us <= 0) return;
    timespec want{time_t(us / 1000000), long(us % 1000000) * 1000};
    while (nanosleep(&want, &want) < 0 && errno == EINTR) {}
}

int process_id() { return int(getpid()); }

FILE* open_file(const std::string& path, const char* mode) { return fopen(path.c_str(), mode); }
FILE* open_recording(const std::string& path) { return open_file(path, "wbe"); }

void remove_file(const std::string& path) { unlink(path.c_str()); }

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
    int fd = socket(a->ai_family, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    bool ok = fd >= 0 && connect(fd, a->ai_addr, a->ai_addrlen) == 0;
    freeaddrinfo(a);
    if (!ok) {
        if (fd >= 0) close(fd);
        return kNoSocket;
    }
    int room = 1 << 20, tos = IPTOS_DSCP_EF;
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &room, sizeof room);
    setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &room, sizeof room);
    setsockopt(fd, IPPROTO_IP, IP_TOS, &tos, sizeof tos);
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

void name_thread(const char* name) { pthread_setname_np(pthread_self(), name); }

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
} // namespace

bool setup_process()
{
    parent = getppid();
    main_wake();
    struct sigaction a{};
    a.sa_handler = on_signal;
    for (int s : {SIGHUP, SIGTERM, SIGINT}) sigaction(s, &a, nullptr);
    signal(SIGPIPE, SIG_IGN);
    prctl(PR_SET_PDEATHSIG, SIGHUP);
    if (getppid() != parent) return false;
    // One arena for each of our many short threads would add up.
    mallopt(M_ARENA_MAX, 4);
    return true;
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
    const char* dir = getenv("XDG_RUNTIME_DIR");
    DIR* d = opendir(dir && *dir ? dir : "/tmp");
    if (!d) return;
    while (auto e = readdir(d)) {
        int pid, n;
        if (sscanf(e->d_name, "bludcord-av-%d-%d.film", &pid, &n) == 2 && kill(pid, 0) < 0 && errno == ESRCH)
            unlinkat(dirfd(d), e->d_name, 0);
    }
    closedir(d);
}

void return_memory() { malloc_trim(0); }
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
