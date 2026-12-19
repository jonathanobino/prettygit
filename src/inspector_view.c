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

void draw_inspector_header(App *app)
{
    char short_hash[13];
    const char *hash_text;
    size_t hash_w;
    char relative[64];
    char absolute[48];
    char *line;

    if (!app->inspector_has_info) {
        app->inspector_hash_x = -1;
        return;
    }
    snprintf(short_hash, sizeof(short_hash), "%.12s",
             app->inspector.full_hash ? app->inspector.full_hash : "");
    hash_text = COLS >= 72 ? app->inspector.full_hash : short_hash;
    hash_w = pg_text_width(hash_text);
    app->inspector_hash_x = -1;
    if ((int)hash_w + 2 < COLS && COLS - (int)hash_w - 2 >= 8) {
        draw_segment(0, 0, COLS - (int)hash_w - 2, app->inspector.subject,
                     (attr_t)A_BOLD);
        app->inspector_hash_x = COLS - (int)hash_w;
        draw_segment(0, app->inspector_hash_x, (int)hash_w, hash_text,
                     (attr_t)A_BOLD | pair_attr(&app->theme, PG_PAIR_HASH));
    } else {
        draw_segment(0, 0, COLS, app->inspector.subject, (attr_t)A_BOLD);
    }
    if (content_height() <= 1) {
        return;
    }
    pg_format_relative_time(app->inspector.timestamp,
                            (long long)time(NULL), relative,
                            sizeof(relative));
    pg_format_local_datetime(app->inspector.timestamp, absolute,
                             sizeof(absolute));
    if (app->inspector.decorations && app->inspector.decorations[0] != '\0') {
        line = dup_printf("%s <%s> · %s · %s · (%s)", app->inspector.author,
                          app->inspector.email, relative, absolute,
                          app->inspector.decorations);
    } else {
        line = dup_printf("%s <%s> · %s · %s", app->inspector.author,
                          app->inspector.email, relative, absolute);
    }
    draw_segment(1, 0, COLS, line, (attr_t)A_DIM);
    free(line);
    if (content_height() <= 2) {
        return;
    }
    if (app->inspector.parent_count == 0) {
        draw_segment(2, 0, COLS,
                     "Root commit · diff against the empty tree",
                     (attr_t)A_DIM);
    } else if (app->inspector.parent_count > 1) {
        line = dup_printf("Merge commit · diff against first parent %.12s",
                          app->inspector.parents[0]);
        draw_segment(2, 0, COLS, line, (attr_t)A_DIM);
        free(line);
    } else {
        line = dup_printf("Parent %.12s · diff against parent",
                          app->inspector.parents[0]);
        draw_segment(2, 0, COLS, line, (attr_t)A_DIM);
        free(line);
    }
}

void draw_inspector_message(App *app)
{
    const char *message =
        app->inspector_has_info && app->inspector.message
            ? app->inspector.message
            : "";
    size_t len = strlen(message);
    size_t pos = 0;
    long long line_index = 0;
    int y = app->diff_top_offset;
    int visible = content_height() - app->diff_top_offset;
    int right = COLS;

    if (visible < 0) {
        visible = 0;
    }
    if (COLS > 1 &&
        scrollbar_metrics(app->message_total_rows, visible,
                          app->message_scroll, NULL, NULL)) {
        right = COLS - 1;
    }
    while (pos < len && y < content_height()) {
        const char *newline = memchr(message + pos, '\n', len - pos);
        size_t line_len =
            newline ? (size_t)(newline - (message + pos)) : (len - pos);
        size_t stored_len = line_len;
        if (stored_len > 0 && message[pos + stored_len - 1] == '\r') {
            stored_len--;
        }
        if (line_index >= app->message_scroll) {
            char *segment = strndup(message + pos, stored_len);
            draw_segment(y, 0, right, segment, 0);
            free(segment);
            y++;
        }
        line_index++;
        pos += line_len + (newline ? 1 : 0);
    }
    draw_scrollbar_at(right, app->diff_top_offset, visible,
                      app->message_total_rows, visible, app->message_scroll);
}
