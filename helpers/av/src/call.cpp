#include "call.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <thread>

#include "dave.hpp"
#include "json.hpp"
#include "os.hpp"
#include "rtp.hpp"
#include "sound.hpp"
#include "video.hpp"
#include "voice.hpp"
#include "web.hpp"

namespace {

enum Flag { kVoice = 1, kSoundshare = 2, kPriority = 4 };
constexpr uint8_t kSilence[3] = {0xF8, 0xFF, 0xFE};
constexpr size_t kPayload = 1100;  // of a video packet, so that all of it fits 1200 bytes
constexpr size_t kKept = 1024;     // sent video packets kept to send again

struct Server {
    std::string endpoint, server, channel, user, session, token;
    uint64_t group = 0;
};

// The voices of one call, as one thing to be heard.
class Voices : public Source {
  public:
    bool mix(float* out, int frames, bool deaf) override
    {
        std::lock_guard lock(m_);
        for (auto& [user, v] : voices_) v->mix(out, frames, deaf ? 0 : sound::volume(user));
        return true;
    }
    void packet(const std::string& user, uint16_t seq, uint32_t time, const uint8_t* p, size_t n, int64_t now)
    {
        std::lock_guard lock(m_);
        auto& v = voices_[user];
        if (!v) v = std::make_unique<Voice>();
        v->packet(seq, time, p, n, now);
    }
    void remove(const std::string& user)
    {
        std::lock_guard lock(m_);
        voices_.erase(user);
    }
    void clear()
    {
        std::lock_guard lock(m_);
        voices_.clear();
    }

  private:
    std::mutex m_;
    std::map<std::string, std::unique_ptr<Voice>> voices_;
};

// Everything needed to send, shared with the microphone's and the encoder's threads.
struct Out {
    std::mutex m;
    SocketId udp = kNoSocket;
    bool ready = false;
    Cipher cipher;
    std::shared_ptr<Dave> dave;
    struct Stream {
        uint32_t ssrc = 0, rtx = 0, packets = 0, bytes = 0, last_time = 0;
        int64_t last_at = 0;
        uint16_t seq = 0, rtx_seq = 0;
    } audio, video;
    uint16_t transport = 0;
    struct Kept {
        uint16_t seq;
        uint32_t time = 0;
        bool marker = false;
        int64_t again = 0;
        Bytes payload;
    };
    std::vector<Kept> kept;
    std::string rid = "100";
};

uint64_t ntp_now()
{
    int64_t us = unix_us();
    return (uint64_t(us / 1000000) + 2208988800u) << 32 | uint64_t(double(us % 1000000) * 4294.967296);
}

std::string uuid()
{
    std::random_device r;
    uint32_t v[4] = {r(), (r() & 0xFFFF0FFF) | 0x4000, (r() & 0x3FFFFFFF) | 0x80000000, r()};
    char b[40];
    snprintf(b, sizeof b, "%08x-%04x-%04x-%04x-%04x%08x", v[0], v[1] >> 16, v[1] & 0xFFFF, v[2] >> 16, v[2] & 0xFFFF, v[3]);
    return b;
}

// In plain words, for the end of a call.
std::string words(int code)
{
    switch (code) {
    case 4004: return "Discord did not accept the call's key.";
    case 4006:
    case 4009: return "The call's session is no longer valid.";
    case 4011: return "The voice server was not found.";
    case 4014: return "You were disconnected from the call.";
    case 4017: return "This call needs end-to-end encryption that this program could not offer.";
    case 4021: return "Discord is limiting how often calls can be joined. Try again later.";
    case 4022: return "The call has ended.";
    default: return "The connection to the call was lost.";
    }
}

class Call : public Talker, public std::enable_shared_from_this<Call> {
  public:
    Call(std::string id, bool stream, bool own, Server s)
      : id_(std::move(id)), stream_(stream), own_(own), server_(std::move(s)), voices_(std::make_shared<Voices>())
    {
        out_.kept.resize(kKept);
    }
    ~Call() override
    {
        if (udp_ != kNoSocket) close_socket(udp_);
    }

    // `before` had the same id and is still saying goodbye; its last words must come first.
    void start(std::shared_ptr<Call> before)
    {
        auto self = shared_from_this();
        std::thread([self, before] {
            name_thread("av-call");
            while (before && !before->ended() && !self->quit_) sleep_us(5000);
            self->run();
        }).detach();
    }

    // Runs `f` on the call's thread.
    void post(std::function<void()> f)
    {
        {
            std::lock_guard lock(posted_m_);
            posted_.push_back(std::move(f));
        }
        wake_.ring();
    }
    void move(Server s)
    {
        interrupt_ = true;
        post([this, s = std::move(s)] {
            server_ = s;
            moved_ = true;
            interrupt_ = false;
        });
    }
    void hang()
    {
        quit_ = interrupt_ = true;
        wake_.ring();
    }
    bool ended() const { return ended_; }

    void look(const std::string& user, bool on, int w, int h);
    void share(Share::Plan plan, bool on);

    void voice(const uint8_t* opus, size_t size, uint32_t time, int level) override;
    void quiet(uint32_t time) override;

  private:
    enum class End { Again, Fresh, Over };
    struct Layer {
        uint32_t ssrc = 0, rtx = 0;
        int quality = 0, w = 0, h = 0;
        bool active = true;
    };
    struct User {
        uint32_t audio = 0;
        int flags = 0;
        bool talking = false;
        int64_t heard = 0;
        std::vector<Layer> layers;
        bool video = false;
    };
    struct Look {
        int w = 0, h = 0;
        uint32_t ssrc = 0, rtx = 0;
        std::unique_ptr<VideoIn> in;
        Codec codec = Codec::None;
        std::unique_ptr<Watcher> watcher;
        int64_t asked = 0, since = 0;
        std::shared_ptr<std::atomic<bool>> bad = std::make_shared<std::atomic<bool>>(false);
    };

    void run();
    void turn(int most_ms);
    void state(const char* what, const std::string& why = "", int code = 0);
    void link_down();
    void forget_server();
    void forget_user(const std::string& user);
    bool open_udp(const std::string& ip, int port);
    void text(int op, const std::string& d);
    void handle(const Json& j);
    void handle_binary(const uint8_t* p, size_t n);
    void session_description(const Json& d);
    void video_state(const Json& d);
    void datagram(uint8_t* p, size_t n);
    void rtp(uint8_t* p, size_t n, const Rtp& h);
    void rtcp(const uint8_t* p, size_t n);
    void video_packet(const Rtp& h, const uint8_t* payload);
    void frames(const std::string& user, Look& k);
    void timers();
    void talking(const std::string& user, bool on);
    void choose(const std::string& user);
    void send_wants();
    void announce_video();
    void sharing(const std::string& what, bool on, const std::string& why = "");
    void send_rtp(Out::Stream& s, int type, bool marker, uint16_t seq, uint32_t time, const uint8_t* ext, size_t ext_size,
                  const uint8_t* head, size_t head_size, const uint8_t* p, size_t n);
    void send_audio(const uint8_t* opus, size_t size, uint32_t time, int level, bool plain);
    void send_video(const uint8_t* p, size_t n, bool key, int64_t at);
    void send_video_packet(const Out::Kept& k, bool again);
    void send_rtcp(Bytes b);
    void start_desktop_sound(const std::string& source);
    void stop_desktop_sound();

    const std::string id_;
    const bool stream_, own_;
    Server server_;
    std::atomic<bool> quit_{false}, interrupt_{false}, ended_{false};
    bool moved_ = false;
    Wake wake_;
    std::mutex posted_m_;
    std::vector<std::function<void()>> posted_;

    // the gateway
    std::unique_ptr<web::Socket> ws_;
    enum class Step { Hello, Ready, Discover, Description, Up, Resume } step_ = Step::Hello;
    int64_t step_at_ = 0;
    bool resumable_ = false, was_up_ = false, told_up_ = false, secure_ = false;
    int64_t seq_ack_ = -1;
    int beat_every_ = 0;
    int64_t beat_at_ = 0, beat_seen_ = 0;
    int tries_ = 0;
    int64_t up_since_ = 0;

    // the media line
    SocketId udp_ = kNoSocket;
    std::string mode_;
    int64_t discover_at_ = 0, ping_at_ = 0, ping_sent_ = 0;
    uint32_t ping_number_ = 0;
    int rtt_ = 80;
    Out out_;
    std::shared_ptr<Dave> dave_;
    std::shared_ptr<Voices> voices_;
    std::atomic<int> speaking_want_{0};
    int speaking_said_ = -1;
    std::atomic<int64_t> spoke_at_{0};

    std::map<std::string, User> users_;
    std::map<uint32_t, std::string> audio_of_;
    struct Early {
        int64_t at;
        Bytes packet;
    };
    std::deque<Early> early_;  // came before we knew whose it is
    std::map<uint32_t, Report> reports_;
    Arrivals arrivals_;
    uint32_t arrivals_media_ = 0;
    int64_t report_at_ = 0, sender_at_ = 0, arrivals_at_ = 0;
    std::map<std::string, Look> looks_;
    bool wants_dirty_ = false;

    std::unique_ptr<Share> share_;
    int mirror_w_ = 0, mirror_h_ = 0;
    uint64_t share_number_ = 0;
    std::atomic<bool> sound_stop_{true};
    std::thread sound_thread_;
    int want_quality_ = 100;
    double want_pixels_ = 0;
};

void Call::state(const char* what, const std::string& why, int code)
{
    Obj o;
    o.s("on", "call").s("id", id_).s("state", what);
    secure_ = dave_ && dave_->secure();
    if (!strcmp(what, "up")) {
        o.b("secure", secure_);
        told_up_ = true;
    }
    if (!strcmp(what, "ended")) o.s("why", why).i("code", code);
    emit(o.done());
}

// ---- the thread

void Call::run()
{
    state("joining");
    if (!stream_) sound::add_talker(shared_from_this());
    if (!own_) sound::add(voices_);
    std::string why;
    int code = 0;
    while (!quit_) {
        if (std::exchange(moved_, false)) {
            if (std::exchange(told_up_, false)) state("again");
            forget_server();
            tries_ = 0;
        }
        ws_ = std::make_unique<web::Socket>();
        std::string endpoint = server_.endpoint;
        if (endpoint.find("://") == std::string::npos) endpoint = "wss://" + endpoint;
        std::string url = endpoint + "/?v=9", failed;
        code = 0;
        if (ws_->open(url, interrupt_, failed)) {
            step_ = Step::Hello;
            step_at_ = now_ms();
            beat_every_ = 0;
            while (!quit_ && !moved_ && !ws_->code()) turn(1000);
            code = ws_->code();
        }
        else say("call %s: %s", id_.c_str(), failed.c_str());
        if (quit_ || moved_) {
            if (moved_ && ws_) ws_->close(1000);
            continue;
        }
        link_down();
        say("call %s: lost, code %d", id_.c_str(), code);

        static const std::set<int> over{4004, 4011, 4012, 4014, 4016, 4017, 4021, 4022};
        bool invalid = code == 4006 || code == 4009;
        if (over.contains(code) || (invalid && !resumable_)) {
            why = words(code);
            break;
        }
        if (now_ms() - up_since_ > 60000 && up_since_) tries_ = 0;
        if (++tries_ > (was_up_ ? 8 : 4)) {
            why = was_up_ ? words(0) : "The voice server could not be reached.";
            break;
        }
        if (std::exchange(told_up_, false)) state("again");
        if (invalid || tries_ > 3) {
            resumable_ = false;
            forget_server();
        }
        up_since_ = 0;
        // Sound may still flow while the gateway is away, so the waiting goes on serving it.
        int64_t until = now_ms() + (tries_ == 1 || invalid ? 50 : std::min(8000, 500 << tries_));
        while (!quit_ && !moved_ && now_ms() < until) turn(int(until - now_ms()));
    }

    if (!stream_) sound::remove_talker(this);
    sound::remove(voices_.get());
    if (share_) sharing(share_->plan().what, false);
    share_.reset();
    sound_stop_ = true;
    if (sound_thread_.joinable()) sound_thread_.join();
    if (ws_ && quit_) ws_->close(1000);
    forget_server();
    looks_.clear();
    ws_.reset();
    state("ended", quit_ ? "" : why, quit_ ? 0 : code);
    ended_ = true;
}

void Call::turn(int most)
{
    int64_t now = now_ms();
    int wait = most;
    auto due = [&](int64_t at) { wait = std::clamp(int(at - now), 0, wait); };
    bool line = ws_ && !ws_->code() && ws_->fd() != kNoSocket;
    if (line && beat_every_) due(beat_at_);
    if (udp_ != kNoSocket) {
        bool watching = false, talking_now = false;
        for (auto& [u, k] : looks_) watching |= k.ssrc != 0;
        for (auto& [u, x] : users_) talking_now |= x.talking;
        if (step_ == Step::Discover) due(discover_at_);
        if (watching) wait = std::min(wait, 20);
        else if (talking_now) wait = std::min(wait, 100);
    }
    Poll p[3] = {{wake_.fd(), kPollIn, 0}, {udp_, kPollIn, 0}, {line ? ws_->fd() : kNoSocket, kPollIn, 0}};
    int n = poll_sockets(p, 3, wait);
    if (n > 0 && p[0].revents) {
        wake_.clear();
        std::vector<std::function<void()>> todo;
        {
            std::lock_guard lock(posted_m_);
            todo.swap(posted_);
        }
        for (auto& f : todo) f();
        if (quit_ || moved_) return;
    }
    if (n > 0 && p[1].revents && udp_ != kNoSocket) {
        uint8_t b[2048];
        for (int i = 0; i < 400; ++i) {
            long got = recv_nowait(udp_, b, sizeof b);
            if (got < 0) break;
            datagram(b, size_t(got));
        }
    }
    if (line) {
        Bytes b;
        for (int i = 0; i < 100 && !ws_->code(); ++i) {
            auto got = ws_->take(b);
            if (got == web::Socket::Text) {
                Json j;
                if (Json::parse({reinterpret_cast<char*>(b.data()), b.size()}, j)) handle(j);
            }
            else if (got == web::Socket::Binary) handle_binary(b.data(), b.size());
            else break;
        }
    }
    timers();
}

void Call::text(int op, const std::string& d)
{
    if (!ws_ || ws_->code() || ws_->fd() == kNoSocket) return;
    std::string s = "{\"op\":" + std::to_string(op) + ",\"d\":" + d + "}";
    ws_->send(s.data(), s.size(), true);
}

// The gateway is gone; the media line may live on until we know better.
void Call::link_down()
{
    ws_.reset();
    speaking_said_ = -1;
    if (step_ != Step::Up && step_ != Step::Resume && step_ != Step::Hello) resumable_ = false;
}

void Call::forget_user(const std::string& user)
{
    auto it = users_.find(user);
    if (it == users_.end()) return;
    talking(user, false);
    if (it->second.video) emit(Obj().s("on", "video").s("id", id_).s("user", user).b("is", false).i("w", 0).i("h", 0).done());
    std::erase_if(audio_of_, [&](auto& a) { return a.second == user; });
    voices_->remove(user);
    if (auto k = looks_.find(user); k != looks_.end()) {
        k->second.ssrc = k->second.rtx = 0;
        k->second.in.reset();
        k->second.watcher.reset();
    }
    users_.erase(it);
}

void Call::forget_server()
{
    {
        std::lock_guard lock(out_.m);
        out_.ready = false;
        out_.udp = kNoSocket;
        out_.dave.reset();
        for (auto& k : out_.kept) k = {};
    }
    if (udp_ != kNoSocket) close_socket(udp_);
    udp_ = kNoSocket;
    while (!users_.empty()) forget_user(users_.begin()->first);
    talking(server_.user, false);
    voices_->clear();
    audio_of_.clear();
    early_.clear();
    reports_.clear();
    arrivals_ = {};
    dave_.reset();
    resumable_ = false;
    seq_ack_ = -1;
    speaking_said_ = -1;
    want_quality_ = 100;
    want_pixels_ = 0;
}

// ---- the gateway

void Call::handle(const Json& j)
{
    if (j.has("seq")) seq_ack_ = int64_t(j.num("seq"));
    auto& d = j["d"];
    switch (j.integer("op", -1, -1, 1000)) {
    case 8: {
        beat_every_ = d.integer("heartbeat_interval", 5000, 100, 600000);
        beat_every_ = std::min(beat_every_, 15000);
        beat_at_ = now_ms() + beat_every_ / 2;
        beat_seen_ = now_ms();
        if (resumable_) {
            step_ = Step::Resume;
            text(7, Obj().s("server_id", server_.server).s("channel_id", server_.channel).s("session_id", server_.session)
                        .s("token", server_.token).i("seq_ack", seq_ack_).done());
        }
        else {
            forget_server();
            step_ = Step::Ready;
            std::string streams = own_ || !stream_
                ? "[" + Obj().s("type", own_ ? "screen" : "video").s("rid", "100").i("quality", 100).done() + "]" : "[]";
            text(0, Obj().s("server_id", server_.server).s("channel_id", server_.channel).s("user_id", server_.user)
                        .s("session_id", server_.session).s("token", server_.token).b("video", true).raw("streams", streams)
                        .i("max_dave_protocol_version", Dave::newest()).done());
        }
        step_at_ = now_ms();
        break;
    }
    case 2: {
        if (step_ != Step::Ready) break;
        std::vector<std::string> modes;
        for (auto& m : d["modes"].list) modes.push_back(m.text());
        auto mode = Cipher::pick(modes);
        uint32_t ssrc = uint32_t(d.num("ssrc"));
        if (!mode || !open_udp(d.str("ip"), d.integer("port", 0, 0, 65535))) {
            say("call %s: no usable media line", id_.c_str());
            text(32, "{}");
            ws_->close(1000);
            break;
        }
        mode_ = mode;
        {
            std::lock_guard lock(out_.m);
            out_.audio = {};
            out_.video = {};
            out_.audio.ssrc = ssrc;
            out_.video.ssrc = ssrc + 1;
            out_.video.rtx = ssrc + 2;
            if (auto& s = d["streams"].list; !s.empty()) {
                out_.video.ssrc = uint32_t(s[0].num("ssrc", ssrc + 1));
                out_.video.rtx = uint32_t(s[0].num("rtx_ssrc", out_.video.ssrc + 1));
                out_.rid = s[0].str("rid", "100").substr(0, 16);
            }
            std::random_device r;
            out_.audio.seq = uint16_t(r());
            out_.video.seq = uint16_t(r());
            out_.video.rtx_seq = uint16_t(r());
        }
        step_ = Step::Discover;
        step_at_ = now_ms();
        discover_at_ = 0;
        break;
    }
    case 4: session_description(d); break;
    case 3: beat_at_ = 0; break;
    case 6: beat_seen_ = now_ms(); break;
    case 9:
        if (step_ != Step::Resume) break;
        step_ = Step::Up;
        up_since_ = now_ms();
        state("up");
        if (share_) announce_video();
        wants_dirty_ = true;
        break;
    case 5: {
        std::string user = d.str("user_id");
        uint32_t ssrc = uint32_t(d.num("ssrc"));
        if (user.empty() || user == server_.user || users_.size() > 5000) break;
        auto& u = users_[user];
        u.flags = d.integer("speaking", 0, 0, 255);
        if (ssrc && ssrc != u.audio) {
            if (u.audio) audio_of_.erase(u.audio);
            u.audio = ssrc;
            audio_of_[ssrc] = user;
        }
        if (!u.flags) talking(user, false);
        break;
    }
    case 11:
        for (auto& u : d["user_ids"].list) {
            if (u.text().empty() || u.text() == server_.user || users_.size() > 5000) continue;
            users_[u.text()];
            if (dave_) dave_->joined(u.text());
        }
        break;
    case 12: video_state(d); break;
    case 13:
        forget_user(d.str("user_id"));
        if (dave_) dave_->left(d.str("user_id"));
        break;
    case 15: {
        uint32_t mine;
        {
            std::lock_guard lock(out_.m);
            mine = out_.video.ssrc;
        }
        std::string key = std::to_string(mine);
        want_quality_ = d.has(key) ? d.integer(key, 100, 0, 100) : d.integer("any", want_quality_, 0, 100);
        want_pixels_ = d["pixelCounts"].num(key, 0);
        if (share_) share_->want(want_quality_, want_pixels_);
        break;
    }
    case 21: if (dave_) dave_->prepare_transition(d.integer("transition_id", 0, 0, 65535), d.integer("protocol_version", 0, 0, 65535)); break;
    case 22: if (dave_) dave_->execute_transition(d.integer("transition_id", 0, 0, 65535)); break;
    case 24: if (dave_) dave_->prepare_epoch(int64_t(d.num("epoch", 1)), d.integer("protocol_version", 1, 0, 65535)); break;
    default: break;
    }
    if (step_ == Step::Up && dave_ && dave_->secure() != secure_) state("up");
}

void Call::handle_binary(const uint8_t* p, size_t n)
{
    if (n < 3) return;
    seq_ack_ = be16(p);
    int op = p[2];
    p += 3;
    n -= 3;
    if (!dave_) {
        // The external sender may come before the session description.
        dave_ = std::make_shared<Dave>(server_.group, server_.user,
            [this](int o, const std::string& d) { text(o, d); },
            [this](int o, const uint8_t* data, size_t size) {
                Bytes b(size + 1);
                b[0] = uint8_t(o);
                memcpy(&b[1], data, size);
                if (ws_ && !ws_->code()) ws_->send(b.data(), b.size(), false);
            });
        for (auto& [user, u] : users_) dave_->joined(user);
    }
    if (op == 25) dave_->external_sender(p, n);
    else if (op == 27) dave_->proposals(p, n);
    else if (op == 29 && n >= 2) dave_->commit(be16(p), p + 2, n - 2);
    else if (op == 30 && n >= 2) dave_->welcome(be16(p), p + 2, n - 2);
    if (step_ == Step::Up && dave_->secure() != secure_) state("up");
}

void Call::session_description(const Json& d)
{
    auto& key = d["secret_key"].list;
    if (step_ == Step::Up && key.empty()) return;
    if (step_ != Step::Description && step_ != Step::Up) return;
    uint8_t k[32];
    if (key.size() != 32) {
        say("call %s: no usable key", id_.c_str());
        ws_->close(1000);
        return;
    }
    for (int i = 0; i < 32; ++i) k[i] = uint8_t(key[size_t(i)].n);
    if (!dave_) {
        uint8_t none[3] = {uint8_t(std::max<int64_t>(seq_ack_, 0) >> 8), uint8_t(std::max<int64_t>(seq_ack_, 0)), 0};
        int64_t ack = seq_ack_;
        handle_binary(none, 3);
        seq_ack_ = ack;
    }
    bool good;
    {
        std::lock_guard lock(out_.m);
        good = out_.cipher.set(d.str("mode", mode_), k);
        dave_->codec(out_.audio.ssrc, Codec::Opus);
        dave_->codec(out_.video.ssrc, Codec::H264);
        out_.dave = dave_;
        out_.udp = udp_;
        out_.ready = good;
    }
    if (!good) {
        ws_->close(1000);
        return;
    }
    for (auto& [user, u] : users_) dave_->joined(user);
    dave_->begin(d.integer("dave_protocol_version", 0, 0, 65535));
    step_ = Step::Up;
    resumable_ = was_up_ = true;
    up_since_ = now_ms();
    // The server wants to hear of both kinds before any packet comes or goes.
    text(5, Obj().i("speaking", 0).i("delay", 0).i("ssrc", out_.audio.ssrc).done());
    speaking_said_ = 0;
    announce_video();
    wants_dirty_ = true;
    ping_at_ = 0;
    report_at_ = sender_at_ = now_ms() + 1000;
    state("up");
}

void Call::announce_video()
{
    uint32_t audio, video, rtx;
    std::string rid;
    {
        std::lock_guard lock(out_.m);
        audio = out_.audio.ssrc;
        video = out_.video.ssrc;
        rtx = out_.video.rtx;
        rid = out_.rid;
    }
    if (!share_) {
        text(12, Obj().i("audio_ssrc", audio).i("video_ssrc", 0).i("rtx_ssrc", 0).raw("streams", "[]").done());
        return;
    }
    Share::Plan p = share_->plan();
    int most_w = p.w > 0 ? p.w : 3840, most_h = p.h > 0 ? p.h : 2160;
    std::string s = Obj().s("type", "video").s("rid", rid).i("ssrc", video).b("active", true).i("quality", 100).i("rtx_ssrc", rtx)
                        .i("max_bitrate", share_top_rate(most_w, most_h, p.fps)).i("max_framerate", p.fps)
                        .raw("max_resolution", Obj().s("type", "fixed").i("width", most_w).i("height", most_h).done()).done();
    text(12, Obj().i("audio_ssrc", audio).i("video_ssrc", video).i("rtx_ssrc", rtx).raw("streams", "[" + s + "]").done());
    share_->want(want_quality_, want_pixels_);
    share_->need_key();
}

void Call::video_state(const Json& d)
{
    std::string user = d.str("user_id");
    if (user.empty() || user == server_.user || users_.size() > 5000) return;
    auto& u = users_[user];
    uint32_t audio = uint32_t(d.num("audio_ssrc"));
    if (audio && audio != u.audio) {
        if (u.audio) audio_of_.erase(u.audio);
        u.audio = audio;
        audio_of_[audio] = user;
    }
    u.layers.clear();
    for (auto& s : d["streams"].list) {
        Layer l;
        l.ssrc = uint32_t(s.num("ssrc"));
        l.rtx = uint32_t(s.num("rtx_ssrc", l.ssrc + 1));
        l.quality = s.integer("quality", 100, 0, 100);
        l.active = s.flag("active", true);
        l.w = s["max_resolution"].integer("width", 0, 0, 16384);
        l.h = s["max_resolution"].integer("height", 0, 0, 16384);
        if (l.ssrc && l.active && u.layers.size() < 8) u.layers.push_back(l);
    }
    uint32_t main = uint32_t(d.num("video_ssrc"));
    if (main && u.layers.empty() && d["streams"].list.empty()) u.layers.push_back({main, main + 1, 100, 0, 0, true});
    bool on = main && !u.layers.empty();
    if (!on) u.layers.clear();
    if (on || u.video) {
        int w = 0, h = 0;
        for (auto& l : u.layers)
            if (l.w > w) w = l.w, h = l.h;
        emit(Obj().s("on", "video").s("id", id_).s("user", user).b("is", on).i("w", w).i("h", h).done());
    }
    u.video = on;
    wants_dirty_ = true;
    choose(user);
}

// ---- looking at people

void Call::look(const std::string& user, bool on, int w, int h)
{
    if (user == server_.user) {
        // What we show ourselves, straight from the camera.
        mirror_w_ = on ? w : 0;
        mirror_h_ = on ? h : 0;
        if (share_) share_->mirror(on, "call:" + id_ + ":" + user, w, h);
        return;
    }
    if (!on) {
        if (looks_.erase(user)) wants_dirty_ = true;
        return;
    }
    auto& k = looks_[user];
    k.w = w;
    k.h = h;
    if (k.watcher) k.watcher->size(w, h);
    choose(user);
}

void Call::choose(const std::string& user)
{
    wants_dirty_ = true;
    auto it = looks_.find(user);
    if (it == looks_.end()) return;
    auto& k = it->second;
    auto u = users_.find(user);
    const Layer* best = nullptr;
    if (u != users_.end())
        for (auto& l : u->second.layers) {
            bool small = k.h > 0 && k.h <= 360;
            if (!best || (small ? l.quality < best->quality : l.quality > best->quality)) best = &l;
        }
    if (!best) {
        k.ssrc = k.rtx = 0;
        k.in.reset();
        k.watcher.reset();
        return;
    }
    if (k.ssrc == best->ssrc) return;
    k.ssrc = best->ssrc;
    k.rtx = best->rtx;
    k.in.reset();
    k.since = now_ms();
    if (k.watcher) return;
    auto bad = k.bad;
    k.watcher = std::make_unique<Watcher>("call:" + id_ + ":" + user, k.w, k.h, [bad] { *bad = true; },
        [id = id_, user](int w, int h) {
            emit(Obj().s("on", "video").s("id", id).s("user", user).b("is", true).i("w", w).i("h", h).done());
        });
}

void Call::send_wants()
{
    // All that is not named, and with it every voice; what shows people nobody looks at is named, and not wanted.
    Obj o, pixels;
    o.i("any", 100);
    std::set<uint32_t> seen;
    for (auto& [user, k] : looks_)
        if (k.ssrc) seen.insert(k.ssrc);
    for (auto& [user, u] : users_)
        for (auto& l : u.layers)
            if (!seen.contains(l.ssrc)) o.i(std::to_string(l.ssrc), 0);
    for (uint32_t ssrc : seen) o.i(std::to_string(ssrc), 100);
    for (auto& [user, k] : looks_) {
        if (!k.ssrc) continue;
        if (k.w > 0 && k.h > 0) pixels.i(std::to_string(k.ssrc), int64_t(k.w) * k.h);
    }
    o.raw("pixelCounts", pixels.done());
    text(15, o.done());
}

// ---- packets in

bool Call::open_udp(const std::string& ip, int port)
{
    if (udp_ != kNoSocket) close_socket(udp_);
    udp_ = open_udp_socket(ip, port);
    return udp_ != kNoSocket;
}

void Call::datagram(uint8_t* p, size_t n)
{
    if (n == 74 && be16(p) == 2 && be16(p + 2) == 70) {
        if (step_ != Step::Discover) return;
        std::string address(reinterpret_cast<char*>(p + 8), strnlen(reinterpret_cast<char*>(p + 8), 64));
        int port = be16(p + 72);
        std::string codecs = Obj().s("name", "opus").s("type", "audio").i("priority", 1000).i("payload_type", kOpusType).done();
        int place = 0;
        for (auto& c : kVideoCodecs)
            if (can_decode(c.codec))
                codecs += "," + Obj().s("name", c.name).s("type", "video").i("priority", 1000 * ++place).i("payload_type", c.type)
                                    .i("rtx_payload_type", c.rtx).b("encode", c.encode).b("decode", true).done();
        step_ = Step::Description;
        step_at_ = now_ms();
        text(1, Obj().s("protocol", "udp")
                    .raw("data", Obj().s("address", address).i("port", port).s("mode", mode_).done())
                    .raw("codecs", "[" + codecs + "]").s("rtc_connection_id", uuid()).raw("experiments", "[]").done());
        return;
    }
    if (n == 8 && be32(p) == 0x1337F00D) {
        if (be32(p + 4) != ping_number_ || !ping_sent_) return;
        rtt_ = int((now_us() - ping_sent_) / 1000);
        ping_sent_ = 0;
        emit(Obj().s("on", "ping").s("id", id_).i("ms", rtt_).done());
        return;
    }
    if (is_rtcp(p, n)) {
        size_t size;
        {
            std::lock_guard lock(out_.m);
            size = out_.ready ? out_.cipher.open(p, n, 8) : 0;
        }
        if (size) rtcp(p, size);
        return;
    }
    size_t clear = rtp_clear(p, n);
    if (!clear) return;
    size_t size;
    {
        std::lock_guard lock(out_.m);
        size = out_.ready ? out_.cipher.open(p, n, clear) : 0;
    }
    Rtp h;
    if (size && rtp_parse(p, size, h)) rtp(p, size, h);
}

void Call::rtp(uint8_t* p, size_t n, const Rtp& h)
{
    int64_t now = now_us();
    if (h.transport >= 0) {
        arrivals_.packet(uint16_t(h.transport), now);
        arrivals_media_ = h.ssrc;
    }
    if (h.type != kOpusType) {
        video_packet(h, p + h.at);
        return;
    }
    auto who = audio_of_.find(h.ssrc);
    if (who == audio_of_.end()) {
        while (!early_.empty() && (now - early_.front().at > 2000000 || early_.size() >= 100)) early_.pop_front();
        early_.push_back({now, Bytes(p, p + n)});
        return;
    }
    if (reports_.size() < 200) reports_[h.ssrc].packet(h, kRate, now);
    if (h.size == 0 || own_) return;
    const std::string& user = who->second;
    const uint8_t* opus = p + h.at;
    size_t size = h.size;
    Bytes plain;
    if (!dave_ || !dave_->decrypt(user, false, opus, size, plain)) return;
    opus = plain.data();
    size = plain.size();
    auto& u = users_[user];
    if (is_silence(opus, size)) talking(user, false);
    else {
        u.heard = now / 1000;
        int flags = h.speaker > 0 ? h.speaker : u.flags;
        if (!stream_ && !(flags & kSoundshare)) talking(user, true);
    }
    voices_->packet(user, h.seq, h.time, opus, size, now);
}

void Call::talking(const std::string& user, bool on)
{
    static const std::string nobody;
    if (user != server_.user) {
        auto it = users_.find(user);
        if (it == users_.end() || it->second.talking == on) return;
        it->second.talking = on;
    }
    else {
        // Our own; the flag lives with the microphone's thread.
        if (on || !(speaking_want_.exchange(0))) return;
    }
    emit(Obj().s("on", "talk").s("id", id_).s("user", user).b("is", on).done());
}

void Call::video_packet(const Rtp& h, const uint8_t* payload)
{
    for (auto& [user, k] : looks_) {
        if (!k.ssrc || (h.ssrc != k.ssrc && h.ssrc != k.rtx)) continue;
        Rtp r = h;
        if (h.ssrc == k.rtx) {
            if (h.size < 2 || !k.in) return;
            r.seq = be16(payload);
            r.at += 2;
            r.size -= 2;
            payload += 2;
        }
        else {
            Codec c = codec_of_type(h.type);
            if (c == Codec::None || c == Codec::Opus) return;
            if (!k.in || c != k.codec) {
                k.in = std::make_unique<VideoIn>(c);
                k.codec = c;
            }
            reports_[h.ssrc].packet(h, 90000, now_us());
        }
        k.in->packet(r, payload, now_ms());
        frames(user, k);
        return;
    }
}

void Call::frames(const std::string& user, Look& k)
{
    Frame f;
    while (k.in && k.in->next(f, now_ms())) {
        Bytes plain;
        bool ok = dave_ && dave_->decrypt(user, true, f.data.data(), f.data.size(), plain);
        if (!ok && dave_ && !f.other.empty()) ok = dave_->decrypt(user, true, f.other.data(), f.other.size(), plain);
        if (!ok) {
            k.in->need_key();
            continue;
        }
        f.data = std::move(plain);
        f.other.clear();
        if (k.watcher) k.watcher->frame(k.codec, std::move(f));
        f = {};
    }
}

void Call::rtcp(const uint8_t* p, size_t n)
{
    Feedback f;
    rtcp_parse(p, n, f);
    if (f.sender)
        if (auto it = reports_.find(f.sender); it != reports_.end()) {
            it->second.lsr = f.sender_ntp;
            it->second.lsr_at = now_us();
        }
    uint32_t audio, video;
    {
        std::lock_guard lock(out_.m);
        audio = out_.audio.ssrc;
        video = out_.video.ssrc;
    }
    double lost = -1;
    for (auto& b : f.blocks) {
        if (b.ssrc == audio) sound::set_loss(int(b.lost * 100));
        if (b.ssrc == video) lost = b.lost;
    }
    if (f.seen >= 20) lost = std::max(lost, double(f.lost) / f.seen);
    if (share_ && (lost >= 0 || f.limit > 0)) share_->loss(std::max(lost, 0.0), f.limit);
    for (uint32_t k : f.keys)
        if (k == video && share_) share_->need_key();
    int64_t now = now_ms();
    size_t again = 0;
    for (auto& [media, seq] : f.nacks) {
        if (media != video || ++again > 500) continue;
        std::lock_guard lock(out_.m);
        auto& k = out_.kept[seq % kKept];
        if (k.payload.empty() || k.seq != seq || now - k.again < 20) continue;
        k.again = now;
        send_video_packet(k, true);
    }
}

// ---- packets out

// With out_.m held.
void Call::send_rtp(Out::Stream& s, int type, bool marker, uint16_t seq, uint32_t time, const uint8_t* ext, size_t ext_size,
                    const uint8_t* head, size_t head_size, const uint8_t* p, size_t n)
{
    Bytes b(16 + ext_size + head_size + n);
    b[0] = 0x90;
    b[1] = uint8_t(type | (marker ? 128 : 0));
    put16(&b[2], seq);
    put32(&b[4], time);
    put32(&b[8], &s == &out_.video && type != kVideoCodecs[0].type ? s.rtx : s.ssrc);
    put16(&b[12], 0xBEDE);
    put16(&b[14], uint16_t(ext_size / 4));
    memcpy(&b[16], ext, ext_size);
    if (head_size) memcpy(&b[16 + ext_size], head, head_size);
    memcpy(&b[16 + ext_size + head_size], p, n);
    out_.cipher.seal(b, 16);
    send_nowait(out_.udp, b.data(), b.size());
}

void Call::send_audio(const uint8_t* opus, size_t size, uint32_t time, int level, bool plain)
{
    std::lock_guard lock(out_.m);
    if (!out_.ready) return;
    Bytes b;
    if (plain) b.assign(opus, opus + size);
    else if (!out_.dave->encrypt(false, out_.audio.ssrc, opus, size, b)) return;
    int flags = own_ ? kSoundshare : kVoice;
    uint8_t ext[4] = {0x10, uint8_t((plain ? 0 : 128) | level), 0x90, uint8_t((flags & 3) << 1 | (flags & 4) >> 2)};
    auto& s = out_.audio;
    send_rtp(s, kOpusType, false, s.seq++, time, ext, 4, nullptr, 0, b.data(), b.size());
    ++s.packets;
    s.bytes += uint32_t(b.size());
    s.last_time = time;
    s.last_at = now_us();
}

void Call::voice(const uint8_t* opus, size_t size, uint32_t time, int level)
{
    spoke_at_ = now_ms();
    if (speaking_want_.exchange(1) == 0) {
        if (!own_) emit(Obj().s("on", "talk").s("id", id_).s("user", server_.user).b("is", true).done());
        wake_.ring();
    }
    send_audio(opus, size, time, level, false);
}

void Call::quiet(uint32_t time)
{
    for (int i = 0; i < 5; ++i) send_audio(kSilence, 3, time + uint32_t(i * kFrame), 127, true);
    if (speaking_want_.exchange(0) && !own_)
        emit(Obj().s("on", "talk").s("id", id_).s("user", server_.user).b("is", false).done());
}

// With out_.m held.
void Call::send_video_packet(const Out::Kept& k, bool again)
{
    auto& s = out_.video;
    // abs-send-time, transport number, playout delay 0, and which layer it is.
    Bytes ext{0x32, 0, 0, 0, 0x51, 0, 0, 0x62, 0, 0, 0};
    uint32_t send_time = uint32_t(uint64_t(now_us() % 64000000) * 262144 / 1000000);
    ext[1] = uint8_t(send_time >> 16);
    ext[2] = uint8_t(send_time >> 8);
    ext[3] = uint8_t(send_time);
    put16(&ext[5], out_.transport++);
    ext.push_back(uint8_t((again ? 12 : 11) << 4 | (out_.rid.size() - 1)));
    ext.insert(ext.end(), out_.rid.begin(), out_.rid.end());
    while (ext.size() % 4) ext.push_back(0);
    uint8_t number[2];
    put16(number, k.seq);
    auto& c = kVideoCodecs[0];
    if (again) send_rtp(s, c.rtx, k.marker, s.rtx_seq++, k.time, ext.data(), ext.size(), number, 2, k.payload.data(), k.payload.size());
    else send_rtp(s, c.type, k.marker, k.seq, k.time, ext.data(), ext.size(), nullptr, 0, k.payload.data(), k.payload.size());
    ++s.packets;
    s.bytes += uint32_t(k.payload.size());
}

void Call::send_video(const uint8_t* p, size_t n, bool, int64_t at)
{
    std::vector<Piece> pieces;
    uint32_t time = uint32_t(at * 9 / 100);
    {
        std::lock_guard lock(out_.m);
        if (!out_.ready) return;
        Bytes b;
        if (!out_.dave->encrypt(true, out_.video.ssrc, p, n, b)) return;
        pieces = packetize_h264(b.data(), b.size(), kPayload);
    }
    // A large picture is spread over a few milliseconds instead of flooding the line at once.
    for (size_t i = 0; i < pieces.size(); ++i) {
        if (i && i % 12 == 0) sleep_us(1000);
        std::lock_guard lock(out_.m);
        if (!out_.ready) return;
        auto& s = out_.video;
        auto& k = out_.kept[s.seq % kKept];
        k = {s.seq, time, pieces[i].last, 0, std::move(pieces[i].data)};
        ++s.seq;
        send_video_packet(k, false);
        s.last_time = time;
        s.last_at = now_us();
    }
}

void Call::send_rtcp(Bytes b)
{
    std::lock_guard lock(out_.m);
    if (!out_.ready) return;
    out_.cipher.seal(b, 8);
    send_nowait(out_.udp, b.data(), b.size());
}

// ---- sharing

void Call::sharing(const std::string& what, bool on, const std::string& why)
{
    emit(Obj().s("on", "sharing").s("id", id_).s("what", what).b("is", on).s("why", why).done());
}

void Call::share(Share::Plan plan, bool on)
{
    if (!on) {
        if (!share_ || share_->plan().what != plan.what) return;
        std::string what = share_->plan().what;
        stop_desktop_sound();
        share_.reset();
        announce_video();
        sharing(what, false);
        return;
    }
    if (share_ && share_->plan().what == "screen" && plan.what == "screen") {
        // At once, and also when nobody looks or the new source cannot be opened.
        if (!plan.sound) stop_desktop_sound();
        share_->change(std::move(plan));
        return;
    }
    if (share_) share({share_->plan().what, "", "", 0, 0, 0, false}, false);
    auto number = ++share_number_;
    std::string what = plan.what;
    share_ = std::make_unique<Share>(plan,
        [this](const uint8_t* p, size_t n, bool key, int64_t at) { send_video(p, n, key, at); },
        [this, what, number] {
            post([this, what, number] {
                if (number != share_number_ || !share_) return;
                sharing(what, true);
                if (share_->plan().sound) start_desktop_sound(share_->plan().source);
            });
        },
        [this, what, number](std::string why) {
            post([this, what, number, why] {
                if (number != share_number_ || !share_) return;
                stop_desktop_sound();
                share_.reset();
                announce_video();
                sharing(what, false, why);
            });
        },
        [this, what, number](std::string why) {
            post([this, what, number, why] {
                if (number != share_number_ || !share_) return;
                if (why.empty()) {
                    if (step_ == Step::Up) announce_video();
                    sharing(what, true);
                    if (share_->plan().sound) start_desktop_sound(share_->plan().source);
                }
                else sharing(what, true, why);
            });
        });
    if (mirror_w_ > 0) share_->mirror(true, "call:" + id_ + ":" + server_.user, mirror_w_, mirror_h_);
    if (step_ == Step::Up) announce_video();
}

// The desktop's sound beside a shared screen: 20 ms at a time by our own clock. A live share whose
// source changed only tells the sound where to take it from.
void Call::start_desktop_sound(const std::string& source)
{
    if (!pulse::open_desktop({source, sound::output_device()})) return;
    if (sound_thread_.joinable()) return;
    sound_stop_ = false;
    sound_thread_ = std::thread([this] {
        name_thread("av-desktop");
        int err;
        auto enc = opus_encoder_create(kRate, 2, OPUS_APPLICATION_AUDIO, &err);
        opus_encoder_ctl(enc, OPUS_SET_BITRATE(128000));
        uint32_t time = 0;
        int empty = 1000;
        int64_t next = now_us();
        while (!sound_stop_) {
            float pcm[2 * kFrame];
            pulse::read_desktop(pcm, kFrame);
            float peak = 0;
            for (float v : pcm) peak = std::max(peak, std::abs(v));
            empty = peak > 0.00003f ? 0 : empty + 1;
            if (empty < 25) {
                uint8_t b[1275];
                int n = opus_encode_float(enc, pcm, kFrame, b, sizeof b);
                if (n > 0) voice(b, size_t(n), time, 20);
            }
            else if (empty == 25) quiet(time);
            time += kFrame;
            next += 20000;
            int64_t wait = next - now_us();
            if (wait > 0) sleep_us(wait);
            else if (wait < -200000) next = now_us();
        }
        opus_encoder_destroy(enc);
        pulse::close_desktop();
    });
}

void Call::stop_desktop_sound()
{
    sound_stop_ = true;
    if (sound_thread_.joinable()) sound_thread_.join();
}

// ---- what is due

void Call::timers()
{
    int64_t now = now_ms();
    bool line = ws_ && !ws_->code() && ws_->fd() != kNoSocket;
    if (line && dave_) dave_->tick();
    if (line) {
        if (step_ != Step::Up && now - step_at_ > 12000) {
            say("call %s: the server stopped answering at step %d", id_.c_str(), int(step_));
            if (step_ == Step::Discover) text(32, "{}");
            ws_->close(4000);
            return;
        }
        if (beat_every_ && now >= beat_at_) {
            if (now - beat_seen_ > beat_every_ + 10000) {
                ws_->close(4000);
                return;
            }
            text(3, Obj().i("t", unix_us() / 1000).i("seq_ack", seq_ack_).done());
            beat_at_ = now + beat_every_;
        }
        if (step_ == Step::Discover && now >= discover_at_) {
            uint8_t b[74] = {};
            put16(b, 1);
            put16(b + 2, 70);
            put32(b + 4, out_.audio.ssrc);
            send_nowait(udp_, b, sizeof b);
            discover_at_ = now + 400;
        }
        if (step_ == Step::Up) {
            int want = speaking_want_ ? (own_ ? kSoundshare : kVoice) : 0;
            // Off is said a good while late, so that pauses between words do not become messages.
            if (want != speaking_said_ && (want || now - spoke_at_ > 2000)) {
                text(5, Obj().i("speaking", want).i("delay", 0).i("ssrc", out_.audio.ssrc).done());
                speaking_said_ = want;
            }
            if (std::exchange(wants_dirty_, false)) send_wants();
        }
    }
    if (udp_ == kNoSocket || !out_.ready) return;
    if (now >= ping_at_) {
        uint8_t b[8];
        put32(b, 0x1337CAFE);
        put32(b + 4, ++ping_number_);
        ping_sent_ = now_us();
        send_nowait(udp_, b, sizeof b);
        ping_at_ = now + 5000;
    }
    if (!early_.empty()) {
        std::deque<Early> held;
        held.swap(early_);
        for (auto& e : held) {
            Rtp h;
            if (now_us() - e.at < 2000000 && rtp_parse(e.packet.data(), e.packet.size(), h)) {
                if (audio_of_.contains(h.ssrc)) rtp(e.packet.data(), e.packet.size(), h);
                else early_.push_back(std::move(e));
            }
        }
    }
    for (auto& [user, u] : users_)
        if (u.talking && now - u.heard > 350) talking(user, false);
    uint32_t self = out_.audio.ssrc;
    for (auto& [user, k] : looks_) {
        if (!k.ssrc) continue;
        if (k.in) {
            if (k.bad->exchange(false)) k.in->need_key();
            frames(user, k);
            if (auto m = k.in->missing(now, rtt_); !m.empty()) send_rtcp(rtcp_nack(self, k.ssrc, m));
        }
        bool wants = !k.in || k.in->take_wants_key() || k.in->waiting();
        int64_t pause = now - k.since < 10000 ? 500 : 2000;
        if (wants && now - k.asked > pause) {
            k.asked = now;
            send_rtcp(rtcp_pli(self, k.ssrc));
        }
    }
    if (arrivals_.any() && now >= arrivals_at_) {
        arrivals_at_ = now + 100;
        send_rtcp(arrivals_.report(self, arrivals_media_));
    }
    if (now >= report_at_) {
        bool video = false;
        std::vector<Report*> all;
        for (auto& [ssrc, r] : reports_)
            if (r.last >= 0 && r.got > r.got_before) {
                all.push_back(&r);
                video |= !audio_of_.contains(ssrc);
            }
        if (!all.empty()) send_rtcp(rtcp_receiver(self, all, now_us()));
        report_at_ = now + (video ? 1000 : 5000);
    }
    if (now >= sender_at_) {
        sender_at_ = now + 5000;
        for (auto s : {&out_.audio, &out_.video}) {
            Bytes b;
            {
                std::lock_guard lock(out_.m);
                int64_t ago = now_us() - s->last_at;
                if (!s->packets || ago > 6000000) continue;
                int rate = s == &out_.audio ? kRate : 90000;
                b = rtcp_sender(s->ssrc, ntp_now(), s->last_time + uint32_t(ago * rate / 1000000), s->packets, s->bytes);
            }
            send_rtcp(std::move(b));
        }
    }
}

// Only the main thread touches these.
std::map<std::string, std::shared_ptr<Call>> all, leaving;

std::shared_ptr<Call> find(const std::string& id)
{
    std::erase_if(all, [](auto& c) { return c.second->ended(); });
    auto it = all.find(id);
    return it == all.end() ? nullptr : it->second;
}

} // namespace

namespace calls {

void join(const Json& c)
{
    std::string id = c.str("id");
    Server s{c.str("endpoint"), c.str("server"), c.str("channel"), c.str("user"), c.str("session"), c.str("token"),
             strtoull(c.str("group", c.str("channel")).c_str(), nullptr, 10)};
    if (id.empty() || s.endpoint.empty() || s.user.empty()) return;
    if (auto old = find(id)) return old->move(std::move(s));
    auto call = std::make_shared<Call>(id, c.str("kind") == "stream", c.flag("own"), std::move(s));
    all[id] = call;
    std::erase_if(leaving, [](auto& c) { return c.second->ended(); });
    auto before = leaving.find(id);
    call->start(before == leaving.end() ? nullptr : before->second);
}

void hang(const std::string& id)
{
    if (auto c = find(id)) {
        c->hang();
        leaving[id] = c;
        all.erase(id);
    }
}

void look(const Json& c)
{
    if (auto call = find(c.str("id")))
        call->post([call = call.get(), user = c.str("user"), on = c.flag("on"), w = c.integer("w", 0, 0, 16384), h = c.integer("h", 0, 0, 16384)] {
            call->look(user, on, w, h);
        });
}

void share(const Json& c, bool screen)
{
    auto call = find(c.str("id"));
    if (!call) return;
    std::string source = screen ? c.str("source") : "";
    int w = c.integer("w", 1280, 0, 16384), h = c.integer("h", 720, 0, 16384);
    if (screen && w <= 0) {
        int sw = 0, sh = 0;
        if (screen_size(source, sw, sh)) {
            w = std::clamp(sw, 2, 3840) / 2 * 2;
            h = std::clamp(sh, 2, 2160) / 2 * 2;
        }
        else {
            w = h = 0;
        }
    }
    Share::Plan p{screen ? "screen" : "camera", c.str("device"), source, w, h, c.integer("fps", 30, 1, 60), screen && c.flag("sound")};
    call->post([call = call.get(), p, on = c.flag("on")] { call->share(p, on); });
}

void leave_all()
{
    std::vector<std::shared_ptr<Call>> left;
    for (auto& [id, c] : all) {
        c->hang();
        left.push_back(c);
    }
    for (auto& [id, c] : leaving) left.push_back(c);
    int64_t until = now_ms() + 1500;
    for (auto& c : left)
        while (!c->ended() && now_ms() < until) sleep_us(5000);
}

} // namespace calls
