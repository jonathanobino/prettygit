#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include "draw.h"

#include <stdlib.h>
#include <wchar.h>
#include "text_util.h"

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
    move(y, x);
    if (wide) {
        waddwstr(stdscr, wide);
    } else {
        waddnstr(stdscr, clipped, -1);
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
