#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include "scrollbar.h"

#include "theme.h"

/* One-column scrollbar metrics. Returns 1 only when the content exceeds
 * the viewport; totals are the values already computed for scrolling. */
int scrollbar_metrics(long long total, long long visible,
                      long long scroll, int *thumb_start,
                      int *thumb_len)
{
    long long track;
    long long len;
    long long max_scroll;
    long long start;

    if (total <= visible || visible <= 0) {
        return 0;
    }
    track = visible;
    len = (visible * visible) / total;
    if (len < 1) {
        len = 1;
    }
    if (len > track) {
        len = track;
    }
    max_scroll = total - visible;
    start = 0;
    if (scroll > 0 && max_scroll > 0 && track > len) {
        start = (scroll * (track - len)) / max_scroll;
    }
    if (start < 0) {
        start = 0;
    }
    if (start > track - len) {
        start = track - len;
    }
    if (thumb_start != NULL) {
        *thumb_start = (int)start;
    }
    if (thumb_len != NULL) {
        *thumb_len = (int)len;
    }
    return 1;
}

void draw_scrollbar_at(int x, int y0, int rows, long long total,
                       long long visible, long long scroll)
{
    int start;
    int len;
    cchar_t track;
    cchar_t thumb;

    if (COLS <= 1 || x < 0 || x >= COLS || y0 < 0 || rows <= 0) {
        return;
    }
    if (!scrollbar_metrics(total, visible, scroll, &start, &len)) {
        return;
    }
    if (setcchar(&track, L"│", A_DIM, 0, NULL) == ERR ||
        setcchar(&thumb, L"┃", A_BOLD, has_colors() ? PG_PAIR_HASH : 0,
                 NULL) == ERR) {
        return;
    }
    mvwvline_set(stdscr, y0, x, &track, (int)visible);
    mvwvline_set(stdscr, y0 + start, x, &thumb, len);
}

int scrollbar_mouse(PgScrollbarDrag *drag, PgScrollbarPane *pane,
                    PgScrollbarTarget target, const PgInputEvent *event)
{
    int start;
    int len;

    if (!event->mouse_pressed) {
        if (event->mouse_button == 1 &&
            drag->target == target) {
            drag->target = PG_SB_NONE;
            return 1;
        }
        return 0;
    }
    if (event->mouse_button != 1) {
        return 0;
    }
    if (!scrollbar_metrics(pane->total, pane->visible, pane->scroll, &start,
                           &len)) {
        return 0;
    }
    if (drag->target == target) {
        long long track = pane->rows;
        long long max_scroll = pane->total - pane->visible;
        long long pos = (long long)event->mouse_y - pane->y0 -
                        drag->offset;
        long long scroll = 0;

        if (pos < 0) {
            pos = 0;
        }
        if (pos > track - len) {
            pos = track - len;
        }
        if (track > len && max_scroll > 0) {
            scroll = (pos * max_scroll) / (track - len);
        }
        pane->scroll = scroll;
        return 1;
    }
    if (event->mouse_x != pane->x || event->mouse_y < pane->y0 ||
        event->mouse_y >= pane->y0 + pane->rows) {
        return 0;
    }
    if (event->mouse_y >= pane->y0 + start &&
        event->mouse_y < pane->y0 + start + len) {
        drag->target = target;
        drag->offset = event->mouse_y - (pane->y0 + start);
        return 1;
    }
    pane->scroll += event->mouse_y < pane->y0 + start
                        ? -pane->visible : pane->visible;
    return 1;
}
