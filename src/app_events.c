#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include "app_internal.h"
#include "highlight.h"

#include <stdlib.h>
#include <string.h>

#include <ncurses.h>

/* ------------------------------------------------------------------ */
/* Event handling                                                      */
/* ------------------------------------------------------------------ */

static int scrollbar_pane(App *app, PgScrollbarTarget target,
                          PgScrollbarPane *pane)
{
    int sidebar_w;
    int diff_x;
    int diff_w;
    int tree_visible;
    int sbs;
    int area_w;

    memset(pane, 0, sizeof(*pane));
    switch (target) {
    case PG_SB_LOG:
        pane->x = COLS - 1;
        pane->y0 = branch_rows();
        pane->rows = log_height();
        pane->total = app->log_total_rows;
        if (pane->total == 0) {
            pane->total = window_display_lines(app);
        }
        pane->visible = pane->rows;
        pane->scroll = app->scroll_line;
        break;
    case PG_SB_STATUS:
        pane->x = COLS - 1;
        pane->y0 = status_top_lines(app);
        pane->rows = status_visible_rows(app);
        pane->total = (long long)app->status_row_count;
        pane->visible = pane->rows;
        pane->scroll = app->status_scroll;
        break;
    case PG_SB_FILE_LIST:
        if (!app->diff_loaded) {
            return 0;
        }
        diff_geometry(app, &sidebar_w, &diff_x, &diff_w, &tree_visible,
                      &sbs);
        if (!tree_visible) {
            return 0;
        }
        area_w = diff_x < COLS ? sidebar_w - 1 : sidebar_w;
        if (area_w < 2) {
            return 0;
        }
        pane->x = area_w - 1;
        pane->y0 = app->diff_top_offset + 1;
        pane->rows = content_height() - pane->y0;
        pane->total = (long long)(app->diff_row_count > 0
                                      ? app->diff_row_count
                                      : app->diff_meta.count);
        pane->visible = pane->rows;
        pane->scroll = app->diff_file_scroll;
        break;
    case PG_SB_PATCH:
        if (!app->diff_loaded || !app->diff_patch_loaded) {
            return 0;
        }
        diff_geometry(app, &sidebar_w, &diff_x, &diff_w, &tree_visible,
                      &sbs);
        if (diff_x >= COLS || diff_w < 2) {
            return 0;
        }
        pane->x = COLS - 1;
        pane->y0 = app->diff_top_offset;
        pane->rows = content_height() - pane->y0;
        pane->total = app->diff_total_rows;
        if (pane->total == 0) {
            pane->total = diff_display_total(app, sbs);
        }
        pane->visible = pane->rows;
        pane->scroll = app->diff_scroll;
        break;
    case PG_SB_MESSAGE:
        if (app->view != PG_VIEW_INSPECTOR || !app->message_mode) {
            return 0;
        }
        pane->x = COLS - 1;
        pane->y0 = app->diff_top_offset;
        pane->rows = content_height() - pane->y0;
        pane->total = app->message_total_rows;
        if (pane->total == 0) {
            pane->total = inspector_message_line_count(app);
        }
        pane->visible = pane->rows;
        pane->scroll = app->message_scroll;
        break;
    case PG_SB_HELP: {
        int hx, hw, htop, hrows, hcol;

        if (!help_modal_geometry(app, &hx, &hw, &htop, &hrows, &hcol)) {
            return 0;
        }
        pane->x = hcol;
        pane->y0 = htop + 1;
        pane->rows = hrows;
        pane->total = (long long)help_line_count(app);
        pane->visible = hrows;
        pane->scroll = app->help_scroll;
        break;
    }
    default:
        return 0;
    }
    if (pane->rows <= 0 || pane->visible <= 0 ||
        pane->total <= pane->visible) {
        return 0;
    }
    return 1;
}

static void scrollbar_set_scroll(App *app, PgScrollbarTarget target,
                                 long long scroll)
{
    switch (target) {
    case PG_SB_LOG:
        app->scroll_line = scroll;
        clamp_scroll(app);
        break;
    case PG_SB_STATUS:
        app->status_scroll = scroll;
        clamp_status_scroll(app);
        break;
    case PG_SB_FILE_LIST:
        app->diff_file_scroll = scroll;
        clamp_diff_scrolls(app);
        break;
    case PG_SB_PATCH:
        app->diff_scroll = scroll;
        clamp_diff_scrolls(app);
        break;
    case PG_SB_MESSAGE:
        app->message_scroll = scroll;
        clamp_message_scroll(app);
        break;
    case PG_SB_HELP:
        app->help_scroll = scroll < 0 ? 0 : scroll;
        break;
    default:
        break;
    }
}

static int handle_scrollbar_mouse(App *app, const PgInputEvent *event,
                                  PgScrollbarTarget target)
{
    PgScrollbarPane pane;

    if (event->type != PG_INPUT_MOUSE || event->mouse_wheel != 0) {
        return 0;
    }
    if (!scrollbar_pane(app, target, &pane)) {
        if (app->drag.target == target) {
            app->drag.target = PG_SB_NONE;
        }
        return 0;
    }
    if (!scrollbar_mouse(&app->drag, &pane, target, event)) {
        return 0;
    }
    scrollbar_set_scroll(app, target, pane.scroll);
    clear_status(app);
    return 1;
}

static void handle_help_scroll(App *app, long long delta)
{
    app->help_scroll += delta;
    if (app->help_scroll < 0) {
        app->help_scroll = 0;
    }
    /* draw_help clamps against the viewport height. */
}

static void handle_log_mouse(App *app, const PgInputEvent *event)
{
    if (event->mouse_wheel != 0) {
        long long delta = event->mouse_wheel > 0 ? 3 : -3;
        if (app->help_mode) {
            handle_help_scroll(app, delta);
        } else if (!app->search_editing) {
            wheel_scroll(app, delta);
        }
        return;
    }
    if (app->help_mode || app->search_editing) {
        return;
    }
    if (event->mouse_pressed && event->mouse_button == 1 &&
        event->mouse_y < content_height() && event->mouse_x >= 0 &&
        event->mouse_x < COLS) {
        long long global = commit_at_display_line(
            app, app->scroll_line + event->mouse_y - branch_rows());
        if (global >= 0) {
            const PgCommit *commit = commit_at(app, (size_t)global);
            clear_status(app);
            app->selected = (size_t)global;
            app->has_selection = 1;
            ensure_selected_visible(app);
            if (commit && commit->full_hash) {
                (void)open_inspector_for_hash(app, commit->full_hash);
            }
        }
    }
}

static int handle_search_char(App *app, uint32_t cp)
{
    if (cp == 3) {
        return 1; /* Ctrl-C */
    }
    if (cp == 27) {
        app->search_editing = 0;
        if (app->confirmed_query) {
            show_current_search_status(app);
        } else {
            clear_status(app);
        }
        return 0;
    }
    if (cp == '\r' || cp == '\n') {
        search_confirm_current(app);
        return 0;
    }
    if (cp == 8 || cp == 127) {
        if (app->edit_length > 0) {
            size_t length = app->edit_length;
            length--;
            while (length > 0 &&
                   ((unsigned char)app->edit_buffer[length] & 0xC0) == 0x80) {
                length--;
            }
            app->edit_length = length;
            app->edit_buffer[length] = '\0';
        }
        return 0;
    }
    if (cp >= 32 && cp <= 0x10FFFF && !(cp >= 0xD800 && cp <= 0xDFFF)) {
        char encoded[8];
        size_t length = 0;
        encode_utf8(cp, encoded, &length);
        if (app->edit_length + length <= PG_EDIT_MAX) {
            memcpy(app->edit_buffer + app->edit_length, encoded, length);
            app->edit_length += length;
            app->edit_buffer[app->edit_length] = '\0';
        }
    }
    return 0;
}

static void handle_mouse(App *app, const PgInputEvent *event)
{
    if (app->help_mode) {
        if (handle_scrollbar_mouse(app, event, PG_SB_HELP)) {
            return;
        }
        if (event->mouse_wheel != 0) {
            handle_help_scroll(app, event->mouse_wheel > 0 ? 3 : -3);
        }
        return;
    }
    if (!app->search_editing) {
        if (app->view == PG_VIEW_STATUS) {
            if (handle_scrollbar_mouse(app, event, PG_SB_STATUS)) {
                return;
            }
        } else if (app->view == PG_VIEW_INSPECTOR && app->message_mode) {
            if (handle_scrollbar_mouse(app, event, PG_SB_MESSAGE)) {
                return;
            }
        } else if (app->view == PG_VIEW_DIFF ||
                   app->view == PG_VIEW_INSPECTOR) {
            if (handle_scrollbar_mouse(app, event, PG_SB_FILE_LIST) ||
                handle_scrollbar_mouse(app, event, PG_SB_PATCH)) {
                return;
            }
        } else if (handle_scrollbar_mouse(app, event, PG_SB_LOG)) {
            return;
        }
    }
    if (app->view != PG_VIEW_INSPECTOR && event->mouse_y < branch_rows()) {
        return;
    }
    if (app->view == PG_VIEW_STATUS) {
        handle_status_mouse(app, event);
    } else if (app->view == PG_VIEW_INSPECTOR) {
        handle_inspector_mouse(app, event);
    } else if (app->view == PG_VIEW_DIFF) {
        handle_diff_mouse(app, event);
    } else {
        handle_log_mouse(app, event);
    }
}

static int handle_help_event(App *app, const PgInputEvent *event)
{
    if (event->type == PG_INPUT_CHAR) {
        uint32_t cp = event->codepoint;
        if (cp == 3 || cp == 'q') {
            return 1;
        }
        if (cp == 27 || cp == '?') {
            app->help_mode = 0;
            return 0;
        }
        if (cp == 'j') {
            handle_help_scroll(app, 1);
        } else if (cp == 'k') {
            handle_help_scroll(app, -1);
        } else if (cp == ' ') {
            handle_help_scroll(app, content_height() > 0
                                        ? content_height()
                                        : 1);
        } else if (cp == 'b') {
            handle_help_scroll(app, -(content_height() > 0
                                      ? content_height()
                                      : 1));
        } else if (cp == 'G') {
            app->help_scroll = (long long)1 << 30;
        }
        return 0;
    }
    if (event->type == PG_SPECIAL) {
        switch (event->special) {
        case PG_SPECIAL_DOWN:
            handle_help_scroll(app, 1);
            break;
        case PG_SPECIAL_UP:
            handle_help_scroll(app, -1);
            break;
        case PG_SPECIAL_PAGE_DOWN:
            handle_help_scroll(app, content_height() > 0 ? content_height()
                                                         : 1);
            break;
        case PG_SPECIAL_PAGE_UP:
            handle_help_scroll(app, -(content_height() > 0 ? content_height()
                                                           : 1));
            break;
        case PG_SPECIAL_HOME:
            app->help_scroll = 0;
            break;
        case PG_SPECIAL_END:
            app->help_scroll = (long long)1 << 30;
            break;
        default:
            break;
        }
        return 0;
    }
    handle_mouse(app, event);
    return 0;
}

static void toggle_day_grouping(App *app)
{
    long long top_commit = commit_at_display_line(app, app->scroll_line);
    int jumped_to_header = 0;

    if (top_commit < 0) {
        /* The top line is a non-selectable day header (or a connector
         * row): anchor on the first commit line below it. */
        top_commit = commit_at_display_line(app, app->scroll_line + 1);
    }
    app->options.group_by_day = app->options.group_by_day ? 0 : 1;
    /* Keep the commit at the top of the viewport in place and keep the
     * selection (a commit index) untouched; only display lines change. */
    if (top_commit >= 0) {
        long long line = display_line_for_commit(app, (size_t)top_commit, NULL);
        if (line >= 0) {
            app->scroll_line = line;
        }
    }
    if (app->options.group_by_day) {
        /* In a long history the current day's header can sit far above
         * the viewport, making the toggle look like a no-op. If no
         * header is visible, scroll to the current day's header. */
        long long anchor = top_commit >= 0
                               ? top_commit
                               : (app->has_selection
                                      ? (long long)app->selected
                                      : -1);

        if (anchor >= 0) {
            long long first = anchor;

            while (first > (long long)app->first_offset) {
                const PgCommit *cur = commit_at(app, (size_t)first);
                const PgCommit *prev =
                    commit_at(app, (size_t)(first - 1));

                if (!cur || !prev ||
                    prev->date_valid != cur->date_valid ||
                    prev->date_year != cur->date_year ||
                    prev->date_yday != cur->date_yday) {
                    break;
                }
                first--;
            }
            {
                long long line =
                    display_line_for_commit(app, (size_t)first, NULL);

                if (line > 0) {
                    long long header = line - 1;
                    long long visible = log_height();

                    if (header < app->scroll_line ||
                        header >= app->scroll_line + visible) {
                        app->scroll_line = header;
                        jumped_to_header = 1;
                    }
                }
            }
        }
    }
    if (jumped_to_header) {
        clamp_scroll(app);
    } else if (app->has_selection) {
        ensure_selected_visible(app);
    } else {
        clamp_scroll(app);
    }
    set_status(app, app->options.group_by_day ? "Day grouping on"
                                               : "Day grouping off");
}

static void toggle_graph(App *app)
{
    int previous = app->options.graph;

    app->options.graph = previous ? 0 : 1;
    if (reload_window(app)) {
        set_status(app, app->options.graph ? "Graph on" : "Graph off");
    } else {
        app->options.graph = previous;
    }
}

static void toggle_diff_focus(App *app)
{
    int sidebar_w;
    int diff_x;
    int diff_w;
    int tree_visible;
    int sbs;

    diff_geometry(app, &sidebar_w, &diff_x, &diff_w, &tree_visible, &sbs);
    if (tree_visible) {
        app->diff_focus_file = app->diff_focus_file ? 0 : 1;
    } else {
        app->diff_tree_visible = 1;
        app->diff_tree_manual = 1;
        app->diff_focus_file = 1;
    }
    clear_status(app);
    clamp_diff_scrolls(app);
}

static void diff_move_cursor_by(App *app, long long delta)
{
    long long target;

    clear_status(app);
    if (app->diff_row_count == 0) {
        return;
    }
    if (app->diff_cursor_row < 0) {
        app->diff_cursor_row =
            app->diff_has_selection
                ? diff_row_for_entry(app, app->diff_selected)
                : 0;
        if (app->diff_cursor_row < 0) {
            app->diff_cursor_row = 0;
        }
    }
    target = app->diff_cursor_row + delta;
    if (target < 0) {
        target = 0;
    }
    if (target >= (long long)app->diff_row_count) {
        target = (long long)app->diff_row_count - 1;
    }
    app->diff_cursor_row = target;
    if (!app->diff_rows[target].is_header) {
        select_diff_entry(app, app->diff_rows[target].entry_index);
    } else {
        diff_ensure_cursor_visible(app);
    }
}

static void diff_scroll_lines_by(App *app, long long delta)
{
    clear_status(app);
    if (delta > 0) {
        if (app->diff_scroll >= diff_max_scroll(app)) {
            diff_cross_to_next_file(app);
            return;
        }
        app->diff_scroll += delta;
    } else if (delta < 0) {
        if (app->diff_scroll == 0) {
            diff_cross_to_prev_file(app);
            return;
        }
        app->diff_scroll += delta;
    }
    clamp_diff_scrolls(app);
}

int refresh_diff_ex(App *app, int announce)
{
    char *selected_path = NULL;
    int saved_focus = app->diff_focus_file;
    int saved_has_selection = app->diff_has_selection;
    long long saved_file_scroll = app->diff_file_scroll;
    long long saved_scroll = app->diff_scroll;
    long long saved_hscroll = app->diff_hscroll;
    int same_path = 0;
    int same_comparison = 0;
    int was_visible = 0;

    if (app->diff_options.mode == PG_DIFF_PREVIEW) {
        if (app->diff_has_selection) {
            start_diff_load_for_selected(app);
            app->dirty_views &= ~(1u << PG_VIEW_DIFF);
            if (announce) {
                set_status(app, "Refreshed");
            }
        }
        return 1;
    }
    {
        long long visible_rows =
            content_height() - app->diff_top_offset - 1;
        long long target_row = diff_selection_target_row(app);

        if (app->diff_has_selection && visible_rows > 0 &&
            target_row >= saved_file_scroll &&
            target_row - saved_file_scroll < visible_rows) {
            was_visible = 1;
        }
    }
    if (saved_has_selection && app->diff_selected < app->diff_meta.count) {
        selected_path = strdup(app->diff_meta.files[app->diff_selected].path);
    }
    same_comparison = diff_metadata_matches_options(app);
    if (!load_diff_metadata_ex(app, selected_path, 0)) {
        free(selected_path);
        return 0;
    }
    app->diff_focus_file = saved_focus;
    if (same_comparison && selected_path && app->diff_has_selection &&
        app->diff_selected < app->diff_meta.count &&
        strcmp(app->diff_meta.files[app->diff_selected].path,
               selected_path) == 0) {
        same_path = 1;
    }
    if (same_path) {
        app->diff_file_scroll = saved_file_scroll;
        app->diff_scroll = saved_scroll;
        app->diff_hscroll = saved_hscroll;
        app->diff_scroll_restore_pending = 1;
        /* Keep restored scroll offsets until the new patch arrives; install
         * clamps them against the fresh rows and widest line. */
        clamp_diff_scrolls(app);
    } else {
        app->diff_scroll_restore_pending = 0;
    }
    if (was_visible) {
        long long row = ensure_diff_file_visible_ex(app, 0);

        if (app->diff_has_selection) {
            app->diff_cursor_row = row;
        }
    }
    free(selected_path);
    if (announce) {
        set_status(app, "Refreshed");
    }
    return 1;
}

static int diff_page_lines(const App *app)
{
    int rows = content_height() - app->diff_top_offset - app->diff_focus_file;
    return rows > 0 ? rows : 1;
}

int handle_diff_char(App *app, uint32_t cp)
{
    long long page_lines = diff_page_lines(app);

    if (cp == '\t') {
        toggle_diff_focus(app);
        return 0;
    }
    if (cp == '+' || cp == '-') {
        int sidebar_w;
        int diff_x;
        int diff_w;
        int tree_visible;
        int sbs;

        diff_geometry(app, &sidebar_w, &diff_x, &diff_w, &tree_visible, &sbs);
        app->diff_sidebar_w_override =
            sidebar_w + (cp == '+' ? 4 : -4);
        if (app->diff_sidebar_w_override < 16) {
            app->diff_sidebar_w_override = 16;
        }
        if (COLS >= 80 && app->diff_sidebar_w_override > COLS - 30) {
            app->diff_sidebar_w_override = COLS - 30;
        }
        if (!diff_tree_effective(app)) {
            app->diff_tree_visible = 1;
            app->diff_tree_manual = 1;
        }
        clear_status(app);
        clamp_diff_scrolls(app);
        return 0;
    }
    if (cp == 't') {
        int now = diff_tree_effective(app);
        app->diff_tree_visible = now ? 0 : 1;
        app->diff_tree_manual = 1;
        if (!app->diff_tree_visible) {
            app->diff_focus_file = 0;
        }
        clear_status(app);
        clamp_diff_scrolls(app);
        return 0;
    }
    if (cp == 's') {
        int sidebar_w;
        int diff_x;
        int diff_w;
        int tree_visible;
        int sbs;
        int current = diff_sbs_preference(app);
        app->diff_layout_sbs_pref = current ? 0 : 1;
        app->diff_layout_manual = 1;
        app->diff_scroll = 0;
        app->diff_scroll_restore_pending = 0;
        diff_geometry(app, &sidebar_w, &diff_x, &diff_w, &tree_visible, &sbs);
        set_status(app, sbs ? "Side-by-side diff" : "Unified diff");
        clamp_diff_scrolls(app);
        return 0;
    }
    if (cp == 'H' || cp == 'h') {
        char *message;
        app->diff_highlight = app->diff_highlight ? 0 : 1;
        message = dup_printf("Syntax highlighting %s (%s)",
                             app->diff_highlight ? "on" : "off",
                             pg_highlight_language_name(app->diff_lang));
        set_status_owned(app, message, 0);
        return 0;
    }
    if (cp == '/') {
        search_start(app);
        return 0;
    }
    if (cp == 'r') {
        (void)refresh_diff_ex(app, 1);
        return 0;
    }
    if (cp == 'g') {
        set_status(app, "Graph applies to the log view");
        return 0;
    }
    if (cp == 'd') {
        set_status(app, "Day grouping applies to the log view");
        return 0;
    }
    if (cp == 'm') {
        set_status(app,
                   "Commit message: open the inspector from the log "
                   "(Enter) or with show");
        return 0;
    }
    if (app->diff_focus_file) {
        switch (cp) {
        case 'j':
            diff_move_cursor_by(app, 1);
            break;
        case 'k':
            diff_move_cursor_by(app, -1);
            break;
        case 'b':
            diff_move_cursor_by(app, -page_lines);
            break;
        case ' ':
            diff_move_cursor_by(app, page_lines);
            break;
        case 'G':
            clear_status(app);
            if (app->diff_meta.count > 0) {
                select_diff_entry(app, app->diff_meta.count - 1);
            }
            break;
        case 'o':
            clear_status(app);
            if (app->diff_cursor_row >= 0 &&
                app->diff_cursor_row < (long long)app->diff_row_count &&
                app->diff_rows[app->diff_cursor_row].is_header) {
                const PgDiffListRow *lrow =
                    &app->diff_rows[app->diff_cursor_row];

                diff_toggle_directory(app, lrow->dir, lrow->dir_len);
            } else if (app->diff_has_selection &&
                       app->diff_selected < app->diff_meta.count) {
                size_t len;
                const char *dir = diff_entry_parent(
                    &app->diff_meta.files[app->diff_selected], &len);

                diff_toggle_directory(app, dir, len);
            }
            break;
        case '[':
            diff_move_cursor_by(app, -1);
            break;
        case ']':
            diff_move_cursor_by(app, 1);
            break;
        case 'n':
            search_jump_current(app, 1);
            break;
        case 'N':
            search_jump_current(app, 0);
            break;
        case '\r':
        case '\n':
            if (app->diff_cursor_row >= 0 &&
                app->diff_cursor_row < (long long)app->diff_row_count &&
                app->diff_rows[app->diff_cursor_row].is_header) {
                const PgDiffListRow *lrow =
                    &app->diff_rows[app->diff_cursor_row];

                clear_status(app);
                diff_toggle_directory(app, lrow->dir, lrow->dir_len);
            } else {
                app->diff_focus_file = 0;
                clear_status(app);
            }
            break;
        default:
            break;
        }
        return 0;
    }
    switch (cp) {
    case 'j':
        diff_scroll_lines_by(app, 1);
        break;
    case 'k':
        diff_scroll_lines_by(app, -1);
        break;
    case 'b':
        diff_scroll_lines_by(app, -page_lines);
        break;
    case ' ':
        diff_scroll_lines_by(app, page_lines);
        break;
    case 'G':
        diff_go_to_last_file(app);
        break;
    case '[':
        clear_status(app);
        jump_diff_hunk(app, 0);
        break;
    case ']':
        clear_status(app);
        jump_diff_hunk(app, 1);
        break;
    case 'n':
        search_jump_current(app, 1);
        break;
    case 'N':
        search_jump_current(app, 0);
        break;
    default:
        break;
    }
    return 0;
}

void handle_diff_special(App *app, PgSpecialKey special)
{
    long long page_lines = diff_page_lines(app);

    if (special == PG_SPECIAL_BACKTAB) {
        toggle_diff_focus(app);
        return;
    }
    if (special == PG_SPECIAL_LEFT) {
        clear_status(app);
        app->diff_hscroll -= 4;
        clamp_diff_scrolls(app);
        return;
    }
    if (special == PG_SPECIAL_RIGHT) {
        clear_status(app);
        app->diff_hscroll += 4;
        clamp_diff_scrolls(app);
        return;
    }
    if (app->diff_focus_file) {
        switch (special) {
        case PG_SPECIAL_UP:
            diff_move_cursor_by(app, -1);
            break;
        case PG_SPECIAL_DOWN:
            diff_move_cursor_by(app, 1);
            break;
        case PG_SPECIAL_PAGE_UP:
            diff_move_cursor_by(app, -page_lines);
            break;
        case PG_SPECIAL_PAGE_DOWN:
            diff_move_cursor_by(app, page_lines);
            break;
        case PG_SPECIAL_HOME:
            clear_status(app);
            if (app->diff_meta.count > 0) {
                select_diff_entry(app, 0);
            }
            break;
        case PG_SPECIAL_END:
            clear_status(app);
            if (app->diff_meta.count > 0) {
                select_diff_entry(app, app->diff_meta.count - 1);
            }
            break;
        default:
            break;
        }
        return;
    }
    switch (special) {
    case PG_SPECIAL_UP:
        diff_scroll_lines_by(app, -1);
        break;
    case PG_SPECIAL_DOWN:
        diff_scroll_lines_by(app, 1);
        break;
    case PG_SPECIAL_PAGE_UP:
        clear_status(app);
        jump_diff_hunk(app, 0);
        break;
    case PG_SPECIAL_PAGE_DOWN:
        clear_status(app);
        jump_diff_hunk(app, 1);
        break;
    case PG_SPECIAL_HOME:
        diff_go_to_first_file(app);
        break;
    case PG_SPECIAL_END:
        diff_go_to_last_file(app);
        break;
    default:
        break;
    }
}

void handle_diff_mouse(App *app, const PgInputEvent *event)
{
    int sidebar_w;
    int diff_x;
    int diff_w;
    int tree_visible;
    int sbs;
    int in_file_pane;

    if (app->search_editing) {
        return;
    }
    diff_geometry(app, &sidebar_w, &diff_x, &diff_w, &tree_visible, &sbs);
    in_file_pane = tree_visible && event->mouse_x < sidebar_w;
    if (event->mouse_wheel != 0) {
        clear_status(app);
        if (in_file_pane) {
            app->diff_file_scroll += event->mouse_wheel > 0 ? 3 : -3;
            clamp_diff_scrolls(app);
        } else {
            diff_scroll_lines_by(app, event->mouse_wheel > 0 ? 3 : -3);
        }
        return;
    }
    if (event->mouse_pressed && event->mouse_button == 1 &&
        event->mouse_y >= 0 && event->mouse_y < content_height() &&
        event->mouse_x >= 0 && event->mouse_x < COLS) {
        clear_status(app);
        if (in_file_pane) {
            app->diff_focus_file = 1;
            if (event->mouse_y >= app->diff_top_offset + 1) {
                long long row_index = app->diff_file_scroll +
                                      (event->mouse_y -
                                       app->diff_top_offset - 1);

                if (row_index >= 0 &&
                    row_index < (long long)app->diff_row_count) {
                    const PgDiffListRow *lrow =
                        &app->diff_rows[row_index];

                    if (lrow->is_header) {
                        app->diff_cursor_row = row_index;
                        diff_toggle_directory(app, lrow->dir,
                                              lrow->dir_len);
                    } else {
                        select_diff_entry(app, lrow->entry_index);
                    }
                }
            }
        } else {
            app->diff_focus_file = 0;
        }
    }
}

static int handle_normal_event(App *app, const PgInputEvent *event)
{
    if (event->type == PG_INPUT_MOUSE) {
        handle_mouse(app, event);
        return 0;
    }
    if (event->type == PG_SPECIAL) {
        if (app->view == PG_VIEW_STATUS) {
            handle_status_special(app, event->special);
            return 0;
        }
        if (app->view == PG_VIEW_DIFF) {
            handle_diff_special(app, event->special);
            return 0;
        }
        if (app->view == PG_VIEW_INSPECTOR) {
            handle_inspector_special(app, event->special);
            return 0;
        }
        switch (event->special) {
        case PG_SPECIAL_UP:
            move_selection_by(app, -1);
            break;
        case PG_SPECIAL_DOWN:
            move_selection_by(app, 1);
            break;
        case PG_SPECIAL_PAGE_UP:
            move_selection_by(app, -visible_commit_count(app));
            break;
        case PG_SPECIAL_PAGE_DOWN:
            move_selection_by(app, visible_commit_count(app));
            break;
        case PG_SPECIAL_HOME:
            go_home(app);
            break;
        case PG_SPECIAL_END:
            go_end(app);
            break;
        case PG_SPECIAL_BACKTAB:
            set_status(app, "Log view has a single pane");
            break;
        default:
            break;
        }
        return 0;
    }

    {
        uint32_t cp = event->codepoint;
        if (app->search_editing) {
            return handle_search_char(app, cp);
        }
        if (cp == 3) { /* Ctrl-C byte (raw mode disables SIGINT) */
            return 1;
        }
        if (cp == 'q') {
            return 1;
        }
        if (cp == 27) {
            if (app->confirmed_query) {
                search_clear(app);
            } else if (app->view == PG_VIEW_INSPECTOR) {
                switch_view(app, app->prev_view);
            }
            return 0;
        }
        if (cp == '?') {
            app->help_mode = 1;
            app->help_scroll = 0;
            return 0;
        }
        if (cp == '1') {
            switch_view(app, PG_VIEW_LOG);
            return 0;
        }
        if (cp == '2') {
            switch_view(app, PG_VIEW_STATUS);
            return 0;
        }
        if (cp == '3') {
            if (app->view == PG_VIEW_DIFF) {
                clear_status(app);
            } else {
                switch_view(app, PG_VIEW_DIFF);
            }
            return 0;
        }
        if (app->view == PG_VIEW_STATUS) {
            return handle_status_char(app, cp);
        }
        if (app->view == PG_VIEW_INSPECTOR) {
            return handle_inspector_char(app, cp);
        }
        if (app->view == PG_VIEW_DIFF) {
            return handle_diff_char(app, cp);
        }
        switch (cp) {
        case '/':
            search_start(app);
            break;
        case 'n':
            search_jump_current(app, 1);
            break;
        case 'N':
            search_jump_current(app, 0);
            break;
        case 'g':
            toggle_graph(app);
            break;
        case 'd':
            toggle_day_grouping(app);
            break;
        case 'm':
            if (app->has_selection) {
                const PgCommit *commit = commit_at(app, app->selected);

                if (commit && commit->full_hash &&
                    open_inspector_for_hash(app, commit->full_hash)) {
                    app->message_mode = 1;
                }
            }
            break;
        case 'r':
            if (reload_window(app)) {
                set_status(app, window_commit_total(app) == 0
                                    ? "Refreshed - no commits found"
                                    : "Refreshed");
            }
            break;
        case 'j':
            move_selection_by(app, 1);
            break;
        case 'k':
            move_selection_by(app, -1);
            break;
        case 'b':
            move_selection_by(app, -visible_commit_count(app));
            break;
        case ' ':
            move_selection_by(app, visible_commit_count(app));
            break;
        case 'G':
            go_end(app);
            break;
        case '\r':
        case '\n':
            if (app->has_selection) {
                const PgCommit *commit = commit_at(app, app->selected);
                if (commit && commit->full_hash) {
                    (void)open_inspector_for_hash(app, commit->full_hash);
                }
            }
            break;
        case 't':
            set_status(app, "File tree is not available in v0.1");
            break;
        case 's':
            set_status(app, "Side-by-side diff is not available in v0.1");
            break;
        case '\t':
            set_status(app, "Log view has a single pane");
            break;
        default:
            break;
        }
    }
    return 0;
}

void apply_watch_refresh(App *app, unsigned mask)
{
    unsigned log_mask = pg_watch_refresh_mask(
        PG_WATCH_TARGET_LOG, app->diff_options.mode,
        app->diff_options.revision_count);
    unsigned status_mask = pg_watch_refresh_mask(
        PG_WATCH_TARGET_STATUS, app->diff_options.mode,
        app->diff_options.revision_count);
    unsigned diff_mask = pg_watch_refresh_mask(
        PG_WATCH_TARGET_DIFF, app->diff_options.mode,
        app->diff_options.revision_count);
    int status_reloaded = 0;

    if (mask & log_mask) {
        if (app->view == PG_VIEW_LOG) {
            cancel_search_edit(app);
            (void)reload_window(app);
        } else {
            app->dirty_views |= 1u << PG_VIEW_LOG;
        }
    }
    if (mask & status_mask) {
        if (app->view == PG_VIEW_STATUS) {
            cancel_search_edit(app);
            if (load_status(app)) {
                status_reloaded = 1;
            }
        } else {
            app->dirty_views |= 1u << PG_VIEW_STATUS;
        }
    }
    if (mask & diff_mask) {
        if (app->view == PG_VIEW_DIFF) {
            cancel_search_edit(app);
            (void)refresh_diff_ex(app, 0);
        } else {
            app->dirty_views |= 1u << PG_VIEW_DIFF;
        }
    }
    if ((mask & PG_WATCH_HEAD) &&
        !(app->view == PG_VIEW_STATUS && status_reloaded)) {
        update_branch(app, NULL);
    }
}

int handle_event(App *app, const PgInputEvent *event)
{
    if (event->type == PG_INPUT_BACKGROUND) {
        PgThemeId target;

        if (app->theme.pinned) {
            return 0;
        }
        target = event->light_background ? app->theme.light_id
                                         : app->theme.dark_id;
        if (target != app->theme.active_id) {
            pg_theme_apply(&app->theme, target);
            clearok(stdscr, TRUE);
        }
        return 0;
    }
    if (app->help_mode) {
        return handle_help_event(app, event);
    }
    int refresh_theme = event->type == PG_INPUT_CHAR && event->codepoint == 'r' &&
                        !app->search_editing;
    int quit = handle_normal_event(app, event);
    if (refresh_theme) {
        if (app->view == PG_VIEW_LOG || app->view == PG_VIEW_DIFF) {
            update_branch(app, NULL);
        }
        request_terminal_background();
    }
    return quit;
}
