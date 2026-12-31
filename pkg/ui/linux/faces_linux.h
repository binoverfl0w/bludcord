// One open font file for every size it is drawn or measured at, shared by the renderer
// (text_linux.c) and the measurer (wgpu_linux.c).
#pragma once
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_SIZES_H
#include <hb.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>

// Held around everything below and around any use of a face.
extern pthread_mutex_t ui_faces_mu;
FT_Library ui_faces_library(void);
// 'px_q4' is in quarter pixels; with 'fixed' a font of bitmaps gets its nearest size. NULL when it cannot be had.
FT_Face    ui_face_open(const char *path, int index, uint32_t px_q4, bool fixed, FT_Size *size, hb_font_t **hb);
void       ui_face_close(FT_Face ft, FT_Size size, hb_font_t *hb);

// A face has one size at a time: this makes it the given one.
static inline FT_Face ui_face_use(FT_Face ft, FT_Size size) {
    if (ft->size != size) FT_Activate_Size(size);
    return ft;
}
