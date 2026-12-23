#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include "app_internal.h"
#include "diff_layout.h"
#include "diff_query.h"
#include "highlight.h"
#include "text_util.h"

#include <stdlib.h>
#include <string.h>

#include <ncurses.h>

/* ------------------------------------------------------------------ */
/* Diff view: async patch loading, navigation, search                  */
/* ------------------------------------------------------------------ */

static int recompute_diff_matches(App *app);

static void reset_diff_patch_state(App *app)
{
    pg_diff_patch_free(&app->diff_patch);
    free(app->diff_patch_path);
    app->diff_patch_path = NULL;
    free(app->diff_patch_error);
    app->diff_patch_error = NULL;
    app->diff_patch_loaded = 0;
    app->diff_cached_total[0] = app->diff_cached_total[1] = -1;
    app->diff_lang = PG_LANG_PLAIN;
    app->diff_scroll_restore_pending = 0;
}

void install_diff_job(App *app, PgDiffJob *job)
{
    {
        /* Compare against the currently selected metadata path: refresh
         * metadata reloads clear the installed patch before the async job
         * arrives. */
        int same_path =
            app->diff_has_selection &&
            app->diff_selected < app->diff_meta.count &&
            app->diff_meta.files[app->diff_selected].path && job->path &&
            strcmp(app->diff_meta.files[app->diff_selected].path,
                   job->path) == 0;

        if (!same_path) {
            app->diff_hscroll = 0;
        }
    }
    reset_diff_patch_state(app);
    if (job->result == 0) {
        const char *sample = NULL;
        size_t i;
        app->diff_patch = job->patch;
        pg_diff_patch_init(&job->patch);
        app->diff_patch_loaded = 1;
        app->diff_patch_path = job->path;
        job->path = NULL;
        free(job->error);
        job->error = NULL;
        if (app->diff_patch.line_count > 0) {
            sample = app->diff_patch.lines[0].text;
        }
        app->diff_lang = pg_highlight_detect(app->diff_patch_path, sample);
        app->diff_max_line_width = 0;
        for (i = 0; i < app->diff_patch.line_count; i++) {
            size_t line_width =
                pg_text_width(app->diff_patch.lines[i].text);
            if (line_width > app->diff_max_line_width) {
                app->diff_max_line_width = line_width;
            }
        }
        if (app->diff_hscroll < 0 ||
            (size_t)app->diff_hscroll > app->diff_max_line_width) {
            app->diff_hscroll = (long long)app->diff_max_line_width;
        }
        if (app->diff_pending_bottom) {
            app->diff_pending_bottom = 0;
            app->diff_scroll = (long long)1 << 40;
        }
        clamp_diff_scrolls(app);
    } else if (job->result != 1) {
        app->diff_scroll = 0;
        app->diff_hscroll = 0;
        app->diff_patch_path = job->path ? strdup(job->path) : NULL;
        app->diff_patch_error = job->error;
        job->error = NULL;
        clamp_diff_scrolls(app);
    }
    pg_diff_job_free(job);
    /* File matches precede patch lines and keep their positions when the
     * selected file finishes loading. */
    long long cursor = app->diff_search_cursor;
    if (recompute_diff_matches(app) && cursor >= 0 &&
        (size_t)cursor < app->diff_match_count &&
        !app->diff_matches[cursor].is_patch_line &&
        app->diff_matches[cursor].index == app->diff_selected) {
        app->diff_search_cursor = cursor;
    }
}

void start_diff_load_for_selected(App *app)
{
    if (!app->diff_loaded || !app->diff_has_selection ||
        app->diff_selected >= app->diff_meta.count) {
        return;
    }
    if (!pg_diff_worker_start(&app->worker, &app->diff_options,
                              &app->diff_meta.files[app->diff_selected])) {
        reset_diff_patch_state(app);
        recompute_diff_matches(app);
        set_status_error_owned(app, strdup("Cannot start diff worker"));
    }
}

int diff_tree_effective(const App *app)
{
    if (app->diff_tree_manual) {
        return app->diff_tree_visible;
    }
    return COLS >= 80;
}

int diff_sbs_preference(const App *app)
{
    if (app->diff_layout_manual) {
        return app->diff_layout_sbs_pref;
    }
    return COLS >= 140;
}

void diff_geometry(const App *app, int *sidebar_w, int *diff_x,
                   int *diff_w, int *tree_visible, int *sbs)
{
    int tree = diff_tree_effective(app);
    int sbs_pref = diff_sbs_preference(app);

    *tree_visible = tree;
    if (tree && COLS >= 80) {
        int want = app->diff_sidebar_w_override > 0
                       ? app->diff_sidebar_w_override
                       : COLS / 4;
        if (app->diff_sidebar_w_override == 0) {
            if (want < 24) {
                want = 24;
            }
            if (want > 40) {
                want = 40;
            }
        }
        if (want > COLS - 30) {
            want = COLS - 30;
        }
        if (want < 16) {
            want = COLS - 1;
        }
        *sidebar_w = want;
        *diff_x = want;
    } else if (tree) {
        *sidebar_w = COLS;
        *diff_x = COLS;
    } else {
        *sidebar_w = 0;
        *diff_x = 0;
    }
    *diff_w = COLS - *diff_x;
    if (*diff_w < 0) {
        *diff_w = 0;
    }
    *sbs = sbs_pref && *diff_w >= 48;
}

/* Standard per-file header lines duplicate the file-list selection, so
 * they are not rendered (rename/mode/binary header lines still are). */
int is_standard_diff_header(const char *line)
{
    return strncmp(line, "diff --git ", 11) == 0 ||
           strncmp(line, "index ", 6) == 0 ||
           strncmp(line, "--- ", 4) == 0 || strncmp(line, "+++ ", 4) == 0;
}

static size_t diff_rendered_header_count(const App *app)
{
    size_t count = 0;
    size_t i;

    if (!app->diff_patch_loaded) {
        return 0;
    }
    for (i = 0; i < app->diff_patch.header_count; i++) {
        if (!is_standard_diff_header(app->diff_patch.header_lines[i])) {
            count++;
        }
    }
    return count;
}

long long diff_display_total(App *app, int sbs)
{
    long long total = 0;
    size_t i;

    if (!app->diff_patch_loaded) {
        return 0;
    }
    if (app->diff_cached_total[!!sbs] >= 0) {
        return app->diff_cached_total[!!sbs];
    }
    total = (long long)diff_rendered_header_count(app);
    if (app->diff_patch.hunk_count == 0 && app->diff_patch.line_count > 0) {
        total += (long long)app->diff_patch.line_count; /* preview lines */
    }
    for (i = 0; i < app->diff_patch.hunk_count; i++) {
        const PgDiffHunk *hunk = &app->diff_patch.hunks[i];
        if (sbs) {
            total += 1 + (long long)pg_diff_sbs_rows(&app->diff_patch, hunk);
        } else {
            total += 1 + (long long)hunk->line_count;
        }
    }
    if (app->diff_patch.binary && app->diff_patch.line_count == 0) {
        total++;
    }
    if (app->diff_patch.truncated_line) {
        total++;
    }
    if (app->diff_patch.unsupported_combined) {
        total++;
    }
    app->diff_cached_total[!!sbs] = total;
    return total;
}

const char *diff_entry_parent(const PgDiffFileEntry *entry,
                              size_t *len)
{
    const char *slash = strrchr(entry->path, '/');

    if (!slash) {
        *len = 0;
        return entry->path;
    }
    *len = (size_t)(slash - entry->path);
    return entry->path;
}

int diff_dir_is_collapsed(const App *app, const char *dir, size_t len)
{
    size_t i;

    for (i = 0; i < app->diff_collapsed_count; i++) {
        const char *name = app->diff_collapsed_dirs[i];

        if (strlen(name) == len && memcmp(name, dir, len) == 0) {
            return 1;
        }
    }
    return 0;
}

static void diff_dir_set_collapsed(App *app, const char *dir, size_t len,
                                   int collapsed)
{
    size_t i;

    for (i = 0; i < app->diff_collapsed_count; i++) {
        const char *name = app->diff_collapsed_dirs[i];

        if (strlen(name) == len && memcmp(name, dir, len) == 0) {
            if (!collapsed) {
                free(app->diff_collapsed_dirs[i]);
                if (i + 1 < app->diff_collapsed_count) {
                    memmove(&app->diff_collapsed_dirs[i],
                            &app->diff_collapsed_dirs[i + 1],
                            (app->diff_collapsed_count - i - 1) *
                                sizeof(char *));
                }
                app->diff_collapsed_count--;
            }
            return;
        }
    }
    if (collapsed) {
        char *copy;

        if (app->diff_collapsed_count == app->diff_collapsed_cap) {
            size_t new_cap = app->diff_collapsed_cap
                                 ? app->diff_collapsed_cap * 2
                                 : 8;
            char **new_data = realloc(app->diff_collapsed_dirs,
                                      new_cap * sizeof(char *));

            if (!new_data) {
                return;
            }
            app->diff_collapsed_dirs = new_data;
            app->diff_collapsed_cap = new_cap;
        }
        copy = malloc(len + 1);
        if (!copy) {
            return;
        }
        memcpy(copy, dir, len);
        copy[len] = '\0';
        app->diff_collapsed_dirs[app->diff_collapsed_count++] = copy;
    }
}

/* Reserve all entries and headers before swapping models. Expanding a
 * group then requires no allocation for rows. */
int reserve_diff_rows(App *app, const PgDiffMeta *fresh)
{
    PgDiffListRow *rows;
    size_t needed;
    size_t runs = 0;
    long long adds = 0, dels = 0;
    size_t i;

    {
        const char *prev_dir = NULL;
        size_t prev_len = 0;

        for (i = 0; i < fresh->count; i++) {
            size_t len;
            const PgDiffFileEntry *file = &fresh->files[i];
            const char *dir = diff_entry_parent(file, &len);

            accumulate_diff_counts(file, &adds, &dels);
            if (i == 0 || len != prev_len || memcmp(dir, prev_dir, len) != 0) {
                runs++;
                prev_dir = dir;
                prev_len = len;
            }
        }
    }

    if (fresh->count > SIZE_MAX / sizeof(*rows) - runs) {
        return 0;
    }
    needed = fresh->count + runs;
    if (needed > app->diff_row_cap) {
        rows = realloc(app->diff_rows, needed * sizeof(*rows));
        if (!rows) {
            return 0;
        }
        app->diff_rows = rows;
        app->diff_row_cap = needed;
    }
    app->diff_total_adds = adds;
    app->diff_total_dels = dels;
    app->diff_show_headers = runs > 1;
    return 1;
}

void diff_rebuild_rows(App *app)
{
    size_t i = 0;

    app->diff_row_count = 0;
    while (i < app->diff_meta.count) {
        size_t len;
        const char *dir = diff_entry_parent(&app->diff_meta.files[i], &len);
        size_t j = i + 1;
        size_t k;
        int collapsed = app->diff_show_headers &&
                        diff_dir_is_collapsed(app, dir, len);

        while (j < app->diff_meta.count) {
            size_t other_len;
            const char *other =
                diff_entry_parent(&app->diff_meta.files[j], &other_len);

            if (other_len != len || memcmp(other, dir, len) != 0) {
                break;
            }
            j++;
        }
        if (app->diff_show_headers) {
            PgDiffListRow row;

            memset(&row, 0, sizeof(row));
            row.is_header = 1;
            row.entry_index = i;
            row.dir = dir;
            row.dir_len = len;
            row.group_count = j - i;
            if (collapsed) {
                for (k = i; k < j; k++) {
                    accumulate_diff_counts(&app->diff_meta.files[k],
                                           &row.group_adds, &row.group_dels);
                }
            }
            app->diff_rows[app->diff_row_count++] = row;
        }
        if (!collapsed) {
            for (k = i; k < j; k++) {
                PgDiffListRow row;

                memset(&row, 0, sizeof(row));
                row.entry_index = k;
                row.dir = dir;
                row.dir_len = len;
                row.group_count = j - i;
                app->diff_rows[app->diff_row_count++] = row;
            }
        }
        i = j;
    }
}

long long diff_row_for_entry(App *app, size_t entry)
{
    size_t i;

    for (i = 0; i < app->diff_row_count; i++) {
        if (!app->diff_rows[i].is_header &&
            app->diff_rows[i].entry_index == entry) {
            return (long long)i;
        }
    }
    return -1;
}

static int diff_expand_entry_group(App *app, size_t entry)
{
    size_t len;
    const char *dir;

    if (entry >= app->diff_meta.count) {
        return 0;
    }
    dir = diff_entry_parent(&app->diff_meta.files[entry], &len);
    if (!diff_dir_is_collapsed(app, dir, len)) {
        return 0;
    }
    diff_dir_set_collapsed(app, dir, len, 0);
    diff_rebuild_rows(app);
    return 1;
}

void clamp_diff_scrolls(App *app)
{
    int sidebar_w;
    int diff_x;
    int diff_w;
    int tree_visible;
    int sbs;
    long long visible;
    long long maximum;

    if (!app->diff_loaded) {
        return;
    }
    diff_geometry(app, &sidebar_w, &diff_x, &diff_w, &tree_visible, &sbs);
    visible = content_height() - app->diff_top_offset - 1;
    if (visible < 0) {
        visible = 0;
    }
    maximum = (long long)(app->diff_row_count > 0
                              ? app->diff_row_count
                              : app->diff_meta.count) -
              visible;
    if (maximum < 0) {
        maximum = 0;
    }
    if (app->diff_file_scroll > maximum) {
        app->diff_file_scroll = maximum;
    }
    if (app->diff_file_scroll < 0) {
        app->diff_file_scroll = 0;
    }
    app->diff_total_rows = diff_display_total(app, sbs);
    maximum = app->diff_total_rows -
              (content_height() - app->diff_top_offset);
    if (maximum < 0) {
        maximum = 0;
    }
    if (app->diff_scroll_restore_pending && !app->diff_patch_loaded) {
        /* A refresh restored the previous offsets; wait for the new patch
         * to arrive and clamp vertical/horizontal offsets there. */
        if (app->diff_scroll < 0) {
            app->diff_scroll = 0;
        }
        if (app->diff_hscroll < 0) {
            app->diff_hscroll = 0;
        }
        return;
    }
    if (app->diff_scroll > maximum) {
        app->diff_scroll = maximum;
    }
    if (app->diff_scroll < 0) {
        app->diff_scroll = 0;
    }
    if (app->diff_hscroll < 0) {
        app->diff_hscroll = 0;
    }
    if ((size_t)app->diff_hscroll > app->diff_max_line_width) {
        app->diff_hscroll = (long long)app->diff_max_line_width;
    }
}

static void ensure_diff_file_visible(App *app)
{
    long long visible = content_height() - app->diff_top_offset - 1;
    long long row;

    if (!app->diff_has_selection || visible <= 0) {
        clamp_diff_scrolls(app);
        return;
    }
    /* Landing on a file (search, status, cross-file navigation, refresh)
     * expands its directory group so the selection is visible. */
    (void)diff_expand_entry_group(app, app->diff_selected);
    row = diff_row_for_entry(app, app->diff_selected);
    if (row < 0) {
        clamp_diff_scrolls(app);
        return;
    }
    if (row < app->diff_file_scroll) {
        app->diff_file_scroll = row;
    } else if (row >= app->diff_file_scroll + visible) {
        app->diff_file_scroll = row - visible + 1;
    }
    clamp_diff_scrolls(app);
}

void diff_ensure_cursor_visible(App *app)
{
    long long visible = content_height() - app->diff_top_offset - 1;

    if (visible <= 0) {
        clamp_diff_scrolls(app);
        return;
    }
    if (app->diff_cursor_row < 0) {
        app->diff_cursor_row =
            app->diff_has_selection
                ? diff_row_for_entry(app, app->diff_selected)
                : 0;
    }
    if (app->diff_cursor_row < app->diff_file_scroll) {
        app->diff_file_scroll = app->diff_cursor_row;
    } else if (app->diff_cursor_row >=
               app->diff_file_scroll + visible) {
        app->diff_file_scroll =
            app->diff_cursor_row - visible + 1;
    }
    clamp_diff_scrolls(app);
}

void diff_toggle_directory(App *app, const char *dir, size_t len)
{
    int was_collapsed = diff_dir_is_collapsed(app, dir, len);
    long long cursor_before = app->diff_cursor_row;
    int cursor_on_header =
        cursor_before >= 0 &&
        cursor_before < (long long)app->diff_row_count &&
        app->diff_rows[cursor_before].is_header &&
        app->diff_rows[cursor_before].dir_len == len &&
        memcmp(app->diff_rows[cursor_before].dir, dir, len) == 0;
    size_t i;
    size_t fallback = (size_t)-1;
    size_t previous = (size_t)-1;

    diff_dir_set_collapsed(app, dir, len, !was_collapsed);
    diff_rebuild_rows(app);
    if (!was_collapsed && app->diff_has_selection &&
        diff_row_for_entry(app, app->diff_selected) < 0) {
        for (i = 0; i < app->diff_row_count; i++) {
            size_t entry;

            if (app->diff_rows[i].is_header) {
                continue;
            }
            entry = app->diff_rows[i].entry_index;
            if (entry > app->diff_selected && fallback == (size_t)-1) {
                fallback = entry;
            }
            if (entry < app->diff_selected) {
                previous = entry;
            }
        }
        if (fallback == (size_t)-1) {
            fallback = previous;
        }
        if (fallback != (size_t)-1 &&
            fallback != app->diff_selected) {
            select_diff_entry(app, fallback);
            if (cursor_on_header) {
                app->diff_cursor_row = cursor_before;
                diff_ensure_cursor_visible(app);
            }
            return;
        }
    }
    if (cursor_on_header) {
        app->diff_cursor_row = cursor_before;
        diff_ensure_cursor_visible(app);
    } else if (app->diff_has_selection) {
        ensure_diff_file_visible(app);
        app->diff_cursor_row =
            diff_row_for_entry(app, app->diff_selected);
    } else {
        clamp_diff_scrolls(app);
    }
}

static int append_diff_match(App *app, int is_patch_line, size_t index)
{
    if (app->diff_match_count == app->diff_match_cap) {
        size_t cap = app->diff_match_cap ? app->diff_match_cap * 2 : 16;
        DiffMatch *matches = realloc(app->diff_matches, cap * sizeof(*matches));
        if (!matches) {
            app->diff_match_count = 0;
            set_status_error_owned(app, strdup("Cannot allocate diff matches"));
            return 0;
        }
        app->diff_matches = matches;
        app->diff_match_cap = cap;
    }
    app->diff_matches[app->diff_match_count++] = (DiffMatch){is_patch_line, index};
    return 1;
}

static int recompute_diff_matches(App *app)
{
    size_t i;

    app->diff_match_count = 0;
    app->diff_search_cursor = -1;
    if (!app->diff_loaded || !app->confirmed_query ||
        app->confirmed_query[0] == '\0') {
        return 1;
    }
    for (i = 0; i < app->diff_meta.count; i++) {
        const PgDiffFileEntry *entry = &app->diff_meta.files[i];
        if (pg_ascii_case_insensitive_contains(entry->path,
                                               app->confirmed_query) ||
            (entry->orig_path &&
             pg_ascii_case_insensitive_contains(entry->orig_path,
                                                app->confirmed_query))) {
            if (!append_diff_match(app, 0, i)) {
                return 0;
            }
        }
    }
    if (app->diff_patch_loaded && app->diff_patch_path &&
        app->diff_has_selection &&
        app->diff_selected < app->diff_meta.count &&
        strcmp(app->diff_patch_path,
               app->diff_meta.files[app->diff_selected].path) == 0) {
        for (i = 0; i < app->diff_patch.line_count; i++) {
            if (pg_ascii_case_insensitive_contains(
                    app->diff_patch.lines[i].text, app->confirmed_query)) {
                if (!append_diff_match(app, 1, i)) {
                    return 0;
                }
            }
        }
    }
    return 1;
}

void show_diff_search_status(App *app)
{
    char *message;

    if (!app->confirmed_query) {
        return;
    }
    message = dup_printf("Search \"%s\": %zu match(es) in loaded diff",
                         app->confirmed_query, app->diff_match_count);
    set_status_owned(app, message, 0);
}

static long long unified_index_for_patch_line(App *app, size_t line_index)
{
    long long total = (long long)diff_rendered_header_count(app);
    size_t h;

    if (app->diff_patch.hunk_count == 0) {
        return total + (long long)line_index; /* preview lines */
    }

    for (h = 0; h < app->diff_patch.hunk_count; h++) {
        const PgDiffHunk *hunk = &app->diff_patch.hunks[h];
        if (line_index < hunk->first_line + hunk->line_count) {
            return total + 1 + (long long)(line_index - hunk->first_line);
        }
        total += 1 + (long long)hunk->line_count;
    }
    return total;
}

static long long sbs_row_for_patch_line(App *app, size_t line_index)
{
    long long total = (long long)diff_rendered_header_count(app);
    size_t h;

    for (h = 0; h < app->diff_patch.hunk_count; h++) {
        const PgDiffHunk *hunk = &app->diff_patch.hunks[h];
        size_t end = hunk->first_line + hunk->line_count;
        PgDiffLayout layout = {0};

        if (line_index >= hunk->first_line && line_index < end) {
            for (size_t i = hunk->first_line; i <= line_index; i++) {
                pg_diff_layout_step(&layout, app->diff_patch.lines[i].kind);
            }
            return total + 1 + (long long)layout.last;
        }
        total += 1 + (long long)pg_diff_sbs_rows(&app->diff_patch, hunk);
    }
    return total;
}

void select_diff_entry(App *app, size_t index)
{
    int changed;

    if (index >= app->diff_meta.count) {
        return;
    }
    changed = !app->diff_has_selection || app->diff_selected != index;
    app->diff_selected = index;
    app->diff_has_selection = 1;
    ensure_diff_file_visible(app);
    app->diff_cursor_row = diff_row_for_entry(app, index);
    if (changed) {
        app->diff_scroll = 0;
        app->diff_hscroll = 0;
        app->diff_pending_bottom = 0;
        app->diff_scroll_restore_pending = 0;
        start_diff_load_for_selected(app);
    }
}

long long diff_max_scroll(App *app)
{
    int sidebar_w;
    int diff_x;
    int diff_w;
    int tree_visible;
    int sbs;
    long long maximum;

    if (!app->diff_loaded) {
        return 0;
    }
    diff_geometry(app, &sidebar_w, &diff_x, &diff_w, &tree_visible, &sbs);
    maximum = diff_display_total(app, sbs) -
              (content_height() - app->diff_top_offset);
    return maximum < 0 ? 0 : maximum;
}

void diff_cross_to_next_file(App *app)
{
    if (app->diff_has_selection &&
        app->diff_selected + 1 < app->diff_meta.count) {
        select_diff_entry(app, app->diff_selected + 1);
        app->diff_pending_bottom = 0;
    }
}

void diff_cross_to_prev_file(App *app)
{
    if (app->diff_has_selection && app->diff_selected > 0) {
        select_diff_entry(app, app->diff_selected - 1);
        app->diff_pending_bottom = 1;
    }
}

void diff_go_to_last_file(App *app)
{
    clear_status(app);
    if (app->diff_meta.count == 0) {
        return;
    }
    if (!app->diff_has_selection ||
        app->diff_selected + 1 < app->diff_meta.count) {
        select_diff_entry(app, app->diff_meta.count - 1);
        app->diff_pending_bottom = 1;
    } else {
        app->diff_scroll = (long long)1 << 40;
        clamp_diff_scrolls(app);
    }
}

void diff_go_to_first_file(App *app)
{
    clear_status(app);
    if (app->diff_meta.count == 0) {
        return;
    }
    if (!app->diff_has_selection || app->diff_selected > 0) {
        select_diff_entry(app, 0);
    } else {
        app->diff_scroll = 0;
    }
}

static void apply_diff_match(App *app, const DiffMatch *match)
{
    int sidebar_w;
    int diff_x;
    int diff_w;
    int tree_visible;
    int sbs;

    if (!match->is_patch_line) {
        app->diff_focus_file = 1;
        select_diff_entry(app, match->index);
        return;
    }
    app->diff_focus_file = 0;
    diff_geometry(app, &sidebar_w, &diff_x, &diff_w, &tree_visible, &sbs);
    if (sbs && app->diff_patch.hunk_count > 0) {
        app->diff_scroll = sbs_row_for_patch_line(app, match->index);
    } else {
        app->diff_scroll = unified_index_for_patch_line(app, match->index);
    }
    clamp_diff_scrolls(app);
}

void jump_diff_hunk(App *app, int forward)
{
    int sidebar_w;
    int diff_x;
    int diff_w;
    int tree_visible;
    int sbs;
    size_t h;
    long long found = -1;

    if (!app->diff_patch_loaded) {
        return;
    }
    diff_geometry(app, &sidebar_w, &diff_x, &diff_w, &tree_visible, &sbs);
    long long total = (long long)diff_rendered_header_count(app);
    for (h = 0; h < app->diff_patch.hunk_count; h++) {
        const PgDiffHunk *hunk = &app->diff_patch.hunks[h];

        if (forward && total > app->diff_scroll) {
            found = total;
            break;
        }
        if (!forward) {
            if (total >= app->diff_scroll) {
                break;
            }
            found = total;
        }
        total += 1 + (long long)(sbs ? pg_diff_sbs_rows(&app->diff_patch, hunk)
                                      : hunk->line_count);
    }
    if (found >= 0) {
        app->diff_focus_file = 0;
        app->diff_scroll = found;
        clamp_diff_scrolls(app);
    } else if (forward && app->diff_has_selection &&
               app->diff_selected + 1 < app->diff_meta.count) {
        diff_cross_to_next_file(app);
    } else if (!forward && app->diff_has_selection &&
               app->diff_selected > 0) {
        diff_cross_to_prev_file(app);
    } else {
        set_status(app, forward ? "No more hunks" : "No previous hunk");
    }
}

void search_confirm_diff(App *app)
{
    app->search_editing = 0;
    free(app->confirmed_query);
    app->confirmed_query = strdup(app->edit_buffer);
    if (!recompute_diff_matches(app)) {
        return;
    }
    if (app->diff_match_count == 0) {
        char *message = dup_printf(
            "No matches for \"%s\" in loaded diff",
            app->confirmed_query ? app->confirmed_query : "");
        set_status_owned(app, message, 0);
        return;
    }
    apply_diff_match(app, &app->diff_matches[0]);
    app->diff_search_cursor = 0;
    show_diff_search_status(app);
}

void search_jump_diff(App *app, int forward)
{
    size_t target_index;

    if (!app->confirmed_query) {
        if (!app->diff_focus_file) {
            jump_diff_hunk(app, forward);
        } else {
            set_status(app, "No active search; press / to search");
        }
        return;
    }
    if (app->diff_match_count == 0) {
        char *message =
            dup_printf("No matches for \"%s\" in loaded diff",
                       app->confirmed_query);
        set_status_owned(app, message, 0);
        return;
    }
    if (forward) {
        if (app->diff_search_cursor < 0 ||
            app->diff_search_cursor + 1 >= (long long)app->diff_match_count) {
            target_index = 0;
        } else {
            target_index = (size_t)(app->diff_search_cursor + 1);
        }
    } else {
        if (app->diff_search_cursor <= 0) {
            target_index = app->diff_match_count - 1;
        } else {
            target_index = (size_t)(app->diff_search_cursor - 1);
        }
    }
    apply_diff_match(app, &app->diff_matches[target_index]);
    app->diff_search_cursor = (long long)target_index;
    show_diff_search_status(app);
}

int load_diff_metadata(App *app, const char *select_path)
{
    PgDiffMeta fresh;
    char *error = NULL;
    size_t i;

    pg_diff_worker_cancel(&app->worker);
    if (pg_diff_fetch_metadata(&app->diff_options, &fresh, &error) != 0) {
        set_status_error_owned(app, error);
        return 0;
    }
    if (!reserve_diff_rows(app, &fresh)) {
        pg_diff_meta_free(&fresh);
        set_status_error_owned(app, strdup("Cannot allocate diff rows"));
        return 0;
    }
    pg_diff_meta_free(&app->diff_meta);
    app->diff_meta = fresh;
    app->diff_loaded = 1;
    diff_rebuild_rows(app);
    app->diff_selected = 0;
    app->diff_has_selection = app->diff_meta.count > 0;
    if (select_path && app->diff_has_selection) {
        for (i = 0; i < app->diff_meta.count; i++) {
            if (strcmp(app->diff_meta.files[i].path, select_path) == 0) {
                app->diff_selected = i;
                break;
            }
        }
    }
    app->diff_file_scroll = 0;
    app->diff_scroll = 0;
    app->diff_hscroll = 0;
    app->diff_focus_file = COLS >= 80;
    reset_diff_patch_state(app);
    ensure_diff_file_visible(app);
    app->diff_cursor_row =
        app->diff_has_selection
            ? diff_row_for_entry(app, app->diff_selected)
            : -1;
    recompute_diff_matches(app);
    if (app->diff_has_selection) {
        start_diff_load_for_selected(app);
    }
    app->dirty_views &= ~(1u << PG_VIEW_DIFF);
    return 1;
}

void clear_search_silent(App *app)
{
    free(app->confirmed_query);
    app->confirmed_query = NULL;
    app->search_editing = 0;
    app->match_count = 0;
    app->status_match_count = 0;
    app->diff_match_count = 0;
    app->diff_search_cursor = -1;
}

int open_diff_for_status_entry(App *app, const PgStatusEntry *entry)
{
    int keep_no_highlight;

    if (entry->group == PG_STATUS_GROUP_CONFLICTED) {
        set_status(app, "Conflicts stay read-only here; resolve with Git");
        return 0;
    }
    pg_diff_worker_cancel(&app->worker);
    keep_no_highlight = app->diff_options.no_highlight;
    free(app->diff_options.preview_path);
    pg_diff_options_init(&app->diff_options);
    app->diff_options.no_highlight = keep_no_highlight;

    app->diff_options.mode = entry->group == PG_STATUS_GROUP_STAGED
                                 ? PG_DIFF_STAGED
                                 : PG_DIFF_UNSTAGED;
    if (entry->group == PG_STATUS_GROUP_UNTRACKED) {
        app->diff_options.include_untracked = 1;
    }
    if (!load_diff_metadata(app, entry->path)) {
        return 0;
    }
    clear_search_silent(app);
    app->view = PG_VIEW_DIFF;
    app->diff_top_offset = branch_rows();
    app->diff_focus_file = 0;
    clear_status(app);
    if (!app->diff_has_selection ||
        strcmp(app->diff_meta.files[app->diff_selected].path,
               entry->path) != 0) {
        set_status(app, "File no longer has those changes");
    }
    return 1;
}
