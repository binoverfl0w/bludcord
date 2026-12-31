// What `desk.blood` asks of C. Each function answers 0 where a system has nothing for it.
#pragma once
#include <stdbool.h>
#include <stdint.h>

/// No answer within the time given, from `desk_child_hear`.
#define DESK_QUIET UINT64_MAX
/// How many programs can be run at once.
#define DESK_CHILDREN 8

// How a program is spoken to: through its input and output, the same but without the variables around
// this program, or through files 3 and 4, where a browser looks for the one who steers it.
enum { DESK_AT_INPUT = 0, DESK_ALONE = 1, DESK_AT_PIPES = 3 };

/// Makes `size` x `size` straight RGBA of the part of a premultiplied picture that has something on it.
/// `bgra` says in which order the picture has its colours. False when it is empty.
bool desk_fit(const uint8_t *from, uint32_t w, uint32_t h, int64_t pitch, bool bgra, uint32_t size, uint8_t *out);
/// The same for a part of it that is given.
void desk_shrink(const uint8_t *from, uint32_t w, uint32_t h, int64_t pitch, bool bgra, uint32_t size, uint8_t *out);

/// One film's header, the same on every system. Reads the newest picture of the `size` bytes mapped at
/// `at`: its size as `w << 32 | h`, or 0. With room for it in `out`, also copies what is on it.
uint64_t desk_film_picture(const uint8_t *at, uint64_t size, uint8_t *out, uint64_t cap);
