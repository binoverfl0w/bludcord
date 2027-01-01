// Linux: how the C libraries here treat memory, and which fonts there are.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "desk.h"
#include <errno.h>
#include <fcntl.h>
#include <fontconfig/fontconfig.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_COLOR_H
#include <hb-ft.h>
#include <hb.h>
#include <malloc.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/prctl.h>
#include <time.h>
#include <unistd.h>

// The C libraries here, the graphics driver first among them, free much of what they take while
// starting. By default most of that stays with the program: every thread has a heap of its own, and
// the size from which memory goes straight back grows with use.
__attribute__((constructor)) static void thrift(void) {
    mallopt(M_ARENA_MAX, 1);
    mallopt(M_MMAP_THRESHOLD, 128 * 1024);
    mallopt(M_TRIM_THRESHOLD, 128 * 1024);
    prctl(PR_SET_THP_DISABLE, 1, 0, 0, 0);
}

uint64_t desk_huge(uint64_t on) {
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    static unsigned        n;
    pthread_mutex_lock(&mu);
    if (on) n++; else if (n) n--;
    prctl(PR_SET_THP_DISABLE, n ? 0 : 1, 0, 0, 0);
    pthread_mutex_unlock(&mu);
    return 0;
}

uint64_t desk_trim(void) { return (uint64_t)malloc_trim(0); }

/// The best match for a Fontconfig pattern such as `sans-serif:italic`, to be destroyed by who asks.
static FcPattern *match(const char *pattern) {
    if (!FcInit()) return NULL;
    FcPattern *pat = FcNameParse((const FcChar8 *)pattern);
    if (!pat) return NULL;
    FcConfigSubstitute(NULL, pat, FcMatchPattern);
    FcDefaultSubstitute(pat);
    FcResult   res = FcResultNoMatch;
    FcPattern *m = FcFontMatch(NULL, pat, &res);
    FcPatternDestroy(pat);
    return m;
}

uint64_t desk_font(const uint8_t *name, uint64_t len, uint8_t *out, uint64_t cap) {
    char buf[128];
    if (!name || len == 0 || len >= sizeof buf || !out) return 0;
    memcpy(buf, name, len);
    buf[len] = 0;
    FcPattern *m = match(buf);
    FcChar8   *file = NULL;
    uint64_t   n = 0;
    if (m && FcPatternGetString(m, FC_FILE, 0, &file) == FcResultMatch && file) {
        n = strlen((const char *)file);
        if (n > cap) n = 0;
        memcpy(out, file, n);
    }
    if (m) FcPatternDestroy(m);
    return n;
}

static int by_name(const void *a, const void *b) { return strcasecmp(*(char *const *)a, *(char *const *)b); }

uint64_t desk_families(uint8_t *out, uint64_t cap) {
    if (!out || !FcInit()) return 0;
    // Those with Latin letters: the rest are signs, or stand in by themselves where they are needed.
    FcPattern   *pat = FcNameParse((const FcChar8 *)":lang=en");
    FcObjectSet *what = FcObjectSetBuild(FC_FAMILY, FC_SPACING, (char *)NULL);
    FcFontSet   *all = pat && what ? FcFontList(NULL, pat, what) : NULL;
    uint64_t     n = 0;
    char       **names = all && all->nfont > 0 ? calloc((size_t)all->nfont, sizeof *names) : NULL;
    int          count = 0;
    for (int i = 0; names && i < all->nfont; i++) {
        FcChar8 *name = NULL;
        int      spacing = FC_PROPORTIONAL;
        if (FcPatternGetString(all->fonts[i], FC_FAMILY, 0, &name) != FcResultMatch || !name || name[0] == '.') continue;
        if (FcPatternGetInteger(all->fonts[i], FC_SPACING, 0, &spacing) != FcResultMatch) spacing = FC_PROPORTIONAL;
        const size_t len = strlen((const char *)name);
        char        *kept = malloc(len + 2);
        if (!kept) continue;
        memcpy(kept, name, len + 1);
        // The sign stands behind the name while they are put in order.
        kept[len + 1] = spacing >= FC_DUAL ? '=' : ' ';
        names[count++] = kept;
    }
    if (count > 1) qsort(names, (size_t)count, sizeof *names, by_name);
    for (int i = 0; i < count; i++) {
        const size_t len = strlen(names[i]);
        if (i + 1 < count && strcasecmp(names[i], names[i + 1]) == 0) {
            if (names[i][len + 1] == '=') names[i + 1][strlen(names[i + 1]) + 1] = '=';
        } else if (n + len + 2 <= cap) {
            out[n++] = (uint8_t)names[i][len + 1];
            memcpy(out + n, names[i], len);
            n += len;
            out[n++] = '\n';
        }
        free(names[i]);
    }
    free(names);
    if (all) FcFontSetDestroy(all);
    if (what) FcObjectSetDestroy(what);
    if (pat) FcPatternDestroy(pat);
    return n;
}

uint64_t desk_slanted(const uint8_t *name, uint64_t len, uint64_t bold, uint8_t *out, uint64_t cap) {
    char family[256];
    if (!name || len == 0 || len >= sizeof family || !out || !FcInit()) return 0;
    memcpy(family, name, len);
    family[len] = 0;
    FcPattern *pat = FcPatternCreate();
    if (!pat) return 0;
    FcPatternAddString(pat, FC_FAMILY, (const FcChar8 *)family);
    FcPatternAddInteger(pat, FC_SLANT, FC_SLANT_ITALIC);
    FcPatternAddInteger(pat, FC_WEIGHT, bold ? FC_WEIGHT_BOLD : FC_WEIGHT_REGULAR);
    FcConfigSubstitute(NULL, pat, FcMatchPattern);
    FcDefaultSubstitute(pat);
    FcResult   res = FcResultNoMatch;
    FcPattern *m = FcFontMatch(NULL, pat, &res);
    FcChar8   *got = NULL, *file = NULL;
    int        slant = FC_SLANT_ROMAN, index = 0;
    uint64_t   n = 0;
    bool       same = false;
    for (int i = 0; m && !same && FcPatternGetString(m, FC_FAMILY, i, &got) == FcResultMatch; i++) same = strcasecmp((const char *)got, family) == 0;
    // A file is named by its path alone, so only the first font in it will do.
    if (same && FcPatternGetInteger(m, FC_SLANT, 0, &slant) == FcResultMatch && slant != FC_SLANT_ROMAN &&
        FcPatternGetInteger(m, FC_INDEX, 0, &index) == FcResultMatch && (index & 0xffff) == 0 &&
        FcPatternGetString(m, FC_FILE, 0, &file) == FcResultMatch && file) {
        n = strlen((const char *)file);
        if (n > cap) n = 0;
        memcpy(out, file, n);
    }
    if (m) FcPatternDestroy(m);
    FcPatternDestroy(pat);
    return n;
}

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static bool            tried;
static FT_Library      lib;
static FT_Face         face;
static hb_font_t      *font;

static void open_font(void) {
    tried = true;
    if (FT_Init_FreeType(&lib) != 0) return;
    FcPattern *m = match("emoji:color=true");
    FcChar8   *file = NULL;
    int        index = 0;
    if (m && FcPatternGetString(m, FC_FILE, 0, &file) == FcResultMatch) {
        FcPatternGetInteger(m, FC_INDEX, 0, &index);
        if (FT_New_Face(lib, (const char *)file, index, &face) == 0) {
            if (!FT_HAS_COLOR(face)) {
                FT_Done_Face(face);
                face = NULL;
            } else {
                // A font of bitmaps has fixed sizes: take the largest. One of outlines is drawn at 128.
                if (face->num_fixed_sizes > 0) {
                    int best = 0;
                    for (int i = 1; i < face->num_fixed_sizes; i++)
                        if (face->available_sizes[i].height > face->available_sizes[best].height) best = i;
                    FT_Select_Size(face, best);
                } else {
                    FT_Set_Pixel_Sizes(face, 0, 128);
                }
                font = hb_ft_font_create_referenced(face);
            }
        }
    }
    if (m) FcPatternDestroy(m);
}

uint64_t desk_emoji(const uint8_t *text, uint64_t len, uint64_t size, uint8_t *out, uint64_t cap) {
    if (!text || len == 0 || len > 128 || size == 0 || size > 512 || !out || cap < size * size * 4) return 0;
    uint64_t ok = 0;
    pthread_mutex_lock(&mu);
    if (!tried) open_font();
    hb_buffer_t *buf = font ? hb_buffer_create() : NULL;
    if (buf) {
        hb_buffer_add_utf8(buf, (const char *)text, (int)len, 0, (int)len);
        hb_buffer_guess_segment_properties(buf);
        hb_shape(font, buf, NULL, 0);
        unsigned int     n = 0;
        hb_glyph_info_t *info = hb_buffer_get_glyph_infos(buf, &n);
        // More than one glyph with a picture means the font does not know the sequence; its first is
        // still the closest thing to it.
        uint32_t gid = 0;
        for (unsigned int i = 0; i < n && !gid; i++) gid = info[i].codepoint;
        if (gid && FT_Load_Glyph(face, gid, FT_LOAD_COLOR) == 0 && FT_Render_Glyph(face->glyph, FT_RENDER_MODE_NORMAL) == 0) {
            const FT_Bitmap *bm = &face->glyph->bitmap;
            if (bm->pixel_mode == FT_PIXEL_MODE_BGRA && bm->width > 0 && bm->rows > 0) {
                // With a negative pitch the last row comes first.
                const uint8_t *top = bm->pitch >= 0 ? bm->buffer : bm->buffer + (int64_t)(bm->rows - 1) * -bm->pitch;
                desk_shrink(top, bm->width, bm->rows, bm->pitch, true, (uint32_t)size, out);
                ok = 1;
            }
        }
        hb_buffer_destroy(buf);
    }
    pthread_mutex_unlock(&mu);
    return ok;
}

// ---- what another program hands over ----

static uint64_t drain_now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}

/// The next of what comes: how many bytes, 0 at its end, -1 when nothing came for `ms`.
static ssize_t drain_some(int fd, uint8_t *out, size_t cap, uint64_t ms) {
    for (uint64_t end = drain_now() + ms;;) {
        uint64_t      now = drain_now();
        struct pollfd p = {.fd = fd, .events = POLLIN};
        int           r = now >= end ? 0 : poll(&p, 1, (int)(end - now));
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        ssize_t n = read(fd, out, cap);
        if (n >= 0 || (errno != EINTR && errno != EAGAIN)) return n;
    }
}

uint64_t desk_drain(uint64_t fd, uint8_t *out, uint64_t cap, uint64_t ms) {
    uint64_t n = 0;
    ssize_t  got = -1;
    while (n < cap && (got = drain_some((int)fd, out + n, cap - n, ms)) > 0) n += (uint64_t)got;
    close((int)fd);
    return got == 0 ? n : 0;
}

uint64_t desk_drain_to(uint64_t fd, const uint8_t *path, uint64_t len, uint64_t most, uint64_t ms) {
    char    name[4096];
    uint8_t part[65536];
    int     to = -1;
    if (len < sizeof name) {
        memcpy(name, path, len);
        name[len] = 0;
        to = open(name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    }
    uint64_t all = 0;
    ssize_t  got = -1;
    while (to >= 0 && (got = drain_some((int)fd, part, sizeof part, ms)) > 0) {
        all += (uint64_t)got;
        ssize_t put = 0;
        for (ssize_t at = 0; at < got && all <= most; at += put) {
            put = write(to, part + at, (size_t)(got - at));
            if (put < 0 && errno == EINTR) put = 0;
            if (put < 0) break;
        }
        if (put < 0 || all > most) { got = -1; break; }
    }
    close((int)fd);
    if (to < 0) return 0;
    if (close(to) != 0) got = -1;
    if (got == 0 && all > 0) return all;
    unlink(name);
    return 0;
}

// ---- the notification area ----
// Nothing of the kind on Linux: the calls answer "not here".
uint64_t desk_tray_start(const uint8_t *tip, uint64_t tip_len, const uint8_t *menu, uint64_t menu_len) {
    (void)tip; (void)tip_len; (void)menu; (void)menu_len;
    return 0;
}
uint64_t desk_tray_set(const uint8_t *tip, uint64_t tip_len, const uint8_t *menu, uint64_t menu_len) {
    (void)tip; (void)tip_len; (void)menu; (void)menu_len;
    return 0;
}
uint64_t desk_tray_take(void) { return 0; }
uint64_t desk_tray_stop(void) { return 0; }
uint64_t desk_one_start(void) { return 0; }
