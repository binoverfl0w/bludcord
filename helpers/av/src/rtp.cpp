#include "rtp.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#include <openssl/evp.h>
#include <sodium.h>

const CodecInfo kVideoCodecs[5] = {
    {Codec::H264, "H264", 103, 104, true},
    {Codec::AV1, "AV1", 101, 102, false},
    {Codec::H265, "H265", 105, 106, false},
    {Codec::VP8, "VP8", 107, 108, false},
    {Codec::VP9, "VP9", 109, 110, false},
};

Codec codec_of_type(int type)
{
    if (type == kOpusType) return Codec::Opus;
    for (auto& c : kVideoCodecs)
        if (c.type == type) return c.codec;
    return Codec::None;
}

bool is_rtx_type(int type)
{
    for (auto& c : kVideoCodecs)
        if (c.rtx == type) return true;
    return false;
}

// ---- transport encryption

struct Cipher::State {
    EVP_CIPHER_CTX* enc = EVP_CIPHER_CTX_new();
    EVP_CIPHER_CTX* dec = EVP_CIPHER_CTX_new();
    uint8_t key[32];
    bool ready = false, aes = false;
    uint32_t counter = 0;
    ~State()
    {
        EVP_CIPHER_CTX_free(enc);
        EVP_CIPHER_CTX_free(dec);
        sodium_memzero(key, sizeof key);
    }
};

Cipher::Cipher() : s_(std::make_unique<State>()) {}
Cipher::~Cipher() = default;

static const char* const kAes = "aead_aes256_gcm_rtpsize";
static const char* const kChaCha = "aead_xchacha20_poly1305_rtpsize";

const char* Cipher::pick(const std::vector<std::string>& modes)
{
    for (auto name : {kAes, kChaCha})
        if (std::find(modes.begin(), modes.end(), name) != modes.end()) return name;
    return nullptr;
}

bool Cipher::set(std::string_view mode, const uint8_t key[32])
{
    s_->ready = false;
    if (mode != kAes && mode != kChaCha) return false;
    s_->aes = mode == kAes;
    memcpy(s_->key, key, 32);
    if (s_->aes
        && (EVP_EncryptInit_ex(s_->enc, EVP_aes_256_gcm(), nullptr, key, nullptr) != 1
            || EVP_DecryptInit_ex(s_->dec, EVP_aes_256_gcm(), nullptr, key, nullptr) != 1))
        return false;
    s_->counter = randombytes_random() >> 1;
    s_->ready = true;
    return true;
}

void Cipher::seal(Bytes& p, size_t clear)
{
    size_t n = p.size(), body = n - clear;
    p.resize(n + 20);
    uint8_t nonce[24] = {};
    put32(nonce, ++s_->counter);
    if (s_->aes) {
        int len;
        EVP_EncryptInit_ex(s_->enc, nullptr, nullptr, nullptr, nonce);
        EVP_EncryptUpdate(s_->enc, nullptr, &len, p.data(), int(clear));
        EVP_EncryptUpdate(s_->enc, p.data() + clear, &len, p.data() + clear, int(body));
        EVP_EncryptFinal_ex(s_->enc, p.data() + n, &len);
        EVP_CIPHER_CTX_ctrl(s_->enc, EVP_CTRL_GCM_GET_TAG, 16, p.data() + n);
    }
    else
        crypto_aead_xchacha20poly1305_ietf_encrypt(p.data() + clear, nullptr, p.data() + clear, body, p.data(), clear,
                                                   nullptr, nonce, s_->key);
    memcpy(p.data() + n + 16, nonce, 4);
}

size_t Cipher::open(uint8_t* p, size_t n, size_t clear)
{
    if (!s_->ready || n < clear + 20 || n > 65536) return 0;
    uint8_t nonce[24] = {};
    memcpy(nonce, p + n - 4, 4);
    size_t end = n - 20;
    if (s_->aes) {
        int len;
        if (EVP_DecryptInit_ex(s_->dec, nullptr, nullptr, nullptr, nonce) != 1) return 0;
        EVP_DecryptUpdate(s_->dec, nullptr, &len, p, int(clear));
        EVP_DecryptUpdate(s_->dec, p + clear, &len, p + clear, int(end - clear));
        EVP_CIPHER_CTX_ctrl(s_->dec, EVP_CTRL_GCM_SET_TAG, 16, p + end);
        return EVP_DecryptFinal_ex(s_->dec, p + end, &len) == 1 ? end : 0;
    }
    return crypto_aead_xchacha20poly1305_ietf_decrypt(p + clear, nullptr, nullptr, p + clear, n - 4 - clear, p, clear,
                                                      nonce, s_->key) == 0 ? end : 0;
}

// ---- RTP

bool is_rtcp(const uint8_t* p, size_t n) { return n >= 8 && p[0] >> 6 == 2 && p[1] >= 192 && p[1] <= 223; }

size_t rtp_clear(const uint8_t* p, size_t n)
{
    if (n < 12 || p[0] >> 6 != 2) return 0;
    size_t clear = 12 + 4 * size_t(p[0] & 15) + (p[0] & 16 ? 4 : 0);
    return clear <= n ? clear : 0;
}

bool rtp_parse(const uint8_t* p, size_t n, Rtp& h)
{
    size_t at = rtp_clear(p, n);
    if (!at) return false;
    h = Rtp();
    h.marker = p[1] & 128;
    h.type = p[1] & 127;
    h.seq = be16(p + 2);
    h.time = be32(p + 4);
    h.ssrc = be32(p + 8);
    if (p[0] & 16) {
        size_t size = 4 * size_t(be16(p + at - 2));
        if (size > n - at) return false;
        if (be16(p + at - 4) == 0xBEDE)
            for (size_t i = at, end = at + size; i < end;) {
                int id = p[i] >> 4;
                size_t len = size_t(p[i] & 15) + 1;
                ++i;
                if (id == 0) continue;
                if (id == 15 || len > end - i) break;
                if (id == 5 && len == 2) h.transport = be16(p + i);
                if (id == 9 && len == 1) h.speaker = (p[i] >> 1 & 3) | (p[i] & 1) << 2;
                i += len;
            }
        at += size;
    }
    size_t pad = p[0] & 32 && n > at ? p[n - 1] : 0;
    if (pad > n - at) return false;
    h.at = at;
    h.size = n - at - pad;
    return true;
}

int64_t unwrap(uint16_t seq, int64_t near) { return near + int16_t(seq - uint16_t(near)); }

// ---- frames

namespace {

constexpr size_t kFrameLimit = 8 << 20;

void start_code(Bytes& out)
{
    static const uint8_t code[4] = {0, 0, 0, 1};
    out.insert(out.end(), code, code + 4);
}

bool h264(const std::vector<const Packet*>& packets, Frame& f)
{
    bool inside = false;
    for (auto p : packets) {
        auto d = p->data.data();
        size_t n = p->data.size();
        if (n == 0) continue;
        int type = d[0] & 31;
        if (type == 24) {
            for (size_t i = 1; i + 2 <= n;) {
                size_t len = be16(d + i);
                i += 2;
                if (len == 0 || len > n - i) return false;
                start_code(f.data);
                f.data.insert(f.data.end(), d + i, d + i + len);
                f.key |= (d[i] & 31) == 5;
                i += len;
            }
        }
        else if (type == 28) {
            if (n < 2) return false;
            bool first = d[1] & 128;
            if (first == inside) return false;
            if (first) {
                start_code(f.data);
                f.data.push_back(uint8_t((d[0] & 0xE0) | (d[1] & 31)));
                f.key |= (d[1] & 31) == 5;
            }
            f.data.insert(f.data.end(), d + 2, d + n);
            inside = !(d[1] & 64);
        }
        else if (type >= 1 && type <= 23) {
            start_code(f.data);
            f.data.insert(f.data.end(), d, d + n);
            f.key |= type == 5;
        }
        else return false;
    }
    return !inside;
}

bool h265(const std::vector<const Packet*>& packets, Frame& f)
{
    bool inside = false;
    auto is_key = [](int t) { return t >= 16 && t <= 21; };
    for (auto p : packets) {
        auto d = p->data.data();
        size_t n = p->data.size();
        if (n < 3) return false;
        int type = d[0] >> 1 & 63;
        if (type == 48) {
            for (size_t i = 2; i + 2 <= n;) {
                size_t len = be16(d + i);
                i += 2;
                if (len < 2 || len > n - i) return false;
                start_code(f.data);
                f.data.insert(f.data.end(), d + i, d + i + len);
                f.key |= is_key(d[i] >> 1 & 63);
                i += len;
            }
        }
        else if (type == 49) {
            bool first = d[2] & 128;
            if (first == inside) return false;
            if (first) {
                start_code(f.data);
                f.data.push_back(uint8_t((d[0] & 0x81) | (d[2] & 63) << 1));
                f.data.push_back(d[1]);
                f.key |= is_key(d[2] & 63);
            }
            f.data.insert(f.data.end(), d + 3, d + n);
            inside = !(d[2] & 64);
        }
        else if (type < 48) {
            start_code(f.data);
            f.data.insert(f.data.end(), d, d + n);
            f.key |= is_key(type);
        }
        else return false;
    }
    return !inside;
}

bool vp8(const std::vector<const Packet*>& packets, Frame& f)
{
    for (auto p : packets) {
        auto d = p->data.data();
        size_t n = p->data.size(), i = 1;
        if (n < 1) return false;
        bool first = d[0] & 16 && !(d[0] & 7);
        if (first != (p == packets[0])) {
            if (p == packets[0]) return false;
        }
        if (d[0] & 128) {
            if (i >= n) return false;
            uint8_t x = d[i++];
            if (x & 128) {
                if (i >= n) return false;
                i += d[i] & 128 ? 2 : 1;
            }
            if (x & 64) ++i;
            if (x & 48) ++i;
        }
        if (i > n) return false;
        f.data.insert(f.data.end(), d + i, d + n);
    }
    f.key = !f.data.empty() && !(f.data[0] & 1);
    return !f.data.empty();
}

bool vp9(const std::vector<const Packet*>& packets, Frame& f)
{
    for (auto p : packets) {
        auto d = p->data.data();
        size_t n = p->data.size(), i = 1;
        if (n < 1) return false;
        uint8_t h = d[0];
        if (p == packets[0]) {
            if (!(h & 8)) return false;
            f.key = !(h & 64);
        }
        if (h & 128) {
            if (i >= n) return false;
            i += d[i] & 128 ? 2 : 1;
        }
        if (h & 32) i += h & 16 ? 1 : 2;
        if ((h & 16) && (h & 64))
            for (int k = 0; k < 3; ++k) {
                if (i >= n) return false;
                if (!(d[i++] & 1)) break;
            }
        if (h & 2) {
            if (i >= n) return false;
            uint8_t ss = d[i++];
            if (ss & 16) i += 4 * (size_t(ss >> 5) + 1);
            if (ss & 8) {
                if (i >= n) return false;
                int groups = d[i++];
                while (groups--) {
                    if (i >= n) return false;
                    i += 1 + size_t(d[i] >> 2 & 3);
                }
            }
        }
        if (i > n) return false;
        f.data.insert(f.data.end(), d + i, d + n);
    }
    return !f.data.empty();
}

bool leb(const uint8_t* d, size_t n, size_t& i, size_t& out)
{
    out = 0;
    for (int k = 0; k < 5; ++k) {
        if (i >= n) return false;
        uint8_t b = d[i++];
        out |= size_t(b & 127) << 7 * k;
        if (!(b & 128)) return true;
    }
    return false;
}

bool av1(const std::vector<const Packet*>& packets, Frame& f)
{
    std::vector<Bytes> units;
    bool open = false;
    for (auto p : packets) {
        auto d = p->data.data();
        size_t n = p->data.size(), i = 1;
        if (n < 1) return false;
        int count = d[0] >> 4 & 3;
        bool carries = d[0] & 128;
        if (carries != open) return false;
        if (p == packets[0]) f.key = d[0] & 8;
        for (int k = 1; i < n; ++k) {
            size_t len = n - i;
            if (count == 0 || k < count) {
                if (!leb(d, n, i, len) || len > n - i) return false;
            }
            if (carries && k == 1) units.back().insert(units.back().end(), d + i, d + i + len);
            else {
                if (units.size() > 200) return false;
                units.emplace_back(d + i, d + i + len);
            }
            i += len;
            if (count && k == count) break;
        }
        open = d[0] & 64;
        if (open && units.empty()) return false;
    }
    if (open) return false;
    for (size_t u = 0; u < units.size(); ++u) {
        auto& b = units[u];
        if (b.empty()) continue;
        size_t head = b[0] & 4 ? 2 : 1;
        if (b.size() < head) return false;
        auto write = [&](Bytes& out, bool sized) {
            if (b[0] & 2 || !sized) {
                out.insert(out.end(), b.begin(), b.end());
                return;
            }
            out.push_back(b[0] | 2);
            if (head == 2) out.push_back(b[1]);
            size_t len = b.size() - head;
            do {
                out.push_back(uint8_t((len & 127) | (len > 127 ? 128 : 0)));
                len >>= 7;
            } while (len);
            out.insert(out.end(), b.begin() + ptrdiff_t(head), b.end());
        };
        write(f.data, u + 1 < units.size());
        write(f.other, true);
    }
    return !f.data.empty();
}

} // namespace

bool depacketize(Codec codec, const std::vector<const Packet*>& packets, Frame& f)
{
    f = Frame();
    if (packets.empty()) return false;
    size_t total = 0;
    for (auto p : packets) total += p->data.size();
    if (total > kFrameLimit) return false;
    f.time = packets[0]->time;
    f.data.reserve(total + 256);
    switch (codec) {
    case Codec::H264: return h264(packets, f) && !f.data.empty();
    case Codec::H265: return h265(packets, f) && !f.data.empty();
    case Codec::VP8: return vp8(packets, f);
    case Codec::VP9: return vp9(packets, f);
    case Codec::AV1: return av1(packets, f);
    default: return false;
    }
}

void VideoIn::reset()
{
    packets_.clear();
    missing_.clear();
    bytes_ = 0;
    next_ = -1;
    stuck_ = 0;
    need_key();
}

void VideoIn::packet(const Rtp& h, const uint8_t* payload, int64_t now)
{
    if (h.size == 0) {
        // Padding the server sends to feel out the line: it has a number and nothing else.
        if (last_ < 0) return;
    }
    int64_t seq = last_ < 0 ? h.seq + 65536 : unwrap(h.seq, last_);
    if (last_ >= 0 && (seq > last_ + 1500 || seq < last_ - 5000)) {
        reset();
        last_ = -1;
        seq = h.seq + 65536;
    }
    if (next_ < 0) next_ = seq;
    if (seq < next_ || packets_.contains(seq)) return;
    for (int64_t s = std::max(last_ + 1, next_); last_ >= 0 && s < seq; ++s) missing_[s] = {now, 0, 0};
    last_ = std::max(last_, seq);
    missing_.erase(seq);
    if (packets_.size() >= 4096 || bytes_ > kFrameLimit) {
        reset();
        next_ = seq;
    }
    bytes_ += h.size;
    packets_[seq] = {h.time, h.marker, Bytes(payload, payload + h.size)};
}

bool VideoIn::next(Frame& out, int64_t now)
{
    while (!packets_.empty()) {
        std::vector<const Packet*> parts;
        auto it = packets_.begin();
        int64_t s = next_;
        bool whole = false, gap = false;
        for (; it != packets_.end(); ++it, ++s) {
            if (it->first != s) {
                gap = true;
                break;
            }
            if (it->second.data.empty()) {
                if (parts.empty()) next_ = s + 1;
                continue;
            }
            if (!parts.empty() && it->second.time != parts[0]->time) {
                whole = true;
                break;
            }
            parts.push_back(&it->second);
            if (it->second.marker) {
                ++it;
                ++s;
                whole = true;
                break;
            }
        }
        if (whole) {
            stuck_ = 0;
            bool good = depacketize(codec_, parts, out);
            for (auto k = packets_.begin(); k != it; ++k) bytes_ -= k->second.data.size();
            packets_.erase(packets_.begin(), it);
            next_ = s;
            if (!good) {
                if (!waiting_) need_key();
                continue;
            }
            if (waiting_ && !out.key) continue;
            waiting_ = false;
            return true;
        }
        if (!gap) {
            // Only the beginning of a frame, or nothing but padding.
            if (parts.empty()) {
                packets_.clear();
                bytes_ = 0;
            }
            return false;
        }
        if (!stuck_) stuck_ = now;
        if (now - stuck_ < (waiting_ ? 300 : 600)) return false;
        // Given up on: go on at the first frame that begins after the hole.
        stuck_ = 0;
        auto from = it;
        for (++it; it != packets_.end(); ++it) {
            auto before = std::prev(it);
            if (before->first + 1 == it->first && (before->second.marker || before->second.time != it->second.time)) break;
        }
        if (it == packets_.end()) it = from;
        for (auto k = packets_.begin(); k != it; ++k) bytes_ -= k->second.data.size();
        packets_.erase(packets_.begin(), it);
        next_ = packets_.begin()->first;
        missing_.erase(missing_.begin(), missing_.lower_bound(next_));
        if (!waiting_) need_key();
    }
    return false;
}

std::vector<uint16_t> VideoIn::missing(int64_t now, int rtt)
{
    std::vector<uint16_t> out;
    int64_t again = std::max(40, rtt * 3 / 2);
    for (auto it = missing_.begin(); it != missing_.end();) {
        auto& [seq, x] = *it;
        if (seq < next_ || x.tries >= 10) {
            it = missing_.erase(it);
            continue;
        }
        if (now - x.since >= 8 && now - x.asked >= again && out.size() < 250) {
            x.asked = now;
            ++x.tries;
            out.push_back(uint16_t(seq));
        }
        ++it;
    }
    return out;
}

// ---- frames out

std::vector<Piece> packetize_h264(const uint8_t* d, size_t n, size_t limit)
{
    struct Unit {
        const uint8_t* p;
        size_t n;
    };
    std::vector<Unit> units;
    size_t from = 0;
    for (size_t i = 0; i + 3 <= n; ++i) {
        if (d[i] || d[i + 1] || d[i + 2] != 1) continue;
        size_t code = i > from && d[i - 1] == 0 ? i - 1 : i;
        if (from && code > from) units.push_back({d + from, code - from});
        from = i + 3;
        i += 2;
    }
    if (from && from < n) units.push_back({d + from, n - from});

    std::vector<Piece> out;
    for (size_t u = 0; u < units.size();) {
        // Small units (the parameter sets before a key frame) share a packet.
        size_t end = u, sum = 1;
        while (end < units.size() && sum + 2 + units[end].n <= limit) sum += 2 + units[end++].n;
        if (end > u + 1) {
            Bytes b{0};
            int importance = 0;
            for (; u < end; ++u) {
                importance = std::max(importance, units[u].p[0] & 0x60);
                b.push_back(uint8_t(units[u].n >> 8));
                b.push_back(uint8_t(units[u].n));
                b.insert(b.end(), units[u].p, units[u].p + units[u].n);
            }
            b[0] = uint8_t(importance | 24);
            out.push_back({std::move(b)});
            continue;
        }
        auto [p, size] = units[u++];
        if (size <= limit) {
            out.push_back({Bytes(p, p + size)});
            continue;
        }
        size_t body = size - 1, count = (body + limit - 3) / (limit - 2);
        for (size_t k = 0, at = 1; k < count; ++k) {
            size_t part = (size - at) / (count - k);
            Bytes b(2 + part);
            b[0] = uint8_t((p[0] & 0xE0) | 28);
            b[1] = uint8_t((k == 0 ? 128 : 0) | (k + 1 == count ? 64 : 0) | (p[0] & 31));
            memcpy(&b[2], p + at, part);
            at += part;
            out.push_back({std::move(b)});
        }
    }
    if (!out.empty()) out.back().last = true;
    return out;
}

// ---- RTCP

void Report::packet(const Rtp& h, int rate, int64_t now)
{
    ssrc = h.ssrc;
    int64_t seq = last < 0 ? h.seq + 65536 : unwrap(h.seq, last);
    if (base < 0 || std::abs(seq - last) > 3000) {
        *this = Report();
        ssrc = h.ssrc;
        base = last = seq = h.seq + 65536;
    }
    last = std::max(last, seq);
    ++got;
    int64_t t = now * rate / 1000000 - h.time;
    if (got > 1) {
        double d = std::abs(double(int32_t(t - transit)));
        if (d < rate) jitter += (d - jitter) / 16;
    }
    transit = t;
}

static Bytes rtcp_head(int count, int type, uint32_t ssrc)
{
    Bytes b(8);
    b[0] = uint8_t(128 | count);
    b[1] = uint8_t(type);
    put32(&b[4], ssrc);
    return b;
}

static void add32(Bytes& b, uint32_t v)
{
    b.resize(b.size() + 4);
    put32(&b[b.size() - 4], v);
}

static Bytes sized(Bytes b)
{
    while (b.size() % 4) b.push_back(0);
    put16(&b[2], uint16_t(b.size() / 4 - 1));
    return b;
}

Bytes rtcp_receiver(uint32_t self, std::vector<Report*> streams, int64_t now)
{
    if (streams.size() > 31) streams.resize(31);
    Bytes b = rtcp_head(int(streams.size()), 201, self);
    for (auto r : streams) {
        int64_t expected = r->last - r->base + 1, lost = expected - r->got;
        int64_t e = expected - r->expected_before, l = e - (r->got - r->got_before);
        r->expected_before = expected;
        r->got_before = r->got;
        uint32_t part = e > 0 && l > 0 ? uint32_t(std::min<int64_t>(255, l * 256 / e)) : 0;
        add32(b, r->ssrc);
        add32(b, part << 24 | uint32_t(std::clamp<int64_t>(lost, 0, 0x7FFFFF)));
        add32(b, uint32_t(r->last - 65536));
        add32(b, uint32_t(r->jitter));
        add32(b, r->lsr);
        add32(b, r->lsr ? uint32_t((now - r->lsr_at) * 65536 / 1000000) : 0);
    }
    return sized(std::move(b));
}

Bytes rtcp_sender(uint32_t ssrc, uint64_t ntp, uint32_t time, uint32_t packets, uint32_t bytes)
{
    Bytes b = rtcp_head(0, 200, ssrc);
    add32(b, uint32_t(ntp >> 32));
    add32(b, uint32_t(ntp));
    add32(b, time);
    add32(b, packets);
    add32(b, bytes);
    return sized(std::move(b));
}

Bytes rtcp_nack(uint32_t self, uint32_t media, const std::vector<uint16_t>& seqs)
{
    Bytes b = rtcp_head(1, 205, self);
    add32(b, media);
    for (size_t i = 0; i < seqs.size();) {
        uint16_t first = seqs[i++], mask = 0;
        while (i < seqs.size() && uint16_t(seqs[i] - first - 1) < 16) mask |= uint16_t(1 << uint16_t(seqs[i++] - first - 1));
        add32(b, uint32_t(first) << 16 | mask);
    }
    return sized(std::move(b));
}

Bytes rtcp_pli(uint32_t self, uint32_t media)
{
    Bytes b = rtcp_head(1, 206, self);
    add32(b, media);
    return sized(std::move(b));
}

void Arrivals::packet(uint16_t number, int64_t now)
{
    int64_t n = last_ < 0 ? number + 65536 : unwrap(number, last_);
    last_ = std::max(last_, n);
    if (seen_.size() < 2000) seen_.emplace(n, now);
}

Bytes Arrivals::report(uint32_t self, uint32_t media)
{
    Bytes b = rtcp_head(15, 205, self);
    add32(b, media);
    int64_t base = seen_.begin()->first;
    int64_t count = std::min<int64_t>(seen_.rbegin()->first - base + 1, 2000);
    int64_t reference = seen_.begin()->second / 64000;
    add32(b, uint32_t(base & 0xFFFF) << 16 | uint32_t(count));
    add32(b, uint32_t(reference & 0xFFFFFF) << 8 | count_++);
    Bytes deltas;
    int64_t clock = reference * 64000;
    for (int64_t i = 0; i < count; i += 7) {
        uint16_t chunk = 0xC000;
        for (int k = 0; k < 7; ++k) {
            auto it = seen_.find(base + i + k);
            if (i + k >= count || it == seen_.end()) continue;
            int64_t d = std::clamp<int64_t>((it->second - clock) / 250, -32768, 32767);
            clock += d * 250;
            if (d >= 0 && d < 256) {
                chunk |= uint16_t(1 << (12 - 2 * k));
                deltas.push_back(uint8_t(d));
            }
            else {
                chunk |= uint16_t(2 << (12 - 2 * k));
                deltas.push_back(uint8_t(d >> 8));
                deltas.push_back(uint8_t(d));
            }
        }
        b.push_back(uint8_t(chunk >> 8));
        b.push_back(uint8_t(chunk));
    }
    b.insert(b.end(), deltas.begin(), deltas.end());
    seen_.clear();
    return sized(std::move(b));
}

static void transport_feedback(const uint8_t* p, size_t n, Feedback& out)
{
    if (n < 8) return;
    int left = be16(p + 2);
    for (size_t i = 8; left > 0 && i + 2 <= n; i += 2) {
        uint16_t c = be16(p + i);
        auto one = [&](int symbol) {
            if (left-- <= 0) return;
            ++out.seen;
            if (symbol == 0) ++out.lost;
        };
        if (!(c & 0x8000)) {
            int run = std::min(c & 0x1FFF, left);
            out.seen += run;
            if (!(c >> 13 & 3)) out.lost += run;
            left -= run;
        }
        else if (c & 0x4000)
            for (int k = 0; k < 7; ++k) one(c >> (12 - 2 * k) & 3);
        else
            for (int k = 0; k < 14; ++k) one(c >> (13 - k) & 1);
    }
}

void rtcp_parse(const uint8_t* p, size_t n, Feedback& out)
{
    while (n >= 8 && p[0] >> 6 == 2) {
        size_t size = 4 * (size_t(be16(p + 2)) + 1);
        if (size > n || size < 8) return;
        int count = p[0] & 31, type = p[1];
        const uint8_t* body = p + 8;
        size_t left = size - 8;
        if (type == 200 && left >= 20) {
            out.sender = be32(p + 4);
            out.sender_ntp = be32(body + 2);
            body += 20;
            left -= 20;
        }
        if (type == 200 || type == 201)
            for (; count > 0 && left >= 24; --count, body += 24, left -= 24)
                out.blocks.push_back({be32(body), body[4] / 256.0, be32(body + 16), be32(body + 20)});
        else if (type == 205 && left >= 4) {
            uint32_t media = be32(body);
            if (count == 1)
                for (size_t i = 4; i + 4 <= left; i += 4) {
                    uint16_t first = be16(body + i), mask = be16(body + i + 2);
                    out.nacks.push_back({media, first});
                    for (int k = 0; k < 16; ++k)
                        if (mask & 1 << k) out.nacks.push_back({media, uint16_t(first + 1 + k)});
                }
            else if (count == 15) transport_feedback(body + 4, left - 4, out);
        }
        else if (type == 206 && left >= 4) {
            if (count == 1) out.keys.push_back(be32(body));
            else if (count == 4)
                for (size_t i = 4; i + 8 <= left; i += 8) out.keys.push_back(be32(body + i));
            else if (count == 15 && left >= 12 && memcmp(body + 4, "REMB", 4) == 0)
                out.limit = double((be32(body + 8) & 0x3FFFF)) * std::pow(2.0, body[9] >> 2);
        }
        p += size;
        n -= size;
    }
}
