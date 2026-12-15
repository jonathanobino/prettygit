#ifndef PRETTYGIT_SCROLLBAR_H
#define PRETTYGIT_SCROLLBAR_H

#include "event_input.h"

typedef enum {
    PG_SB_NONE = 0,
    PG_SB_LOG,
    PG_SB_STATUS,
    PG_SB_FILE_LIST,
    PG_SB_PATCH,
    PG_SB_MESSAGE,
    PG_SB_HELP
} PgScrollbarTarget;

typedef struct {
    int x;
    int y0;
    int rows;
    long long total;
    long long visible;
    long long scroll;
} PgScrollbarPane;

typedef struct {
    PgScrollbarTarget target;
    int offset;
} PgScrollbarDrag;

int scrollbar_metrics(long long total, long long visible,
                      long long scroll, int *thumb_start,
                      int *thumb_len);
void draw_scrollbar_at(int x, int y0, int rows, long long total,
                       long long visible, long long scroll);
int scrollbar_mouse(PgScrollbarDrag *drag, PgScrollbarPane *pane,
                    PgScrollbarTarget target, const PgInputEvent *event);

#endif
