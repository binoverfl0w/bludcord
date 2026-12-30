// Fonts for the characters the chosen face lacks: Fontconfig answers one per character, so every
// script the machine has a font for is drawn. Shared by the renderer and the measurer, which each
// keep their own table.
#pragma once
#include <fontconfig/fontconfig.h>
#include <hb.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define UI_ALT_FACES 24u
#define UI_ALT_CACHE 1024u

typedef struct { char path[1024]; int index; } UiAltFace;
typedef struct { uint32_t cp; uint8_t face; } UiAltHit; // face: 0 not asked, 255 none, else index + 1
typedef struct {
    UiAltFace faces[UI_ALT_FACES];
    uint32_t  count;
    UiAltHit  hits[UI_ALT_CACHE];
    uint32_t  turn;
} UiAlts;

// The index of a face that has 'cp', or UINT32_MAX.
static uint32_t ui_alt_for(UiAlts *a, uint32_t cp) {
    if (cp <= 0x20u || cp == 0xFFFDu) return UINT32_MAX;
    // Four places for each character, so that two on the screen do not push each other out.
    uint32_t home = (cp * 2654435761u) >> 22;
    UiAltHit *h = NULL;
    for (uint32_t i = 0; i < 4u; i++) {
        UiAltHit *at = &a->hits[(home + i) % UI_ALT_CACHE];
        if (at->face && at->cp == cp) return at->face == 255u ? UINT32_MAX : at->face - 1u;
        if (!h && !at->face) h = at;
    }
    if (!h) h = &a->hits[(home + (a->turn++ & 3u)) % UI_ALT_CACHE];
    h->cp = cp;
    h->face = 255u;
    FcCharSet *cs = FcCharSetCreate();
    FcPattern *pat = FcPatternCreate();
    if (cs && pat) {
        FcCharSetAddChar(cs, cp);
        FcPatternAddString(pat, FC_FAMILY, (const FcChar8 *)"sans-serif");
        FcPatternAddCharSet(pat, FC_CHARSET, cs);
        FcPatternAddBool(pat, FC_SCALABLE, FcTrue);
        FcPatternAddBool(pat, FC_COLOR, FcFalse);
        FcConfigSubstitute(NULL, pat, FcMatchPattern);
        FcDefaultSubstitute(pat);
        FcResult res = FcResultNoMatch;
        FcFontSet *set = FcFontSort(NULL, pat, FcTrue, NULL, &res);
        for (int i = 0; set && i < set->nfont; i++) {
            FcPattern *m = set->fonts[i];
            FcCharSet *has = NULL;
            FcBool color = FcFalse;
            FcChar8 *file = NULL;
            int index = 0;
            if (FcPatternGetCharSet(m, FC_CHARSET, 0, &has) != FcResultMatch || !FcCharSetHasChar(has, cp)) continue;
            if (FcPatternGetBool(m, FC_COLOR, 0, &color) == FcResultMatch && color) continue;
            if (FcPatternGetString(m, FC_FILE, 0, &file) != FcResultMatch || !file) continue;
            if (FcPatternGetInteger(m, FC_INDEX, 0, &index) != FcResultMatch) index = 0;
            uint32_t k = 0;
            while (k < a->count && !(a->faces[k].index == index && strcmp(a->faces[k].path, (const char *)file) == 0)) k++;
            if (k == a->count) {
                if (k == UI_ALT_FACES || strlen((const char *)file) >= sizeof(a->faces[k].path)) break;
                snprintf(a->faces[k].path, sizeof(a->faces[k].path), "%s", (const char *)file);
                a->faces[k].index = index;
                a->count++;
            }
            h->face = (uint8_t)(k + 1u);
            break;
        }
        if (set) FcFontSetDestroy(set);
    }
    if (pat) FcPatternDestroy(pat);
    if (cs) FcCharSetDestroy(cs);
    return h->face == 255u ? UINT32_MAX : h->face - 1u;
}

// The first character of a shaped run that its face lacks, or 0. Tabs and line ends are never drawn.
static uint32_t ui_first_missing(hb_buffer_t *buf, const uint8_t *s, uint32_t len) {
    unsigned int n = 0;
    const hb_glyph_info_t *info = hb_buffer_get_glyph_infos(buf, &n);
    for (unsigned int i = 0; i < n; i++) {
        uint32_t cp = info[i].codepoint == 0u ? ui_utf8_scalar_at(s, len, info[i].cluster) : 0u;
        if (cp > 0x20u) return cp;
    }
    return 0u;
}
