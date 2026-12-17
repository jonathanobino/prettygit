#ifndef PRETTYGIT_DRAW_H
#define PRETTYGIT_DRAW_H

#include <ncurses.h>

void draw_refresh(void);
int draw_segment_offset(int y, int x, int max_width, const char *text,
                        attr_t attr, size_t offset_width);
int draw_segment(int y, int x, int max_width, const char *text,
                 attr_t attr);
int draw_search_segment(int y, int x, int width, const char *text, attr_t attr,
                        const char *query, int current);
int draw_search_run(int y, int x, int width, char *text, attr_t attr,
                    const char *mask, int current);
void fill_span(int y, int x, int width, attr_t attr);
void fill_line(int y, int width, attr_t attr);

#endif
