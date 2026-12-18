#ifndef PRETTYGIT_THEME_H
#define PRETTYGIT_THEME_H

#include <ncurses.h>
#include "highlight.h"

typedef struct {
    int colors_ready;
    int diff_bg_custom;
    int diff_accents;
    int inline_colors;
    int selection_custom;
    int diff_light_theme;
    int graph_lane_ready;
} PgTheme;

#define PG_PAIR_HASH 1
#define PG_PAIR_GRAPH 2
#define PG_PAIR_ERROR 3
#define PG_PAIR_ADD 4
#define PG_PAIR_WARN 5
#define PG_PAIR_SYNTAX_TYPE 6
/* Each tinted background has five syntax foregrounds. */
#define PG_PAIR_ADD_BG_PLAIN 10
#define PG_PAIR_ADD_BG_KEYWORD 11
#define PG_PAIR_ADD_BG_STRING 12
#define PG_PAIR_ADD_BG_NUMBER 13
#define PG_PAIR_ADD_BG_TYPE 14
#define PG_PAIR_DEL_BG_PLAIN 15
#define PG_PAIR_DEL_BG_KEYWORD 16
#define PG_PAIR_DEL_BG_STRING 17
#define PG_PAIR_DEL_BG_NUMBER 18
#define PG_PAIR_DEL_BG_TYPE 19
#define PG_COLOR_ADD_BG 16
#define PG_COLOR_DEL_BG 17
#define PG_COLOR_FG_PLAIN 18
#define PG_COLOR_FG_KEYWORD 19
#define PG_COLOR_FG_STRING 20
#define PG_COLOR_FG_TYPE 21
#define PG_COLOR_FG_NUMBER 22
#define PG_PAIR_SELECTED 20
#define PG_PAIR_SELECTED_META 21
#define PG_PAIR_SELECTED_HASH 22
#define PG_PAIR_GRAPH_LOG 23
#define PG_PAIR_LOG_META 24
#define PG_COLOR_HASH_FG 23
#define PG_COLOR_SELECT_BG 24
#define PG_COLOR_SELECT_FG 25
#define PG_COLOR_SELECT_META 26
#define PG_COLOR_GRAPH_LOG 27
#define PG_COLOR_HUNK_BG 28
#define PG_COLOR_MISSING_BG 29
#define PG_COLOR_INSERT 30
#define PG_COLOR_REMOVE 31
#define PG_PAIR_HUNK 25
#define PG_PAIR_HUNK_MARK 26
#define PG_PAIR_HUNK_OLD 27
#define PG_PAIR_HUNK_NEW 28
#define PG_PAIR_MISSING 29
#define PG_PAIR_INSERT 30
#define PG_PAIR_REMOVE 31
#define PG_COLOR_INLINE_ADD 32
#define PG_COLOR_INLINE_DEL 33
#define PG_PAIR_INLINE_ADD 32
#define PG_PAIR_INLINE_DEL 37
/* Graph lane palette: slot 0 (the primary lane) keeps the muted
 * slate/dim base style; slots 1..5 are distinct hues. Pairs start
 * after the inline-change range (PG_PAIR_INLINE_DEL + 4). */
#define PG_GRAPH_HUES 5
#define PG_PAIR_GRAPH_LANE_0 42
#define PG_COLOR_GRAPH_LANE_0 34
#define PG_DIFF_BG_NORMAL 0
#define PG_DIFF_BG_ADD 1
#define PG_DIFF_BG_DELETE 2

int terminal_is_light(void);
void request_terminal_background(void);
void pg_theme_init(PgTheme *theme);
attr_t muted_light_attr(const PgTheme *theme);
attr_t pair_attr(const PgTheme *theme, int pair);
/* Hue 0..PG_GRAPH_HUES-1 for a translated graph lane; 0 when the
 * palette is unavailable (caller falls back to the base style). */
attr_t pg_graph_lane_attr(const PgTheme *theme, int hue);
attr_t inline_change_attr(const PgTheme *theme, attr_t attr);
attr_t diff_bg_plain_attr(const PgTheme *theme, int bg, attr_t fallback);
attr_t syntax_token_attr(const PgTheme *theme, PgTokenKind kind,
                         attr_t plain_attr, int bg);
attr_t status_code_attr(const PgTheme *theme, char code, int selected);

#endif
