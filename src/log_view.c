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

static void draw_commit_line1(const App *app, int y, const PgCommit *commit,
                              const char *graph, int selected, int right)
{
    int x = 0;
    attr_t base = selected ? (app->theme.selection_custom
                                ? pair_attr(&app->theme, PG_PAIR_SELECTED)
                                : (attr_t)A_REVERSE)
                           : 0;
    size_t hash_width = pg_text_width(commit->short_hash);
    int remaining;
    int subject_budget;

    {
        int graph_w =
            (graph && graph[0] != '\0') ? (int)pg_text_width(graph) + 1 : 0;
        attr_t graph_attr =
            app->theme.selection_custom
                ? pair_attr(&app->theme, PG_PAIR_GRAPH_LOG)
                : (pair_attr(&app->theme, PG_PAIR_GRAPH) | (attr_t)A_DIM);

        if (selected && graph_w < right) {
            /* Keep the graph gutter outside the selected band. */
            fill_span(y, graph_w, right - graph_w, base);
        }
        if (graph && graph[0] != '\0') {
            x = draw_segment(y, x, right - x, graph, graph_attr);
            if (x < right) {
                x = draw_segment(y, x, right - x, " ", graph_attr);
            }
        }
    }
    remaining = right - x;
    if (remaining <= 0) {
        return;
    }
    subject_budget = remaining - (int)hash_width - 2;
    if (subject_budget >= 8) {
        draw_segment(y, x, subject_budget, commit->subject, base);
        draw_segment(y, right - (int)hash_width, (int)hash_width,
                     commit->short_hash,
                     selected ? (app->theme.selection_custom
                                     ? (pair_attr(&app->theme, PG_PAIR_SELECTED_HASH) |
                                        (attr_t)A_BOLD)
                                     : (base | pair_attr(&app->theme, PG_PAIR_HASH) |
                                        (attr_t)A_BOLD))
                              : pair_attr(&app->theme, PG_PAIR_HASH));
    } else {
        draw_segment(y, x, remaining, commit->subject, base);
    }
}

static void draw_commit_line2(const App *app, int y, const PgCommit *commit,
                              const char *graph, int selected, int right)
{
    int x = 0;
    attr_t base = selected ? (app->theme.selection_custom
                                ? pair_attr(&app->theme, PG_PAIR_SELECTED)
                                : (attr_t)A_REVERSE)
                           : 0;
    attr_t meta = selected ? (app->theme.selection_custom
                                  ? pair_attr(&app->theme, PG_PAIR_SELECTED_META)
                                  : base)
                           : (attr_t)A_DIM;
    attr_t graph_attr =
        app->theme.selection_custom
            ? pair_attr(&app->theme, PG_PAIR_GRAPH_LOG)
            : (pair_attr(&app->theme, PG_PAIR_GRAPH) | (attr_t)A_DIM);
    char relative[64];

    {
        int graph_w =
            (graph && graph[0] != '\0') ? (int)pg_text_width(graph) + 1 : 0;

        if (selected && graph_w < right) {
            fill_span(y, graph_w, right - graph_w, base);
        }
    }
    if (graph && graph[0] != '\0') {
        char *continuation = graph_continuation(graph);
        x = draw_segment(y, x, right - x, continuation, graph_attr);
        free(continuation);
        if (x < right) {
            x = draw_segment(y, x, right - x, " ", graph_attr);
        }
    } else {
        x = draw_segment(y, x, right - x, "  ", meta);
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

static void draw_day_header(int y, const PgCommit *commit, int right)
{
    char date[64];
    char text[96];
    const char *rel = NULL;
    struct tm commit_tm;
    struct tm now_tm;
    time_t commit_t = (time_t)commit->timestamp;
    time_t now_t = time(NULL);
    int x;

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
    if (rel) {
        snprintf(text, sizeof(text), "%s · %s", rel, date);
    } else {
        snprintf(text, sizeof(text), "%s", date);
    }
    x = draw_segment(y, 0, right, text, (attr_t)A_DIM);
    if (x + 2 < right) {
        int rx = x + 2;

        while (rx < right) {
            char rule[64 * 3 + 1];
            int chunk = right - rx;
            int i;

            if (chunk > 64) {
                chunk = 64;
            }
            for (i = 0; i < chunk; i++) {
                memcpy(rule + 3 * i, "\xE2\x94\x80", 3);
            }
            rule[3 * chunk] = '\0';
            rx = draw_segment(y, rx, chunk, rule, (attr_t)A_DIM);
        }
    }
}

void draw_log(const App *app)
{
    int visible = content_height();
    long long line = 0;
    int y = 0;
    size_t global = app->first_offset;
    size_t p;
    size_t r;
    const PgCommit *previous = NULL;
    int right;

    right = COLS;
    if (COLS > 1 &&
        scrollbar_metrics(app->log_total_rows, visible, app->scroll_line,
                          NULL, NULL)) {
        right = COLS - 1;
    }
    for (p = 0; p < app->page_count; p++) {
        for (r = 0; r < app->pages[p].row_count; r++) {
            PgLogRow *row = &app->pages[p].rows[r];
            if (!row->is_commit) {
                if (line >= app->scroll_line && y < visible) {
                    draw_segment(y, 0, right, row->graph,
                                 app->theme.selection_custom
                                     ? pair_attr(&app->theme, PG_PAIR_GRAPH_LOG)
                                     : (pair_attr(&app->theme, PG_PAIR_GRAPH) |
                                        (attr_t)A_DIM));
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
                        draw_day_header(y, commit, right);
                        y++;
                    }
                    line++;
                }
                if (line >= app->scroll_line && y < visible) {
                    draw_commit_line1(app, y, commit, row->graph, selected,
                                      right);
                    y++;
                }
                line++;
                if (line >= app->scroll_line && y < visible) {
                    draw_commit_line2(app, y, commit, row->graph, selected,
                                      right);
                    y++;
                }
                line++;
                previous = commit;
                global++;
                if (y >= visible) {
                    draw_scrollbar_at(right, 0, visible,
                                      app->log_total_rows, visible,
                                      app->scroll_line);
                    return;
                }
            }
        }
    }
    draw_scrollbar_at(right, 0, visible, app->log_total_rows, visible,
                      app->scroll_line);
}
