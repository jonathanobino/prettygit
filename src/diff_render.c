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

/* Draw one line's text with syntax tokens over plain segments. `text` is
 * the full stored line; drawing is clipped to `budget` cells. */
static int draw_highlighted_text(const App *app, int y, int x, int budget,
                                 const char *text, PgLexState *state_before,
                                 attr_t plain_attr, int bg)
{
    char *clipped = pg_text_clip_offset(
        text, diff_line_hscroll_offset(app, text, budget),
        budget > 0 ? (size_t)budget : 0);
    PgToken tokens[PG_HIGHLIGHT_MAX_TOKENS_PER_LINE];
    PgLexState state_copy = *state_before;
    size_t token_count;
    size_t cursor = 0;
    size_t i;
    int cur_x = x;

    if (!clipped) {
        return x;
    }
    token_count = pg_highlight_line(clipped, app->diff_lang, &state_copy,
                                    tokens, PG_HIGHLIGHT_MAX_TOKENS_PER_LINE);
    for (i = 0; i < token_count; i++) {
        if (tokens[i].start > cursor) {
            char *segment = strndup(clipped + cursor,
                                          tokens[i].start - cursor);
            if (segment) {
                cur_x = draw_segment(y, cur_x, budget - (cur_x - x), segment,
                                     plain_attr);
                free(segment);
            }
        }
        if (tokens[i].end > tokens[i].start) {
            char *segment = strndup(clipped + tokens[i].start,
                                          tokens[i].end - tokens[i].start);
            if (segment) {
                cur_x = draw_segment(
                    y, cur_x, budget - (cur_x - x), segment,
                    syntax_token_attr(&app->theme, tokens[i].kind, plain_attr, bg));
                free(segment);
            }
        }
        cursor = tokens[i].end;
    }
    if (cursor < strlen(clipped)) {
        cur_x = draw_segment(y, cur_x, budget - (cur_x - x), clipped + cursor,
                             plain_attr);
    }
    free(clipped);
    return cur_x;
}

static int number_width(long long value)
{
    long long v = value;
    int width = 1;

    if (v < 0) {
        v = -v;
        width++;
    }
    while (v >= 10) {
        v /= 10;
        width++;
    }
    return width;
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

static int diff_highlight_active(const App *app)
{
    return app->diff_highlight && app->diff_lang != PG_LANG_PLAIN &&
           app->diff_patch_loaded;
}

static void draw_diff_unified(const App *app, int pane_x, int pane_w, int visible)
{
    long long display = 0;
    int y = app->diff_top_offset;
    size_t i;
    int old_width = 1;
    int new_width = 1;

    if (!app->diff_patch_loaded) {
        return;
    }
    for (i = 0; i < app->diff_patch.hunk_count; i++) {
        const PgDiffHunk *hunk = &app->diff_patch.hunks[i];
        long long old_end = hunk->old_start + hunk->old_count;
        long long new_end = hunk->new_start + hunk->new_count;
        int ow = number_width(old_end > 0 ? old_end : 1);
        int nw = number_width(new_end > 0 ? new_end : 1);
        if (ow > old_width) {
            old_width = ow;
        }
        if (nw > new_width) {
            new_width = nw;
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
    if (app->diff_patch.hunk_count == 0 && app->diff_patch.line_count > 0) {
        /* Untracked preview: lines without hunks, drawn as context. */
        PgLexState preview_state;
        if (new_width < number_width(
                            app->diff_patch
                                .lines[app->diff_patch.line_count - 1]
                                .new_no)) {
            new_width = number_width(
                app->diff_patch.lines[app->diff_patch.line_count - 1].new_no);
        }
        pg_highlight_init_state(&preview_state);
        for (i = 0; i < app->diff_patch.line_count && y < visible; i++) {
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
                x = draw_segment(y, x, pane_w - (x - pane_x), new_field, 0);
                x = draw_segment(y, x, pane_w - (x - pane_x), "  ", 0);
                if (diff_highlight_active(app)) {
                    draw_highlighted_text(app, y, x, text_budget, line->text,
                                          &before, 0, PG_DIFF_BG_NORMAL);
                } else {
                    draw_segment_offset(
                        y, x, text_budget, line->text, 0,
                        diff_line_hscroll_offset(app, line->text,
                                                 text_budget));
                }
                y++;
            }
            display++;
        }
    }
    for (i = 0; i < app->diff_patch.hunk_count && y < visible; i++) {
        const PgDiffHunk *hunk = &app->diff_patch.hunks[i];
        PgLexState state;
        size_t j;
        long long hunk_end_display =
            display + 1 + (long long)hunk->line_count;

        if (display >= app->diff_scroll && y < visible) {
            draw_segment(y, pane_x, pane_w, hunk->header, (attr_t)A_DIM);
            y++;
        }
        display++;
        pg_highlight_init_state(&state);
        if (hunk_end_display <= app->diff_scroll) {
            display += (long long)hunk->line_count;
            continue;
        }
        for (j = 0; j < hunk->line_count && y < visible; j++) {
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
                    plain = pair_attr(&app->theme, PG_PAIR_ADD);
                } else if (line->kind == '-') {
                    plain = pair_attr(&app->theme, PG_PAIR_ERROR);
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
                    snprintf(old_field, sizeof(old_field), "%*lld", old_width,
                             line->old_no);
                } else {
                    memset(old_field, ' ', (size_t)old_width);
                    old_field[old_width] = '\0';
                }
                if (line->new_no > 0) {
                    snprintf(new_field, sizeof(new_field), "%*lld", new_width,
                             line->new_no);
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
                x = draw_segment(y, x, pane_w - (x - pane_x), old_field,
                                 plain);
                x = draw_segment(y, x, pane_w - (x - pane_x), " ", plain);
                x = draw_segment(y, x, pane_w - (x - pane_x), new_field,
                                 plain);
                x = draw_segment(y, x, pane_w - (x - pane_x), " ", plain);
                x = draw_segment(y, x, pane_w - (x - pane_x), sign_text,
                                 plain);
                if (diff_highlight_active(app) &&
                    line->kind != PG_DIFF_LINE_MARKER) {
                    draw_highlighted_text(app, y, x, text_budget, line->text,
                                          &before, text_plain, bg);
                } else {
                    draw_segment_offset(
                        y, x, text_budget, line->text, text_plain,
                        diff_line_hscroll_offset(app, line->text,
                                                 text_budget));
                }
                y++;
            }
            display++;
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
                         const PgDiffLine *line, PgLexState *state_before,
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
    cur_x = draw_segment(y, cur_x, width - (cur_x - x), field, plain);
    cur_x = draw_segment(y, cur_x, width - (cur_x - x), " ", plain);
    cur_x = draw_segment(y, cur_x, width - (cur_x - x), sign_text, plain);
    {
        attr_t text_plain = diff_bg_plain_attr(&app->theme, bg, plain);
        if (state_before && diff_highlight_active(app) &&
            line->kind != PG_DIFF_LINE_MARKER) {
            cur_x = draw_highlighted_text(app, y, cur_x, text_budget,
                                          line->text, state_before,
                                          text_plain, bg);
        } else {
            cur_x = draw_segment_offset(
                y, cur_x, text_budget, line->text, text_plain,
                diff_line_hscroll_offset(app, line->text, text_budget));
        }
    }
    return cur_x;
}

static void draw_diff_sbs(const App *app, int pane_x, int pane_w, int visible)
{
    long long display = 0;
    int y = app->diff_top_offset;
    size_t i;
    int left_w;
    int right_x;
    int right_w;
    int old_width = 1;
    int new_width = 1;

    if (!app->diff_patch_loaded || pane_w < 2) {
        return;
    }
    left_w = (pane_w - 1) / 2;
    right_x = pane_x + left_w + 1;
    right_w = pane_w - left_w - 1;
    for (i = 0; i < app->diff_patch.hunk_count; i++) {
        const PgDiffHunk *hunk = &app->diff_patch.hunks[i];
        int ow = number_width(hunk->old_start + hunk->old_count);
        int nw = number_width(hunk->new_start + hunk->new_count);
        if (ow > old_width) {
            old_width = ow;
        }
        if (nw > new_width) {
            new_width = nw;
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
    for (i = 0; i < app->diff_patch.hunk_count && y < visible; i++) {
        const PgDiffHunk *hunk = &app->diff_patch.hunks[i];
        PgLexState old_state;
        PgLexState new_state;
        size_t idx = hunk->first_line;
        size_t end = hunk->first_line + hunk->line_count;
        long long hunk_rows = (long long)pg_diff_sbs_rows(&app->diff_patch, hunk);
        PgDiffLayout layout = {0};
        int old_end = -1;
        int new_end = -1;

        pg_highlight_init_state(&old_state);
        pg_highlight_init_state(&new_state);
        if (display >= app->diff_scroll && y < visible) {
            draw_segment(y++, pane_x, pane_w, hunk->header, (attr_t)A_DIM);
        }
        display++;
        if (display + hunk_rows <= app->diff_scroll) {
            display += hunk_rows;
            continue;
        }
        for (; idx < end; idx++) {
            const PgDiffLine *line = &app->diff_patch.lines[idx];
            char kind = line->kind;
            size_t row = pg_diff_layout_step(&layout, kind);
            int screen_y = app->diff_top_offset +
                           (int)(display + (long long)row - app->diff_scroll);
            int in_view = screen_y >= app->diff_top_offset && screen_y < visible;
            int bg = diff_bg_for_kind(kind);

            /* A later addition can still align with a visible deletion. */
            if (screen_y >= visible) {
                long long limit = app->diff_scroll + visible - app->diff_top_offset;
                if (display + (long long)layout.old_next >= limit &&
                    display + (long long)layout.new_next >= limit) {
                    break;
                }
                continue;
            }
            if (kind == PG_DIFF_LINE_MARKER) {
                if (in_view && old_end >= pane_x) {
                    draw_segment(screen_y, old_end, pane_x + left_w - old_end,
                                 line->text, (attr_t)A_DIM);
                }
                if (in_view && new_end >= right_x) {
                    draw_segment(screen_y, new_end, right_x + right_w - new_end,
                                 line->text, (attr_t)A_DIM);
                }
                continue;
            }
            old_end = new_end = -1;
            if (kind != PG_DIFF_LINE_ADD) {
                PgLexState before = old_state;
                lex_advance_discard(app, line->text, &old_state);
                if (in_view) {
                    attr_t plain = kind == '-' ? pair_attr(&app->theme, PG_PAIR_ERROR) : 0;
                    if (kind == '-') {
                        fill_span(screen_y, pane_x, left_w,
                                  diff_bg_plain_attr(&app->theme, bg, plain));
                    }
                    old_end = draw_sbs_side(app, screen_y, pane_x, left_w,
                                            line->old_no, old_width, kind,
                                            line, &before, plain, bg);
                }
            }
            if (kind != PG_DIFF_LINE_DELETE) {
                PgLexState before = new_state;
                lex_advance_discard(app, line->text, &new_state);
                if (in_view) {
                    attr_t plain = kind == '+' ? pair_attr(&app->theme, PG_PAIR_ADD) : 0;
                    if (kind == '+') {
                        fill_span(screen_y, right_x, right_w,
                                  diff_bg_plain_attr(&app->theme, bg, plain));
                    }
                    new_end = draw_sbs_side(app, screen_y, right_x, right_w,
                                            line->new_no, new_width, kind,
                                            line, &before, plain, bg);
                }
            }
            if (in_view) {
                draw_segment(screen_y, pane_x + left_w, 1, "\xE2\x94\x82",
                             (attr_t)A_DIM);
            }
        }
        display += hunk_rows;
        y = app->diff_top_offset + (int)(display - app->diff_scroll);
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

static void draw_diff_file_list(const App *app, int area_w)
{
    int visible = content_height();
    int y = app->diff_top_offset;
    long long row;
    char *header;
    int adds_digits = 1;
    int dels_digits = 1;
    int rows_visible;
    int eff_w;
    int drop_counts = 0;

    if (area_w <= 0 || visible <= 0) {
        return;
    }
    rows_visible = visible - app->diff_top_offset - 1;
    if (rows_visible < 0) {
        rows_visible = 0;
    }
    eff_w = area_w;
    if (area_w > 1 &&
        scrollbar_metrics((long long)(app->diff_row_count > 0
                                          ? app->diff_row_count
                                          : app->diff_meta.count),
                          rows_visible, app->diff_file_scroll, NULL,
                          NULL)) {
        eff_w = area_w - 1;
    }
    header = dup_printf("Files (%zu)", app->diff_meta.count);
    {
        int header_x = draw_segment(
            y, 0, eff_w, header ? header : "Files",
            app->diff_focus_file ? (attr_t)A_BOLD : (attr_t)A_DIM);
        long long total_adds = 0;
        long long total_dels = 0;
        int has_totals = 0;
        size_t entry_i;
        size_t max_basename_w = 0;

        for (entry_i = 0; entry_i < app->diff_meta.count; entry_i++) {
            const PgDiffFileEntry *entry = &app->diff_meta.files[entry_i];
            const char *slash = strrchr(entry->path, '/');
            size_t basename_w =
                pg_text_width(slash ? slash + 1 : entry->path);

            if (basename_w > max_basename_w) {
                max_basename_w = basename_w;
            }
            if (entry->has_counts && !entry->binary_counts) {
                int aw = number_width(entry->adds);
                int dw = number_width(entry->dels);
                total_adds += entry->adds;
                total_dels += entry->dels;
                has_totals = 1;
                if (aw > adds_digits) {
                    adds_digits = aw;
                }
                if (dw > dels_digits) {
                    dels_digits = dw;
                }
            }
        }
        {
            long long budget_with_counts = (long long)eff_w - 2 -
                                           (adds_digits + dels_digits + 5);

            if (budget_with_counts < 0 ||
                max_basename_w > (size_t)budget_with_counts) {
                drop_counts = 1;
            }
        }
        if (has_totals && header_x < eff_w) {
            char adds_text[32];
            char dels_text[32];
            int total_w;
            int start_x;
            snprintf(adds_text, sizeof(adds_text), " +%lld", total_adds);
            snprintf(dels_text, sizeof(dels_text), " -%lld", total_dels);
            total_w = (int)pg_text_width(adds_text) +
                      (int)pg_text_width(dels_text);
            start_x = eff_w - total_w;
            if (start_x < header_x + 1) {
                start_x = header_x;
            }
            header_x = draw_segment(
                y, start_x, eff_w - start_x, adds_text,
                pair_attr(&app->theme, PG_PAIR_ADD) |
                    (app->diff_focus_file ? (attr_t)A_BOLD
                                          : (attr_t)A_DIM));
            if (header_x < eff_w) {
                draw_segment(y, header_x, eff_w - header_x, dels_text,
                             pair_attr(&app->theme, PG_PAIR_ERROR) |
                                 (app->diff_focus_file ? (attr_t)A_BOLD
                                                       : (attr_t)A_DIM));
            }
        }
    }
    free(header);
    y++;
    for (row = app->diff_file_scroll;
         row < (long long)app->diff_row_count && y < visible; row++) {
        const PgDiffListRow *lrow = &app->diff_rows[row];
        const PgDiffFileEntry *entry;
        int selected;

        if (lrow->is_header) {
            int collapsed =
                diff_dir_is_collapsed(app, lrow->dir, lrow->dir_len);
            char *dir_text =
                lrow->dir_len ? strndup(lrow->dir, lrow->dir_len)
                              : strdup(".");
            char *gheader = dup_printf(
                "%s %s (%zu)", collapsed ? "\xE2\x96\xB8" : "\xE2\x96\xBE",
                dir_text ? dir_text : "?", lrow->group_count);

            {
                int hind = 0;
                size_t hi;
                int hx = 0;

                for (hi = 0; hi < lrow->dir_len; hi++) {
                    if (lrow->dir[hi] == '/') {
                        hind++;
                    }
                }
                if (hind > 8) {
                    hind = 8;
                }
                for (hi = 0; hi < (size_t)hind; hi++) {
                    hx = draw_segment(y, hx, eff_w - hx, " ", 0);
                }
                draw_segment(y, hx, eff_w - hx, gheader ? gheader : "?",
                             app->diff_focus_file &&
                                     row == app->diff_cursor_row
                                 ? (attr_t)(A_BOLD | A_UNDERLINE)
                                 : (attr_t)A_BOLD);
            }
            free(dir_text);
            free(gheader);
            y++;
            continue;
        }
        entry = &app->diff_meta.files[lrow->entry_index];
        selected = app->diff_has_selection &&
                   lrow->entry_index == app->diff_selected;
        /* The keyboard cursor (header or entry) is underlined whenever
         * the file pane has focus; the patch-selected entry keeps a
         * reversed basename when the cursor is on a header. */
        int cursor = app->diff_focus_file && row == app->diff_cursor_row;
        attr_t base = cursor ? (attr_t)A_UNDERLINE : 0;
        int x = 0;
        char code_text[2];
        char adds_text[32] = "";
        char dels_text[32] = "";
        int suffix_w = 0;
        int show_counts = entry->has_counts && !drop_counts;
        int path_budget;

        {
            /* One space of indent per path level below the header. */
            int indent = 0;
            const char *p;

            for (p = entry->path; *p; p++) {
                if (*p == '/') {
                    indent++;
                }
            }
            if (indent > 8) {
                indent = 8;
            }
            while (indent-- > 0) {
                x = draw_segment(y, x, eff_w - x, " ", base);
            }
        }
        code_text[0] = entry->code;
        code_text[1] = '\0';
        {
            /* Status letter chips share the diff line tints for A/D. */
            attr_t code_attr;
            if (cursor) {
                code_attr = status_code_attr(&app->theme, entry->code, 0) |
                            (attr_t)A_UNDERLINE;
            } else if (entry->code == 'A') {
                code_attr = diff_bg_plain_attr(
                    &app->theme, PG_DIFF_BG_ADD, pair_attr(&app->theme, PG_PAIR_ADD));
            } else if (entry->code == 'D' || entry->code == 'U') {
                code_attr = diff_bg_plain_attr(
                    &app->theme, PG_DIFF_BG_DELETE, pair_attr(&app->theme, PG_PAIR_ERROR));
            } else {
                code_attr = status_code_attr(&app->theme, entry->code, 0);
            }
            x = draw_segment(y, x, eff_w - x, code_text, code_attr);
        }
        x = draw_segment(y, x, eff_w - x, " ", base);
        if (entry->binary_counts) {
            suffix_w = (int)pg_text_width(" binary");
        } else if (show_counts) {
            /* Fixed-width fields so the numbers form aligned columns. */
            snprintf(adds_text, sizeof(adds_text), " +%*lld", adds_digits,
                     entry->adds);
            snprintf(dels_text, sizeof(dels_text), " -%*lld", dels_digits,
                     entry->dels);
            suffix_w = adds_digits + dels_digits + 4;
        }
        path_budget = eff_w - x - (show_counts ? suffix_w + 1 : 0);
        if (path_budget < 1) {
            path_budget = eff_w - x;
            show_counts = 0;
        }
        if (path_budget > 0) {
            /* Two-tone path: directory part dim, basename emphasized. */
            int path_end = x + path_budget;
            attr_t name_attr;
            if (cursor) {
                name_attr = (attr_t)(A_BOLD | A_UNDERLINE);
            } else if (selected && !app->diff_focus_file) {
                name_attr = (attr_t)(A_BOLD | A_UNDERLINE);
            } else {
                name_attr = (attr_t)A_BOLD;
            }
            long long full_w =
                entry->orig_path
                    ? (long long)pg_text_width(entry->orig_path) + 4 +
                          (long long)pg_text_width(entry->path)
                    : (long long)pg_text_width(entry->path);

            if (full_w > (long long)path_budget) {
                /* Narrow pane: prioritize the target basename over the
                 * directory and any rename origin. */
                const char *slash = strrchr(entry->path, '/');

                x = draw_segment(y, x, path_budget,
                                 slash ? slash + 1 : entry->path, name_attr);
            } else if (entry->orig_path) {
                x = draw_segment(y, x, path_end - x, entry->orig_path,
                                 base | (attr_t)A_DIM);
                if (x < path_end) {
                    x = draw_segment(y, x, path_end - x, " -> ",
                                     base | (attr_t)A_DIM);
                }
                if (x < path_end) {
                    x = draw_segment(y, x, path_end - x, entry->path,
                                     name_attr);
                }
            } else {
                const char *slash = strrchr(entry->path, '/');
                if (slash) {
                    char *dir = strndup(
                        entry->path, (size_t)(slash + 1 - entry->path));
                    if (dir) {
                        x = draw_segment(y, x, path_end - x, dir,
                                         base | (attr_t)A_DIM);
                        free(dir);
                    }
                    if (x < path_end) {
                        x = draw_segment(y, x, path_end - x, slash + 1,
                                         name_attr);
                    }
                } else {
                    x = draw_segment(y, x, path_end - x, entry->path,
                                     name_attr);
                }
            }
        }
        if (show_counts && x < eff_w) {
            int counts_x = eff_w - suffix_w;
            if (counts_x < x) {
                counts_x = x;
            }
            if (entry->binary_counts) {
                draw_segment(y, counts_x, eff_w - counts_x, " binary",
                             base | pair_attr(&app->theme, PG_PAIR_WARN));
            } else {
                /* Counts are foreground-only semantic colours (no
                 * tinted backgrounds); the cursor row underlines them. */
                attr_t adds_attr =
                    pair_attr(&app->theme, PG_PAIR_ADD) |
                    (cursor ? (attr_t)A_UNDERLINE : 0);
                attr_t dels_attr =
                    pair_attr(&app->theme, PG_PAIR_ERROR) |
                    (cursor ? (attr_t)A_UNDERLINE : 0);
                x = draw_segment(y, counts_x, eff_w - counts_x, adds_text,
                                 adds_attr);
                if (x < eff_w) {
                    draw_segment(y, x, eff_w - x, dels_text, dels_attr);
                }
            }
        }
        y++;
    }
    draw_scrollbar_at(area_w - 1, app->diff_top_offset + 1, rows_visible,
                      (long long)(app->diff_row_count > 0
                                      ? app->diff_row_count
                                      : app->diff_meta.count),
                      rows_visible, app->diff_file_scroll);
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
        if (app->diff_focus_file && diff_x < COLS) {
            /* selection already shown reversed in the file list */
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
        (!app->diff_patch_loaded || !app->diff_patch_path ||
         strcmp(app->diff_patch_path,
                app->diff_meta.files[app->diff_selected].path) != 0)) {
        char *loading = dup_printf(
            "Loading diff for %s...",
            app->diff_meta.files[app->diff_selected].path);
        draw_segment(app->diff_top_offset, diff_x, eff_diff_w, loading,
                     (attr_t)A_DIM);
        free(loading);
        return;
    }
    if (!app->diff_patch_loaded && app->diff_patch_error) {
        draw_segment(app->diff_top_offset, diff_x, eff_diff_w,
                     "Could not load diff", (attr_t)A_BOLD);
        if (content_height() > app->diff_top_offset + 1) {
            draw_segment(app->diff_top_offset + 1, diff_x, eff_diff_w,
                         app->diff_patch_error,
                         pair_attr(&app->theme, PG_PAIR_ERROR));
        }
        return;
    }
    if (!app->diff_patch_loaded) {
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
