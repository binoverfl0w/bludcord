// Files dragged onto a window from other programs. The shells call these on the thread that has the window;
// Blood reads what came through `drops.blood` on the same one.
#ifndef UI_DROPS_H
#define UI_DROPS_H
#include <stdbool.h>
#include <stdint.h>

// The most that a list of files may take.
#define UI_DROP_MAX 262144u

/// Whether the program takes files at all.
bool ui_drops_wanted(void);
/// Files are over a window now, or no longer.
void ui_drops_hang(bool over);
/// Files were let go of, as a `text/uri-list`.
void ui_drops_give(const uint8_t *text, uint64_t len);
#endif
