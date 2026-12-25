#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include "diff_layout.h"
#include "app_internal.h"
#include "draw.h"
#include "text_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int diff_bg_for_kind(char kind)
{
    if (kind == '+') {
        return PG_DIFF_BG_ADD;
    }
    if (kind == '-') {
        return PG_DIFF_BG_DELETE;
    }
    return PG_DIFF_BG_NORMAL;
}

/* Effective horizontal offset for one line: only lines wider than the
 * text viewport scroll, and only far enough to reach their own end.
 * Short lines stay put instead of being blanked by a global offset
 * chosen for the longest line in the patch. */
static size_t diff_line_hscroll_offset(const App *app, const char *text,
                                       int budget)
{
    size_t width;
    size_t max_offset;
    size_t offset;

    if (app->diff_hscroll <= 0 || budget <= 0 || !text) {
        return 0;
    }
    width = pg_text_width(text);
    if (width <= (size_t)budget) {
        return 0;
    }
    max_offset = width - (size_t)budget;
    offset = (size_t)app->diff_hscroll;
    return offset > max_offset ? max_offset : offset;
}

static int diff_highlight_active(const App *app)
{
    return app->diff_highlight && app->diff_lang != PG_LANG_PLAIN &&
           app->diff_patch_loaded;
}

static int current_match(const App *app, int patch, size_t index)
{
    long long cursor = app->diff_search_cursor;
    if (cursor < 0 || (size_t)cursor >= app->diff_match_count) {
        return 0;
    }
    const DiffMatch *match = &app->diff_matches[cursor];
    return match->is_patch_line == patch && match->index == index;
}

/* Intersect syntax runs and the changed span after viewport clipping.
 * Split the local copy in place so the patch and token offsets stay intact. */
static int draw_diff_text(const App *app, int y, int x, int budget,
                          const PgDiffHunk *hunk, const PgDiffLine *line,
                          PgLexState before, attr_t plain, int bg)
{
    PgToken tokens[PG_HIGHLIGHT_MAX_TOKENS_PER_LINE];
    size_t count = 0, token = 0, pos = 0;
    int cur_x = x;
    int highlight = diff_highlight_active(app) && line->kind != PG_DIFF_LINE_MARKER;
    PgTextSpan change = {0};

    if (budget <= 0) {
        return x;
    }
    if (hunk && bg != PG_DIFF_BG_NORMAL) {
        change = pg_diff_change_span(&app->diff_patch, hunk, line);
    }
    size_t offset = diff_line_hscroll_offset(app, line->text, budget);
    if (!app->confirmed_query && !highlight && change.start == change.end) {
        return draw_segment_offset(y, x, budget, line->text, plain, offset);
    }
    char *mask;
    char *text = pg_text_clip_search(line->text, offset, (size_t)budget, &change,
                                     app->confirmed_query, &mask);
    int current = current_match(app, 1, (size_t)(line - app->diff_patch.lines));
    if (!text) {
        return x;
    }
    size_t len = strlen(text);
    if (highlight) {
        count = pg_highlight_line(text, app->diff_lang, &before, tokens,
                                  PG_HIGHLIGHT_MAX_TOKENS_PER_LINE);
    }
    while (pos < len && cur_x - x < budget) {
        size_t end = len;
        attr_t attr = plain;

        while (token < count && tokens[token].end <= pos) {
            token++;
        }
        if (token < count) {
            if (pos < tokens[token].start) {
                end = tokens[token].start;
            } else {
                end = tokens[token].end;
                attr = syntax_token_attr(&app->theme, tokens[token].kind, plain, bg);
            }
        }
        if (pos < change.start) {
            if (change.start < end) {
                end = change.start;
            }
        } else if (pos < change.end) {
            /* On reduced palettes reserve underline for search hits. */
            if (mask && !app->theme.inline_colors) {
                attr |= A_BOLD;
            } else {
                attr = inline_change_attr(&app->theme, attr);
            }
            if (change.end < end) {
                end = change.end;
            }
        }
        char saved = text[end];
        text[end] = '\0';
        cur_x = draw_search_run(y, cur_x, budget - (cur_x - x), text + pos,
                                attr, mask ? mask + pos : NULL, current);
        text[end] = saved;
        pos = end;
    }
    free(mask);
    free(text);
    return cur_x;
}

/* Gutter fields are formatted into a 32-byte buffer with "%*lld"; a long long
 * has at most 20 digits, so cap the widths there and keep every snprintf and
 * memset in bounds. */
static int gutter_width(int width)
{
    return pg_diff_gutter_width(width);
}

/* Advance the lexer over a line that is not being drawn. */
static void lex_advance_discard(const App *app, const char *text,
                                PgLexState *state)
{
    PgToken discard[32];

    if (app->diff_highlight && app->diff_lang != PG_LANG_PLAIN) {
        (void)pg_highlight_line(text, app->diff_lang, state, discard,
                                sizeof(discard) / sizeof(discard[0]));
    }
}

static attr_t change_attr(const PgTheme *theme, int added)
{
    if (theme->diff_accents) {
        return pair_attr(theme, added ? PG_PAIR_INSERT : PG_PAIR_REMOVE);
    }
    return pair_attr(theme, added ? PG_PAIR_ADD : PG_PAIR_ERROR);
}

static void draw_hunk_header(const PgTheme *theme, int y, int x, int width,
                             const char *header)
{
    int end = x + width;
    attr_t base = theme->diff_accents ? pair_attr(theme, PG_PAIR_HUNK) : 0;
    attr_t mark = pair_attr(theme, theme->diff_accents ? PG_PAIR_HUNK_MARK
                                                       : PG_PAIR_HASH) | A_BOLD;
    const char *part = header;

    if (base) {
        fill_span(y, x, width, base);
    }
    /* Preserve Git's spelling of ranges (including omitted counts). */
    for (int i = 0; i < 4 && x < end; i++) {
        char token[64];
        size_t n = strcspn(part, " ");
        attr_t attr = mark;

        if (n == 0 || n >= sizeof(token)) {
            break;
        }
        if (i == 1 || i == 2) {
            attr = theme->diff_accents
                       ? pair_attr(theme, i == 1 ? PG_PAIR_HUNK_OLD : PG_PAIR_HUNK_NEW)
                       : change_attr(theme, i == 2);
        }
        memcpy(token, part, n);
        token[n] = '\0';
        x = draw_segment(y, x, end - x, token, attr);
        part += n;
        if (!*part) {
            return;
        }
        part++;
        x++;
    }
    draw_segment(y, x, end - x, part, base);
}

static void draw_missing_side(const PgTheme *theme, int y, int x, int width)
{
    if (theme->diff_accents) {
        fill_span(y, x, width, pair_attr(theme, PG_PAIR_MISSING));
    } else {
        draw_segment(y, x, width, "·", A_DIM);
    }
}

static void draw_diff_unified(const App *app, int pane_x, int pane_w,
                               int visible)
{
    long long display = 0;
    int y = app->diff_top_offset;
    size_t i;
    int old_width;
    int new_width;

    if (!app->diff_patch_loaded) {
        return;
    }
    old_width = app->diff_patch.unified_old_width;
    new_width = app->diff_patch.unified_new_width;
    for (i = 0; i < app->diff_patch.header_count && y < visible; i++) {
        if (is_standard_diff_header(app->diff_patch.header_lines[i])) {
            continue;
        }
        if (display >= app->diff_scroll && y < visible) {
            draw_segment(y, pane_x, pane_w, app->diff_patch.header_lines[i],
                         (attr_t)A_DIM);
            y++;
        }
        display++;
    }
    if (app->diff_patch.hunk_count == 0 && app->diff_patch.line_count > 0) {
        /* Untracked preview: lines without hunks, drawn as context. */
        PgLexState preview_state;
        size_t start = 0;
        if (new_width < pg_diff_number_width(
                            app->diff_patch
                                .lines[app->diff_patch.line_count - 1]
                                .new_no)) {
            new_width = gutter_width(pg_diff_number_width(
                app->diff_patch.lines[app->diff_patch.line_count - 1]
                    .new_no));
        }
        if (app->diff_scroll > display) {
            long long skip = app->diff_scroll - display;

            start = skip >= (long long)app->diff_patch.line_count
                        ? app->diff_patch.line_count : (size_t)skip;
        }
        pg_highlight_init_state(&preview_state);
        if (start > 0 && app->diff_highlight &&
            app->diff_lang != PG_LANG_PLAIN) {
            pg_diff_unified_state_at(&app->diff_patch, 0,
                                     app->diff_patch.line_count, start,
                                     app->diff_lang, &preview_state);
        }
        display += (long long)start;
        for (i = start; i < app->diff_patch.line_count && y < visible; i++) {
            const PgDiffLine *line = &app->diff_patch.lines[i];
            PgLexState before = preview_state;

            lex_advance_discard(app, line->text, &preview_state);
            if (display >= app->diff_scroll && y < visible) {
                char old_field[32];
                char new_field[32];
                int x = pane_x;
                int prefix = old_width + 1 + new_width + 1 + 1;
                int text_budget = pane_w - prefix;
                if (text_budget < 0) {
                    text_budget = 0;
                }
                memset(old_field, ' ', (size_t)old_width);
                old_field[old_width] = '\0';
                snprintf(new_field, sizeof(new_field), "%*lld", new_width,
                         line->new_no);
                x = draw_segment(y, x, pane_w - (x - pane_x), old_field, 0);
                x = draw_segment(y, x, pane_w - (x - pane_x), " ", 0);
                x = draw_segment(y, x, pane_w - (x - pane_x), new_field, A_DIM);
                x = draw_segment(y, x, pane_w - (x - pane_x), "  ", 0);
                draw_diff_text(app, y, x, text_budget, NULL, line, before,
                               0, PG_DIFF_BG_NORMAL);
                y++;
            }
            display++;
        }
    }
    if (app->diff_patch.hunk_count > 0) {
        long long hunk_base = display;
        size_t hunk_start = 0;

        if (app->diff_patch.layout_ready) {
            size_t low = 0;
            size_t high = app->diff_patch.hunk_count;

            while (low < high) {
                size_t middle = low + (high - low) / 2;
                const PgDiffHunk *hunk = &app->diff_patch.hunks[middle];
                long long end = hunk_base + hunk->unified_offset + 1 +
                                (long long)hunk->line_count;

                if (end <= app->diff_scroll) {
                    low = middle + 1;
                } else {
                    high = middle;
                }
            }
            hunk_start = low;
            display = hunk_start < app->diff_patch.hunk_count
                          ? hunk_base
                                + app->diff_patch.hunks[hunk_start]
                                      .unified_offset
                          : hunk_base + app->diff_patch.unified_rows;
        }
        for (i = hunk_start; i < app->diff_patch.hunk_count && y < visible;
             i++) {
            const PgDiffHunk *hunk = &app->diff_patch.hunks[i];
            PgLexState state;
            size_t j;
            size_t skip_j = 0;
            long long hunk_end_display =
                display + 1 + (long long)hunk->line_count;
            long long line_start_display = display + 1;

            if (display >= app->diff_scroll && y < visible) {
                draw_hunk_header(&app->theme, y, pane_x, pane_w,
                                 hunk->header);
                y++;
            }
            display++;
            if (hunk_end_display <= app->diff_scroll) {
                display += (long long)hunk->line_count;
                continue;
            }
            if (app->diff_patch.layout_ready &&
                app->diff_scroll > line_start_display) {
                long long skip = app->diff_scroll - line_start_display;

                if (skip > (long long)hunk->line_count) {
                    skip = (long long)hunk->line_count;
                }
                skip_j = (size_t)skip;
            }
            pg_highlight_init_state(&state);
            if (skip_j > 0 && app->diff_highlight &&
                app->diff_lang != PG_LANG_PLAIN) {
                pg_diff_unified_state_at(&app->diff_patch,
                                         hunk->first_line,
                                         hunk->line_count,
                                         hunk->first_line + skip_j,
                                         app->diff_lang, &state);
            }
            display += (long long)skip_j;
            for (j = skip_j; j < hunk->line_count && y < visible; j++) {
                const PgDiffLine *line =
                    &app->diff_patch.lines[hunk->first_line + j];
                int in_view = display >= app->diff_scroll && y < visible;
                PgLexState before = state;

                lex_advance_discard(app, line->text, &state);
                if (in_view) {
                    char old_field[32];
                    char new_field[32];
                    char sign_text[2];
                    attr_t plain = 0;
                    attr_t text_plain = 0;
                    int bg = PG_DIFF_BG_NORMAL;
                    int x = pane_x;
                    int prefix;
                    int text_budget;

                    if (line->kind == '+') {
                        plain = change_attr(&app->theme, 1);
                    } else if (line->kind == '-') {
                        plain = change_attr(&app->theme, 0);
                    } else if (line->kind == '\\') {
                        plain = (attr_t)A_DIM;
                    }
                    bg = diff_bg_for_kind(line->kind);
                    text_plain = diff_bg_plain_attr(&app->theme, bg, plain);
                    if (bg != PG_DIFF_BG_NORMAL) {
                        fill_span(y, pane_x, pane_w, text_plain);
                    }
                    /* Gutter/sign below use `plain` (semantic fg on the
                     * default background); text uses the tinted pair. */
                    if (line->old_no > 0) {
                        snprintf(old_field, sizeof(old_field), "%*lld",
                                 old_width, line->old_no);
                    } else {
                        memset(old_field, ' ', (size_t)old_width);
                        old_field[old_width] = '\0';
                    }
                    if (line->new_no > 0) {
                        snprintf(new_field, sizeof(new_field), "%*lld",
                                 new_width, line->new_no);
                    } else {
                        memset(new_field, ' ', (size_t)new_width);
                        new_field[new_width] = '\0';
                    }
                    sign_text[0] = line->kind == ' ' ? ' ' : line->kind;
                    sign_text[1] = '\0';
                    prefix = old_width + 1 + new_width + 1 + 1;
                    text_budget = pane_w - prefix;
                    if (text_budget < 0) {
                        text_budget = 0;
                    }
                    attr_t numbers = line->kind == ' ' ? A_DIM : plain;
                    x = draw_segment(y, x, pane_w - (x - pane_x), old_field,
                                     numbers);
                    x = draw_segment(y, x, pane_w - (x - pane_x), " ", plain);
                    x = draw_segment(y, x, pane_w - (x - pane_x), new_field,
                                     numbers);
                    x = draw_segment(y, x, pane_w - (x - pane_x), " ", plain);
                    x = draw_segment(y, x, pane_w - (x - pane_x), sign_text,
                                     plain);
                    if (text_budget > 1) {
                        x++;
                        text_budget--;
                    }
                    draw_diff_text(app, y, x, text_budget, hunk, line, before,
                                   text_plain, bg);
                    y++;
                }
                display++;
            }
        }
    }
    if (app->diff_patch.binary && app->diff_patch.line_count == 0) {
        if (display >= app->diff_scroll && y < visible) {
            draw_segment(y, pane_x, pane_w, "Binary content is not shown.",
                         (attr_t)A_DIM);
            y++;
        }
        display++;
    }
    if (app->diff_patch.unsupported_combined) {
        if (display >= app->diff_scroll && y < visible) {
            draw_segment(y, pane_x, pane_w,
                         "Combined (merge) diff is not shown in this view.",
                         (attr_t)A_DIM);
            y++;
        }
        display++;
    }
    if (app->diff_patch.truncated_line) {
        if (display >= app->diff_scroll && y < visible) {
            draw_segment(y, pane_x, pane_w, "... (long lines truncated)",
                         (attr_t)A_DIM);
            y++;
        }
    }
}

/* Draw one side-by-side cell (gutter + sign + text) at (y,x,width). */
static int draw_sbs_side(const App *app, int y, int x, int width,
                         long long number, int num_width, char sign,
                         const PgDiffHunk *hunk, const PgDiffLine *line, PgLexState before,
                         attr_t plain, int bg)
{
    char field[32];
    char sign_text[2];
    int cur_x = x;
    int prefix;
    int text_budget;

    if (width <= 0) {
        return x;
    }
    if (num_width > 20) {
        num_width = 20;
    }
    if (number > 0) {
        snprintf(field, sizeof(field), "%*lld", num_width, number);
    } else {
        memset(field, ' ', (size_t)num_width);
        field[num_width] = '\0';
    }
    sign_text[0] = sign;
    sign_text[1] = '\0';
    prefix = num_width + 1 + 1;
    text_budget = width - prefix;
    if (text_budget < 0) {
        text_budget = 0;
    }
    cur_x = draw_segment(y, cur_x, width - (cur_x - x), field, sign == ' ' ? A_DIM : plain);
    cur_x = draw_segment(y, cur_x, width - (cur_x - x), " ", plain);
    cur_x = draw_segment(y, cur_x, width - (cur_x - x), sign_text, plain);
    if (text_budget > 1) {
        cur_x++;
        text_budget--;
    }
    attr_t text_plain = diff_bg_plain_attr(&app->theme, bg, plain);
    return draw_diff_text(app, y, cur_x, text_budget, hunk, line, before,
                          text_plain, bg);
}

static void draw_diff_sbs(const App *app, int pane_x, int pane_w, int visible)
{
    long long display = 0;
    int y = app->diff_top_offset;
    size_t i;
    int left_w;
    int right_x;
    int right_w;
    int num_width;

    if (!app->diff_patch_loaded || pane_w < 2) {
        return;
    }
    left_w = (pane_w - 1) / 2;
    right_x = pane_x + left_w + 1;
    right_w = pane_w - left_w - 1;
    if (app->diff_patch.layout_ready) {
        num_width = app->diff_patch.sbs_num_width;
    } else {
        num_width = 1;
        for (i = 0; i < app->diff_patch.hunk_count; i++) {
            const PgDiffHunk *hunk = &app->diff_patch.hunks[i];
            int ow = gutter_width(pg_diff_number_width(hunk->old_start +
                                                       hunk->old_count));
            int nw = gutter_width(pg_diff_number_width(hunk->new_start +
                                                       hunk->new_count));
            if (ow > num_width) {
                num_width = ow;
            }
            if (nw > num_width) {
                num_width = nw;
            }
        }
    }
    for (i = 0; i < app->diff_patch.header_count && y < visible; i++) {
        if (is_standard_diff_header(app->diff_patch.header_lines[i])) {
            continue;
        }
        if (display >= app->diff_scroll && y < visible) {
            draw_segment(y, pane_x, pane_w, app->diff_patch.header_lines[i],
                         (attr_t)A_DIM);
            y++;
        }
        display++;
    }
    {
        long long hunk_base = display;
        size_t hunk_start = 0;

        if (app->diff_patch.layout_ready) {
            size_t low = 0;
            size_t high = app->diff_patch.hunk_count;

            while (low < high) {
                size_t middle = low + (high - low) / 2;
                const PgDiffHunk *hunk = &app->diff_patch.hunks[middle];
                long long end = hunk_base + hunk->sbs_offset + 1 +
                                (long long)hunk->sbs_rows;

                if (end <= app->diff_scroll) {
                    low = middle + 1;
                } else {
                    high = middle;
                }
            }
            hunk_start = low;
            display = hunk_start < app->diff_patch.hunk_count
                          ? hunk_base +
                                app->diff_patch.hunks[hunk_start].sbs_offset
                          : hunk_base + app->diff_patch.sbs_rows;
        }
        for (i = hunk_start; i < app->diff_patch.hunk_count && y < visible;
             i++) {
            const PgDiffHunk *hunk = &app->diff_patch.hunks[i];
            PgLexState old_state;
            PgLexState new_state;
            size_t idx;
            size_t end = hunk->first_line + hunk->line_count;
            long long hunk_rows = app->diff_patch.layout_ready
                                      ? (long long)hunk->sbs_rows
                                      : (long long)pg_diff_sbs_rows(
                                            &app->diff_patch, hunk);
            PgDiffLayout layout;
            int old_end = -1;
            int new_end = -1;

            if (display >= app->diff_scroll && y < visible) {
                draw_hunk_header(&app->theme, y++, pane_x, pane_w,
                                 hunk->header);
            }
            display++;
            if (display + hunk_rows <= app->diff_scroll) {
                display += hunk_rows;
                continue;
            }
            idx = hunk->first_line;
            if (app->diff_scroll > display) {
                pg_diff_sbs_state_for_row(&app->diff_patch, hunk,
                                          app->diff_scroll - display, &idx,
                                          &layout, &old_state, &new_state);
            } else {
                memset(&layout, 0, sizeof(layout));
                pg_highlight_init_state(&old_state);
                pg_highlight_init_state(&new_state);
            }
            for (; idx < end; idx++) {
                const PgDiffLine *line = &app->diff_patch.lines[idx];
                char kind = line->kind;
                size_t row = pg_diff_layout_step(&layout, kind);
                int screen_y = app->diff_top_offset +
                               (int)(display + (long long)row -
                                     app->diff_scroll);
                int in_view =
                    screen_y >= app->diff_top_offset && screen_y < visible;
                int bg = diff_bg_for_kind(kind);

                /* A later addition can still align with a visible deletion. */
                if (screen_y >= visible) {
                    long long limit = app->diff_scroll + visible -
                                      app->diff_top_offset;
                    if (display + (long long)layout.old_next >= limit &&
                        display + (long long)layout.new_next >= limit) {
                        break;
                    }
                    continue;
                }
                if (kind == PG_DIFF_LINE_MARKER) {
                    if (in_view && old_end >= pane_x) {
                        draw_search_segment(screen_y, old_end,
                                            pane_x + left_w - old_end,
                                            line->text, A_DIM,
                                            app->confirmed_query,
                                            current_match(app, 1, idx));
                    }
                    if (in_view && new_end >= right_x) {
                        draw_search_segment(screen_y, new_end,
                                            right_x + right_w - new_end,
                                            line->text, A_DIM,
                                            app->confirmed_query,
                                            current_match(app, 1, idx));
                    }
                    continue;
                }
                old_end = new_end = -1;
                /* A later paired line paints over the placeholder. */
                if (in_view && kind == '-' && row >= layout.new_next) {
                    draw_missing_side(&app->theme, screen_y, right_x, right_w);
                } else if (in_view && kind == '+' && row >= layout.old_next) {
                    draw_missing_side(&app->theme, screen_y, pane_x, left_w);
                }
                if (kind != PG_DIFF_LINE_ADD) {
                    PgLexState before = old_state;
                    lex_advance_discard(app, line->text, &old_state);
                    if (in_view) {
                        attr_t plain =
                            kind == '-' ? change_attr(&app->theme, 0) : 0;
                        if (kind == '-') {
                            fill_span(screen_y, pane_x, left_w,
                                      diff_bg_plain_attr(&app->theme, bg,
                                                         plain));
                        }
                        old_end = draw_sbs_side(app, screen_y, pane_x, left_w,
                                                line->old_no, num_width, kind,
                                                hunk, line, before, plain, bg);
                    }
                }
                if (kind != PG_DIFF_LINE_DELETE) {
                    PgLexState before = new_state;
                    lex_advance_discard(app, line->text, &new_state);
                    if (in_view) {
                        attr_t plain =
                            kind == '+' ? change_attr(&app->theme, 1) : 0;
                        if (kind == '+') {
                            fill_span(screen_y, right_x, right_w,
                                      diff_bg_plain_attr(&app->theme, bg,
                                                         plain));
                        }
                        new_end =
                            draw_sbs_side(app, screen_y, right_x, right_w,
                                          line->new_no, num_width, kind, hunk,
                                          line, before, plain, bg);
                    }
                }
                if (in_view) {
                    draw_segment(screen_y, pane_x + left_w, 1,
                                 "\xE2\x94\x82", (attr_t)A_DIM);
                }
            }
            display += hunk_rows;
            y = app->diff_top_offset + (int)(display - app->diff_scroll);
        }
    }
    if (app->diff_patch.binary && app->diff_patch.line_count == 0) {
        if (display >= app->diff_scroll && y < visible) {
            draw_segment(y, pane_x, pane_w, "Binary content is not shown.",
                         (attr_t)A_DIM);
            y++;
        }
        display++;
    }
    if (app->diff_patch.unsupported_combined) {
        if (display >= app->diff_scroll && y < visible) {
            draw_segment(y, pane_x, pane_w,
                         "Combined (merge) diff is not shown in this view.",
                         (attr_t)A_DIM);
            y++;
        }
        display++;
    }
    if (app->diff_patch.truncated_line) {
        if (display >= app->diff_scroll && y < visible) {
            draw_segment(y, pane_x, pane_w, "... (long lines truncated)",
                         (attr_t)A_DIM);
        }
    }
}

static void draw_count(const PgTheme *theme, int y, int end, long long value,
                       int added, attr_t base)
{
    char text[32];

    if (value > 0) {
        int len = snprintf(text, sizeof(text), "%c%lld", added ? '+' : '-', value);
        draw_segment(y, end - len, len, text,
                     base ? base : change_attr(theme, added));
    }
}

static void draw_counts(const App *app, int y, int width, int del_width,
                        long long adds, long long dels, attr_t base)
{
    draw_count(&app->theme, y, width - del_width, adds, 1, base);
    draw_count(&app->theme, y, width, dels, 0, base);
}

static void draw_file_name(int y, int x, int budget, const PgDiffFileEntry *file,
                           int grouped, attr_t base, const char *query, int current)
{
    const char *slash = strrchr(file->path, '/');
    const char *name = slash ? slash + 1 : file->path;
    const char *target = grouped ? name : file->path;
    const char *source = file->orig_path;
    int end = x + budget;

    /* Keep a matching directory or slash visible in grouped paths. */
    int path_match = query && *query && slash &&
                     pg_ascii_case_insensitive_contains(file->path, query) &&
                     (!pg_ascii_case_insensitive_contains(name, query) ||
                      strchr(query, '/'));
    if (path_match) {
        target = file->path;
    }
    if (source && grouped && slash && target == name) {
        size_t prefix = (size_t)(name - file->path);
        if (strncmp(source, file->path, prefix) == 0 &&
            !strchr(source + prefix, '/')) {
            source += prefix;
        }
    }
    if (source && pg_text_width(source) + 4 + pg_text_width(target) <=
                      (size_t)budget) {
        x = draw_search_segment(y, x, end - x, source, base | A_DIM, query, current);
        x = draw_segment(y, x, end - x, " -> ", base | A_DIM);
    }
    if (path_match) {
        draw_search_segment(y, x, end - x, target, base | A_BOLD, query, current);
        return;
    }
    if (target != name && pg_text_width(target) <= (size_t)(end - x)) {
        char *dir = strndup(target, (size_t)(name - target));
        if (dir) {
            x = draw_search_segment(y, x, end - x, dir, base | A_DIM, query, current);
            free(dir);
        }
    }
    draw_search_segment(y, x, end - x, name, base | A_BOLD, query, current);
}

#define DIFF_TREE_INDENT_STEP 2
#define DIFF_TREE_INDENT_MAX 8

static int diff_tree_indent(int depth)
{
    int limit = DIFF_TREE_INDENT_MAX / DIFF_TREE_INDENT_STEP;

    if (depth <= 0) {
        return 0;
    }
    if (depth >= limit) {
        return DIFF_TREE_INDENT_MAX;
    }
    return depth * DIFF_TREE_INDENT_STEP;
}

/* Draw the final path component within avail cells. When it exceeds the
 * budget, keep its tail after an ellipsis so siblings differing only at
 * the end remain distinguishable. */
static int draw_tree_final(int y, int x, int avail, const char *final,
                           size_t final_width, attr_t attr)
{
    if (avail <= 0) {
        return x;
    }
    if (final_width <= (size_t)avail || avail == 1) {
        return draw_segment(y, x, avail, final, attr);
    }
    {
        int end = x + avail;
        size_t tail_width = (size_t)avail - 1;
        size_t offset = final_width - tail_width;

        x = draw_segment(y, x, 1, "\xE2\x80\xA6", attr);
        if (x < end) {
            x = draw_segment_offset(y, x, end - x, final, attr, offset);
        }
        return x;
    }
}

/* Draw one header label within avail cells, eliding leading components
 * ("…/trailing/components") and preserving the final component's tail
 * when it alone exceeds the budget. */
static int draw_tree_label(int y, int x, int avail, const char *label,
                           size_t label_len, attr_t attr)
{
    char *copy;
    size_t width;

    if (avail <= 0 || label_len == 0) {
        return x;
    }
    copy = malloc(label_len + 1);
    if (!copy) {
        return x;
    }
    memcpy(copy, label, label_len);
    copy[label_len] = '\0';
    width = pg_text_width(copy);
    if (width <= (size_t)avail) {
        x = draw_segment(y, x, avail, copy, attr);
    } else {
        const char *last_slash = strrchr(copy, '/');
        const char *final = last_slash ? last_slash + 1 : copy;
        size_t final_width = pg_text_width(final);
        size_t final_off = (size_t)(final - copy);

        if (final_width + 2 <= (size_t)avail) {
            size_t best = final_off;
            size_t best_width = final_width;
            const char *start = final;

            /* Measure components right-to-left for the longest trailing
             * suffix that fits after the "…/" elision marker. */
            while (start > copy && start[-1] == '/') {
                char *slash = (char *)start - 1;
                const char *comp = slash;
                char saved;
                size_t comp_width;

                while (comp > copy && comp[-1] != '/') {
                    comp--;
                }
                saved = *slash;
                *slash = '\0';
                comp_width = pg_text_width(comp);
                *slash = saved;
                if (best_width + 1 + comp_width + 2 > (size_t)avail) {
                    break;
                }
                best_width += 1 + comp_width;
                best = (size_t)(comp - copy);
                start = comp;
            }
            while (pg_text_width(copy + best) + 2 > (size_t)avail) {
                const char *next = strchr(copy + best, '/');

                if (!next || next[1] == '\0') {
                    break;
                }
                best = (size_t)(next + 1 - copy);
            }
            if (pg_text_width(copy + best) + 2 <= (size_t)avail) {
                int label_end = x + avail;

                x = draw_segment(y, x, label_end - x, "\xE2\x80\xA6/", attr);
                if (x < label_end) {
                    x = draw_segment(y, x, label_end - x, copy + best, attr);
                }
            } else {
                x = draw_tree_final(y, x, avail, final, final_width, attr);
            }
        } else {
            /* Even the final component alone leaves no room beside the
             * elision marker: keep its tail visible instead. */
            x = draw_tree_final(y, x, avail, final, final_width, attr);
        }
    }
    free(copy);
    return x;
}

static void draw_diff_file_list(const App *app, int area_w)
{
    int visible = content_height();
    int y = app->diff_top_offset;
    int rows = visible - y - 1;
    int width = area_w;
    int add_width = app->diff_total_adds ? pg_diff_number_width(app->diff_total_adds) + 2 : 0;
    int del_width = app->diff_total_dels ? pg_diff_number_width(app->diff_total_dels) + 2 : 0;
    int counts = add_width + del_width;
    char header[48];
    int end;

    if (area_w <= 0 || y >= visible) {
        return;
    }
    if (area_w > 1 && scrollbar_metrics((long long)app->diff_row_count, rows,
                                        app->diff_file_scroll, NULL, NULL)) {
        width--;
    }
    snprintf(header, sizeof(header), "Files (%zu)", app->diff_meta.count);
    end = draw_segment(y, 0, width, header, app->diff_focus_file ? A_BOLD : A_DIM);
    if (end + counts <= width) {
        draw_counts(app, y, width, del_width, app->diff_total_adds,
                    app->diff_total_dels, 0);
    }
    y++;
    for (long long row = app->diff_file_scroll;
         row < (long long)app->diff_row_count && y < visible; row++, y++) {
        const PgDiffListRow *item = &app->diff_rows[row];
        int cursor = app->diff_focus_file && row == app->diff_cursor_row;
        int selected = !item->is_header && app->diff_has_selection &&
                       item->entry_index == app->diff_selected;
        attr_t base = 0;
        int x = 0;

        if (cursor || selected) {
            if (cursor) {
                base = app->theme.selection_custom
                           ? pair_attr(&app->theme, PG_PAIR_SELECTED) : A_REVERSE;
            } else if (app->theme.diff_accents) {
                base = pair_attr(&app->theme, PG_PAIR_HUNK);
            }
            if (base) {
                fill_span(y, 0, width, base);
            }
        }
        if (item->is_header) {
            int closed = diff_dir_is_collapsed(app, item->dir, item->dir_len);
            int indent = diff_tree_indent(item->depth);
            const char *label;
            size_t label_len;
            char suffix[48];
            int suffix_w;
            int remaining;

            if (item->dir_len == 0) {
                label = "Root";
                label_len = 4;
            } else {
                size_t off = item->label_off <= item->dir_len
                                 ? item->label_off : 0;

                label = item->dir + off;
                label_len = item->dir_len - off;
            }
            snprintf(suffix, sizeof(suffix), " (%zu)", item->group_count);
            suffix_w = (int)strlen(suffix);
            if (indent > 0 && width - indent - 1 - suffix_w < 1) {
                indent = 0;
            }
            x = draw_segment(y, indent, width - indent,
                             closed ? "▸" : "▾", base | A_BOLD);
            remaining = width - x;
            x = draw_tree_label(y, x, remaining - suffix_w, label, label_len,
                                base | A_BOLD);
            remaining = width - x;
            if (remaining > 0) {
                if (suffix_w <= remaining) {
                    x = draw_segment(y, x, remaining, suffix, base | A_BOLD);
                } else {
                    x = draw_segment_offset(y, x, remaining, suffix,
                                            base | A_BOLD,
                                            (size_t)(suffix_w - remaining));
                }
            }
            end = x;
            if (closed && end + counts <= width) {
                draw_counts(app, y, width, del_width, item->group_adds,
                            item->group_dels, base);
            }
            continue;
        }

        const PgDiffFileEntry *file = &app->diff_meta.files[item->entry_index];
        const char *slash = strrchr(file->path, '/');
        size_t name_width = pg_text_width(slash ? slash + 1 : file->path);
        char code[] = {file->code, 0};
        int suffix = file->binary_counts ? 7 : counts;
        int show = file->has_counts && (file->binary_counts ||
                   file->adds > 0 || file->dels > 0);

        x = diff_tree_indent(item->depth);
        if (width >= 3) {
            if (cursor || selected) {
                draw_segment(y, 0, 1, "▎", cursor
                    ? pair_attr(&app->theme, PG_PAIR_HASH) | A_BOLD : A_DIM);
            }
            x++;
        }
        x = draw_segment(y, x, width - x, code,
                         status_code_attr(&app->theme, file->code, 0) | A_BOLD);
        if (x >= width) {
            continue;
        }
        /* Drop the gap before truncating a basename by one cell. */
        if (name_width != (size_t)(width - x) && width - x > 1) {
            x++;
        }
        if (show && suffix <= width - x &&
            name_width <= (size_t)(width - x - suffix)) {
            if (file->binary_counts) {
                draw_segment(y, width - 6, 6, "binary",
                             base ? base : pair_attr(&app->theme, PG_PAIR_WARN));
            } else {
                draw_counts(app, y, width, del_width, file->adds, file->dels, base);
            }
        } else {
            suffix = 0;
        }
        draw_file_name(y, x, width - x - suffix, file, app->diff_show_headers,
                       base, app->confirmed_query, current_match(app, 0, item->entry_index));
    }
    draw_scrollbar_at(area_w - 1, app->diff_top_offset + 1, rows,
                      (long long)app->diff_row_count, rows, app->diff_file_scroll);
}

void draw_diff(const App *app)
{
    int sidebar_w;
    int diff_x;
    int diff_w;
    int tree_visible;
    int sbs;
    const char *detail;
    int area_w;
    int eff_diff_w;
    int patch_visible;

    if (!app->diff_loaded) {
        draw_segment(app->diff_top_offset, 0, COLS, "Could not load diff",
                     (attr_t)A_BOLD);
        return;
    }
    if (app->diff_meta.count == 0) {
        switch (app->diff_options.mode) {
        case PG_DIFF_STAGED:
        case PG_DIFF_STAGED_REVISION:
            detail = "There are no staged changes.";
            break;
        case PG_DIFF_REVISIONS:
            detail = "There are no differences for the selected revisions.";
            break;
        case PG_DIFF_PREVIEW:
            detail = "Nothing to preview.";
            break;
        default:
            detail = "There are no unstaged changes.";
            break;
        }
        draw_segment(app->diff_top_offset, 0, COLS, "No changes",
                     (attr_t)A_BOLD);
        if (content_height() > app->diff_top_offset + 1) {
            draw_segment(app->diff_top_offset + 1, 0, COLS, detail,
                         (attr_t)A_DIM);
        }
        if (content_height() > app->diff_top_offset + 2) {
            draw_segment(app->diff_top_offset + 2, 0, COLS,
                         "Press r to refresh, or q to quit.", (attr_t)A_DIM);
        }
        return;
    }
    diff_geometry(app, &sidebar_w, &diff_x, &diff_w, &tree_visible, &sbs);
    if (tree_visible) {
        area_w = diff_x < COLS ? sidebar_w - 1 : sidebar_w;
        if (area_w < 0) {
            area_w = 0;
        }
        draw_diff_file_list(app, area_w);
        if (diff_x < COLS && content_height() > app->diff_top_offset) {
            cchar_t divider;
            if (setcchar(&divider, L"│", A_DIM, 0, NULL) == OK) {
                mvwvline_set(stdscr, app->diff_top_offset, area_w, &divider,
                             content_height() - app->diff_top_offset);
            }
        }
    }
    if (diff_x >= COLS) {
        return;
    }
    patch_visible = content_height() - app->diff_top_offset;
    if (patch_visible < 0) {
        patch_visible = 0;
    }
    eff_diff_w = diff_w;
    if (diff_w > 1 &&
        scrollbar_metrics(app->diff_total_rows, patch_visible,
                          app->diff_scroll, NULL, NULL)) {
        eff_diff_w = diff_w - 1;
    }
    if (app->worker.job && app->diff_has_selection &&
        (!app->diff_patch_loaded || !diff_patch_matches_selection(app))) {
        char *loading = dup_printf(
            "Loading diff for %s...",
            app->diff_meta.files[app->diff_selected].path);
        draw_segment(app->diff_top_offset, diff_x, eff_diff_w, loading,
                     (attr_t)A_DIM);
        free(loading);
        return;
    }
    if (!app->diff_patch_loaded) {
        if (app->diff_patch_error && diff_patch_matches_selection(app)) {
            draw_segment(app->diff_top_offset, diff_x, eff_diff_w,
                         "Could not load diff", (attr_t)A_BOLD);
            if (content_height() > app->diff_top_offset + 1) {
                draw_segment(app->diff_top_offset + 1, diff_x, eff_diff_w,
                             app->diff_patch_error,
                             pair_attr(&app->theme, PG_PAIR_ERROR));
            }
        }
        return;
    }
    if (!diff_patch_matches_selection(app)) {
        return;
    }
    if (sbs && app->diff_patch.hunk_count > 0) {
        draw_diff_sbs(app, diff_x, eff_diff_w,
                      app->diff_top_offset + patch_visible);
    } else {
        draw_diff_unified(app, diff_x, eff_diff_w,
                          app->diff_top_offset + patch_visible);
    }
    draw_scrollbar_at(COLS - 1, app->diff_top_offset, patch_visible,
                      app->diff_total_rows, patch_visible, app->diff_scroll);
}
