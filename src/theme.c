#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include "theme.h"

#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

attr_t pair_attr(const PgTheme *theme, int pair)
{
    if (!theme->colors_ready) {
        return 0;
    }
    return (attr_t)COLOR_PAIR(pair);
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

/* Parse an OSC 11 reply "rgb:RR/GG/BB" (1-4 hex digits per component).
 * Returns 1 and sets *light_out when a response was parsed. */
static int parse_osc11_response(const char *buf, size_t len, int *light_out)
{
    size_t i;
    double components[3];
    int comp;

    for (i = 0; i + 4 <= len; i++) {
        if (memcmp(buf + i, "rgb:", 4) == 0) {
            size_t pos = i + 4;
            for (comp = 0; comp < 3; comp++) {
                long value = 0;
                int digits = 0;
                while (pos < len) {
                    char c = buf[pos];
                    int digit;
                    if (c >= '0' && c <= '9') {
                        digit = c - '0';
                    } else if (c >= 'a' && c <= 'f') {
                        digit = c - 'a' + 10;
                    } else if (c >= 'A' && c <= 'F') {
                        digit = c - 'A' + 10;
                    } else {
                        break;
                    }
                    value = value * 16 + digit;
                    digits++;
                    pos++;
                    if (digits > 4) {
                        return 0;
                    }
                }
                if (digits == 0) {
                    return 0;
                }
                components[comp] =
                    (double)value / (double)((1 << (4 * digits)) - 1);
                if (comp < 2) {
                    if (pos >= len || buf[pos] != '/') {
                        return 0;
                    }
                    pos++;
                }
            }
            {
                double luminance = 0.2126 * components[0] +
                                   0.7152 * components[1] +
                                   0.0722 * components[2];
                *light_out = luminance > 0.5;
            }
            return 1;
        }
    }
    return 0;
}

/* Best-effort light/dark terminal detection for diff background tints:
 * COLORFGBG first, then an OSC 11 background query (30 ms). Defaults to
 * dark when the terminal does not answer. Runs before initscr with the
 * tty briefly in raw mode; the original termios is always restored. */
int terminal_is_light(void)
{
    const char *fgbg = getenv("COLORFGBG");
    struct termios original;
    struct termios raw;
    struct pollfd pfd;
    char buffer[128];
    ssize_t count;
    int light = 0;

    if (fgbg) {
        const char *separator = strrchr(fgbg, ';');
        if (separator) {
            long bg = strtol(separator + 1, NULL, 10);
            return bg == 7 || bg == 15;
        }
    }
    if (tcgetattr(STDIN_FILENO, &original) != 0) {
        return 0;
    }
    raw = original;
    cfmakeraw(&raw);
    if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) != 0) {
        return 0;
    }
    {
        static const char query[] = "\033]11;?\007";
        ssize_t written = write(STDOUT_FILENO, query, sizeof(query) - 1);
        (void)written;
    }
    pfd.fd = STDIN_FILENO;
    pfd.events = POLLIN;
    pfd.revents = 0;
    if (poll(&pfd, 1, 30) > 0 && (pfd.revents & POLLIN)) {
        count = read(STDIN_FILENO, buffer, sizeof(buffer) - 1);
        if (count > 0) {
            (void)parse_osc11_response(buffer, (size_t)count, &light);
        }
    }
    (void)tcsetattr(STDIN_FILENO, TCSANOW, &original);
    return light;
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
                theme->diff_bg_custom = 1;
                init_pair(PG_PAIR_ADD_BG_PLAIN, PG_COLOR_FG_PLAIN,
                          PG_COLOR_ADD_BG);
                init_pair(PG_PAIR_ADD_BG_KEYWORD, PG_COLOR_FG_KEYWORD,
                          PG_COLOR_ADD_BG);
                init_pair(PG_PAIR_ADD_BG_STRING, PG_COLOR_FG_STRING,
                          PG_COLOR_ADD_BG);
                init_pair(PG_PAIR_ADD_BG_NUMBER, PG_COLOR_FG_NUMBER,
                          PG_COLOR_ADD_BG);
                init_pair(PG_PAIR_ADD_BG_TYPE, PG_COLOR_FG_TYPE,
                          PG_COLOR_ADD_BG);
                init_pair(PG_PAIR_DEL_BG_PLAIN, PG_COLOR_FG_PLAIN,
                          PG_COLOR_DEL_BG);
                init_pair(PG_PAIR_DEL_BG_KEYWORD, PG_COLOR_FG_KEYWORD,
                          PG_COLOR_DEL_BG);
                init_pair(PG_PAIR_DEL_BG_STRING, PG_COLOR_FG_STRING,
                          PG_COLOR_DEL_BG);
                init_pair(PG_PAIR_DEL_BG_NUMBER, PG_COLOR_FG_NUMBER,
                          PG_COLOR_DEL_BG);
                init_pair(PG_PAIR_DEL_BG_TYPE, PG_COLOR_FG_TYPE,
                          PG_COLOR_DEL_BG);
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
