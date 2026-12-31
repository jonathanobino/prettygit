#ifndef PRETTYGIT_THEME_H
#define PRETTYGIT_THEME_H

#include <ncurses.h>
#include "highlight.h"

typedef enum {
    PG_THEME_SYSTEM_LIGHT = 0,
    PG_THEME_SYSTEM_DARK,
    PG_THEME_CATPPUCCIN_LATTE,
    PG_THEME_CATPPUCCIN_MOCHA,
    PG_THEME_SOLARIZED_LIGHT,
    PG_THEME_SOLARIZED_DARK,
    PG_THEME_GRUVBOX_LIGHT,
    PG_THEME_GRUVBOX_DARK,
    PG_THEME_COUNT
} PgThemeId;

typedef enum {
    PG_THEME_FAMILY_SYSTEM = 0,
    PG_THEME_FAMILY_CATPPUCCIN,
    PG_THEME_FAMILY_SOLARIZED,
    PG_THEME_FAMILY_GRUVBOX,
    PG_THEME_FAMILY_COUNT
} PgThemeFamily;

/* A parsed theme selector: either a family (follows the terminal
 * background) or one concrete variant (pins its palette). */
typedef struct {
    int is_family;
    int value; /* PgThemeFamily when is_family, PgThemeId otherwise */
} PgThemeName;

typedef enum {
    PG_ROLE_FG_PLAIN = 0,
    PG_ROLE_FG_KEYWORD,
    PG_ROLE_FG_STRING,
    PG_ROLE_FG_NUMBER,
    PG_ROLE_FG_TYPE,
    PG_ROLE_ADD_BG,
    PG_ROLE_DEL_BG,
    PG_ROLE_INLINE_ADD_BG,
    PG_ROLE_INLINE_DEL_BG,
    PG_ROLE_HASH_FG,
    PG_ROLE_SELECT_BG,
    PG_ROLE_SELECT_FG,
    PG_ROLE_SELECT_META,
    PG_ROLE_GRAPH_LOG,
    PG_ROLE_HUNK_BG,
    PG_ROLE_MISSING_BG,
    PG_ROLE_INSERT_FG,
    PG_ROLE_REMOVE_FG,
    PG_ROLE_LANE_0,
    PG_ROLE_LANE_1,
    PG_ROLE_LANE_2,
    PG_ROLE_LANE_3,
    PG_ROLE_LANE_4,
    PG_ROLE_COUNT
} PgRole;

typedef struct {
    PgThemeId light_id;
    PgThemeId dark_id;
    int pinned;
} PgThemePlan;

typedef struct {
    int colors_ready;
    int diff_bg_custom;
    int diff_accents;
    int inline_colors;
    int selection_custom;
    int diff_light_theme;
    int graph_lane_ready;
    PgThemeId light_id;
    PgThemeId dark_id;
    PgThemeId active_id;
    int pinned;
    short resolved[PG_ROLE_COUNT];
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
/* Reset/reinitialize capabilities for a concrete theme variant. Keeps
 * theme->light_id, dark_id and pinned intact. */
void pg_theme_apply(PgTheme *theme, PgThemeId id);
/* Legacy entry point: System on the side selected by diff_light_theme. */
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

/* Pure theme selection helpers (no terminal or ncurses state). Strict
 * lowercase names: system, catppuccin, solarized, gruvbox and the six
 * variants catppuccin-latte, catppuccin-mocha, solarized-light,
 * solarized-dark, gruvbox-light, gruvbox-dark. */
int pg_theme_parse_name(const char *text, PgThemeName *out);
int pg_theme_name_for_side(const PgThemeName *name, int light,
                           PgThemeId *out);
int pg_theme_name_valid_for_side(const PgThemeName *name, int light);
int pg_theme_is_light(PgThemeId id);

/* Resolve the light/dark variant ids and whether the selection is pinned.
 * CLI (when present) replaces all config theme keys. Without CLI,
 * theme_light/theme_dark override their side; an unset side falls back to
 * the configured `theme`, then to System. A single variant as `theme`
 * (with no side override) or on the CLI pins the palette. */
void pg_theme_resolve(const PgThemeName *cli, int cli_set,
                      const PgThemeName *cfg_theme, int cfg_theme_set,
                      const PgThemeName *cfg_light, int cfg_light_set,
                      const PgThemeName *cfg_dark, int cfg_dark_set,
                      PgThemePlan *out);

/* Read one role's RGB (0..1000) from the built-in palette table. */
void pg_theme_palette_entry(PgThemeId id, PgRole role, short out[3]);
/* Nearest xterm 256/16-color index (0..1000 RGB inputs). */
short pg_theme_quantize_256(short r, short g, short b);
short pg_theme_quantize_16(short r, short g, short b);

#endif
