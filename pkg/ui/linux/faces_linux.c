#include "ui_linux.h"
#if UI_LINUX_HAS_TEXT
#include "faces_linux.h"
#include <hb-ft.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct OpenFace {
    struct OpenFace *next;
    FT_Face          ft;
    hb_face_t       *hbf; // the tables HarfBuzz reads, and its plans for shaping
    int              index;
    uint32_t         users;
    char             path[];
} OpenFace;

pthread_mutex_t   ui_faces_mu = PTHREAD_MUTEX_INITIALIZER;
static FT_Library faces_lib;
static OpenFace  *open_faces;

FT_Library ui_faces_library(void) {
    if (!faces_lib && FT_Init_FreeType(&faces_lib) != 0) faces_lib = NULL;
    return faces_lib;
}

static OpenFace *open_face(const char *path, int index) {
    for (OpenFace *o = open_faces; o; o = o->next) {
        if (o->index == index && strcmp(o->path, path) == 0) { o->users++; return o; }
    }
    size_t n = strlen(path) + 1u;
    FT_Library lib = ui_faces_library();
    OpenFace *o = lib ? calloc(1, sizeof(OpenFace) + n) : NULL;
    if (!o) return NULL;
    if (FT_New_Face(lib, path, index, &o->ft) != 0) { free(o); return NULL; }
    o->hbf = hb_ft_face_create_referenced(o->ft);
    memcpy(o->path, path, n);
    o->index = index;
    o->users = 1u;
    o->next = open_faces;
    open_faces = o;
    return o;
}

static bool nearest_fixed(FT_Face ft, uint32_t px_q4) {
    if (ft->num_fixed_sizes <= 0 || !ft->available_sizes) return false;
    int best = 0;
    double want = (double)px_q4 * 0.25;
    for (int i = 1; i < ft->num_fixed_sizes; i++) {
        if (fabs((double)ft->available_sizes[i].height - want) < fabs((double)ft->available_sizes[best].height - want)) best = i;
    }
    return FT_Select_Size(ft, best) == 0;
}

void ui_face_close(FT_Face ft, FT_Size size, hb_font_t *hb) {
    if (hb) hb_font_destroy(hb);
    if (size) FT_Done_Size(size);
    for (OpenFace **at = &open_faces; ft && *at; at = &(*at)->next) {
        OpenFace *o = *at;
        if (o->ft != ft) continue;
        if (--o->users == 0u) { *at = o->next; hb_face_destroy(o->hbf); FT_Done_Face(o->ft); free(o); }
        return;
    }
}

FT_Face ui_face_open(const char *path, int index, uint32_t px_q4, bool fixed, FT_Size *size, hb_font_t **hb) {
    *size = NULL;
    *hb = NULL;
    OpenFace *o = open_face(path, index);
    if (!o) return NULL;
    FT_Face ft = o->ft;
    if (FT_New_Size(ft, size) == 0 && FT_Activate_Size(*size) == 0 &&
        (FT_Set_Char_Size(ft, 0, (FT_F26Dot6)(px_q4 * 16u), 72, 72) == 0 || (fixed && nearest_fixed(ft, px_q4)))) {
        // This makes a table reader of its own; every size shares the file's instead.
        *hb = hb_ft_font_create_referenced(ft);
        if (*hb) { hb_font_set_face(*hb, o->hbf); return ft; }
    }
    ui_face_close(ft, *size, NULL);
    *size = NULL;
    return NULL;
}
#endif
