#include "web.hpp"

#include <algorithm>
#include <cstring>

#include <curl/curl.h>

namespace web {

void start() { curl_global_init(CURL_GLOBAL_DEFAULT); }

bool allowed(const std::string& url, bool socket)
{
    if (url.starts_with(socket ? "wss://" : "https://")) return true;
    if (!url.starts_with(socket ? "ws://" : "http://")) return false;
    if (testing()) return true;
    return socket && (url.starts_with("ws://127.0.0.1:") || url.starts_with("ws://localhost:") || url.starts_with("ws://[::1]:"));
}

// Which certificates are trusted is written in a file whose place depends on the distribution, and this
// may have been built on another one. Schannel has none to name: it asks Windows.
static void trust(CURL* e)
{
    if (const char* found = ca_file()) curl_easy_setopt(e, CURLOPT_CAINFO, found);
}

// ---- files

constexpr size_t kRoom = 1 << 20;  // read ahead this much, then let the server wait

struct File::State {
    std::string url;
    CURLM* multi = nullptr;
    CURL* easy = nullptr;
    Bytes data;        // what has come in
    size_t at = 0;     // how much of it is used up
    int64_t place = 0; // where in the file data[at] is
    size_t keep = 0;
    int64_t size = -1;
    int64_t skip = 0;  // of a server that began at the start though we asked for the middle
    int64_t asked = 0;
    bool ranges = true, paused = false, done = false, begun = false;
    long status = 0;
    int retries = 0;
    std::atomic<bool> stop{false};
    ~State() { drop(); if (multi) curl_multi_cleanup(multi); }
    void drop()
    {
        if (!easy) return;
        curl_multi_remove_handle(multi, easy);
        curl_easy_cleanup(easy);
        easy = nullptr;
    }
};

static size_t on_data(char* p, size_t, size_t n, void* user)
{
    auto& s = *static_cast<File::State*>(user);
    if (s.stop) return 0;
    if (!s.begun) {
        curl_easy_getinfo(s.easy, CURLINFO_RESPONSE_CODE, &s.status);
        if (s.status != 200 && s.status != 206) return 0;
        curl_off_t length = -1;
        curl_easy_getinfo(s.easy, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &length);
        if (s.status == 200) {
            s.ranges = s.asked == 0;
            s.skip = s.asked;
            if (length > 0) s.size = length;
        }
        else if (length > 0) s.size = s.asked + length;
        s.begun = true;
    }
    size_t whole = n;
    if (s.skip > 0) {
        size_t k = size_t(std::min<int64_t>(s.skip, int64_t(n)));
        s.skip -= int64_t(k);
        p += k;
        n -= k;
    }
    if (n && s.data.size() - s.at > kRoom) {
        s.skip += int64_t(whole - n);  // a paused piece is given to us again as a whole
        s.paused = true;
        return CURL_WRITEFUNC_PAUSE;
    }
    s.data.insert(s.data.end(), p, p + n);
    return whole;
}

File::File(std::string url, size_t keep) : s_(std::make_unique<State>())
{
    s_->url = std::move(url);
    s_->keep = keep;
    s_->multi = curl_multi_init();
}

File::~File() = default;

void File::stop()
{
    s_->stop = true;
    curl_multi_wakeup(s_->multi);
}

bool File::open(int64_t from)
{
    auto& s = *s_;
    s.drop();
    s.data.clear();
    s.at = 0;
    s.place = s.asked = from;
    s.skip = 0;
    s.done = s.paused = s.begun = false;
    s.status = 0;
    if (!allowed(s.url, false)) {
        why_ = "Only https addresses can be played.";
        return false;
    }
    s.easy = curl_easy_init();
    auto e = s.easy;
    trust(e);
    curl_easy_setopt(e, CURLOPT_URL, s.url.c_str());
    curl_easy_setopt(e, CURLOPT_PROTOCOLS_STR, testing() ? "https,http" : "https");
    curl_easy_setopt(e, CURLOPT_REDIR_PROTOCOLS_STR, testing() ? "https,http" : "https");
    curl_easy_setopt(e, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(e, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(e, CURLOPT_USERAGENT, kUserAgent);
    curl_easy_setopt(e, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(e, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(e, CURLOPT_WRITEFUNCTION, on_data);
    curl_easy_setopt(e, CURLOPT_WRITEDATA, &s);
    curl_easy_setopt(e, CURLOPT_BUFFERSIZE, 65536L);
    std::string range = std::to_string(from) + "-";
    curl_easy_setopt(e, CURLOPT_RANGE, range.c_str());
    curl_multi_add_handle(s.multi, e);
    return true;
}

// Waits until something new is there. False when nothing more will come.
bool File::fill()
{
    auto& s = *s_;
    size_t before = s.data.size();
    int64_t since = now_ms();
    while (!s.stop && !s.done) {
        if (s.paused && s.data.size() - s.at < kRoom / 2) {
            s.paused = false;
            curl_easy_pause(s.easy, CURLPAUSE_CONT);
        }
        int running;
        curl_multi_perform(s.multi, &running);
        int left;
        while (auto msg = curl_multi_info_read(s.multi, &left)) {
            if (msg->msg != CURLMSG_DONE) continue;
            s.done = true;
            CURLcode r = msg->data.result;
            curl_easy_getinfo(s.easy, CURLINFO_RESPONSE_CODE, &s.status);
            bool answered = s.status == 200 || s.status == 206;
            int64_t have = s.place + int64_t(s.data.size() - s.at);
            if (s.status == 416 || (answered && r == CURLE_OK)) break;
            if (!answered && s.status) {
                why_ = s.status == 404 || s.status == 403 || s.status == 410 ? "The file is not there any more."
                                                                             : "The server answered " + std::to_string(s.status) + ".";
                break;
            }
            // A line that broke in the middle is taken up again where it broke.
            if (s.begun && s.ranges && s.retries++ < 4 && s.data.size() == s.at) return open(have) && fill();
            if (s.data.size() == s.at) why_ = std::string("The connection failed: ") + curl_easy_strerror(r) + ".";
        }
        if (s.data.size() > before) return true;
        if (s.done) break;
        if (now_ms() - since > 30000) {
            why_ = "The server stopped answering.";
            return false;
        }
        curl_multi_poll(s.multi, nullptr, 0, 1000, nullptr);
    }
    return false;
}

int File::read(uint8_t* to, int size)
{
    auto& s = *s_;
    if (!s.easy && !s.done && !open(0)) return -1;
    if (s.at == s.data.size()) {
        why_.clear();
        if (!fill()) return s.stop || !why_.empty() ? -1 : 0;
    }
    else if (!s.done && s.data.size() - s.at < kRoom / 2) {
        // Keep the rest coming without waiting for it.
        if (s.paused) {
            s.paused = false;
            curl_easy_pause(s.easy, CURLPAUSE_CONT);
        }
        int running;
        curl_multi_perform(s.multi, &running);
    }
    size_t n = std::min(size_t(size), s.data.size() - s.at);
    memcpy(to, s.data.data() + s.at, n);
    s.at += n;
    s.place += int64_t(n);
    s.retries = 0;
    if (s.data.size() > s.keep && s.at > kRoom / 2) {
        s.data.erase(s.data.begin(), s.data.begin() + ptrdiff_t(s.at));
        s.at = 0;
    }
    return int(n);
}

bool File::seek(int64_t to)
{
    auto& s = *s_;
    if (to < 0) return false;
    int64_t ahead = to - s.place;
    if (ahead >= -int64_t(s.at) && ahead <= int64_t(s.data.size() - s.at)) {
        s.at = size_t(int64_t(s.at) + ahead);
        s.place = to;
        return true;
    }
    return open(to);
}

int64_t File::size()
{
    auto& s = *s_;
    if (!s.easy && !s.done && !open(0)) return -1;
    if (!s.begun && !s.done) fill();
    return s.size;
}

// ---- WebSocket

Socket::Socket() = default;

Socket::~Socket()
{
    if (curl_) curl_easy_cleanup(static_cast<CURL*>(curl_));
}

bool Socket::open(const std::string& url, const std::atomic<bool>& quit, std::string& why)
{
    if (!allowed(url, true)) {
        why = "The server's address is not one we may use.";
        return false;
    }
    auto e = curl_easy_init();
    curl_ = e;
    trust(e);
    curl_easy_setopt(e, CURLOPT_URL, url.c_str());
    curl_easy_setopt(e, CURLOPT_PROTOCOLS_STR, "wss,ws");
    curl_easy_setopt(e, CURLOPT_CONNECT_ONLY, 2L);
    curl_easy_setopt(e, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(e, CURLOPT_TIMEOUT, 15L);
    curl_easy_setopt(e, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(e, CURLOPT_USERAGENT, kUserAgent);
    curl_easy_setopt(e, CURLOPT_TCP_KEEPALIVE, 1L);
    curl_easy_setopt(e, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(e, CURLOPT_XFERINFODATA, &quit);
    curl_easy_setopt(e, CURLOPT_XFERINFOFUNCTION,
                     +[](void* q, curl_off_t, curl_off_t, curl_off_t, curl_off_t) -> int { return *static_cast<const std::atomic<bool>*>(q); });
    CURLcode r = curl_easy_perform(e);
    if (r != CURLE_OK) {
        why = std::string(curl_easy_strerror(r)) + ".";
        return false;
    }
    curl_socket_t fd = CURL_SOCKET_BAD;
    curl_easy_getinfo(e, CURLINFO_ACTIVESOCKET, &fd);
    if (fd == CURL_SOCKET_BAD) return false;
    fd_ = SocketId(fd);
    return true;
}

bool Socket::send(const void* data, size_t size, bool text)
{
    if (code_) return false;
    auto p = static_cast<const char*>(data);
    size_t at = 0;
    int64_t until = now_ms() + 3000;
    while (true) {
        size_t sent = 0;
        CURLcode r = curl_ws_send(static_cast<CURL*>(curl_), p + at, size - at, &sent, 0, text ? CURLWS_TEXT : CURLWS_BINARY);
        at += sent;
        if (r == CURLE_OK && at >= size) return true;
        if ((r != CURLE_OK && r != CURLE_AGAIN) || now_ms() > until) return false;
        Poll f{fd_, kPollOut, 0};
        poll_sockets(&f, 1, 100);
    }
}

Socket::Got Socket::take(Bytes& out)
{
    if (code_) return Closed;
    for (;;) {
        uint8_t b[16384];
        size_t n = 0;
        const curl_ws_frame* meta = nullptr;
        CURLcode r = curl_ws_recv(static_cast<CURL*>(curl_), b, sizeof b, &n, &meta);
        if (r == CURLE_AGAIN) return Nothing;
        if (r != CURLE_OK || !meta) {
            code_ = 1006;
            return Closed;
        }
        if (meta->flags & CURLWS_CLOSE) {
            code_ = n >= 2 ? be16(b) : 1005;
            return Closed;
        }
        if (meta->flags & (CURLWS_PING | CURLWS_PONG)) continue;
        if (meta->flags & CURLWS_TEXT) text_ = true;
        if (meta->flags & CURLWS_BINARY) text_ = false;
        part_.insert(part_.end(), b, b + n);
        if (part_.size() > 16 << 20) {
            code_ = 1009;
            return Closed;
        }
        if (meta->bytesleft > 0 || (meta->flags & CURLWS_CONT)) continue;
        out = std::exchange(part_, {});
        return text_ ? Text : Binary;
    }
}

void Socket::close(int code)
{
    if (!curl_ || fd_ == kNoSocket || code_) return;
    uint8_t b[2];
    put16(b, uint16_t(code));
    size_t sent;
    curl_ws_send(static_cast<CURL*>(curl_), b, 2, &sent, 0, CURLWS_CLOSE);
    code_ = code;
}

} // namespace web
