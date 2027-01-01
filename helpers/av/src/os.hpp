// What differs between Linux, macOS and Windows, in one place for the files they share.
#pragma once
#include <cstdint>
#include <cstdio>
#include <string>

#ifdef _WIN32
using SocketId = intptr_t;  // a SOCKET is 64 bits wide; never cut it
#else
using SocketId = int;
#endif
constexpr SocketId kNoSocket = -1;

// Sleeps at least `us` microseconds; good to about a millisecond.
void sleep_us(int64_t us);
int process_id();

// fopen by a UTF-8 path. `mode` is fopen's, with "e" (close on exec) allowed where there is such a thing.
FILE* open_file(const std::string& path, const char* mode);
// Creates the file a recording goes to: on Windows only a new .ogg directly in the temporary folder.
FILE* open_recording(const std::string& path);
void remove_file(const std::string& path);
#ifndef _WIN32
// Where pictures for the parent go: $XDG_RUNTIME_DIR, else the system's folder for such files.
std::string runtime_dir();
#endif

// One item for poll_sockets(): same layout as pollfd, with a socket-wide descriptor.
struct Poll {
    SocketId fd;
    short events, revents;
};
constexpr short kPollIn = 1, kPollOut = 4;
// Polls the items whose fd is not negative. Returns how many have something, 0 at the timeout, -1 on error.
int poll_sockets(Poll* items, int count, int timeout_ms);

// A UDP socket connected to ip:port, non-blocking, with resets from an unreachable port ignored.
// kNoSocket if it cannot be made.
SocketId open_udp_socket(const std::string& ip, int port);
void close_socket(SocketId s);
bool send_nowait(SocketId s, const void* data, size_t size);
// Bytes received without waiting, or -1 when there is nothing.
long recv_nowait(SocketId s, void* data, size_t size);

// A socket to wake a poll_sockets() with.
class Wake {
  public:
    Wake();
    ~Wake();
    Wake(const Wake&) = delete;
    void ring() const;
    void clear() const;
    SocketId fd() const { return fd_; }

  private:
    SocketId fd_;
#ifdef __APPLE__
    SocketId ring_;  // the end of the pipe that is written to
#endif
};

// Rings when the main thread should look round again; it sleeps for good otherwise.
Wake& main_wake();

// Writes all of it, in binary. stdout false when the reader is gone; stderr says nothing.
bool write_stdout(const char* data, size_t size);
void write_stderr(const char* data, size_t size);
void name_thread(const char* name);

// Commands, one JSON object per line. On Windows a thread reads standard input, for a pipe cannot be
// polled with sockets; elsewhere the main loop polls input_fd() itself.
void input_start();
SocketId input_fd();
bool input_read(std::string& out);  // one chunk, without waiting
bool input_ended();

// The program's start and end.
bool setup_process();  // false when the parent is already gone
bool stopping();
void start_alarm();    // ends us in four seconds, however stuck we are
void quiet_stderr();   // sends what libraries print to stderr nowhere
void tidy();           // picture files left by a helper that was killed
void return_memory();
[[noreturn]] void exit_now(int code);

int64_t unix_us();
// The file with the system's trusted certificates, or null when the system keeps them itself.
const char* ca_file();
#ifdef _WIN32
inline constexpr const char* kUserAgent = "Mozilla/5.0 (Windows NT 10.0; Win64; x64)";
inline constexpr const char* kNoSoundServer = "Windows' sound service does not answer.";
#elif defined(__APPLE__)
inline constexpr const char* kUserAgent = "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7)";
inline constexpr const char* kNoSoundServer = "macOS' sound service does not answer.";
#else
inline constexpr const char* kUserAgent = "Mozilla/5.0 (X11; Linux x86_64)";
inline constexpr const char* kNoSoundServer = "There is no sound server (PipeWire or PulseAudio).";
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// printf checked as the C library of the target reads it (MinGW's reads %lld and %zu like GNU's).
#ifdef __MINGW32__
#define AV_FORMAT(a, b) __attribute__((format(gnu_printf, a, b)))
#else
#define AV_FORMAT(a, b) __attribute__((format(printf, a, b)))
#endif
