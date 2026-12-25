#include "ogg.hpp"

#include <array>
#include <cstring>
#include <random>

namespace {
constexpr std::array<uint32_t, 256> make_table()
{
    std::array<uint32_t, 256> t{};
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t r = i << 24;
        for (int k = 0; k < 8; ++k) r = r & 0x80000000u ? r << 1 ^ 0x04c11db7u : r << 1;
        t[i] = r;
    }
    return t;
}
constexpr auto table = make_table();
void le(uint8_t* p, uint64_t v, int n)
{
    for (int i = 0; i < n; ++i) p[i] = uint8_t(v >> 8 * i);
}
} // namespace

OggOpus::~OggOpus()
{
    if (f_) fclose(f_);
}

bool OggOpus::open(const std::string& path, int skip)
{
    f_ = open_recording(path);
    if (!f_) return false;
    serial_ = std::random_device{}();
    skip_ = skip;
    uint8_t head[19] = {'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, 1};
    le(head + 10, uint64_t(skip), 2);
    le(head + 12, 48000, 4);
    put(head, sizeof head);
    page(2, 0);
    Bytes tags = {'O', 'p', 'u', 's', 'T', 'a', 'g', 's', 4, 0, 0, 0, 'o', 'p', 'u', 's', 0, 0, 0, 0};
    put(tags.data(), tags.size());
    page(0, 0);
    return ok_;
}

void OggOpus::put(const uint8_t* data, size_t size)
{
    body_.insert(body_.end(), data, data + size);
    for (size_t n = size; ; n -= 255) {
        sizes_.push_back(uint8_t(n >= 255 ? 255 : n));
        if (n < 255) break;
    }
}

void OggOpus::packet(const uint8_t* data, size_t size, int samples)
{
    // The page is written before the next packet, so that the last one can be marked as the end.
    if (packets_ >= 50 || sizes_.size() + size / 255 + 1 > 255) page(0, position_);
    put(data, size);
    ++packets_;
    position_ += samples;
}

void OggOpus::page(int flags, int64_t position)
{
    uint8_t head[27] = {'O', 'g', 'g', 'S', 0, uint8_t(flags)};
    le(head + 6, uint64_t(position), 8);
    le(head + 14, serial_, 4);
    le(head + 18, number_++, 4);
    head[26] = uint8_t(sizes_.size());
    uint32_t crc = 0;
    auto add = [&](const uint8_t* p, size_t n) {
        for (size_t i = 0; i < n; ++i) crc = crc << 8 ^ table[(crc >> 24 ^ p[i]) & 255];
    };
    add(head, sizeof head);
    add(sizes_.data(), sizes_.size());
    add(body_.data(), body_.size());
    le(head + 22, crc, 4);
    ok_ = ok_ && fwrite(head, 1, sizeof head, f_) == sizeof head
        && fwrite(sizes_.data(), 1, sizes_.size(), f_) == sizes_.size()
        && fwrite(body_.data(), 1, body_.size(), f_) == body_.size();
    sizes_.clear();
    body_.clear();
    packets_ = 0;
}

bool OggOpus::finish(int64_t total)
{
    page(4, std::min(position_, total + skip_));
    ok_ = fclose(f_) == 0 && ok_;
    f_ = nullptr;
    return ok_;
}
