#pragma once
#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "os.hpp"

using Bytes = std::vector<uint8_t>;

// Milliseconds and microseconds of a clock that never goes back.
int64_t now_us();
inline int64_t now_ms() { return now_us() / 1000; }

// To stderr, only with BLUDCORD_AV_LOG=1. Never pass tokens, keys or whole payloads.
bool logging();
void say(const char* format, ...) AV_FORMAT(1, 2);

// One line to the parent. Never blocks: a thread does the writing.
void emit(const std::string& line);
void emit_start();
void emit_finish();  // writes what is left, for at most half a second

void trouble(const std::string& text);

std::string base64(const uint8_t* data, size_t size);

// Only true in the test run: allows made-up devices, plain http and other test doors.
bool testing();

// Loudness 0 to 1 and beyond to 2 for a slider of 0..100(..200), in the way ears hear it.
float slider(double percent);

inline uint16_t be16(const uint8_t* p) { return uint16_t(p[0] << 8 | p[1]); }
inline uint32_t be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
inline void put16(uint8_t* p, uint16_t v) { p[0] = uint8_t(v >> 8); p[1] = uint8_t(v); }
inline void put32(uint8_t* p, uint32_t v) { p[0] = uint8_t(v >> 24); p[1] = uint8_t(v >> 16); p[2] = uint8_t(v >> 8); p[3] = uint8_t(v); }
