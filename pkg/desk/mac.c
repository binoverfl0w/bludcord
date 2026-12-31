// macOS: its emoji, and memory given back. Everything else it does for programs is in `ui.desktop`.
#include "desk.h"
#include <CoreGraphics/CoreGraphics.h>
#include <CoreText/CoreText.h>
#include <malloc/malloc.h>
#include <stdlib.h>
#include <string.h>

uint64_t desk_huge(uint64_t on) { (void)on; return 0; }
uint64_t desk_trim(void) { return malloc_zone_pressure_relief(NULL, 0); }

/// Fonts are asked for by pattern only with Fontconfig.
uint64_t desk_font(const uint8_t *name, uint64_t len, uint8_t *out, uint64_t cap) {
    (void)name; (void)len; (void)out; (void)cap;
    return 0;
}

uint64_t desk_families(uint8_t *out, uint64_t cap) {
    CFArrayRef all = out ? CTFontManagerCopyAvailableFontFamilyNames() : NULL;
    uint64_t   n = 0;
    for (CFIndex i = 0; all && i < CFArrayGetCount(all); i++) {
        CFStringRef name = (CFStringRef)CFArrayGetValueAtIndex(all, i);
        char        text[256];
        // Names that begin with a point are the system's own.
        if (!CFStringGetCString(name, text, sizeof text, kCFStringEncodingUTF8) || !text[0] || text[0] == '.') continue;
        CTFontRef font = CTFontCreateWithName(name, 12, NULL);
        if (!font) continue;
        const CTFontSymbolicTraits traits = CTFontGetSymbolicTraits(font);
        const UniChar              a = 'a';
        CGGlyph                    glyph = 0;
        const bool                 latin = CTFontGetGlyphsForCharacters(font, &a, &glyph, 1);
        CFRelease(font);
        const size_t len = strlen(text);
        if (!latin || (traits & kCTFontTraitClassMask) == kCTFontClassSymbolic || n + len + 2 > cap) continue;
        out[n++] = traits & kCTFontTraitMonoSpace ? '=' : ' ';
        memcpy(out + n, text, len);
        n += len;
        out[n++] = '\n';
    }
    if (all) CFRelease(all);
    return n;
}

uint64_t desk_slanted(const uint8_t *name, uint64_t len, uint64_t bold, uint8_t *out, uint64_t cap) {
    if (!name || len == 0 || len > 255 || !out || cap < 2) return 0;
    CFStringRef want = CFStringCreateWithBytes(NULL, name, (CFIndex)len, kCFStringEncodingUTF8, false);
    CTFontRef   font = want ? CTFontCreateWithName(want, 12, NULL) : NULL;
    const CTFontSymbolicTraits ask = kCTFontTraitItalic | (bold ? kCTFontTraitBold : 0);
    CTFontRef   leans = font ? CTFontCreateCopyWithSymbolicTraits(font, 0, NULL, ask, kCTFontTraitItalic | kCTFontTraitBold) : NULL;
    CFStringRef family = leans ? CTFontCopyFamilyName(leans) : NULL;
    CFStringRef full = leans ? CTFontCopyPostScriptName(leans) : NULL;
    uint64_t    n = 0;
    if (family && full && CFEqual(family, want) && CFStringGetCString(full, (char *)out, (CFIndex)cap, kCFStringEncodingUTF8)) n = strlen((const char *)out);
    if (full) CFRelease(full);
    if (family) CFRelease(family);
    if (leans) CFRelease(leans);
    if (font) CFRelease(font);
    if (want) CFRelease(want);
    return n;
}

/// Whether a line is written in the font it was asked for in, and not in one that stands in for it.
static bool all_in(CTLineRef line, CFStringRef want) {
    CFArrayRef runs = CTLineGetGlyphRuns(line);
    bool       good = CFArrayGetCount(runs) > 0;
    for (CFIndex i = 0; good && i < CFArrayGetCount(runs); i++) {
        CFDictionaryRef how = CTRunGetAttributes((CTRunRef)CFArrayGetValueAtIndex(runs, i));
        CTFontRef       f = (CTFontRef)CFDictionaryGetValue(how, kCTFontAttributeName);
        CFStringRef     name = f ? CTFontCopyPostScriptName(f) : NULL;
        good = name && CFEqual(name, want);
        if (name) CFRelease(name);
    }
    return good;
}

uint64_t desk_emoji(const uint8_t *text, uint64_t len, uint64_t size, uint8_t *out, uint64_t cap) {
    enum { WIDE = 256 };
    if (!text || len == 0 || len > 128 || size == 0 || size > 512 || !out || cap < size * size * 4) return 0;
    uint64_t        ok = 0;
    CFStringRef     name = CFSTR("AppleColorEmoji");
    CFStringRef     s = CFStringCreateWithBytes(NULL, text, (CFIndex)len, kCFStringEncodingUTF8, false);
    CTFontRef       font = CTFontCreateWithName(name, 160, NULL);
    CGColorSpaceRef rgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    uint8_t        *px = calloc(WIDE * WIDE, 4);
    if (s && font && rgb && px) {
        const void     *k[] = { kCTFontAttributeName }, *v[] = { font };
        CFDictionaryRef how = CFDictionaryCreate(NULL, k, v, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CFAttributedStringRef said = CFAttributedStringCreate(NULL, s, how);
        CTLineRef             line = CTLineCreateWithAttributedString(said);
        CGContextRef          c = CGBitmapContextCreate(px, WIDE, WIDE, 8, WIDE * 4, rgb, (uint32_t)kCGImageAlphaPremultipliedLast | (uint32_t)kCGBitmapByteOrder32Big);
        if (line && c && all_in(line, name)) {
            CGContextSetTextPosition(c, 16, 56);
            CTLineDraw(line, c);
            CGContextFlush(c);
            ok = desk_fit(px, WIDE, WIDE, WIDE * 4, false, (uint32_t)size, out);
        }
        if (c) CGContextRelease(c);
        if (line) CFRelease(line);
        if (said) CFRelease(said);
        if (how) CFRelease(how);
    }
    free(px);
    if (rgb) CGColorSpaceRelease(rgb);
    if (font) CFRelease(font);
    if (s) CFRelease(s);
    return ok;
}
