#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include "app_internal.h"
#include "draw.h"
#include "log_graph.h"
#include "text_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static attr_t graph_style(const PgTheme *theme)
{
    return theme->selection_custom
               ? pair_attr(theme, PG_PAIR_GRAPH_LOG)
               : pair_attr(theme, PG_PAIR_GRAPH) | A_DIM;
}

/* Style for one graph glyph: palette hues follow the logical lane,
 * while the base and primary-lane bytes keep the muted look. Commit
 * dots are bold. */
static attr_t lane_attr(const PgTheme *theme, unsigned char lane)
{
    int hue = (lane & 0x7f) - 2;
    attr_t attr = hue >= 0 ? pg_graph_lane_attr(theme, hue) : 0;

    if (!attr) {
        attr = graph_style(theme);
    }
    if (lane & 0x80) {
        attr |= A_BOLD;
    }
    return attr;
}

static size_t utf8_glyph_len(const char *s)
{
    unsigned char b = (unsigned char)*s;

    if (b < 0x80) {
        return 1;
    }
    if ((b & 0xE0) == 0xC0) {
        return 2;
    }
    if ((b & 0xF0) == 0xE0) {
        return 3;
    }
    if ((b & 0xF8) == 0xF0) {
        return 4;
    }
    return 1;
}

/* Draw one graph row, splitting it into runs of one lane color. The
 * glyphs are single-cell, so the lane byte indexes glyphs directly. */
static int draw_graph_row(const PgTheme *theme, int y, int x, int max_width,
                          const char *graph, const unsigned char *lanes)
{
    /* One run of a single lane color. Translated rows are bounded by
     * PG_GRAPH_ROW_CELLS single-cell glyphs of at most three bytes. */
    char run[PG_GRAPH_ROW_CELLS * 3 + 1];
    size_t byte = 0;
    int cells = 0;

    if (!graph || !*graph) {
        return x;
    }
    if (!lanes) {
        return draw_segment(y, x, max_width, graph, graph_style(theme));
    }
    while (graph[byte] && cells < max_width) {
        unsigned char lane = lanes[cells];
        size_t run_start = byte;
        size_t run_bytes;
        int run_cells = 0;

        do {
            byte += utf8_glyph_len(graph + byte);
            cells++;
            run_cells++;
        } while (graph[byte] && cells < max_width &&
                 lanes[cells] == lane);
        run_bytes = byte - run_start;
        if (run_bytes >= sizeof(run)) {
            break; /* defensive: never draw a corrupted glyph */
        }
        memcpy(run, graph + run_start, run_bytes);
        run[run_bytes] = '\0';
        x = draw_segment(y, x, max_width - cells + run_cells, run,
                         lane_attr(theme, lane));
    }
    return x;
}

static int draw_commit_prefix(const PgTheme *theme, int y, int left, int right,
                              const char *graph, const unsigned char *lanes,
                              int selected, attr_t base)
{
    int x = left;

    if (selected && left > 0) {
        draw_segment(y, 0, 1, "▎", pair_attr(theme, PG_PAIR_HASH) | A_BOLD);
    }
    if (graph && *graph) {
        x = draw_graph_row(theme, y, x, right - x, graph, lanes);
        if (x < right) {
            x++;
        }
    }
    if (selected && x < right) {
        fill_span(y, x, right - x, base);
    }
    return x;
}

static void draw_commit_line1(const App *app, int y, const PgCommit *commit,
                              const char *graph, const unsigned char *lanes,
                              int selected, int left, int right)
{
    attr_t base = selected ? (app->theme.selection_custom
                                ? pair_attr(&app->theme, PG_PAIR_SELECTED)
                                : (attr_t)A_REVERSE)
                           : 0;
    size_t hash_width = pg_text_width(commit->short_hash);
    int remaining;
    int subject_budget;
    int x = draw_commit_prefix(&app->theme, y, left, right, graph, lanes,
                               selected, base);

    remaining = right - x;
    if (remaining <= 0) {
        return;
    }
    subject_budget = remaining - (int)hash_width - 2;
    /* Narrow layouts drop the outer padding. Keep a gap beside the
     * scrollbar if the subject still fits its eight-cell minimum. */
    if (left == 1 && right == COLS - 1 && subject_budget > 8) {
        right--;
        subject_budget--;
    }
    if (subject_budget >= 8) {
        draw_search_segment(y, x, subject_budget, commit->subject, base,
                            app->confirmed_query, selected);
        attr_t hash = pair_attr(&app->theme, PG_PAIR_HASH) | A_DIM;
        if (selected) {
            hash = app->theme.selection_custom
                       ? pair_attr(&app->theme, PG_PAIR_SELECTED_HASH) | A_BOLD
                       : base | pair_attr(&app->theme, PG_PAIR_HASH) | A_BOLD;
        } else if (app->theme.diff_light_theme) {
            hash = muted_light_attr(&app->theme);
        }
        draw_search_segment(y, right - (int)hash_width, (int)hash_width,
                            commit->short_hash, hash, app->confirmed_query, selected);
    } else {
        draw_search_segment(y, x, remaining, commit->subject, base,
                            app->confirmed_query, selected);
    }
}

static void draw_commit_line2(const App *app, int y, const PgCommit *commit,
                              const char *graph, const unsigned char *lanes,
                              int selected, int left, int right)
{
    attr_t base = selected ? (app->theme.selection_custom
                                ? pair_attr(&app->theme, PG_PAIR_SELECTED)
                                : (attr_t)A_REVERSE)
                           : 0;
    attr_t meta = selected ? (app->theme.selection_custom
                                  ? pair_attr(&app->theme, PG_PAIR_SELECTED_META)
                                  : base)
                           : (app->theme.selection_custom
                                  ? pair_attr(&app->theme, PG_PAIR_LOG_META)
                                  : A_NORMAL);
    char relative[64];
    char *continuation = graph && *graph ? pg_graph_continuation(graph)
                                         : NULL;
    int x = draw_commit_prefix(&app->theme, y, left, right, continuation,
                               lanes, selected, base);

    free(continuation);
    if (!graph || !*graph) {
        x += 2;
    }
    if (x >= right) {
        return;
    }
    x = draw_search_segment(y, x, right - x, commit->author, meta,
                            app->confirmed_query, selected);
    if (x >= right) {
        return;
    }
    x = draw_segment(y, x, right - x, " · ", meta);
    if (x >= right) {
        return;
    }
    pg_format_relative_time(commit->timestamp, (long long)time(NULL),
                            relative, sizeof(relative));
    x = draw_segment(y, x, right - x, relative, meta);
    if (x >= right) {
        return;
    }
    if (commit->decorations && commit->decorations[0] != '\0') {
        x = draw_segment(y, x, right - x, " · (", meta);
        if (x >= right) {
            return;
        }
        attr_t refs = selected && app->theme.selection_custom
                          ? pair_attr(&app->theme, PG_PAIR_SELECTED_HASH)
                          : base | pair_attr(&app->theme, PG_PAIR_HASH);
        x = draw_search_segment(y, x, right - x, commit->decorations,
                                refs | A_BOLD, app->confirmed_query, selected);
        if (x >= right) {
            return;
        }
        draw_segment(y, x, right - x, ")", meta);
    }
}

static void draw_day_header(const PgTheme *theme, int y, const PgCommit *commit,
                            int left, int right)
{
    char date[64];
    static const char *const weekdays[] = {
        "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"
    };
    const char *rel = NULL;
    struct tm commit_tm;
    struct tm now_tm;
    time_t commit_t = (time_t)commit->timestamp;
    time_t now_t = time(NULL);
    int x = left;
    attr_t accent = pair_attr(theme, PG_PAIR_HASH) | A_BOLD;

    pg_format_local_date(commit->timestamp, date, sizeof(date));
    if (localtime_r(&commit_t, &commit_tm) &&
        localtime_r(&now_t, &now_tm)) {
        if (commit_tm.tm_year == now_tm.tm_year &&
            commit_tm.tm_mon == now_tm.tm_mon &&
            commit_tm.tm_mday == now_tm.tm_mday) {
            rel = "Today";
        } else {
            struct tm rel_tm = now_tm;
            struct tm yesterday_tm;
            time_t yesterday_t;

            rel_tm.tm_hour = 12;
            rel_tm.tm_min = 0;
            rel_tm.tm_sec = 0;
            rel = weekdays[commit_tm.tm_wday];
            rel_tm.tm_isdst = -1;
            rel_tm.tm_mday--;
            yesterday_t = mktime(&rel_tm);
            if (yesterday_t != (time_t)-1 &&
                localtime_r(&yesterday_t, &yesterday_tm) &&
                commit_tm.tm_year == yesterday_tm.tm_year &&
                commit_tm.tm_mon == yesterday_tm.tm_mon &&
                commit_tm.tm_mday == yesterday_tm.tm_mday) {
                rel = "Yesterday";
            }
        }
    }
    if (rel && (int)(strlen(rel) + 3 + strlen(date)) <= right - x) {
        x = draw_segment(y, x, right - x, rel, accent);
        x = draw_segment(y, x, right - x, " · ", A_DIM);
        x = draw_segment(y, x, right - x, date, A_BOLD);
    } else {
        x = draw_segment(y, x, right - x, date, accent);
    }
    if (right - x >= 6) {
        cchar_t rule;

        if (setcchar(&rule, L"─", A_DIM, 0, NULL) == OK) {
            mvwhline_set(stdscr, y, x + 2, &rule, right - x - 2);
        }
    }
}

/* The log viewport must start blank every frame: rows repaint in
 * place at different depths and widths, so any cell left untouched
 * (shorter text, scrolled content, removed day headers) would keep
 * glyphs from earlier frames beside the graph. */
static void erase_log_viewport(int top, int visible, int right)
{
    int y;

    for (y = top; y < visible; y++) {
        if (right > 0) {
            fill_span(y, 0, right, 0);
        }
    }
}

void draw_log(const App *app)
{
    int visible = content_height();
    long long line = 0;
    int top = branch_rows();
    int rows = log_height();
    int y = top;
    size_t global = app->first_offset;
    size_t p;
    size_t r;
    const PgCommit *previous = NULL;
    int left;
    int right;
    int scrollbar_x = COLS;

    if (COLS > 1 &&
        scrollbar_metrics(app->log_total_rows, rows, app->scroll_line,
                          NULL, NULL)) {
        scrollbar_x = COLS - 1;
    }
    /* Drop padding before sacrificing the marker or subject text. */
    left = scrollbar_x >= 24 ? 2 : (scrollbar_x >= 9 ? 1 : 0);
    right = scrollbar_x - (left == 2);
    erase_log_viewport(top, visible, right);
    for (p = 0; p < app->page_count; p++) {
        for (r = 0; r < app->pages[p].row_count; r++) {
            PgLogRow *row = &app->pages[p].rows[r];
            if (!row->is_commit) {
                if (line >= app->scroll_line && y < visible) {
                    draw_graph_row(&app->theme, y, left, right - left,
                                   row->graph, row->graph_lanes);
                    y++;
                }
                line++;
                continue;
            }
            {
                const PgCommit *commit =
                    &app->pages[p].commits[row->commit_index];
                int selected = app->has_selection && global == app->selected;
                if (commit_starts_day_group(app, commit, previous)) {
                    if (line >= app->scroll_line && y < visible) {
                        draw_day_header(&app->theme, y, commit, left, right);
                        y++;
                    }
                    line++;
                }
                if (line >= app->scroll_line && y < visible) {
                    draw_commit_line1(app, y, commit, row->graph,
                                      row->graph_lanes, selected, left,
                                      right);
                    y++;
                }
                line++;
                if (line >= app->scroll_line && y < visible) {
                    draw_commit_line2(app, y, commit, row->graph,
                                      row->graph_lanes, selected, left,
                                      right);
                    y++;
                }
                line++;
                previous = commit;
                global++;
                if (y >= visible) {
                    draw_scrollbar_at(scrollbar_x, top, rows,
                                      app->log_total_rows, rows,
                                      app->scroll_line);
                    return;
                }
            }
        }
    }
    draw_scrollbar_at(scrollbar_x, top, rows, app->log_total_rows, rows,
                      app->scroll_line);
}
