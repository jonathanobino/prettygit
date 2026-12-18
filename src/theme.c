#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include "theme.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

attr_t pair_attr(const PgTheme *theme, int pair)
{
    if (!theme->colors_ready) {
        return 0;
    }
    return (attr_t)COLOR_PAIR(pair);
}

attr_t pg_graph_lane_attr(const PgTheme *theme, int hue)
{
    if (!theme->graph_lane_ready || hue < 0 || hue >= PG_GRAPH_HUES) {
        return 0;
    }
    return pair_attr(theme, PG_PAIR_GRAPH_LANE_0 + hue);
}

attr_t muted_light_attr(const PgTheme *theme)
{
    return theme->selection_custom ? pair_attr(theme, PG_PAIR_GRAPH_LOG) : A_NORMAL;
}

/* Plain-text attribute for a diff line background. Without colors this is
 * the caller's fallback (semantic foreground pair); with colors it is the
 * tinted-background pair. */
attr_t diff_bg_plain_attr(const PgTheme *theme, int bg, attr_t fallback)
{
    if (bg == PG_DIFF_BG_NORMAL || !theme->diff_bg_custom) {
        return fallback;
    }
    if (bg == PG_DIFF_BG_ADD) {
        return pair_attr(theme, PG_PAIR_ADD_BG_PLAIN);
    }
    return pair_attr(theme, PG_PAIR_DEL_BG_PLAIN);
}

/* Attribute for one syntax token on a given line background.
 * COLOR_PAIR values are bit fields: OR-ing two pairs would select a third,
 * unintended pair, so colored tokens always use exactly one pair. */
attr_t syntax_token_attr(const PgTheme *theme, PgTokenKind kind,
                         attr_t plain_attr, int bg)
{
    if (!theme->colors_ready) {
        return plain_attr;
    }
    if (bg != PG_DIFF_BG_NORMAL && theme->diff_bg_custom) {
        int base_pair = bg == PG_DIFF_BG_ADD ? PG_PAIR_ADD_BG_PLAIN
                                             : PG_PAIR_DEL_BG_PLAIN;
        switch (kind) {
        case PG_TOK_KEYWORD:
            return pair_attr(theme, base_pair + 1);
        case PG_TOK_STRING:
            return pair_attr(theme, base_pair + 2);
        case PG_TOK_NUMBER:
            return pair_attr(theme, base_pair + 3);
        case PG_TOK_TYPE:
            return pair_attr(theme, base_pair + 4);
        case PG_TOK_COMMENT:
            return pair_attr(theme, base_pair) | (attr_t)A_DIM;
        default:
            return pair_attr(theme, base_pair);
        }
    }
    switch (kind) {
    case PG_TOK_KEYWORD:
        return pair_attr(theme, PG_PAIR_GRAPH);
    case PG_TOK_STRING:
        return pair_attr(theme, PG_PAIR_WARN);
    case PG_TOK_COMMENT:
        return (attr_t)A_DIM;
    case PG_TOK_NUMBER:
        return pair_attr(theme, PG_PAIR_HASH);
    case PG_TOK_TYPE:
        return pair_attr(theme, PG_PAIR_SYNTAX_TYPE);
    default:
        return plain_attr;
    }
}

/* Initial fallback while waiting for the terminal's actual background. */
int terminal_is_light(void)
{
    const char *fgbg = getenv("COLORFGBG");
    const char *separator = fgbg ? strrchr(fgbg, ';') : NULL;

    return separator && (strcmp(separator + 1, "7") == 0 ||
                         strcmp(separator + 1, "15") == 0);
}

void request_terminal_background(void)
{
    fputs("\033]11;?\007", stdout);
    fflush(stdout);
}

/* Keep the same five syntax foregrounds on both levels of tint. */
static int init_diff_pairs(short base, short background)
{
    return init_pair(base, PG_COLOR_FG_PLAIN, background) == OK &&
           init_pair(base + 1, PG_COLOR_FG_KEYWORD, background) == OK &&
           init_pair(base + 2, PG_COLOR_FG_STRING, background) == OK &&
           init_pair(base + 3, PG_COLOR_FG_NUMBER, background) == OK &&
           init_pair(base + 4, PG_COLOR_FG_TYPE, background) == OK;
}

attr_t inline_change_attr(const PgTheme *theme, attr_t attr)
{
    int pair = PAIR_NUMBER(attr);

    if (theme->inline_colors && pair >= PG_PAIR_ADD_BG_PLAIN &&
        pair <= PG_PAIR_DEL_BG_TYPE) {
        return (attr & ~(attr_t)A_COLOR) |
               pair_attr(theme, PG_PAIR_INLINE_ADD + pair - PG_PAIR_ADD_BG_PLAIN);
    }
    return attr | A_UNDERLINE;
}

void pg_theme_init(PgTheme *theme)
{
    if (has_colors()) {
        start_color();
        use_default_colors();
        init_pair(PG_PAIR_HASH, COLOR_CYAN, -1);
        init_pair(PG_PAIR_GRAPH, COLOR_MAGENTA, -1);
        init_pair(PG_PAIR_ERROR, COLOR_RED, -1);
        init_pair(PG_PAIR_ADD, COLOR_GREEN, -1);
        init_pair(PG_PAIR_WARN, COLOR_YELLOW, -1);
        init_pair(PG_PAIR_SYNTAX_TYPE, COLOR_BLUE, -1);
        theme->colors_ready = 1;
        /* Diff line backgrounds (see below for palette selection). */
        /* init_color takes 0-1000 per channel. Foregrounds are explicit
         * RGB values (palette indices 16+) because the named ANSI
         * white/black entries flip meaning between light and dark
         * terminal themes. The palette follows the detected theme:
         * pale tints with dark text on light themes, dark tints with
         * light text on dark themes. */
        {
            int light = theme->diff_light_theme;
            int custom_ok = COLOR_PAIRS > PG_PAIR_DEL_BG_TYPE &&
                            can_change_color() &&
                            COLORS > PG_COLOR_FG_NUMBER &&
                            init_color(PG_COLOR_ADD_BG,
                                       light ? 865 : 126, light ? 945 : 220,
                                       light ? 885 : 177) == OK &&
                            init_color(PG_COLOR_DEL_BG,
                                       light ? 990 : 251, light ? 890 : 146,
                                       light ? 910 : 181) == OK &&
                            init_color(PG_COLOR_FG_PLAIN,
                                       light ? 160 : 950, light ? 160 : 950,
                                       light ? 160 : 950) == OK &&
                            init_color(PG_COLOR_FG_KEYWORD,
                                       light ? 670 : 1000, light ? 0 : 550,
                                       light ? 670 : 1000) == OK &&
                            init_color(PG_COLOR_FG_STRING,
                                       light ? 590 : 1000, light ? 450 : 1000,
                                       light ? 0 : 550) == OK &&
                            init_color(PG_COLOR_FG_TYPE,
                                       light ? 0 : 550, light ? 275 : 780,
                                       light ? 705 : 1000) == OK &&
                            init_color(PG_COLOR_FG_NUMBER,
                                       light ? 0 : 950, light ? 510 : 950,
                                       light ? 510 : 950) == OK;
            if (custom_ok) {
                theme->diff_bg_custom =
                    init_diff_pairs(PG_PAIR_ADD_BG_PLAIN, PG_COLOR_ADD_BG) &&
                    init_diff_pairs(PG_PAIR_DEL_BG_PLAIN, PG_COLOR_DEL_BG);
                theme->inline_colors = theme->diff_bg_custom &&
                    COLORS > PG_COLOR_INLINE_DEL && COLOR_PAIRS > PG_PAIR_INLINE_DEL + 4 &&
                    init_color(PG_COLOR_INLINE_ADD, light ? 650 : 170,
                               light ? 880 : 350, light ? 720 : 245) == OK &&
                    init_color(PG_COLOR_INLINE_DEL, light ? 985 : 415,
                               light ? 745 : 185, light ? 775 : 225) == OK &&
                    init_diff_pairs(PG_PAIR_INLINE_ADD, PG_COLOR_INLINE_ADD) &&
                    init_diff_pairs(PG_PAIR_INLINE_DEL, PG_COLOR_INLINE_DEL);
            }
            {
                /* Log-view palette: sky hashes/decorations, muted
                 * slate graph gutter, and a soft slate selection band
                 * instead of plain ANSI reverse. */
                int log_ok =
                    COLOR_PAIRS > PG_PAIR_LOG_META &&
                    can_change_color() &&
                    COLORS > PG_COLOR_GRAPH_LOG &&
                    init_color(PG_COLOR_HASH_FG, light ? 0 : 490,
                               light ? 412 : 827,
                               light ? 627 : 988) == OK &&
                    init_color(PG_COLOR_SELECT_BG, light ? 840 : 169,
                               light ? 867 : 200,
                               light ? 961 : 302) == OK &&
                    init_color(PG_COLOR_SELECT_FG, light ? 78 : 1000,
                               light ? 94 : 1000,
                               light ? 149 : 1000) == OK &&
                    init_color(PG_COLOR_SELECT_META, light ? 275 : 765,
                               light ? 314 : 812,
                               light ? 431 : 937) == OK &&
                    init_color(PG_COLOR_GRAPH_LOG, light ? 353 : 357,
                               light ? 392 : 420,
                               light ? 549 : 549) == OK;

                if (log_ok) {
                    theme->selection_custom = 1;
                    init_pair(PG_PAIR_HASH, PG_COLOR_HASH_FG, -1);
                    init_pair(PG_PAIR_GRAPH_LOG, PG_COLOR_GRAPH_LOG, -1);
                    init_pair(PG_PAIR_LOG_META, PG_COLOR_SELECT_META, -1);
                    init_pair(PG_PAIR_SELECTED, PG_COLOR_SELECT_FG,
                              PG_COLOR_SELECT_BG);
                    init_pair(PG_PAIR_SELECTED_META, PG_COLOR_SELECT_META,
                              PG_COLOR_SELECT_BG);
                    init_pair(PG_PAIR_SELECTED_HASH, PG_COLOR_HASH_FG,
                              PG_COLOR_SELECT_BG);
                }
            }
            {
                /* Graph lane hues. The primary lane keeps the muted
                 * slate/dim base style, so linear history stays quiet;
                 * branch and merge lanes get distinct colors that
                 * follow the lane, not the screen column. Custom RGB
                 * when the terminal allows it, basic ANSI otherwise. */
                static const short ansi_hues[PG_GRAPH_HUES] = {
                    COLOR_RED, COLOR_GREEN, COLOR_YELLOW, COLOR_BLUE,
                    COLOR_MAGENTA
                };
                int hue;
                int lane_ok = COLOR_PAIRS >
                              PG_PAIR_GRAPH_LANE_0 + PG_GRAPH_HUES - 1;

                for (hue = 0; lane_ok && hue < PG_GRAPH_HUES; hue++) {
                    lane_ok = init_pair(PG_PAIR_GRAPH_LANE_0 + hue,
                                        ansi_hues[hue], -1) == OK;
                }
                if (lane_ok && can_change_color() &&
                    COLORS > PG_COLOR_GRAPH_LANE_0 + PG_GRAPH_HUES - 1) {
                    /* Dark themes: bright, saturated; light themes:
                     * deeper, readable against a bright background. */
                    static const short dark_hues[PG_GRAPH_HUES][3] = {
                        {960, 340, 340}, {430, 800, 480}, {930, 780, 420},
                        {480, 690, 1000}, {890, 530, 980}
                    };
                    static const short light_hues[PG_GRAPH_HUES][3] = {
                        {740, 160, 200}, {160, 560, 300}, {800, 620, 120},
                        {220, 420, 780}, {700, 300, 720}
                    };
                    const short (*pick)[3] = theme->diff_light_theme
                                                 ? light_hues
                                                 : dark_hues;

                    for (hue = 0; hue < PG_GRAPH_HUES; hue++) {
                        if (init_color(PG_COLOR_GRAPH_LANE_0 + hue,
                                       pick[hue][0], pick[hue][1],
                                       pick[hue][2]) != OK) {
                            break;
                        }
                        init_pair(PG_PAIR_GRAPH_LANE_0 + hue,
                                  PG_COLOR_GRAPH_LANE_0 + hue, -1);
                    }
                }
                theme->graph_lane_ready = lane_ok;
            }
        }
        if (theme->selection_custom && theme->diff_bg_custom &&
            COLORS > PG_COLOR_REMOVE && COLOR_PAIRS > PG_PAIR_REMOVE) {
            int light = theme->diff_light_theme;

            theme->diff_accents =
                init_color(PG_COLOR_HUNK_BG, light ? 885 : 145,
                           light ? 910 : 165, light ? 960 : 240) == OK &&
                init_color(PG_COLOR_MISSING_BG, light ? 955 : 85,
                           light ? 960 : 88, light ? 975 : 125) == OK &&
                init_color(PG_COLOR_INSERT, light ? 45 : 620,
                           light ? 395 : 808, light ? 195 : 416) == OK &&
                init_color(PG_COLOR_REMOVE, light ? 685 : 969,
                           light ? 130 : 463, light ? 245 : 557) == OK &&
                init_pair(PG_PAIR_HUNK, PG_COLOR_FG_PLAIN, PG_COLOR_HUNK_BG) == OK &&
                init_pair(PG_PAIR_HUNK_MARK, PG_COLOR_HASH_FG, PG_COLOR_HUNK_BG) == OK &&
                init_pair(PG_PAIR_HUNK_OLD, PG_COLOR_REMOVE, PG_COLOR_HUNK_BG) == OK &&
                init_pair(PG_PAIR_HUNK_NEW, PG_COLOR_INSERT, PG_COLOR_HUNK_BG) == OK &&
                init_pair(PG_PAIR_MISSING, -1, PG_COLOR_MISSING_BG) == OK &&
                init_pair(PG_PAIR_INSERT, PG_COLOR_INSERT, -1) == OK &&
                init_pair(PG_PAIR_REMOVE, PG_COLOR_REMOVE, -1) == OK;
        }
    }
}

attr_t status_code_attr(const PgTheme *theme, char code, int selected)
{
    attr_t semantic;

    switch (code) {
    case 'A':
        semantic = pair_attr(theme, PG_PAIR_ADD);
        break;
    case 'D':
    case 'U':
        semantic = pair_attr(theme, PG_PAIR_ERROR);
        break;
    case 'R':
    case 'C':
        semantic = pair_attr(theme, PG_PAIR_GRAPH);
        break;
    case 'M':
    case 'T':
        semantic = pair_attr(theme, PG_PAIR_WARN);
        break;
    case '?':
        semantic = (attr_t)A_DIM;
        break;
    default:
        return selected ? (attr_t)A_REVERSE : 0;
    }
    /* On a selected row the semantic colour is kept as a chip by
     * reversing it (coloured background, default foreground) instead
     * of dropping it to plain reverse. */
    return selected ? (semantic | (attr_t)A_REVERSE) : semantic;
}
