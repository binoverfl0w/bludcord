// The same on every system: waking the window from another thread, times, and making pictures smaller.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "desk.h"
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

// `ui`'s own. Its Blood side belongs to the one task that has the window.
extern uint64_t blood_ui_post_event(uint64_t host, uint64_t kind, uint64_t mods, int64_t a, int64_t b);

// No event of the toolkit's own: it only ends the wait for one.
#define WAKE_EVENT 0x4002u

static _Atomic uint64_t window;
static _Atomic bool     nudged;

uint64_t desk_set_window(uint64_t host) {
    atomic_store(&window, host);
    return host;
}

uint64_t desk_wake(void) {
    uint64_t host = atomic_load(&window);
    if (host == 0 || atomic_exchange(&nudged, true)) return 0;
    return blood_ui_post_event(host, WAKE_EVENT, 0, 0, 0);
}

uint64_t desk_woken(void) { return atomic_exchange(&nudged, false); }

static double now_ms(void) {
#ifdef _WIN32
    LARGE_INTEGER t, f;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&f);
    return (double)t.QuadPart * 1e3 / (double)f.QuadPart;
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
#endif
}

static double born;
static bool   timed;
__attribute__((constructor)) static void begin(void) {
    born = now_ms();
    timed = getenv("BLUDCORD_TIMES") != NULL;
}

uint64_t desk_stamp(const uint8_t *what, uint64_t len) {
    if (timed) fprintf(stderr, "%7.0f ms  %.*s\n", now_ms() - born, (int)len, (const char *)what);
    return 0;
}

// Averaged down over each output pixel's own area, in premultiplied colour, in the middle of a square.
void desk_shrink(const uint8_t *from, uint32_t w, uint32_t h, int64_t pitch, bool bgra, uint32_t size, uint8_t *out) {
    const double side = w > h ? w : h, step = side / size, ox = (side - w) / 2.0, oy = (side - h) / 2.0;
    for (uint32_t y = 0; y < size; y++) {
        for (uint32_t x = 0; x < size; x++) {
            const double y0 = y * step - oy, y1 = y0 + step, x0 = x * step - ox, x1 = x0 + step;
            double       c[4] = {0}, area = 0;
            for (int64_t sy = (int64_t)floor(y0); (double)sy < y1; sy++) {
                const double hy = fmin((double)sy + 1, y1) - fmax((double)sy, y0);
                for (int64_t sx = (int64_t)floor(x0); (double)sx < x1; sx++) {
                    const double part = hy * (fmin((double)sx + 1, x1) - fmax((double)sx, x0));
                    area += part;
                    if (sx < 0 || sy < 0 || sx >= w || sy >= h) continue;
                    const uint8_t *p = from + sy * pitch + sx * 4;
                    for (int k = 0; k < 4; k++) c[k] += part * p[k];
                }
            }
            uint8_t     *o = out + ((uint64_t)y * size + x) * 4;
            const double a = c[3];
            for (int k = 0; k < 3; k++) o[k] = a > 0 ? (uint8_t)fmin(255, c[bgra ? 2 - k : k] * 255 / a + 0.5) : 0;
            o[3] = area > 0 ? (uint8_t)(a / area + 0.5) : 0;
        }
    }
}

bool desk_fit(const uint8_t *from, uint32_t w, uint32_t h, int64_t pitch, bool bgra, uint32_t size, uint8_t *out) {
    uint32_t left = w, right = 0, top = h, bottom = 0;
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            if (from[(int64_t)y * pitch + x * 4 + 3] == 0) continue;
            if (x < left) left = x;
            if (x + 1 > right) right = x + 1;
            if (y < top) top = y;
            bottom = y + 1;
        }
    }
    if (left >= right) return false;
    desk_shrink(from + (int64_t)top * pitch + left * 4, right - left, bottom - top, pitch, bgra, size, out);
    return true;
}

// `helpers/av/PROTOCOL.md` has the layout. Every value is read once and looked at before it is used.
uint64_t desk_film_picture(const uint8_t *at, uint64_t size, uint8_t *out, uint64_t cap) {
    if (!at || size < 64) return 0;
    uint32_t magic, newest, dims[2];
    uint64_t from;
    memcpy(&magic, at, 4);
    newest = __atomic_load_n((const uint32_t *)(at + 4), __ATOMIC_ACQUIRE);
    if (magic != 0x46434256u || newest > 1) return 0;
    memcpy(dims, at + 8 + (uint64_t)newest * 8, 8);
    memcpy(&from, at + 24 + (uint64_t)newest * 8, 8);
    if (dims[0] == 0 || dims[1] == 0 || dims[0] > 8192 || dims[1] > 8192) return 0;
    const uint64_t all = (uint64_t)dims[0] * dims[1] * 4;
    if (from > size || all > size - from) return 0;
    if (out && cap >= all) memcpy(out, at + from, all);
    return (uint64_t)dims[0] << 32 | dims[1];
}
