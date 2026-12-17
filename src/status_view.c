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

void draw_status(const App *app)
{
    int visible = content_height();
    int top = status_top_lines(app);
    int rows_visible = status_visible_rows(app);
    int right = COLS;
    int y = branch_rows();
    char *line = NULL;
    size_t row_index;

    if (visible <= 0) {
        return;
    }
    if (COLS > 1 &&
        scrollbar_metrics((long long)app->status_row_count, rows_visible,
                          app->status_scroll, NULL, NULL)) {
        right = COLS - 1;
    }
    /* Upstream / ahead-behind line. */
    if (top > y && y < visible) {
        if (app->status.has_upstream && app->status.has_ab) {
            if (app->status.ahead == 0 && app->status.behind == 0) {
                line = dup_printf("Upstream %s · up to date",
                                  app->status.upstream);
            } else {
                line = dup_printf("Upstream %s · ahead %lld, behind %lld",
                                  app->status.upstream, app->status.ahead,
                                  app->status.behind);
            }
        } else if (app->status.has_upstream) {
            line = dup_printf("Upstream %s", app->status.upstream);
        }
        if (line) {
            draw_segment(y, 0, COLS, line, (attr_t)A_DIM);
            free(line);
            line = NULL;
        }
        y++;
    }
    if (app->status.entry_count == 0) {
        if (y < visible) {
            draw_segment(y, 0, COLS, "Working tree clean", (attr_t)A_DIM);
        }
        return;
    }
    for (row_index = (size_t)app->status_scroll;
         row_index < app->status_row_count && y < visible; row_index++) {
        const PgStatusRow *row = &app->status_rows[row_index];
        int selected = app->status_has_selection &&
                       row_index == app->status_selected_row;

        if (row->is_header) {
            const char *marker = app->group_collapsed[row->group]
                                     ? "\xE2\x96\xB8"
                                     : "\xE2\x96\xBE";
            char *header = dup_printf("%s %s (%zu)", marker,
                                      status_group_name(row->group),
                                      row->group_count);
            draw_segment(y, 0, right, header,
                         selected ? (attr_t)(A_BOLD | A_UNDERLINE)
                                  : (attr_t)A_BOLD);
            free(header);
        } else {
            const PgStatusEntry *entry =
                &app->status.entries[row->entry_index];
            attr_t base = selected ? (attr_t)A_UNDERLINE : 0;
            int x = 0;

            x = draw_segment(y, x, right - x, "  ", base);
            if (x < right) {
                char code_text[2];
                code_text[0] = entry->code;
                code_text[1] = '\0';
                x = draw_segment(y, x, right - x, code_text,
                                 status_code_attr(&app->theme, entry->code, 0) |
                                     (selected ? (attr_t)A_UNDERLINE : 0));
            }
            x = draw_segment(y, x, right - x, "  ", base);
            if (x < right) {
                const char *path = entry->path;
                size_t width = pg_text_width(path);
                if (entry->group == PG_STATUS_GROUP_UNTRACKED) {
                    base |= A_DIM;
                }
                if (entry->orig_path) {
                    width += pg_text_width(entry->orig_path) + 4;
                }
                if (width > (size_t)(right - x)) {
                    const char *slash = strrchr(path, '/');
                    path = slash ? slash + 1 : path;
                } else if (entry->orig_path) {
                    x = draw_search_segment(y, x, right - x, entry->orig_path,
                                            base, app->confirmed_query, selected);
                    x = draw_segment(y, x, right - x, " -> ", base);
                }
                draw_search_segment(y, x, right - x, path, base,
                                    app->confirmed_query, selected);
            }
        }
        y++;
    }
    draw_scrollbar_at(COLS - 1, top, rows_visible,
                      (long long)app->status_row_count, rows_visible,
                      app->status_scroll);
}
