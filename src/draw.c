#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include "draw.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
    int selector; /* U+FE0F follows: paint the emoji pair */
    attr_t attr;
} PendingEmoji;

static PendingEmoji *pending;
static size_t pending_count, pending_capacity;

static void draw_wide(const wchar_t *text, attr_t attr, int y, int end_x)
{
    const wchar_t *start = text;

    for (; *text; text++) {
        if (*text < 0x231A || !pg_text_is_wide_emoji(*text) ||
            (text[1] != (wchar_t)0xFE0F && wcwidth(*text) == 2) ||
            wcwidth(L'\u3000') != 2) {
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
            y, getcurx(stdscr), *text, text[1] == (wchar_t)0xFE0F, attr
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

/* Drop queued emoji overlays inside the rectangle (rows y0..y1 and
 * columns x0..x1, inclusive). Overlays (help modal, toast) erase the
 * underlying cells in stdscr, so same-frame emoji queued for those
 * cells must not be painted over them. */
void draw_drop_pending(int y0, int y1, int x0, int x1)
{
    size_t kept = 0;
    size_t i;

    for (i = 0; i < pending_count; i++) {
        const PendingEmoji *e = &pending[i];

        if (e->y >= y0 && e->y <= y1 && e->x >= x0 && e->x <= x1) {
            continue;
        }
        pending[kept++] = *e;
    }
    pending_count = kept;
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
        if (e->selector) {
            /* Keep the emoji presentation the subject carries; the
             * base alone would render in text style. */
            fputs("\xEF\xB8\x8F", stdout);
        }
    }
    vidattr(A_NORMAL);
    fputs("\0338", stdout);
    fflush(stdout);
    free(pending);
    pending = NULL;
    pending_count = pending_capacity = 0;
}

static int draw_clipped(int y, int x, int max_width, const char *clipped,
                        attr_t attr)
{
    wchar_t *wide;
    size_t width;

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
    if (width > (size_t)(COLS - x) && COLS - x > 0) {
        return COLS;
    }
    return x + (int)width;
}

/* Split a clipped, writable run without changing its syntax color pair. */
int draw_search_run(int y, int x, int width, char *text, attr_t attr,
                    const char *mask, int current)
{
    int end = x + width;

    if (!mask) {
        return draw_clipped(y, x, width, text, attr);
    }
    while (*text && x < end) {
        size_t n = 1;
        attr_t style = attr;
        if (*mask) {
            style = (attr & ~(attr_t)(A_DIM | A_BOLD)) | A_UNDERLINE;
            if (current) {
                style |= A_BOLD;
            }
        }
        while (text[n] && mask[n] == *mask) {
            n++;
        }
        char saved = text[n];
        text[n] = '\0';
        x = draw_clipped(y, x, end - x, text, style);
        text[n] = saved;
        text += n;
        mask += n;
    }
    return x;
}

static int draw_text(int y, int x, int width, const char *text, attr_t attr,
                     size_t offset, const char *query, int current)
{
    char *mask;
    if (!text || width <= 0 || y < 0 || x < 0 || COLS <= 0) {
        return x;
    }
    char *clipped = pg_text_clip_search(text, offset, (size_t)width, NULL,
                                        query, &mask);
    if (clipped) {
        x = draw_search_run(y, x, width, clipped, attr, mask, current);
        free(clipped);
        free(mask);
    }
    return x;
}

int draw_search_segment(int y, int x, int width, const char *text, attr_t attr,
                        const char *query, int current)
{
    return draw_text(y, x, width, text, attr, 0, query, current);
}

int draw_segment_offset(int y, int x, int max_width, const char *text,
                        attr_t attr, size_t offset_width)
{
    return draw_text(y, x, max_width, text, attr, offset_width, NULL, 0);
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
