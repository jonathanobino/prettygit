#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include "draw.h"

#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#if defined(__APPLE__)
#include <term.h>
#endif
#include "text_util.h"

/* Some macOS locales classify printable emoji as non-printable. Reserve
 * a wide space so ncurses tracks both cells and clears them on scroll.
 * Only known emoji can reach the terminal outside ncurses. */
typedef struct {
    int y, x;
    wchar_t glyph;
    attr_t attr;
} PendingEmoji;

static PendingEmoji *pending;
static size_t pending_count, pending_capacity;

static void draw_wide(const wchar_t *text, attr_t attr, int y, int end_x)
{
    const wchar_t *start = text;

    for (; *text; text++) {
        if (*text < 0x231A || !pg_text_is_wide_emoji(*text) ||
            wcwidth(*text) == 2 || wcwidth(L'\u3000') != 2) {
            continue;
        }
        if (text > start) {
            waddnwstr(stdscr, start, (int)(text - start));
        }
        /* A joined sequence can consume more cells in ncurses than in
         * the terminal. Never queue a glyph outside this segment. */
        if (getcury(stdscr) != y || getcurx(stdscr) + 1 >= end_x) {
            return;
        }
        if (pending_count == pending_capacity) {
            size_t cap = pending_capacity ? pending_capacity * 2 : 16;
            PendingEmoji *next = realloc(pending, cap * sizeof(*next));
            if (!next) {
                waddwstr(stdscr, text);
                return;
            }
            pending = next;
            pending_capacity = cap;
        }
        pending[pending_count++] = (PendingEmoji){
            y, getcurx(stdscr), *text, attr
        };
        waddwstr(stdscr, L"\u3000");
        if (text[1] == 0xFE0F) {
            text++;
        }
        start = text + 1;
    }
    if (*start) {
        waddwstr(stdscr, start);
    }
}

void draw_refresh(void)
{
    size_t i;

#if defined(__APPLE__) && defined(repeat_char)
    /* Apple's ncurses can drop runs of multibyte glyphs when terminfo
     * advertises the byte-oriented REP capability (e.g. Ghostty). */
    char *saved_repeat = repeat_char;
    repeat_char = NULL;
    refresh();
    repeat_char = saved_repeat;
#else
    refresh();
#endif
    if (!pending_count) {
        return;
    }
    fputs("\0337", stdout);
    for (i = 0; i < pending_count; i++) {
        const PendingEmoji *e = &pending[i];
        printf("\033[%d;%dH", e->y + 1, e->x + 1);
        vidattr(e->attr);
        printf("%lc", e->glyph);
    }
    vidattr(A_NORMAL);
    fputs("\0338", stdout);
    fflush(stdout);
    free(pending);
    pending = NULL;
    pending_count = pending_capacity = 0;
}

/* Draw a clipped UTF-8 segment; returns the next x cursor position. */
int draw_segment_offset(int y, int x, int max_width, const char *text,
                        attr_t attr, size_t offset_width)
{
    char *clipped;
    wchar_t *wide;
    size_t width;

    if (!text || max_width <= 0 || y < 0 || x < 0 || COLS <= 0) {
        return x;
    }
    clipped = pg_text_clip_offset(text, offset_width, (size_t)max_width);
    if (!clipped) {
        return x;
    }
    width = pg_text_width(clipped);
    wide = pg_text_to_wide(clipped);
    wattron(stdscr, attr);
    if (wmove(stdscr, y, x) == OK) {
        if (wide) {
            draw_wide(wide, attr, y, max_width < COLS - x ? x + max_width : COLS);
        } else {
            waddnstr(stdscr, clipped, -1);
        }
    }
    wattroff(stdscr, attr);
    free(wide);
    free(clipped);
    if (width > (size_t)(COLS - x) && COLS - x > 0) {
        return COLS;
    }
    return x + (int)width;
}

int draw_segment(int y, int x, int max_width, const char *text,
                 attr_t attr)
{
    return draw_segment_offset(y, x, max_width, text, attr, 0);
}

void fill_span(int y, int x, int width, attr_t attr)
{
    wchar_t *spaces;
    int i;

    if (y < 0 || x < 0 || width <= 0) {
        return;
    }
    spaces = malloc(((size_t)width + 1) * sizeof(wchar_t));
    if (!spaces) {
        return;
    }
    for (i = 0; i < width; i++) {
        spaces[i] = L' ';
    }
    spaces[width] = L'\0';
    wattron(stdscr, attr);
    move(y, x);
    waddwstr(stdscr, spaces);
    wattroff(stdscr, attr);
    free(spaces);
}

void fill_line(int y, int width, attr_t attr)
{
    fill_span(y, 0, width, attr);
}
