// The web, by libcurl: files for the player, and the voice server's WebSocket.
#pragma once
#include <atomic>
#include <memory>
#include <string>

#include "util.hpp"

namespace web {

void start();

// True for https (and wss); in a test run also for the plain kinds. A plain address on this very
// machine is always fine for a WebSocket: there is no line to listen in on.
bool allowed(const std::string& url, bool socket);

// A file read from the web in order, with jumps. Used from one thread; stop() from any.
class File {
  public:
    // Up to `keep` bytes stay in memory after they were read, for going back without asking again.
    explicit File(std::string url, size_t keep = 0);
    ~File();
    File(const File&) = delete;
    // Up to `size` bytes; 0 at the end, -1 on failure (see why()).
    int read(uint8_t* to, int size);
    bool seek(int64_t to);
    int64_t size();  // -1 when the server does not say
    void stop();
    const std::string& why() const { return why_; }
    struct State;

  private:
    bool open(int64_t from);
    bool fill();
    std::unique_ptr<State> s_;
    std::string why_;
};

class Socket {
  public:
    Socket();
    ~Socket();
    Socket(const Socket&) = delete;
    // Waits for the handshake. `quit` ends the waiting early.
    bool open(const std::string& url, const std::atomic<bool>& quit, std::string& why);
    bool send(const void* data, size_t size, bool text);
    enum Got { Text, Binary, Closed, Nothing };
    Got take(Bytes& out);
    SocketId fd() const { return fd_; }
    int code() const { return code_; }
    void close(int code);

  private:
    void* curl_ = nullptr;
    SocketId fd_ = kNoSocket;
    int code_ = 0;
    Bytes part_;
    bool text_ = false;
};

} // namespace web
