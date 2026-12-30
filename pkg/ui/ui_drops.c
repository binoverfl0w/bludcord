#include "ui_drops.h"
#include <stdlib.h>
#include <string.h>

extern uint64_t blood_ui_post_event(uint64_t host, uint64_t kind, uint64_t mods, int64_t a, int64_t b);

// No event of the toolkit's own: it only ends the wait for one.
#define DROP_EVENT 0x4003u

static uint64_t listener;
static bool     hangs;
static uint8_t *list;
static uint64_t list_len;

static void tell(void) { if (listener) (void)blood_ui_post_event(listener, DROP_EVENT, 0, 0, 0); }

bool ui_drops_wanted(void) { return listener != 0; }

void ui_drops_hang(bool over) {
    if (hangs == over) return;
    hangs = over;
    tell();
}

void ui_drops_give(const uint8_t *text, uint64_t len) {
    if (!listener || len == 0 || len > UI_DROP_MAX) return;
    uint8_t *copy = malloc((size_t)len);
    if (!copy) return;
    memcpy(copy, text, (size_t)len);
    free(list);
    list = copy;
    list_len = len;
    tell();
}

/// From now on files can be dropped, and `host` is woken when they are; 0 ends it.
uint64_t blood_ui_drops_listen(uint64_t host) { listener = host; return host; }
uint64_t blood_ui_drops_over(void) { return hangs; }
uint64_t blood_ui_drops_size(void) { return list_len; }

/// The list, once.
uint64_t blood_ui_drops_take(uint8_t *out, uint64_t cap) {
    uint64_t n = list_len <= cap ? list_len : 0;
    if (n) memcpy(out, list, (size_t)n);
    free(list);
    list = NULL;
    list_len = 0;
    return n;
}
