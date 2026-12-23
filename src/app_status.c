#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include "app_internal.h"
#include "status_query.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include <ncurses.h>

/* ------------------------------------------------------------------ */
/* Status view: data, rows, navigation, search                         */
/* ------------------------------------------------------------------ */

const char *status_group_name(PgStatusGroup group)
{
    switch (group) {
    case PG_STATUS_GROUP_CONFLICTED:
        return "Conflicted";
    case PG_STATUS_GROUP_STAGED:
        return "Staged changes";
    case PG_STATUS_GROUP_UNSTAGED:
        return "Unstaged changes";
    case PG_STATUS_GROUP_UNTRACKED:
        return "Untracked files";
    default:
        return "Files";
    }
}

static size_t status_group_count(const App *app, PgStatusGroup group)
{
    size_t count = 0;
    size_t i;

    for (i = 0; i < app->status.entry_count; i++) {
        if (app->status.entries[i].group == group) {
            count++;
        }
    }
    return count;
}

int status_top_lines(const App *app)
{
    int top = branch_rows();
    return top + (app->status.has_upstream && content_height() > top + 1);
}

int status_visible_rows(const App *app)
{
    int visible = content_height() - status_top_lines(app);
    (void)app;
    return visible > 0 ? visible : 0;
}

void clamp_status_scroll(App *app)
{
    long long maximum =
        (long long)app->status_row_count - status_visible_rows(app);

    if (maximum < 0) {
        maximum = 0;
    }
    if (app->status_scroll > maximum) {
        app->status_scroll = maximum;
    }
    if (app->status_scroll < 0) {
        app->status_scroll = 0;
    }
}

void ensure_status_selected_visible(App *app)
{
    int visible = status_visible_rows(app);

    if (!app->status_has_selection || visible <= 0) {
        return;
    }
    if ((long long)app->status_selected_row < app->status_scroll) {
        app->status_scroll = (long long)app->status_selected_row;
    } else if ((long long)app->status_selected_row >=
               app->status_scroll + visible) {
        app->status_scroll =
            (long long)app->status_selected_row - visible + 1;
    }
    clamp_status_scroll(app);
}

void accumulate_diff_counts(const PgDiffFileEntry *file,
                            long long *adds, long long *dels)
{
    if (!file->has_counts || file->binary_counts) {
        return;
    }
    if (file->adds > 0 && file->adds <= LLONG_MAX - *adds) {
        *adds += file->adds;
    }
    if (file->dels > 0 && file->dels <= LLONG_MAX - *dels) {
        *dels += file->dels;
    }
}

/* Reserve all entries and headers before swapping models. Expanding a
 * group then requires no allocation for rows. */
int reserve_status_rows(App *app, const PgStatus *fresh)
{
    PgStatusRow *rows;
    size_t needed;

    if (fresh->entry_count > SIZE_MAX / sizeof(*rows) - PG_STATUS_GROUP_COUNT) {
        return 0;
    }
    needed = fresh->entry_count + PG_STATUS_GROUP_COUNT;
    if (needed > app->status_row_cap) {
        rows = realloc(app->status_rows, needed * sizeof(*rows));
        if (!rows) {
            return 0;
        }
        app->status_rows = rows;
        app->status_row_cap = needed;
    }
    return 1;
}

void rebuild_status_rows(App *app)
{
    size_t g;
    size_t i;

    app->status_row_count = 0;
    for (g = 0; g < PG_STATUS_GROUP_COUNT; g++) {
        size_t count = status_group_count(app, (PgStatusGroup)g);
        PgStatusRow header;

        if (count == 0) {
            continue;
        }
        memset(&header, 0, sizeof(header));
        header.is_header = 1;
        header.group = (PgStatusGroup)g;
        header.group_count = count;
        app->status_rows[app->status_row_count++] = header;
        if (app->group_collapsed[g]) {
            continue;
        }
        for (i = 0; i < app->status.entry_count; i++) {
            PgStatusRow row;
            if (app->status.entries[i].group != (PgStatusGroup)g) {
                continue;
            }
            memset(&row, 0, sizeof(row));
            row.group = (PgStatusGroup)g;
            row.entry_index = i;
            app->status_rows[app->status_row_count++] = row;
        }
    }
}

/* Selection identity used to keep the status selection stable across
 * reloads and collapse toggles. */
typedef struct {
    int valid;
    int is_header;
    PgStatusGroup group;
    char code;
    char *path;
    char *orig_path;
    size_t fallback_row;
} StatusIdentity;

static void capture_status_identity(App *app, StatusIdentity *identity)
{
    memset(identity, 0, sizeof(*identity));
    identity->fallback_row = app->status_selected_row;
    if (!app->status_has_selection ||
        app->status_selected_row >= app->status_row_count) {
        return;
    }
    {
        const PgStatusRow *row = &app->status_rows[app->status_selected_row];
        identity->is_header = row->is_header;
        identity->group = row->group;
        identity->valid = 1;
        if (!row->is_header) {
            const PgStatusEntry *entry =
                &app->status.entries[row->entry_index];
            identity->code = entry->code;
            identity->path = strdup(entry->path ? entry->path : "");
            identity->orig_path =
                entry->orig_path ? strdup(entry->orig_path) : NULL;
            if (!identity->path) {
                identity->valid = 0;
            }
        }
    }
}

static void free_status_identity(StatusIdentity *identity)
{
    free(identity->path);
    free(identity->orig_path);
}

static void restore_status_identity(App *app,
                                    const StatusIdentity *identity)
{
    size_t i;

    app->status_has_selection = 0;
    if (app->status_row_count == 0) {
        app->status_scroll = 0;
        return;
    }
    if (identity->valid) {
        for (i = 0; i < app->status_row_count; i++) {
            const PgStatusRow *row = &app->status_rows[i];
            if (row->is_header != identity->is_header ||
                row->group != identity->group) {
                continue;
            }
            if (row->is_header) {
                app->status_selected_row = i;
                app->status_has_selection = 1;
                break;
            }
            {
                const PgStatusEntry *entry =
                    &app->status.entries[row->entry_index];
                int orig_matches =
                    (entry->orig_path == NULL && identity->orig_path == NULL) ||
                    (entry->orig_path && identity->orig_path &&
                     strcmp(entry->orig_path, identity->orig_path) == 0);
                if (entry->code == identity->code && orig_matches &&
                    entry->path && identity->path &&
                    strcmp(entry->path, identity->path) == 0) {
                    app->status_selected_row = i;
                    app->status_has_selection = 1;
                    break;
                }
            }
        }
    }
    if (!app->status_has_selection) {
        app->status_selected_row = identity->fallback_row;
        if (app->status_selected_row >= app->status_row_count) {
            app->status_selected_row = app->status_row_count - 1;
        }
        app->status_has_selection = 1;
    }
    ensure_status_selected_visible(app);
}

static void recompute_status_matches(App *app)
{
    size_t i;

    app->status_match_count = 0;
    if (!app->status_loaded || !app->confirmed_query ||
        app->confirmed_query[0] == '\0') {
        return;
    }
    for (i = 0; i < app->status.entry_count; i++) {
        if (pg_status_entry_matches_query(&app->status.entries[i],
                                          app->confirmed_query)) {
            if (app->status_match_count == app->status_match_cap) {
                size_t new_cap = app->status_match_cap
                                     ? app->status_match_cap * 2
                                     : 16;
                size_t *new_data = realloc(app->status_matches,
                                           new_cap * sizeof(size_t));
                if (!new_data) {
                    return;
                }
                app->status_matches = new_data;
                app->status_match_cap = new_cap;
            }
            app->status_matches[app->status_match_count++] = i;
        }
    }
}

void show_status_search_status(App *app)
{
    char *message;

    if (!app->confirmed_query) {
        return;
    }
    message = dup_printf("Search \"%s\": %zu match(es) in loaded status entries",
                         app->confirmed_query, app->status_match_count);
    set_status_owned(app, message, 0);
}

static int find_status_row_for_entry(App *app, size_t entry_index)
{
    size_t i;

    for (i = 0; i < app->status_row_count; i++) {
        if (!app->status_rows[i].is_header &&
            app->status_rows[i].entry_index == entry_index) {
            return (int)i;
        }
    }
    return -1;
}

/* Select an entry, expanding its group first if needed. */
static void select_status_entry(App *app, size_t entry_index)
{
    PgStatusGroup group;
    int row;

    if (entry_index >= app->status.entry_count) {
        return;
    }
    group = app->status.entries[entry_index].group;
    if (app->group_collapsed[group]) {
        app->group_collapsed[group] = 0;
        rebuild_status_rows(app);
    }
    row = find_status_row_for_entry(app, entry_index);
    if (row < 0) {
        return;
    }
    app->status_selected_row = (size_t)row;
    app->status_has_selection = 1;
    ensure_status_selected_visible(app);
}

/* Load or reload status data. On failure the previous data is kept and the
 * error is shown in the footer. */
int load_status(App *app)
{
    PgStatus fresh;
    char *error = NULL;
    StatusIdentity identity;

    capture_status_identity(app, &identity);
    if (pg_status_fetch(&fresh, &error) != 0) {
        free_status_identity(&identity);
        set_status_error_owned(app, error);
        return 0;
    }
    if (!reserve_status_rows(app, &fresh)) {
        pg_status_free(&fresh);
        free_status_identity(&identity);
        set_status_error_owned(app, strdup("Cannot allocate status rows"));
        return 0;
    }
    pg_status_free(&app->status);
    app->status = fresh;
    update_branch(app, &fresh);
    app->status_loaded = 1;
    rebuild_status_rows(app);
    if (identity.valid || app->status_row_count > 0) {
        restore_status_identity(app, &identity);
    } else {
        app->status_has_selection = 0;
        app->status_scroll = 0;
    }
    free_status_identity(&identity);
    recompute_status_matches(app);
    app->dirty_views &= ~(1u << PG_VIEW_STATUS);
    return 1;
}

int ensure_log_loaded(App *app)
{
    PgPage page;
    char *error = NULL;

    if (app->log_loaded) {
        return 1;
    }
    if (pg_log_fetch_page(&app->options, 0, &page, &error) != 0) {
        set_status_error_owned(app, error);
        return 0;
    }
    free_window_pages(app);
    app->pages = malloc(sizeof(PgPage));
    if (!app->pages) {
        pg_page_free(&page);
        set_status(app, "out of memory");
        return 0;
    }
    app->pages[0] = page;
    app->page_count = 1;
    app->page_cap = 1;
    app->first_offset = 0;
    app->log_loaded = 1;
    if (window_commit_total(app) > 0) {
        app->has_selection = 1;
        app->selected = 0;
    } else {
        app->has_selection = 0;
    }
    app->scroll_line = 0;
    recompute_log_matches(app);
    app->dirty_views &= ~(1u << PG_VIEW_LOG);
    return 1;
}

void switch_view(App *app, PgView target)
{
    if (target == app->view) {
        clear_status(app);
        return;
    }
    if (target == PG_VIEW_STATUS) {
        if (!app->status_loaded) {
            if (!load_status(app)) {
                return; /* stay in current view; footer holds the error */
            }
        } else if (app->dirty_views & (1u << PG_VIEW_STATUS)) {
            if (!load_status(app)) {
                return;
            }
        }
    } else if (target == PG_VIEW_DIFF) {
        if (app->diff_options.mode == PG_DIFF_COMMIT) {
            pg_diff_worker_cancel(&app->worker);
            /* Leaving the inspector: restore the caller's diff scope. */
            free(app->diff_options.preview_path);
            free((void *)app->inspector_revisions);
            app->inspector_revisions = NULL;
            app->diff_options = app->base_diff_options;
            app->diff_loaded = 0;
        }
        if (!app->diff_loaded) {
            if (!load_diff_metadata(app, NULL)) {
                return;
            }
        } else if (app->dirty_views & (1u << PG_VIEW_DIFF)) {
            if (!refresh_diff_ex(app, 0)) {
                return;
            }
        }
    } else if (!app->log_loaded) {
        if (!ensure_log_loaded(app)) {
            return; /* stay in current view; footer holds the error */
        }
    } else if (app->dirty_views & (1u << PG_VIEW_LOG)) {
        if (!reload_window(app)) {
            return;
        }
    }
    /* Search is scoped to the current view. */
    free(app->confirmed_query);
    app->confirmed_query = NULL;
    app->search_editing = 0;
    app->match_count = 0;
    app->status_match_count = 0;
    app->diff_match_count = 0;
    app->diff_search_cursor = -1;
    if (!app->branch_header) {
        update_branch(app, NULL);
    }
    app->view = target;
    app->diff_top_offset = target == PG_VIEW_INSPECTOR ? 3 : branch_rows();
    clear_status(app);
    if (target == PG_VIEW_LOG) {
        ensure_selected_visible(app);
    } else if (target == PG_VIEW_STATUS) {
        ensure_status_selected_visible(app);
    } else {
        clamp_diff_scrolls(app);
    }
}

static void status_move_selection_by(App *app, long long delta)
{
    long long target;

    clear_status(app);
    if (app->status_row_count == 0) {
        return;
    }
    if (!app->status_has_selection) {
        app->status_selected_row = 0;
        app->status_has_selection = 1;
        ensure_status_selected_visible(app);
        return;
    }
    target = (long long)app->status_selected_row + delta;
    if (target < 0) {
        target = 0;
    }
    if (target >= (long long)app->status_row_count) {
        target = (long long)app->status_row_count - 1;
    }
    app->status_selected_row = (size_t)target;
    ensure_status_selected_visible(app);
}

static long long status_cursor_entry(App *app)
{
    const PgStatusRow *row;
    size_t i;

    if (!app->status_has_selection ||
        app->status_selected_row >= app->status_row_count) {
        return -1;
    }
    row = &app->status_rows[app->status_selected_row];
    if (!row->is_header) {
        return (long long)row->entry_index;
    }
    for (i = 0; i < app->status.entry_count; i++) {
        if (app->status.entries[i].group == row->group) {
            return (long long)i - 1;
        }
    }
    return -1;
}

void search_confirm_status(App *app)
{
    size_t i;
    long long cursor = status_cursor_entry(app);
    size_t target = 0;
    int found = 0;

    app->search_editing = 0;
    free(app->confirmed_query);
    app->confirmed_query = strdup(app->edit_buffer);
    recompute_status_matches(app);
    if (app->status_match_count == 0) {
        char *message = dup_printf(
            "No matches for \"%s\" in loaded status entries",
            app->confirmed_query ? app->confirmed_query : "");
        set_status_owned(app, message, 0);
        return;
    }
    for (i = 0; i < app->status_match_count; i++) {
        if ((long long)app->status_matches[i] >= cursor) {
            target = app->status_matches[i];
            found = 1;
            break;
        }
    }
    if (!found) {
        target = app->status_matches[0];
    }
    select_status_entry(app, target);
    show_status_search_status(app);
}

void search_jump_status(App *app, int forward)
{
    size_t i;
    long long cursor;
    size_t target = 0;
    int found = 0;

    if (!app->confirmed_query) {
        set_status(app, "No active search; press / to search");
        return;
    }
    if (app->status_match_count == 0) {
        char *message = dup_printf(
            "No matches for \"%s\" in loaded status entries",
            app->confirmed_query);
        set_status_owned(app, message, 0);
        return;
    }
    cursor = status_cursor_entry(app);
    if (forward) {
        for (i = 0; i < app->status_match_count; i++) {
            if ((long long)app->status_matches[i] > cursor) {
                target = app->status_matches[i];
                found = 1;
                break;
            }
        }
        if (!found) {
            target = app->status_matches[0];
        }
    } else {
        for (i = app->status_match_count; i > 0; i--) {
            if ((long long)app->status_matches[i - 1] < cursor) {
                target = app->status_matches[i - 1];
                found = 1;
                break;
            }
        }
        if (!found) {
            target = app->status_matches[app->status_match_count - 1];
        }
    }
    select_status_entry(app, target);
    show_status_search_status(app);
}

static void toggle_status_group(App *app, PgStatusGroup group)
{
    StatusIdentity identity;

    capture_status_identity(app, &identity);
    app->group_collapsed[group] = app->group_collapsed[group] ? 0 : 1;
    rebuild_status_rows(app);
    restore_status_identity(app, &identity);
    free_status_identity(&identity);
    clear_status(app);
}

int handle_status_char(App *app, uint32_t cp)
{
    if (cp == 'j') {
        status_move_selection_by(app, 1);
    } else if (cp == 'k') {
        status_move_selection_by(app, -1);
    } else if (cp == 'b') {
        status_move_selection_by(app,
                                  -(status_visible_rows(app) > 0
                                        ? status_visible_rows(app)
                                        : 1));
    } else if (cp == ' ') {
        status_move_selection_by(app,
                                  status_visible_rows(app) > 0
                                      ? status_visible_rows(app)
                                      : 1);
    } else if (cp == 'G') {
        clear_status(app);
        if (app->status_row_count > 0) {
            app->status_selected_row = app->status_row_count - 1;
            app->status_has_selection = 1;
            ensure_status_selected_visible(app);
        }
    } else if (cp == '/') {
        search_start(app);
    } else if (cp == 'n') {
        search_jump_status(app, 1);
    } else if (cp == 'N') {
        search_jump_status(app, 0);
    } else if (cp == 'r') {
        if (load_status(app)) {
            set_status(app, "Refreshed");
        }
    } else if (cp == '\r' || cp == '\n') {
        if (app->status_has_selection &&
            app->status_selected_row < app->status_row_count &&
            app->status_rows[app->status_selected_row].is_header) {
            toggle_status_group(
                app, app->status_rows[app->status_selected_row].group);
        } else if (app->status_has_selection) {
            const PgStatusRow *row =
                &app->status_rows[app->status_selected_row];
            (void)open_diff_for_status_entry(
                app, &app->status.entries[row->entry_index]);
        }
    } else if (cp == '\t') {
        set_status(app, "Status view has a single pane");
    } else if (cp == 'd') {
        set_status(app, "Day grouping applies to the log view");
    } else if (cp == 'g') {
        set_status(app, "Graph applies to the log view");
    }
    return 0;
}

void handle_status_special(App *app, PgSpecialKey special)
{
    switch (special) {
    case PG_SPECIAL_UP:
        status_move_selection_by(app, -1);
        break;
    case PG_SPECIAL_DOWN:
        status_move_selection_by(app, 1);
        break;
    case PG_SPECIAL_PAGE_UP:
        status_move_selection_by(app,
                                  -(status_visible_rows(app) > 0
                                        ? status_visible_rows(app)
                                        : 1));
        break;
    case PG_SPECIAL_PAGE_DOWN:
        status_move_selection_by(app, status_visible_rows(app) > 0
                                          ? status_visible_rows(app)
                                          : 1);
        break;
    case PG_SPECIAL_HOME:
        clear_status(app);
        if (app->status_row_count > 0) {
            app->status_selected_row = 0;
            app->status_has_selection = 1;
            ensure_status_selected_visible(app);
        }
        break;
    case PG_SPECIAL_END:
        clear_status(app);
        if (app->status_row_count > 0) {
            app->status_selected_row = app->status_row_count - 1;
            app->status_has_selection = 1;
            ensure_status_selected_visible(app);
        }
        break;
    case PG_SPECIAL_BACKTAB:
        set_status(app, "Status view has a single pane");
        break;
    default:
        break;
    }
}

void handle_status_mouse(App *app, const PgInputEvent *event)
{
    if (app->search_editing) {
        return;
    }
    if (event->mouse_wheel != 0) {
        long long maximum =
            (long long)app->status_row_count - status_visible_rows(app);
        clear_status(app);
        if (maximum < 0) {
            maximum = 0;
        }
        app->status_scroll += event->mouse_wheel > 0 ? 3 : -3;
        clamp_status_scroll(app);
        return;
    }
    if (app->search_editing) {
        return;
    }
    if (event->mouse_pressed && event->mouse_button == 1 &&
        event->mouse_y >= status_top_lines(app) &&
        event->mouse_y < content_height() && event->mouse_x >= 0 &&
        event->mouse_x < COLS) {
        long long row = app->status_scroll +
                        (event->mouse_y - status_top_lines(app));
        if (row >= 0 && row < (long long)app->status_row_count) {
            clear_status(app);
            app->status_selected_row = (size_t)row;
            app->status_has_selection = 1;
            ensure_status_selected_visible(app);
            if (app->status_rows[app->status_selected_row].is_header) {
                toggle_status_group(
                    app, app->status_rows[app->status_selected_row].group);
            }
        }
    }
}
