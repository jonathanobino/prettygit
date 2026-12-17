#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include "app_internal.h"
#include "draw.h"
#include "text_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Graph prefix for a commit's second line: '*' becomes '|', transient
 * edge characters become spaces, verticals are preserved. */
static char *graph_continuation(const char *graph)
{
    char *copy;
    size_t i;

    if (!graph) {
        graph = "";
    }
    copy = strdup(graph);
    if (!copy) {
        return NULL;
    }
    for (i = 0; copy[i] != '\0'; i++) {
        if (copy[i] == '*') {
            copy[i] = '|';
        } else if (copy[i] == '\\' || copy[i] == '/' || copy[i] == '_' ||
                   copy[i] == '-') {
            copy[i] = ' ';
        }
    }
    return copy;
}

static attr_t graph_style(const PgTheme *theme)
{
    return theme->selection_custom
               ? pair_attr(theme, PG_PAIR_GRAPH_LOG)
               : pair_attr(theme, PG_PAIR_GRAPH) | A_DIM;
}

static int draw_commit_prefix(const PgTheme *theme, int y, int left, int right,
                              const char *graph, int selected, attr_t base)
{
    int x = left;

    if (selected && left > 0) {
        draw_segment(y, 0, 1, "▎", pair_attr(theme, PG_PAIR_HASH) | A_BOLD);
    }
    if (graph && *graph) {
        x = draw_segment(y, x, right - x, graph, graph_style(theme));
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
                              const char *graph, int selected, int left, int right)
{
    attr_t base = selected ? (app->theme.selection_custom
                                ? pair_attr(&app->theme, PG_PAIR_SELECTED)
                                : (attr_t)A_REVERSE)
                           : 0;
    size_t hash_width = pg_text_width(commit->short_hash);
    int remaining;
    int subject_budget;
    int x = draw_commit_prefix(&app->theme, y, left, right, graph, selected, base);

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
        draw_segment(y, x, subject_budget, commit->subject, base);
        draw_segment(y, right - (int)hash_width, (int)hash_width,
                     commit->short_hash,
                     selected ? (app->theme.selection_custom
                                     ? (pair_attr(&app->theme, PG_PAIR_SELECTED_HASH) |
                                        (attr_t)A_BOLD)
                                     : (base | pair_attr(&app->theme, PG_PAIR_HASH) |
                                        (attr_t)A_BOLD))
                              : (app->theme.diff_light_theme
                                     ? muted_light_attr(&app->theme)
                                     : pair_attr(&app->theme, PG_PAIR_HASH) | A_DIM));
    } else {
        draw_segment(y, x, remaining, commit->subject, base);
    }
}

static void draw_commit_line2(const App *app, int y, const PgCommit *commit,
                              const char *graph, int selected, int left, int right)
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
    char *continuation = graph && *graph ? graph_continuation(graph) : NULL;
    int x = draw_commit_prefix(&app->theme, y, left, right, continuation,
                               selected, base);

    free(continuation);
    if (!graph || !*graph) {
        x += 2;
    }
    if (x >= right) {
        return;
    }
    x = draw_segment(y, x, right - x, commit->author, meta);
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
        x = draw_segment(y, x, right - x, commit->decorations,
                         selected ? (app->theme.selection_custom
                                         ? (pair_attr(&app->theme,
                                                    PG_PAIR_SELECTED_HASH) |
                                            (attr_t)A_BOLD)
                                         : (base |
                                            pair_attr(&app->theme, PG_PAIR_HASH) |
                                            (attr_t)A_BOLD))
                                  : (pair_attr(&app->theme, PG_PAIR_HASH) |
                                     (attr_t)A_BOLD));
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
    for (p = 0; p < app->page_count; p++) {
        for (r = 0; r < app->pages[p].row_count; r++) {
            PgLogRow *row = &app->pages[p].rows[r];
            if (!row->is_commit) {
                if (line >= app->scroll_line && y < visible) {
                    draw_segment(y, left, right - left, row->graph,
                                 graph_style(&app->theme));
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
                    draw_commit_line1(app, y, commit, row->graph, selected,
                                      left, right);
                    y++;
                }
                line++;
                if (line >= app->scroll_line && y < visible) {
                    draw_commit_line2(app, y, commit, row->graph, selected,
                                      left, right);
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
