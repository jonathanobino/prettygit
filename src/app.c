#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include "app.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>

#include <ncurses.h>

#include "diff_query.h"
#include "event_input.h"
#include "git_process.h"
#include "highlight.h"
#include "inspect_query.h"
#include "status_query.h"
#include "text_util.h"

#include <pthread.h>

#define PG_PAIR_HASH 1
#define PG_PAIR_GRAPH 2
#define PG_PAIR_ERROR 3
#define PG_PAIR_ADD 4
#define PG_PAIR_WARN 5
#define PG_PAIR_SYNTAX_TYPE 6
/* Diff line backgrounds: custom-mode pairs 10..19 (plain, keyword, string,
 * number, type for add then delete); basic-mode pairs 10 (add) and 11
 * (delete) with black foregrounds. Custom colors 8/9 are the dark tints. */
#define PG_PAIR_ADD_BG_PLAIN 10
#define PG_PAIR_ADD_BG_KEYWORD 11
#define PG_PAIR_ADD_BG_STRING 12
#define PG_PAIR_ADD_BG_NUMBER 13
#define PG_PAIR_ADD_BG_TYPE 14
#define PG_PAIR_DEL_BG_PLAIN 15
#define PG_PAIR_DEL_BG_KEYWORD 16
#define PG_PAIR_DEL_BG_STRING 17
#define PG_PAIR_DEL_BG_NUMBER 18
#define PG_PAIR_DEL_BG_TYPE 19
#define PG_PAIR_DEL_BG_BASIC 11
#define PG_COLOR_ADD_BG 16
#define PG_COLOR_DEL_BG 17
#define PG_COLOR_FG_PLAIN 18
#define PG_COLOR_FG_KEYWORD 19
#define PG_COLOR_FG_STRING 20
#define PG_COLOR_FG_TYPE 21
#define PG_COLOR_FG_NUMBER 22
#define PG_PAIR_SELECTED 20
#define PG_PAIR_SELECTED_META 21
#define PG_PAIR_SELECTED_HASH 22
#define PG_PAIR_GRAPH_LOG 23
#define PG_COLOR_HASH_FG 23
#define PG_COLOR_SELECT_BG 24
#define PG_COLOR_SELECT_FG 25
#define PG_COLOR_SELECT_META 26
#define PG_COLOR_GRAPH_LOG 27
#define PG_DIFF_BG_NORMAL 0
#define PG_DIFF_BG_ADD 1
#define PG_DIFF_BG_DELETE 2

#define PG_EDIT_MAX 255

enum LoadResult {
    LOAD_OK = 0,
    LOAD_NO_MORE = 1,
    LOAD_FAILED = 2
};

/* One row of the status view: a group header or a grouped entry. */
typedef struct {
    int is_header;
    PgStatusGroup group;
    size_t entry_index; /* valid when !is_header */
    size_t group_count; /* valid when is_header */
} PgStatusRow;

/* One diff search target: a file-list entry or a patch line. */
typedef struct {
    int is_patch_line;
    size_t index; /* entry index, or patch line index */
} DiffMatch;

/* One row of the diff file list: a directory header or a file entry.
 * dir/dir_len point into the first entry path of the run (owned by
 * diff_meta); entry_index is valid when !is_header. */
typedef struct {
    int is_header;
    size_t entry_index;
    const char *dir;
    size_t dir_len;
    size_t group_count;
} PgDiffListRow;

/* One asynchronous patch-load job, owned by the worker until posted to
 * the app mailbox, then by the main thread. */
typedef struct DiffJob {
    unsigned long long id;
    PgDiffOptions options; /* shallow copy; preview_path borrowed from App */
    char *path;
    char *orig_path;
    int is_untracked;
    atomic_bool cancel;
    PgDiffPatch patch;
    char *error;
    int result;
    struct App_s *owner;
} DiffJob;

typedef enum {
    PG_SB_NONE = 0,
    PG_SB_LOG,
    PG_SB_STATUS,
    PG_SB_FILE_LIST,
    PG_SB_PATCH,
    PG_SB_MESSAGE,
    PG_SB_HELP
} PgScrollbarTarget;

typedef struct App_s {
    PgLogOptions options; /* shallow copy; arrays borrowed from caller */
    int empty_repository;
    PgView view;
    int log_loaded;

    /* Bounded window of consecutive history pages. */
    PgPage *pages;
    size_t page_count;
    size_t page_cap;
    size_t first_offset; /* global commit index of pages[0] */

    int has_selection;
    size_t selected; /* global commit index */
    long long scroll_line;

    /* Search (loaded window only). */
    int search_editing;
    char edit_buffer[PG_EDIT_MAX + 1];
    size_t edit_length;
    char *confirmed_query;
    size_t *matches; /* global commit indices, ascending */
    size_t match_count;
    size_t match_cap;

    /* Status view data (loaded lazily on first entry, then retained). */
    PgStatus status;
    int status_loaded;
    int group_collapsed[PG_STATUS_GROUP_COUNT];
    PgStatusRow *status_rows;
    size_t status_row_count;
    size_t status_row_cap;
    int status_has_selection;
    size_t status_selected_row;
    long long status_scroll;
    size_t *status_matches; /* entry indices, ascending */
    size_t status_match_count;
    size_t status_match_cap;

    /* Diff view state. diff_options is a shallow copy (revision/pathspec
     * arrays borrowed from the caller); preview_path, when set by the app
     * itself (status untracked preview), is owned and freed by the app.
     * base_diff_options is the caller's original diff scope, restored
     * when leaving the inspector. */
    PgDiffOptions diff_options;
    PgDiffOptions base_diff_options;
    PgCommitInfo inspector;
    int inspector_has_info;
    PgView prev_view;
    const char **inspector_revisions;
    int message_mode;
    long long message_scroll;
    int inspector_hash_x;
    int diff_top_offset;
    PgDiffMeta diff_meta;
    int diff_loaded;
    int diff_has_selection;
    size_t diff_selected;
    long long diff_cursor_row;
    PgDiffListRow *diff_rows;
    size_t diff_row_count;
    size_t diff_row_cap;
    int diff_show_headers;
    char **diff_collapsed_dirs;
    size_t diff_collapsed_count;
    size_t diff_collapsed_cap;
    long long diff_file_scroll;
    long long diff_scroll;
    long long diff_hscroll;
    size_t diff_max_line_width;
    int diff_focus_file;
    int diff_tree_visible;
    int diff_tree_manual;
    int diff_sidebar_w_override;
    int diff_layout_sbs_pref;
    int diff_layout_manual;
    int diff_highlight;
    int diff_bg_custom;
    int selection_custom;
    int diff_light_theme;
    PgDiffPatch diff_patch;
    int diff_patch_loaded;
    char *diff_patch_path;
    char *diff_patch_error;
    PgLang diff_lang;
    /* Async patch loading (one cancellable worker, mailbox + self-pipe). */
    pthread_t diff_thread;
    int diff_thread_started;
    int diff_worker_active;
    int diff_pipe[2];
    pthread_mutex_t diff_mutex;
    void *diff_mailbox; /* DiffJob* posted by the worker */
    void *diff_job;     /* DiffJob* currently running (for cancel) */
    unsigned long long diff_request_seq;
    unsigned long long diff_loading_id;
    int diff_loading;
    int diff_pending_bottom;
    DiffMatch *diff_matches;
    size_t diff_match_count;
    size_t diff_match_cap;
    long long diff_search_cursor;

    char *status_message;
    int status_is_error;

    int help_mode;
    long long help_scroll;
    PgScrollbarTarget scrollbar_drag;
    int scrollbar_grab_offset;
    long long log_total_rows;
    long long diff_total_rows;
    long long message_total_rows;

    int colors_ready;
    int quit;
} App;

static int load_diff_metadata(App *app, const char *select_path);
static int open_diff_for_status_entry(App *app, const PgStatusEntry *entry);
static void cancel_and_join_diff_worker(App *app);
static void clamp_diff_scrolls(App *app);
static long long diff_max_scroll(App *app);
static void search_confirm_diff(App *app);
static void search_jump_diff(App *app, int forward);
static void show_diff_search_status(App *app);
static void handle_diff_mouse(App *app, const PgInputEvent *event);
static void refresh_diff(App *app);
static int handle_diff_char(App *app, uint32_t cp);
static void handle_diff_special(App *app, PgSpecialKey special);
static void select_diff_entry(App *app, size_t index);
static int number_width(long long value);

static volatile sig_atomic_t stop_requested = 0;
static volatile sig_atomic_t resize_requested = 0;

static void handle_stop_signal(int signo)
{
    (void)signo;
    stop_requested = 1;
}

static void handle_resize_signal(int signo)
{
    (void)signo;
    resize_requested = 1;
}

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

static char *dup_printf(const char *format, ...)
{
    va_list args;
    va_list copy;
    int needed;
    char *buffer;

    va_start(args, format);
    va_copy(copy, args);
    needed = vsnprintf(NULL, 0, format, copy);
    va_end(copy);
    if (needed < 0) {
        va_end(args);
        return NULL;
    }
    buffer = malloc((size_t)needed + 1);
    if (!buffer) {
        va_end(args);
        return NULL;
    }
    vsnprintf(buffer, (size_t)needed + 1, format, args);
    va_end(args);
    return buffer;
}

static void set_status_owned(App *app, char *message, int is_error)
{
    free(app->status_message);
    app->status_message = message;
    app->status_is_error = is_error;
}

static void set_status(App *app, const char *message)
{
    set_status_owned(app, message ? strdup(message) : NULL, 0);
}

static void set_status_error_owned(App *app, char *message)
{
    set_status_owned(app, message, 1);
}

static void clear_status(App *app)
{
    free(app->status_message);
    app->status_message = NULL;
    app->status_is_error = 0;
}

static size_t page_display_lines(const PgPage *page)
{
    size_t lines = 0;
    size_t i;

    for (i = 0; i < page->row_count; i++) {
        lines += page->rows[i].is_commit ? 2 : 1;
    }
    return lines;
}

static size_t window_commit_total(const App *app)
{
    size_t total = 0;
    size_t i;

    for (i = 0; i < app->page_count; i++) {
        total += app->pages[i].commit_count;
    }
    return total;
}

/* Day grouping is a display-only layer: a commit starts a group when its
 * cached local date differs from the previous displayed commit's date.
 * Ordering, selection indices and paging are commit-based and unaffected. */
static int commit_starts_day_group(const App *app, const PgCommit *commit,
                                   const PgCommit *previous)
{
    if (!app->options.group_by_day || !commit) {
        return 0;
    }
    if (!previous) {
        return 1;
    }
    return previous->date_valid != commit->date_valid ||
           previous->date_year != commit->date_year ||
           previous->date_yday != commit->date_yday;
}

static long long window_display_lines(const App *app)
{
    long long total = 0;
    size_t i;
    size_t c;
    const PgCommit *previous = NULL;

    for (i = 0; i < app->page_count; i++) {
        total += (long long)page_display_lines(&app->pages[i]);
        if (app->options.group_by_day) {
            for (c = 0; c < app->pages[i].commit_count; c++) {
                const PgCommit *commit = &app->pages[i].commits[c];
                if (commit_starts_day_group(app, commit, previous)) {
                    total++;
                }
                previous = commit;
            }
        }
    }
    return total;
}

static int commit_in_window(const App *app, unsigned long long global_index)
{
    unsigned long long start = app->first_offset;
    unsigned long long end = start + window_commit_total(app);
    return global_index >= start && global_index < end;
}

/* Commit pointer for a global index inside the window, or NULL. */
static const PgCommit *commit_at(const App *app, size_t global_index)
{
    size_t remaining = global_index;
    size_t i;

    if (global_index < app->first_offset) {
        return NULL;
    }
    remaining -= app->first_offset;
    for (i = 0; i < app->page_count; i++) {
        if (remaining < app->pages[i].commit_count) {
            return &app->pages[i].commits[remaining];
        }
        remaining -= app->pages[i].commit_count;
    }
    return NULL;
}

static long long display_line_for_commit(const App *app, size_t global_index)
{
    long long line = 0;
    size_t global = app->first_offset;
    size_t p;
    size_t r;
    const PgCommit *previous = NULL;

    for (p = 0; p < app->page_count; p++) {
        for (r = 0; r < app->pages[p].row_count; r++) {
            const PgCommit *commit;
            if (!app->pages[p].rows[r].is_commit) {
                line++;
                continue;
            }
            commit = &app->pages[p].commits[app->pages[p].rows[r].commit_index];
            if (commit_starts_day_group(app, commit, previous)) {
                line++;
            }
            if (global == global_index) {
                return line;
            }
            previous = commit;
            global++;
            line += 2;
        }
    }
    return -1;
}

/* Global index of the commit under a display line, or -1. Graph connector
 * rows belong to the following commit (or the previous one at the end). */
static long long commit_at_display_line(const App *app, long long target_line)
{
    long long line = 0;
    size_t global = app->first_offset;
    size_t total_end = app->first_offset + window_commit_total(app);
    size_t p;
    size_t r;
    const PgCommit *previous = NULL;

    for (p = 0; p < app->page_count; p++) {
        for (r = 0; r < app->pages[p].row_count; r++) {
            const PgCommit *commit;
            if (!app->pages[p].rows[r].is_commit) {
                if (line == target_line) {
                    if (global < total_end) {
                        return (long long)global;
                    }
                    if (global > app->first_offset) {
                        return (long long)(global - 1);
                    }
                    return -1;
                }
                line++;
                continue;
            }
            commit = &app->pages[p].commits[app->pages[p].rows[r].commit_index];
            if (commit_starts_day_group(app, commit, previous)) {
                if (line == target_line) {
                    return -1; /* day headers are non-selectable */
                }
                line++;
            }
            if (target_line == line || target_line == line + 1) {
                return (long long)global;
            }
            previous = commit;
            global++;
            line += 2;
        }
    }
    return -1;
}

static int content_height(void)
{
    if (LINES > 1) {
        return LINES - 1;
    }
    return 0;
}

static void clamp_scroll(App *app)
{
    long long total = window_display_lines(app);
    long long maximum = total - content_height();

    app->log_total_rows = total;

    if (maximum < 0) {
        maximum = 0;
    }
    if (app->scroll_line > maximum) {
        app->scroll_line = maximum;
    }
    if (app->scroll_line < 0) {
        app->scroll_line = 0;
    }
}

static void ensure_selected_visible(App *app)
{
    long long line;
    int visible = content_height();

    if (!app->has_selection || visible <= 0) {
        return;
    }
    line = display_line_for_commit(app, app->selected);
    if (line < 0) {
        return;
    }
    if (line < app->scroll_line) {
        app->scroll_line = line;
    } else if (line + 1 > app->scroll_line + visible - 1) {
        app->scroll_line = line + 2 - visible;
    }
    clamp_scroll(app);
}

/* ------------------------------------------------------------------ */
/* Search over the loaded window                                       */
/* ------------------------------------------------------------------ */

static void recompute_log_matches(App *app)
{
    size_t global = app->first_offset;
    size_t p;
    size_t i;

    app->match_count = 0;
    if (!app->confirmed_query || app->confirmed_query[0] == '\0') {
        return;
    }
    for (p = 0; p < app->page_count; p++) {
        for (i = 0; i < app->pages[p].commit_count; i++, global++) {
            if (pg_commit_matches_query(&app->pages[p].commits[i],
                                        app->confirmed_query)) {
                if (app->match_count == app->match_cap) {
                    size_t new_cap = app->match_cap ? app->match_cap * 2 : 16;
                    size_t *new_data = realloc(app->matches,
                                               new_cap * sizeof(size_t));
                    if (!new_data) {
                        return;
                    }
                    app->matches = new_data;
                    app->match_cap = new_cap;
                }
                app->matches[app->match_count++] = global;
            }
        }
    }
}

static void show_log_search_status(App *app)
{
    char *message;

    if (!app->confirmed_query) {
        return;
    }
    message = dup_printf("Search \"%s\": %zu match(es) in loaded commits",
                         app->confirmed_query, app->match_count);
    set_status_owned(app, message, 0);
}

/* ------------------------------------------------------------------ */
/* Window loading / eviction                                           */
/* ------------------------------------------------------------------ */

static void free_window_pages(App *app)
{
    size_t i;

    for (i = 0; i < app->page_count; i++) {
        pg_page_free(&app->pages[i]);
    }
    free(app->pages);
    app->pages = NULL;
    app->page_count = 0;
    app->page_cap = 0;
}

static int fetch_page_into(App *app, size_t offset, PgPage *page)
{
    char *error = NULL;

    if (pg_log_fetch_page(&app->options, offset, page, &error) != 0) {
        set_status_error_owned(app, error);
        return LOAD_FAILED;
    }
    return LOAD_OK;
}

/* Replace the whole window with the single page at offset. */
static int replace_window_with_page(App *app, size_t offset)
{
    PgPage page;
    int result = fetch_page_into(app, offset, &page);

    if (result != LOAD_OK) {
        return result;
    }
    free_window_pages(app);
    app->pages = malloc(sizeof(PgPage));
    if (!app->pages) {
        pg_page_free(&page);
        set_status(app, "out of memory");
        return LOAD_FAILED;
    }
    app->pages[0] = page;
    app->page_count = 1;
    app->page_cap = 1;
    app->first_offset = offset;
    recompute_log_matches(app);
    return LOAD_OK;
}

static int load_next_page(App *app, long long *evicted_lines_out)
{
    PgPage page;
    size_t offset;
    int result;

    if (evicted_lines_out) {
        *evicted_lines_out = 0;
    }
    if (app->page_count == 0) {
        return replace_window_with_page(app, 0);
    }
    if (!app->pages[app->page_count - 1].has_more) {
        return LOAD_NO_MORE;
    }
    offset = app->first_offset + app->page_count * PG_LOG_PAGE_SIZE;
    result = fetch_page_into(app, offset, &page);
    if (result != LOAD_OK) {
        return result;
    }
    if (app->page_count == app->page_cap) {
        size_t new_cap = app->page_cap ? app->page_cap * 2 : 4;
        PgPage *new_pages = realloc(app->pages, new_cap * sizeof(PgPage));
        if (!new_pages) {
            pg_page_free(&page);
            set_status(app, "out of memory");
            return LOAD_FAILED;
        }
        app->pages = new_pages;
        app->page_cap = new_cap;
    }
    app->pages[app->page_count++] = page;
    if (app->page_count > PG_LOG_WINDOW_PAGES) {
        long long evicted = (long long)page_display_lines(&app->pages[0]);
        if (app->options.group_by_day && app->pages[0].commit_count > 0) {
            evicted++; /* the evicted page led the window: it had a header */
        }
        pg_page_free(&app->pages[0]);
        memmove(&app->pages[0], &app->pages[1],
                (app->page_count - 1) * sizeof(PgPage));
        app->page_count--;
        app->first_offset += PG_LOG_PAGE_SIZE;
        if (evicted_lines_out) {
            *evicted_lines_out = evicted;
        }
    }
    recompute_log_matches(app);
    return LOAD_OK;
}

static int load_prev_page(App *app, long long *added_lines_out)
{
    PgPage page;
    size_t offset;
    int result;

    if (added_lines_out) {
        *added_lines_out = 0;
    }
    if (app->page_count == 0) {
        return replace_window_with_page(app, 0);
    }
    if (app->first_offset == 0) {
        return LOAD_NO_MORE;
    }
    if (app->first_offset < PG_LOG_PAGE_SIZE) {
        return LOAD_NO_MORE;
    }
    offset = app->first_offset - PG_LOG_PAGE_SIZE;
    result = fetch_page_into(app, offset, &page);
    if (result != LOAD_OK) {
        return result;
    }
    if (added_lines_out) {
        long long added = (long long)page_display_lines(&page);
        if (app->options.group_by_day && page.commit_count > 0) {
            added++; /* the new page becomes the window head: +1 header */
        }
        *added_lines_out = added;
    }
    if (app->page_count == app->page_cap) {
        size_t new_cap = app->page_cap ? app->page_cap * 2 : 4;
        PgPage *new_pages = realloc(app->pages, new_cap * sizeof(PgPage));
        if (!new_pages) {
            pg_page_free(&page);
            set_status(app, "out of memory");
            return LOAD_FAILED;
        }
        app->pages = new_pages;
        app->page_cap = new_cap;
    }
    memmove(&app->pages[1], &app->pages[0],
            app->page_count * sizeof(PgPage));
    app->pages[0] = page;
    app->page_count++;
    app->first_offset = offset;
    if (app->page_count > PG_LOG_WINDOW_PAGES) {
        pg_page_free(&app->pages[app->page_count - 1]);
        app->page_count--;
    }
    recompute_log_matches(app);
    return LOAD_OK;
}

/* Make the page holding global_index part of the retained window. */
static int ensure_commit_available(App *app, unsigned long long global_index)
{
    size_t page_offset;
    size_t next_offset;
    int result;

    if (commit_in_window(app, global_index)) {
        return LOAD_OK;
    }
    if (app->page_count > 0) {
        if (global_index < app->first_offset && app->first_offset == 0) {
            return LOAD_NO_MORE;
        }
        if (global_index >=
                app->first_offset + window_commit_total(app) &&
            !app->pages[app->page_count - 1].has_more) {
            return LOAD_NO_MORE; /* known end of history */
        }
    }
    page_offset = (size_t)(global_index / PG_LOG_PAGE_SIZE) * PG_LOG_PAGE_SIZE;
    if (app->page_count == 0) {
        result = replace_window_with_page(app, page_offset);
    } else if (page_offset ==
               app->first_offset + app->page_count * PG_LOG_PAGE_SIZE) {
        next_offset = page_offset;
        (void)next_offset;
        result = load_next_page(app, NULL);
    } else if (page_offset + PG_LOG_PAGE_SIZE == app->first_offset) {
        result = load_prev_page(app, NULL);
    } else {
        result = replace_window_with_page(app, page_offset);
    }
    if (result == LOAD_OK && commit_in_window(app, global_index)) {
        return LOAD_OK;
    }
    if (result == LOAD_OK) {
        return LOAD_NO_MORE; /* history shrank between probes */
    }
    return result;
}

/* Reload the retained window range from Git, preserving the selection by
 * full hash when that commit is still inside the reloaded range.
 * graph_changed lets the caller revert its option on failure. */
static int reload_window(App *app)
{
    char *saved_hash = NULL;
    size_t old_selected = app->selected;
    int had_selection = app->has_selection;
    size_t old_first = app->first_offset;
    size_t old_count = app->page_count;
    size_t want = old_count ? old_count : 1;
    size_t cap = want;
    PgPage *fresh;
    size_t fresh_count = 0;
    size_t i;
    int failed = 0;

    if (had_selection && commit_in_window(app, app->selected)) {
        const PgCommit *commit = commit_at(app, app->selected);
        if (commit && commit->full_hash) {
            saved_hash = strdup(commit->full_hash);
        }
    }
    fresh = calloc(cap, sizeof(PgPage));
    if (!fresh) {
        free(saved_hash);
        set_status(app, "out of memory");
        return 0;
    }
    for (i = 0; i < want; i++) {
        size_t offset = old_first + i * PG_LOG_PAGE_SIZE;
        if (fetch_page_into(app, offset, &fresh[fresh_count]) != LOAD_OK) {
            failed = 1;
            break;
        }
        fresh_count++;
        if (!fresh[fresh_count - 1].has_more) {
            break;
        }
    }
    if (failed) {
        for (i = 0; i < cap; i++) {
            pg_page_free(&fresh[i]);
        }
        free(fresh);
        free(saved_hash);
        return 0; /* status already describes the failure */
    }
    free_window_pages(app);
    app->pages = fresh;
    app->page_count = fresh_count;
    app->page_cap = cap;
    app->first_offset = old_first;

    {
        size_t total = window_commit_total(app);
        size_t found_index = 0;
        int found = 0;

        if (saved_hash && total > 0) {
            size_t global = app->first_offset;
            size_t p;
            for (p = 0; p < app->page_count && !found; p++) {
                size_t c;
                for (c = 0; c < app->pages[p].commit_count; c++, global++) {
                    if (strcmp(app->pages[p].commits[c].full_hash,
                               saved_hash) == 0) {
                        found_index = global;
                        found = 1;
                        break;
                    }
                }
                if (!found && p + 1 < app->page_count) {
                    /* global already advanced past this page */
                }
            }
        }
        recompute_log_matches(app);
        if (total == 0) {
            app->has_selection = 0;
            app->scroll_line = 0;
        } else if (found) {
            app->selected = found_index;
            app->has_selection = 1;
        } else {
            size_t target = old_selected;
            if (target < app->first_offset) {
                target = app->first_offset;
            }
            if (target >= app->first_offset + total) {
                if (had_selection &&
                    ensure_commit_available(app, target) == LOAD_OK) {
                    app->selected = target;
                } else {
                    app->selected = app->first_offset + total - 1;
                }
            } else {
                app->selected = target;
            }
            app->has_selection = 1;
        }
    }
    free(saved_hash);
    ensure_selected_visible(app);
    return 1;
}

/* ------------------------------------------------------------------ */
/* Navigation                                                          */
/* ------------------------------------------------------------------ */

static void move_selection_by(App *app, long long delta)
{
    unsigned long long desired;
    int result;

    clear_status(app);
    if (window_commit_total(app) == 0 && app->page_count == 0) {
        if (ensure_commit_available(app, 0) != LOAD_OK) {
            return;
        }
    }
    if (!app->has_selection) {
        if (window_commit_total(app) == 0) {
            return;
        }
        desired = app->first_offset;
    } else if (delta > 0) {
        desired = (unsigned long long)app->selected +
                  (unsigned long long)delta;
    } else if (delta < 0) {
        unsigned long long magnitude = (unsigned long long)(-delta);
        if ((unsigned long long)app->selected < magnitude) {
            desired = 0;
        } else {
            desired = (unsigned long long)app->selected - magnitude;
        }
    } else {
        desired = app->selected;
    }

    result = ensure_commit_available(app, desired);
    if (result == LOAD_FAILED) {
        return; /* keep the selection; status holds the error */
    }
    if (result == LOAD_OK) {
        app->selected = (size_t)desired;
        app->has_selection = 1;
    } else if (window_commit_total(app) > 0) {
        /* History shrank or ended: land on the nearest loaded commit. */
        if (delta >= 0) {
            app->selected = app->first_offset + window_commit_total(app) - 1;
        } else {
            app->selected = app->first_offset;
        }
        app->has_selection = 1;
    } else {
        app->has_selection = 0;
        return;
    }
    ensure_selected_visible(app);
}

static void go_home(App *app)
{
    clear_status(app);
    if (ensure_commit_available(app, 0) == LOAD_OK) {
        app->selected = 0;
        app->has_selection = 1;
        ensure_selected_visible(app);
    } else if (window_commit_total(app) > 0 && app->first_offset == 0) {
        app->selected = 0;
        app->has_selection = 1;
        ensure_selected_visible(app);
    }
}

static void go_end(App *app)
{
    long long count = 0;
    char *error = NULL;
    unsigned long long target;
    int result;

    clear_status(app);
    if (pg_log_count_commits(&app->options, &count, &error) != 0) {
        set_status_error_owned(app, error);
        return;
    }
    if (count <= 0) {
        set_status(app, "No commits found");
        return;
    }
    target = (unsigned long long)(count - 1);
    result = ensure_commit_available(app, target);
    if (result == LOAD_OK) {
        app->selected = (size_t)target;
        app->has_selection = 1;
        ensure_selected_visible(app);
    } else if (result != LOAD_FAILED && window_commit_total(app) > 0) {
        app->selected = app->first_offset + window_commit_total(app) - 1;
        app->has_selection = 1;
        ensure_selected_visible(app);
        set_status(app, "History changed; showing the last loaded commit");
    }
}

static long long visible_commit_count(App *app)
{
    int visible = content_height() / 2;
    (void)app;
    return visible > 0 ? visible : 1;
}

static void wheel_scroll(App *app, long long delta)
{
    long long maximum;
    long long desired;

    clear_status(app);
    if (delta > 0) {
        maximum = window_display_lines(app) - content_height();
        if (maximum < 0) {
            maximum = 0;
        }
        desired = app->scroll_line + delta;
        if (desired > maximum &&
            app->page_count > 0 &&
            app->pages[app->page_count - 1].has_more) {
            long long evicted = 0;
            int result = load_next_page(app, &evicted);
            if (result == LOAD_OK) {
                app->scroll_line = app->scroll_line - evicted + delta;
            } else if (result == LOAD_NO_MORE) {
                app->scroll_line = maximum;
            }
            /* on failure keep the scroll position and the error status */
        } else {
            app->scroll_line = desired;
        }
    } else if (delta < 0) {
        desired = app->scroll_line + delta;
        if (desired < 0 && app->first_offset > 0) {
            long long added = 0;
            long long before = app->scroll_line;
            int result = load_prev_page(app, &added);
            if (result == LOAD_OK) {
                app->scroll_line = before + added + delta;
            } else if (result == LOAD_NO_MORE) {
                app->scroll_line = 0;
            }
        } else {
            app->scroll_line = desired;
        }
    }
    clamp_scroll(app);
}

/* ------------------------------------------------------------------ */
/* Search actions                                                      */
/* ------------------------------------------------------------------ */

static void encode_utf8(uint32_t cp, char *out, size_t *length)
{
    if (cp < 0x80) {
        out[(*length)++] = (char)cp;
    } else if (cp < 0x800) {
        out[(*length)++] = (char)(0xC0 | (cp >> 6));
        out[(*length)++] = (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out[(*length)++] = (char)(0xE0 | (cp >> 12));
        out[(*length)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[(*length)++] = (char)(0x80 | (cp & 0x3F));
    } else {
        out[(*length)++] = (char)(0xF0 | (cp >> 18));
        out[(*length)++] = (char)(0x80 | ((cp >> 12) & 0x3F));
        out[(*length)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[(*length)++] = (char)(0x80 | (cp & 0x3F));
    }
    out[*length] = '\0';
}

static void search_start(App *app)
{
    app->search_editing = 1;
    app->edit_length = 0;
    app->edit_buffer[0] = '\0';
    if (app->confirmed_query) {
        size_t length = strlen(app->confirmed_query);
        if (length > PG_EDIT_MAX) {
            length = PG_EDIT_MAX;
        }
        memcpy(app->edit_buffer, app->confirmed_query, length);
        app->edit_length = length;
        app->edit_buffer[length] = '\0';
    }
    clear_status(app);
}

static void search_confirm_log(App *app)
{
    size_t i;
    int jumped = 0;

    app->search_editing = 0;
    free(app->confirmed_query);
    app->confirmed_query = strdup(app->edit_buffer);
    recompute_log_matches(app);
    if (app->match_count == 0) {
        char *message = dup_printf(
            "No matches for \"%s\" in loaded commits",
            app->confirmed_query ? app->confirmed_query : "");
        set_status_owned(app, message, 0);
        return;
    }
    if (app->has_selection) {
        for (i = 0; i < app->match_count; i++) {
            if (app->matches[i] >= app->selected) {
                app->selected = app->matches[i];
                jumped = 1;
                break;
            }
        }
    }
    if (!jumped) {
        app->selected = app->matches[0];
        app->has_selection = 1;
    }
    app->has_selection = 1;
    ensure_selected_visible(app);
    show_log_search_status(app);
}

static void search_jump_log(App *app, int forward)
{
    size_t i;
    size_t target = 0;
    int found = 0;

    if (!app->confirmed_query) {
        set_status(app, "No active search; press / to search");
        return;
    }
    if (app->match_count == 0) {
        char *message = dup_printf("No matches for \"%s\" in loaded commits",
                                   app->confirmed_query);
        set_status_owned(app, message, 0);
        return;
    }
    if (forward) {
        for (i = 0; i < app->match_count; i++) {
            if (!app->has_selection || app->matches[i] > app->selected) {
                target = app->matches[i];
                found = 1;
                break;
            }
        }
        if (!found) {
            target = app->matches[0];
        }
    } else {
        for (i = app->match_count; i > 0; i--) {
            if (!app->has_selection || app->matches[i - 1] < app->selected) {
                target = app->matches[i - 1];
                found = 1;
                break;
            }
        }
        if (!found) {
            target = app->matches[app->match_count - 1];
        }
    }
    app->selected = target;
    app->has_selection = 1;
    ensure_selected_visible(app);
    show_log_search_status(app);
}

static void search_clear(App *app)
{
    free(app->confirmed_query);
    app->confirmed_query = NULL;
    app->match_count = 0;
    app->status_match_count = 0;
    app->diff_match_count = 0;
    app->diff_search_cursor = -1;
    set_status(app, "Search cleared");
}

/* ------------------------------------------------------------------ */
/* Status view: data, rows, navigation, search                         */
/* ------------------------------------------------------------------ */

static const char *status_group_name(PgStatusGroup group)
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

static int status_top_lines(const App *app)
{
    return (app->status.has_upstream || app->status.has_ab) ? 2 : 1;
}

static int status_visible_rows(App *app)
{
    int visible = content_height() - status_top_lines(app);
    (void)app;
    return visible > 0 ? visible : 0;
}

static void clamp_status_scroll(App *app)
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

static void ensure_status_selected_visible(App *app)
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

/* Reserve all entries and headers before swapping models. Expanding a
 * group then requires no allocation for rows. */
static int reserve_status_rows(App *app, const PgStatus *fresh)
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

static void rebuild_status_rows(App *app)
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

static void show_status_search_status(App *app)
{
    char *message;

    if (!app->confirmed_query) {
        return;
    }
    message = dup_printf("Search \"%s\": %zu match(es) in loaded status entries",
                         app->confirmed_query, app->status_match_count);
    set_status_owned(app, message, 0);
}

static void show_current_search_status(App *app)
{
    if (app->view == PG_VIEW_STATUS) {
        show_status_search_status(app);
    } else if (app->view == PG_VIEW_DIFF) {
        show_diff_search_status(app);
    } else {
        show_log_search_status(app);
    }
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
static int load_status(App *app)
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
    return 1;
}

static int ensure_log_loaded(App *app)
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
    return 1;
}

static void switch_view(App *app, PgView target)
{
    if (target == app->view) {
        clear_status(app);
        return;
    }
    if (target == PG_VIEW_STATUS) {
        if (!app->status_loaded && !load_status(app)) {
            return; /* stay in current view; footer holds the error */
        }
    } else if (target == PG_VIEW_DIFF) {
        if (app->diff_options.mode == PG_DIFF_COMMIT) {
            /* Leaving the inspector: restore the caller's diff scope. */
            free(app->diff_options.preview_path);
            free((void *)app->inspector_revisions);
            app->inspector_revisions = NULL;
            app->diff_options = app->base_diff_options;
            app->diff_loaded = 0;
        }
        if (!app->diff_loaded && !load_diff_metadata(app, NULL)) {
            return;
        }
    } else if (!ensure_log_loaded(app)) {
        return; /* stay in current view; footer holds the error */
    }
    /* Search is scoped to the current view. */
    free(app->confirmed_query);
    app->confirmed_query = NULL;
    app->search_editing = 0;
    app->match_count = 0;
    app->status_match_count = 0;
    app->diff_match_count = 0;
    app->diff_search_cursor = -1;
    app->view = target;
    app->diff_top_offset = target == PG_VIEW_INSPECTOR ? 3 : 0;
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

static void search_confirm_status(App *app)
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

static void search_confirm_current(App *app)
{
    if (app->view == PG_VIEW_STATUS) {
        search_confirm_status(app);
    } else if (app->view == PG_VIEW_DIFF) {
        search_confirm_diff(app);
    } else {
        search_confirm_log(app);
    }
}

static void search_jump_status(App *app, int forward)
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

static void search_jump_current(App *app, int forward)
{
    if (app->view == PG_VIEW_STATUS) {
        search_jump_status(app, forward);
    } else if (app->view == PG_VIEW_DIFF) {
        search_jump_diff(app, forward);
    } else {
        search_jump_log(app, forward);
    }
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

static int handle_status_char(App *app, uint32_t cp)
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

static void handle_status_special(App *app, PgSpecialKey special)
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

static void handle_status_mouse(App *app, const PgInputEvent *event)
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

/* ------------------------------------------------------------------ */
/* Diff view: async patch loading, navigation, search                  */
/* ------------------------------------------------------------------ */

static void free_diff_job(DiffJob *job)
{
    if (!job) {
        return;
    }
    pg_diff_patch_free(&job->patch);
    free(job->error);
    free(job->path);
    free(job->orig_path);
    free(job);
}

static void *diff_worker_main(void *arg)
{
    DiffJob *job = arg;
    App *app = job->owner;

    job->result = pg_diff_fetch_patch(&job->options, job->path,
                                      job->orig_path, job->is_untracked,
                                      &job->patch, &job->error,
                                      &job->cancel);
    pthread_mutex_lock(&app->diff_mutex);
    app->diff_mailbox = job;
    pthread_mutex_unlock(&app->diff_mutex);
    (void)!write(app->diff_pipe[1], "x", 1);
    return NULL;
}

static void cancel_and_join_diff_worker(App *app)
{
    void *mailbox;

    if (app->diff_thread_started) {
        if (app->diff_job) {
            DiffJob *job = app->diff_job;
            atomic_store(&job->cancel, 1);
        }
        pthread_join(app->diff_thread, NULL);
        app->diff_thread_started = 0;
    }
    app->diff_worker_active = 0;
    app->diff_loading = 0;
    pthread_mutex_lock(&app->diff_mutex);
    mailbox = app->diff_mailbox;
    app->diff_mailbox = NULL;
    pthread_mutex_unlock(&app->diff_mutex);
    if (mailbox && mailbox == app->diff_job) {
        app->diff_job = NULL;
    }
    free_diff_job(mailbox);
    free_diff_job(app->diff_job);
    app->diff_job = NULL;
}

static void recompute_diff_matches(App *app);

static void install_diff_job(App *app, DiffJob *job)
{
    if (job->id != app->diff_loading_id) {
        free_diff_job(job);
        return;
    }
    app->diff_loading = 0;
    {
        int same_path = app->diff_patch_loaded && app->diff_patch_path &&
                        job->path &&
                        strcmp(app->diff_patch_path, job->path) == 0;
        if (!same_path) {
            app->diff_hscroll = 0;
        }
    }
    pg_diff_patch_free(&app->diff_patch);
    free(app->diff_patch_path);
    app->diff_patch_path = NULL;
    free(app->diff_patch_error);
    app->diff_patch_error = NULL;
    app->diff_patch_loaded = 0;
    app->diff_lang = PG_LANG_PLAIN;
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
            clamp_diff_scrolls(app);
        }
    } else if (job->result != 1) {
        app->diff_patch_path = job->path ? strdup(job->path) : NULL;
        app->diff_patch_error = job->error;
        job->error = NULL;
    }
    free_diff_job(job);
    recompute_diff_matches(app);
}

static void poll_diff_mailbox(App *app)
{
    DiffJob *job = NULL;

    pthread_mutex_lock(&app->diff_mutex);
    job = app->diff_mailbox;
    app->diff_mailbox = NULL;
    pthread_mutex_unlock(&app->diff_mutex);
    if (!job) {
        return;
    }
    if ((void *)job == app->diff_job) {
        app->diff_job = NULL;
    }
    app->diff_worker_active = 0;
    install_diff_job(app, job);
}

static void start_diff_load_for_selected(App *app)
{
    DiffJob *job;
    const PgDiffFileEntry *entry;

    if (!app->diff_loaded || !app->diff_has_selection ||
        app->diff_selected >= app->diff_meta.count) {
        app->diff_loading = 0;
        return;
    }
    cancel_and_join_diff_worker(app);
    entry = &app->diff_meta.files[app->diff_selected];
    job = calloc(1, sizeof(DiffJob));
    if (!job) {
        set_status(app, "out of memory");
        return;
    }
    job->owner = app;
    job->id = ++app->diff_request_seq;
    app->diff_loading_id = job->id;
    job->options = app->diff_options;
    job->path = strdup(entry->path ? entry->path : "");
    job->orig_path = entry->orig_path ? strdup(entry->orig_path) : NULL;
    job->is_untracked = entry->code == '?';
    atomic_init(&job->cancel, 0);
    if (!job->path || (entry->orig_path && !job->orig_path)) {
        free_diff_job(job);
        set_status(app, "out of memory");
        return;
    }
    pg_diff_patch_init(&job->patch);
    app->diff_job = job;
    app->diff_loading = 1;
    app->diff_worker_active = 1;
    if (pthread_create(&app->diff_thread, NULL, diff_worker_main, job) != 0) {
        /* Fall back to a synchronous load if the thread cannot start. */
        app->diff_job = NULL;
        app->diff_worker_active = 0;
        job->result = pg_diff_fetch_patch(&job->options, job->path,
                                          job->orig_path, job->is_untracked,
                                          &job->patch, &job->error,
                                          &job->cancel);
        install_diff_job(app, job);
        return;
    }
    app->diff_thread_started = 1;
}

static int diff_tree_effective(App *app)
{
    if (app->diff_tree_manual) {
        return app->diff_tree_visible;
    }
    return COLS >= 80;
}

static int diff_sbs_preference(App *app)
{
    if (app->diff_layout_manual) {
        return app->diff_layout_sbs_pref;
    }
    return COLS >= 140;
}

static void diff_geometry(App *app, int *sidebar_w, int *diff_x,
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

/* Rows in one hunk side-by-side: context lines pair up, and the
 * delete/add blocks between them are aligned with blank placeholders. */
static size_t sbs_hunk_rows(const PgDiffPatch *patch, const PgDiffHunk *hunk)
{
    size_t rows = 0;
    size_t i = hunk->first_line;
    size_t end = hunk->first_line + hunk->line_count;

    while (i < end) {
        if (patch->lines[i].kind == PG_DIFF_LINE_CONTEXT) {
            rows++;
            i++;
        } else {
            size_t old_n = 0;
            size_t new_n = 0;
            while (i < end && patch->lines[i].kind != PG_DIFF_LINE_CONTEXT &&
                   patch->lines[i].kind != PG_DIFF_LINE_MARKER) {
                if (patch->lines[i].kind == PG_DIFF_LINE_DELETE) {
                    old_n++;
                } else if (patch->lines[i].kind == PG_DIFF_LINE_ADD) {
                    new_n++;
                }
                i++;
            }
            rows += old_n > new_n ? old_n : new_n;
            while (i < end &&
                   patch->lines[i].kind == PG_DIFF_LINE_MARKER) {
                i++; /* markers attach to the preceding line's row */
            }
        }
    }
    return rows;
}

/* Standard per-file header lines duplicate the file-list selection, so
 * they are not rendered (rename/mode/binary header lines still are). */
static int is_standard_diff_header(const char *line)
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

static long long diff_display_total(App *app, int sbs)
{
    long long total = 0;
    size_t i;

    if (!app->diff_patch_loaded) {
        return 0;
    }
    total = (long long)diff_rendered_header_count(app);
    if (app->diff_patch.hunk_count == 0 && app->diff_patch.line_count > 0) {
        total += (long long)app->diff_patch.line_count; /* preview lines */
    }
    for (i = 0; i < app->diff_patch.hunk_count; i++) {
        const PgDiffHunk *hunk = &app->diff_patch.hunks[i];
        if (sbs) {
            total += 1 + (long long)sbs_hunk_rows(&app->diff_patch, hunk);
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
    return total;
}

static const char *diff_entry_parent(const PgDiffFileEntry *entry,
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

static int diff_dir_is_collapsed(App *app, const char *dir, size_t len)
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
static int reserve_diff_rows(App *app, const PgDiffMeta *fresh)
{
    PgDiffListRow *rows;
    size_t needed;
    size_t runs = 0;
    size_t i;

    {
        const char *prev_dir = NULL;
        size_t prev_len = 0;

        for (i = 0; i < fresh->count; i++) {
            size_t len;
            const char *dir =
                diff_entry_parent(&fresh->files[i], &len);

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
    app->diff_show_headers = runs > 1;
    return 1;
}

static void diff_rebuild_rows(App *app)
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

static long long diff_row_for_entry(App *app, size_t entry)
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

static void clamp_diff_scrolls(App *app)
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

static void diff_ensure_cursor_visible(App *app)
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

static void diff_toggle_directory(App *app, const char *dir, size_t len)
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

static void recompute_diff_matches(App *app)
{
    size_t i;

    app->diff_match_count = 0;
    app->diff_search_cursor = -1;
    if (!app->diff_loaded || !app->confirmed_query ||
        app->confirmed_query[0] == '\0') {
        return;
    }
    for (i = 0; i < app->diff_meta.count; i++) {
        const PgDiffFileEntry *entry = &app->diff_meta.files[i];
        if (pg_ascii_case_insensitive_contains(entry->path,
                                               app->confirmed_query) ||
            (entry->orig_path &&
             pg_ascii_case_insensitive_contains(entry->orig_path,
                                                app->confirmed_query))) {
            if (app->diff_match_count == app->diff_match_cap) {
                size_t new_cap = app->diff_match_cap
                                     ? app->diff_match_cap * 2
                                     : 16;
                DiffMatch *new_data =
                    realloc(app->diff_matches, new_cap * sizeof(DiffMatch));
                if (!new_data) {
                    return;
                }
                app->diff_matches = new_data;
                app->diff_match_cap = new_cap;
            }
            app->diff_matches[app->diff_match_count].is_patch_line = 0;
            app->diff_matches[app->diff_match_count].index = i;
            app->diff_match_count++;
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
                if (app->diff_match_count == app->diff_match_cap) {
                    size_t new_cap = app->diff_match_cap * 2;
                    DiffMatch *new_data = realloc(
                        app->diff_matches, new_cap * sizeof(DiffMatch));
                    if (!new_data) {
                        return;
                    }
                    app->diff_matches = new_data;
                    app->diff_match_cap = new_cap;
                }
                app->diff_matches[app->diff_match_count].is_patch_line = 1;
                app->diff_matches[app->diff_match_count].index = i;
                app->diff_match_count++;
            }
        }
    }
}

static void show_diff_search_status(App *app)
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
        size_t row = 0;
        size_t i = hunk->first_line;
        size_t end = hunk->first_line + hunk->line_count;

        if (line_index < hunk->first_line ||
            line_index >= end) {
            total += 1 + (long long)sbs_hunk_rows(&app->diff_patch, hunk);
            continue;
        }
        while (i < end) {
            if (app->diff_patch.lines[i].kind == PG_DIFF_LINE_CONTEXT) {
                if (i == line_index) {
                    return total + 1 + (long long)row;
                }
                i++;
                row++;
            } else {
                size_t block_start = i;
                size_t old_ord = 0;
                size_t new_ord = 0;
                while (i < end &&
                       app->diff_patch.lines[i].kind !=
                           PG_DIFF_LINE_CONTEXT &&
                       app->diff_patch.lines[i].kind !=
                           PG_DIFF_LINE_MARKER) {
                    if (i == line_index) {
                        char k = app->diff_patch.lines[i].kind;
                        size_t ord = k == PG_DIFF_LINE_DELETE ? old_ord
                                                               : new_ord;
                        return total + 1 + (long long)(row + ord);
                    }
                    if (app->diff_patch.lines[i].kind ==
                        PG_DIFF_LINE_DELETE) {
                        old_ord++;
                    } else if (app->diff_patch.lines[i].kind ==
                               PG_DIFF_LINE_ADD) {
                        new_ord++;
                    }
                    i++;
                }
                (void)block_start;
                row += old_ord > new_ord ? old_ord : new_ord;
                while (i < end &&
                       app->diff_patch.lines[i].kind ==
                           PG_DIFF_LINE_MARKER) {
                    if (i == line_index) {
                        return total + 1 + (long long)(row - 1);
                    }
                    i++;
                }
            }
        }
        return total + 1 + (long long)row;
    }
    return total;
}

static void select_diff_entry(App *app, size_t index)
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
        start_diff_load_for_selected(app);
    }
}

static long long diff_max_scroll(App *app)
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

static void diff_cross_to_next_file(App *app)
{
    if (app->diff_has_selection &&
        app->diff_selected + 1 < app->diff_meta.count) {
        select_diff_entry(app, app->diff_selected + 1);
        app->diff_pending_bottom = 0;
    }
}

static void diff_cross_to_prev_file(App *app)
{
    if (app->diff_has_selection && app->diff_selected > 0) {
        select_diff_entry(app, app->diff_selected - 1);
        app->diff_pending_bottom = 1;
    }
}

static void diff_go_to_last_file(App *app)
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

static void diff_go_to_first_file(App *app)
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

static void jump_diff_hunk(App *app, int forward)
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
    for (h = 0; h < app->diff_patch.hunk_count; h++) {
        long long total = (long long)diff_rendered_header_count(app);
        size_t k;
        for (k = 0; k < h; k++) {
            const PgDiffHunk *prev = &app->diff_patch.hunks[k];
            if (sbs) {
                total += 1 + (long long)sbs_hunk_rows(&app->diff_patch, prev);
            } else {
                total += 1 + (long long)prev->line_count;
            }
        }
        if (forward && total > app->diff_scroll) {
            found = total;
            break;
        }
        if (!forward && total < app->diff_scroll) {
            found = total;
        }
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

static void search_confirm_diff(App *app)
{
    app->search_editing = 0;
    free(app->confirmed_query);
    app->confirmed_query = strdup(app->edit_buffer);
    recompute_diff_matches(app);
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

static void search_jump_diff(App *app, int forward)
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

static void reset_diff_patch_state(App *app)
{
    pg_diff_patch_free(&app->diff_patch);
    free(app->diff_patch_path);
    app->diff_patch_path = NULL;
    free(app->diff_patch_error);
    app->diff_patch_error = NULL;
    app->diff_patch_loaded = 0;
    app->diff_lang = PG_LANG_PLAIN;
}

static int load_diff_metadata(App *app, const char *select_path)
{
    PgDiffMeta fresh;
    char *error = NULL;
    size_t i;

    cancel_and_join_diff_worker(app);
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
    return 1;
}

static void clear_search_silent(App *app)
{
    free(app->confirmed_query);
    app->confirmed_query = NULL;
    app->search_editing = 0;
    app->match_count = 0;
    app->status_match_count = 0;
    app->diff_match_count = 0;
    app->diff_search_cursor = -1;
}

static int open_diff_for_status_entry(App *app, const PgStatusEntry *entry)
{
    int keep_no_highlight;

    if (entry->group == PG_STATUS_GROUP_CONFLICTED) {
        set_status(app, "Conflicts stay read-only here; resolve with Git");
        return 0;
    }
    cancel_and_join_diff_worker(app);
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
    app->diff_focus_file = 0;
    clear_status(app);
    if (!app->diff_has_selection ||
        strcmp(app->diff_meta.files[app->diff_selected].path,
               entry->path) != 0) {
        set_status(app, "File no longer has those changes");
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* Commit inspector                                                    */
/* ------------------------------------------------------------------ */

static void build_inspector_diff_options(App *app)
{
    int keep_no_highlight = app->diff_options.no_highlight;
    size_t count = app->inspector.parent_count > 0 ? 2 : 1;
    const char **slots;

    free(app->diff_options.preview_path);
    free((void *)app->inspector_revisions);
    app->inspector_revisions = NULL;
    pg_diff_options_init(&app->diff_options);
    app->diff_options.no_highlight = keep_no_highlight;
    app->diff_options.mode = PG_DIFF_COMMIT;
    slots = calloc(count, sizeof(char *));
    if (!slots) {
        return;
    }
    if (count == 2) {
        slots[0] = app->inspector.parents[0];
        slots[1] = app->inspector.full_hash;
    } else {
        slots[0] = app->inspector.full_hash;
    }
    app->inspector_revisions = slots;
    app->diff_options.revisions = slots;
    app->diff_options.revision_count = count;
}

static int install_inspector(App *app, PgCommitInfo *info)
{
    cancel_and_join_diff_worker(app);
    if (app->view != PG_VIEW_INSPECTOR) {
        app->prev_view = app->view;
    }
    free((void *)app->inspector_revisions);
    app->inspector_revisions = NULL;
    pg_commit_info_free(&app->inspector);
    app->inspector = *info;
    pg_commit_info_init(info);
    app->inspector_has_info = 1;
    build_inspector_diff_options(app);
    app->diff_top_offset = 3;
    app->message_mode = 0;
    app->message_scroll = 0;
    clear_search_silent(app);
    app->view = PG_VIEW_INSPECTOR;
    if (!load_diff_metadata(app, NULL)) {
        /* Keep the header visible with the load error in the footer. */
        pg_diff_meta_free(&app->diff_meta);
        pg_diff_meta_init(&app->diff_meta);
        app->diff_loaded = 0;
        app->diff_focus_file = 0;
        return 1;
    }
    app->diff_focus_file = 0;
    clear_status(app);
    return 1;
}

static int open_inspector_for_hash(App *app, const char *rev_or_hash)
{
    PgCommitInfo info;
    char *error = NULL;

    if (pg_commit_info_fetch(rev_or_hash, &info, &error) != 0) {
        set_status_error_owned(app, error);
        return 0;
    }
    return install_inspector(app, &info);
}

static void copy_inspector_hash(App *app)
{
    if (!app->inspector_has_info || !app->inspector.full_hash) {
        return;
    }
    if (pg_clipboard_copy(app->inspector.full_hash) == 0) {
        char *message =
            dup_printf("Copied %s to clipboard", app->inspector.full_hash);
        set_status_owned(app, message, 0);
    } else {
        set_status_error_owned(
            app, dup_printf("Clipboard unavailable (pbcopy/xclip/xsel/"
                            "wl-copy not found)"));
    }
}

static long long inspector_message_line_count(const App *app)
{
    long long count = 0;
    const char *message;
    size_t i;
    size_t len;

    if (!app->inspector_has_info || !app->inspector.message ||
        app->inspector.message[0] == '\0') {
        return 0;
    }
    message = app->inspector.message;
    len = strlen(message);
    for (i = 0; i < len; i++) {
        if (message[i] == '\n') {
            count++;
        }
    }
    if (len > 0 && message[len - 1] != '\n') {
        count++;
    }
    return count;
}

static void clamp_message_scroll(App *app)
{
    long long visible = content_height() - app->diff_top_offset;
    long long maximum;

    app->message_total_rows = inspector_message_line_count(app);
    maximum = app->message_total_rows - visible;

    if (maximum < 0) {
        maximum = 0;
    }
    if (app->message_scroll > maximum) {
        app->message_scroll = maximum;
    }
    if (app->message_scroll < 0) {
        app->message_scroll = 0;
    }
}

static int handle_inspector_char(App *app, uint32_t cp)
{
    long long page_lines =
        content_height() - app->diff_top_offset > 0
            ? content_height() - app->diff_top_offset
            : 1;

    if (cp == 'm') {
        app->message_mode = app->message_mode ? 0 : 1;
        clamp_message_scroll(app);
        clear_status(app);
        return 0;
    }
    if (cp == 'y') {
        copy_inspector_hash(app);
        return 0;
    }
    if (app->message_mode) {
        if (cp == 'j') {
            clear_status(app);
            app->message_scroll++;
            clamp_message_scroll(app);
        } else if (cp == 'k') {
            clear_status(app);
            app->message_scroll--;
            clamp_message_scroll(app);
        } else if (cp == 'b') {
            clear_status(app);
            app->message_scroll -= page_lines;
            clamp_message_scroll(app);
        } else if (cp == ' ') {
            clear_status(app);
            app->message_scroll += page_lines;
            clamp_message_scroll(app);
        } else if (cp == 'G') {
            clear_status(app);
            app->message_scroll = (long long)1 << 40;
            clamp_message_scroll(app);
        } else if (cp == '/') {
            search_start(app);
        } else if (cp == 'n') {
            search_jump_current(app, 1);
        } else if (cp == 'N') {
            search_jump_current(app, 0);
        } else if (cp == 'r') {
            refresh_diff(app);
        }
        return 0;
    }
    return handle_diff_char(app, cp);
}

static void handle_inspector_special(App *app, PgSpecialKey special)
{
    long long page_lines =
        content_height() - app->diff_top_offset > 0
            ? content_height() - app->diff_top_offset
            : 1;

    if (app->message_mode) {
        clear_status(app);
        switch (special) {
        case PG_SPECIAL_UP:
            app->message_scroll--;
            break;
        case PG_SPECIAL_DOWN:
            app->message_scroll++;
            break;
        case PG_SPECIAL_PAGE_UP:
            app->message_scroll -= page_lines;
            break;
        case PG_SPECIAL_PAGE_DOWN:
            app->message_scroll += page_lines;
            break;
        case PG_SPECIAL_HOME:
            app->message_scroll = 0;
            break;
        case PG_SPECIAL_END:
            app->message_scroll = (long long)1 << 40;
            break;
        default:
            break;
        }
        clamp_message_scroll(app);
        return;
    }
    handle_diff_special(app, special);
}

static void handle_inspector_mouse(App *app, const PgInputEvent *event)
{
    if (event->mouse_pressed && event->mouse_button == 1 &&
        event->mouse_y == 0 && app->inspector_hash_x >= 0 &&
        event->mouse_x >= app->inspector_hash_x) {
        copy_inspector_hash(app);
        return;
    }
    if (app->message_mode) {
        if (event->mouse_wheel != 0 && !app->search_editing) {
            clear_status(app);
            app->message_scroll += event->mouse_wheel > 0 ? 3 : -3;
            clamp_message_scroll(app);
        }
        return;
    }
    handle_diff_mouse(app, event);
}

/* ------------------------------------------------------------------ */
/* Drawing                                                             */
/* ------------------------------------------------------------------ */

static attr_t pair_attr(const App *app, int pair)
{
    if (!app->colors_ready) {
        return 0;
    }
    return (attr_t)COLOR_PAIR(pair);
}

/* Draw a clipped UTF-8 segment; returns the next x cursor position. */
static int draw_segment_offset(int y, int x, int max_width, const char *text,
                               attr_t attr, size_t offset_width)
{
    char *clipped;
    wchar_t *wide;
    size_t width;

    if (!text || max_width <= 0 || y < 0 || x < 0 || COLS <= 0) {
        return x;
    }
    clipped = pg_text_clip_offset(text, offset_width, (size_t)max_width);
    if (!clipped) {
        return x;
    }
    width = pg_text_width(clipped);
    wide = pg_text_to_wide(clipped);
    wattron(stdscr, attr);
    move(y, x);
    if (wide) {
        waddwstr(stdscr, wide);
    } else {
        waddnstr(stdscr, clipped, -1);
    }
    wattroff(stdscr, attr);
    free(wide);
    free(clipped);
    if (width > (size_t)(COLS - x) && COLS - x > 0) {
        return COLS;
    }
    return x + (int)width;
}

static int draw_segment(int y, int x, int max_width, const char *text,
                        attr_t attr)
{
    return draw_segment_offset(y, x, max_width, text, attr, 0);
}

static void fill_span(int y, int x, int width, attr_t attr)
{
    wchar_t *spaces;
    int i;

    if (y < 0 || x < 0 || width <= 0) {
        return;
    }
    spaces = malloc(((size_t)width + 1) * sizeof(wchar_t));
    if (!spaces) {
        return;
    }
    for (i = 0; i < width; i++) {
        spaces[i] = L' ';
    }
    spaces[width] = L'\0';
    wattron(stdscr, attr);
    move(y, x);
    waddwstr(stdscr, spaces);
    wattroff(stdscr, attr);
    free(spaces);
}

static void fill_line(int y, int width, attr_t attr)
{
    fill_span(y, 0, width, attr);
}

/* One-column scrollbar metrics. Returns 1 only when the content exceeds
 * the viewport; totals are the values already computed for scrolling. */
static int scrollbar_metrics(long long total, long long visible,
                             long long scroll, int *thumb_start,
                             int *thumb_len)
{
    long long track;
    long long len;
    long long max_scroll;
    long long start;

    if (total <= visible || visible <= 0) {
        return 0;
    }
    track = visible;
    len = (visible * visible) / total;
    if (len < 1) {
        len = 1;
    }
    if (len > track) {
        len = track;
    }
    max_scroll = total - visible;
    start = 0;
    if (scroll > 0 && max_scroll > 0 && track > len) {
        start = (scroll * (track - len)) / max_scroll;
    }
    if (start < 0) {
        start = 0;
    }
    if (start > track - len) {
        start = track - len;
    }
    if (thumb_start != NULL) {
        *thumb_start = (int)start;
    }
    if (thumb_len != NULL) {
        *thumb_len = (int)len;
    }
    return 1;
}

static void draw_scrollbar_at(int x, int y0, int rows, long long total,
                              long long visible, long long scroll)
{
    int start;
    int len;
    int i;

    if (COLS <= 1 || x < 0 || x >= COLS || y0 < 0 || rows <= 0) {
        return;
    }
    if (!scrollbar_metrics(total, visible, scroll, &start, &len)) {
        return;
    }
    if (rows != (int)visible) {
        rows = (int)visible;
    }
    for (i = 0; i < rows; i++) {
        int in_thumb = i >= start && i < start + len;
        draw_segment(y0 + i, x, 1, "\xE2\x94\x82",
                     in_thumb ? (attr_t)A_BOLD : (attr_t)A_DIM);
    }
}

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

static void draw_commit_line1(App *app, int y, const PgCommit *commit,
                             const char *graph, int selected, int right)
{
    int x = 0;
    attr_t base = selected ? (app->selection_custom
                                ? pair_attr(app, PG_PAIR_SELECTED)
                                : (attr_t)A_REVERSE)
                           : 0;
    size_t hash_width = pg_text_width(commit->short_hash);
    int remaining;
    int subject_budget;

    {
        int graph_w =
            (graph && graph[0] != '\0') ? (int)pg_text_width(graph) + 1 : 0;
        attr_t graph_attr =
            app->selection_custom
                ? pair_attr(app, PG_PAIR_GRAPH_LOG)
                : (pair_attr(app, PG_PAIR_GRAPH) | (attr_t)A_DIM);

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
                     selected ? (app->selection_custom
                                     ? (pair_attr(app, PG_PAIR_SELECTED_HASH) |
                                        (attr_t)A_BOLD)
                                     : (base | pair_attr(app, PG_PAIR_HASH) |
                                        (attr_t)A_BOLD))
                              : pair_attr(app, PG_PAIR_HASH));
    } else {
        draw_segment(y, x, remaining, commit->subject, base);
    }
}

static void draw_commit_line2(App *app, int y, const PgCommit *commit,
                             const char *graph, int selected, int right)
{
    int x = 0;
    attr_t base = selected ? (app->selection_custom
                                ? pair_attr(app, PG_PAIR_SELECTED)
                                : (attr_t)A_REVERSE)
                           : 0;
    attr_t meta = selected ? (app->selection_custom
                                  ? pair_attr(app, PG_PAIR_SELECTED_META)
                                  : base)
                           : (attr_t)A_DIM;
    attr_t graph_attr =
        app->selection_custom
            ? pair_attr(app, PG_PAIR_GRAPH_LOG)
            : (pair_attr(app, PG_PAIR_GRAPH) | (attr_t)A_DIM);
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
                         selected ? (app->selection_custom
                                         ? (pair_attr(app,
                                                    PG_PAIR_SELECTED_HASH) |
                                            (attr_t)A_BOLD)
                                         : (base |
                                            pair_attr(app, PG_PAIR_HASH) |
                                            (attr_t)A_BOLD))
                                  : (pair_attr(app, PG_PAIR_HASH) |
                                     (attr_t)A_BOLD));
        if (x >= right) {
            return;
        }
        draw_segment(y, x, right - x, ")", meta);
    }
}

static const char *const help_lines_log[] = {
    "PrettyGit 0.5.0 - log view",
    "",
    "Navigation",
    "  j / k, Up / Down        Next / previous commit",
    "  PgUp / PgDn, b / Space  Page up / down",
    "  Home / End, G           First / last commit",
    "  Mouse wheel             Scroll (click selects a commit)",
    "  Tab / Shift-Tab         Pane focus (single pane in this view)",
    "",
    "Log",
    "  g                       Toggle graph",
    "  d                       Toggle day grouping (local-date headers)",
    "  r                       Refresh from local Git state (no fetch)",
    "  Enter                   Commit inspector",
    "  m                       Full commit message (inspector)",
    "",
    "Search (loaded commits only)",
    "  /                       Start search of loaded metadata",
    "  Enter                   Confirm search",
    "  n / N                   Next / previous match",
    "  Esc                     Cancel search / clear query",
    "",
    "Views",
    "  1                       Log",
    "  2                       Status",
    "  3                       Diff",
    "",
    "  ?                       This help",
    "  q                       Quit",
    "",
    "Scope and limits",
    "  Default: all refs, newest first, graph off.",
    "  A revision restricts the scope; --all unions all refs.",
    "  Loads 500 commits at a time; keeps at most 4 pages (2000 commits).",
    "  Further history loads on demand unless -n limits it.",
    "  Search covers loaded metadata only (subject, author, hash, refs).",
    "  Graph connectors at a page boundary are drawn for that page.",
    "",
    "PrettyGit is read-only: it never writes repository files, index or refs.",
};

static const char *const help_lines_status[] = {
    "PrettyGit 0.5.0 - status view",
    "",
    "Navigation",
    "  j / k, Up / Down        Next / previous row",
    "  PgUp / PgDn, b / Space  Page up / down",
    "  Home / End, G           First / last row",
    "  Mouse wheel             Scroll (click selects a row)",
    "  Tab / Shift-Tab         Pane focus (single pane in this view)",
    "",
    "Groups and files",
    "  Enter on a group header Collapse / expand the group",
    "  Enter on a file         Open its diff (untracked: preview)",
    "  r                       Refresh (read-only: never stages,",
    "                            writes the index, or fetches)",
    "",
    "Search (loaded status entries only)",
    "  /                       Start search of loaded paths",
    "  Enter                   Confirm search",
    "  n / N                   Next / previous match",
    "  Esc                     Cancel search / clear query",
    "",
    "Views",
    "  1                       Log",
    "  2                       Status",
    "  3                       Diff",
    "",
    "  ?                       This help",
    "  q                       Quit",
    "",
    "Scope and limits",
    "  Branch, upstream and ahead/behind counts are shown when available.",
    "  A file can appear under both Staged and Unstaged changes.",
    "  Ignored files are excluded. Search covers loaded paths only.",
    "",
    "PrettyGit is read-only: it never writes repository files, index or refs.",
};

static const char *const help_lines_diff[] = {
    "PrettyGit 0.5.0 - diff view",
    "",
    "Panes",
    "  Tab / Shift-Tab         Toggle focus: file list / diff",
    "  t                       Show or hide the file list",
    "  + / -                   Widen / narrow the file list",
    "  s                       Toggle unified / side-by-side",
    "  Mouse click             Select a file, toggle a group, or focus",
    "  Mouse wheel             Scroll the pane under the pointer",
    "",
    "Diff pane",
    "  j / k, Up / Down        Scroll one line",
    "  PgUp / PgDn             Previous / next hunk",
    "  [ / ]                   Previous / next hunk",
    "  Home / End, G           First file top / last file bottom",
    "  Left / Right            Scroll long lines horizontally",
    "  Scroll past either end  Move to the adjacent file",
    "  b / Space               Page up / down",
    "",
    "File list",
    "  j / k, Up / Down        Previous / next row (header or file)",
    "  PgUp / PgDn, b / Space  Page up / down",
    "  Home / End, G           First / last file",
    "  Enter / o               Toggle group (header) / focus diff (file)",
    "",
    "Common",
    "  H / h                   Toggle syntax highlighting",
    "  r                       Refresh from local Git state (no fetch)",
    "  /                       Search loaded files and the current patch",
    "  n / N                   Next / previous match (or hunk in diff)",
    "  Esc                     Cancel search / clear query",
    "  1 / 2 / 3               Log / status / diff views",
    "  ?                       This help",
    "  q                       Quit",
    "",
    "Scope and limits",
    "  Only the selected file's patch is loaded (on demand, cancellable).",
    "  Patches are capped at 16 MiB; binary files show metadata only.",
    "",
    "PrettyGit is read-only: it never writes repository files, index or refs.",
};

static const char *const help_lines_inspector[] = {
    "PrettyGit 0.5.0 - commit inspector",
    "",
    "Header",
    "  Click the hash          Copy the full hash to the clipboard",
    "  y                       Copy the full hash to the clipboard",
    "  m                       Toggle the full commit message",
    "  Esc                     Back to the previous view",
    "",
    "Diff (same keys as the diff view)",
    "  Tab / Shift-Tab         Toggle focus: file list / diff",
    "  t                       Show or hide the file list",
    "  s                       Toggle unified / side-by-side",
    "  + / -                   Widen / narrow the file list",
    "  H / h                   Toggle syntax highlighting",
    "  Left / Right            Scroll long lines horizontally",
    "  PgUp / PgDn, [ / ]      Previous / next hunk",
    "  j / k, b / Space        Scroll the focused pane",
    "  r                       Refresh files and patch from Git",
    "",
    "Common",
    "  /                       Search loaded files and the current patch",
    "  n / N                   Next / previous match",
    "  1 / 2 / 3               Log / status / diff views",
    "  ?                       This help",
    "  q                       Quit",
    "",
    "Merges diff against the first parent; root commits against the",
    "empty tree (via Git's own root handling).",
    "",
    "PrettyGit is read-only: it never writes repository files, index or refs.",
};

static void draw_footer(App *app)
{
    int y;
    attr_t attr;

    if (LINES <= 0 || COLS <= 0) {
        return;
    }
    y = LINES - 1;
    if (app->status_message && app->status_is_error) {
        attr = app->colors_ready ? pair_attr(app, PG_PAIR_ERROR)
                                 : (attr_t)A_REVERSE;
    } else {
        attr = (attr_t)A_DIM;
    }
    fill_line(y, COLS, attr);
    if (app->search_editing) {
        const char *scope = (app->view == PG_VIEW_DIFF ||
                             app->view == PG_VIEW_INSPECTOR)
                                ? "loaded diff"
                            : app->view == PG_VIEW_STATUS
                                  ? "loaded status entries"
                                  : "loaded metadata";
        char *prompt = dup_printf("/%s (%s)  Esc cancel", app->edit_buffer,
                                  scope);
        draw_segment(y, 0, COLS, prompt, attr);
        free(prompt);
    } else if (app->help_mode) {
        draw_segment(y, 0, COLS, "Help - j/k scroll - Esc back - q quit",
                     attr);
    } else if (app->status_message) {
        if (app->status_is_error) {
            draw_segment(y, 0, COLS, app->status_message, attr);
        } else {
            /* Transient info stays visible without hiding the
             * persistent help/quit hints. */
            int x = draw_segment(y, 0, COLS, app->status_message, attr);

            if (x < COLS) {
                draw_segment(y, x, COLS - x, " · ? help · q quit", attr);
            }
        }
    } else if (app->confirmed_query) {
        char *footer;
        if (app->view == PG_VIEW_DIFF || app->view == PG_VIEW_INSPECTOR) {
            footer = dup_printf(
                "Search \"%s\": %zu in loaded diff - n/N - Esc clear - "
                "? help - q",
                app->confirmed_query, app->diff_match_count);
        } else if (app->view == PG_VIEW_STATUS) {
            footer = dup_printf(
                "Search \"%s\": %zu in loaded status - n/N - Esc clear - "
                "? help - q",
                app->confirmed_query, app->status_match_count);
        } else {
            footer = dup_printf(
                "Search \"%s\": %zu in loaded - n/N - Esc clear - ? help - q",
                app->confirmed_query, app->match_count);
        }
        draw_segment(y, 0, COLS, footer, attr);
        free(footer);
    } else if (app->view == PG_VIEW_STATUS) {
        draw_segment(y, 0, COLS,
                     "j/k navigate - PgUp/PgDn page - / search - Enter "
                     "group - r refresh - ? help - q quit",
                     attr);
    } else if (app->view == PG_VIEW_DIFF || app->view == PG_VIEW_INSPECTOR) {
        int sidebar_w;
        int diff_x;
        int diff_w;
        int tree_visible;
        int sbs;
        int focus_x;
        diff_geometry(app, &sidebar_w, &diff_x, &diff_w, &tree_visible, &sbs);
        focus_x = draw_segment(
            y, 0, COLS,
            app->view == PG_VIEW_INSPECTOR && app->message_mode
                ? "[Message] "
                : tree_visible && app->diff_focus_file ? "[Files] "
                                                       : "[Diff] ",
            (attr_t)A_BOLD);
        if (focus_x < COLS) {
            const char *hints =
                app->view == PG_VIEW_INSPECTOR && app->message_mode
                    ? "m diff - j/k scroll message - PgUp/PgDn page - "
                      "y copy hash - Esc back - ? help - q quit"
                    : app->view == PG_VIEW_INSPECTOR
                          ? "m message - y copy hash - Esc back - "
                            "Tab pane - j/k move - PgDn hunk - s layout - "
                            "t tree - H highlight - r refresh - ? help - "
                            "q quit"
                          : "Tab pane - j/k move - PgDn hunk - s layout - "
                            "t tree - H highlight - r refresh - ? help - "
                            "q quit";

            draw_segment(y, focus_x, COLS - focus_x, hints, attr);
        }
    } else if (app->options.graph) {
        draw_segment(y, 0, COLS,
                     "graph on - j/k navigate - PgUp/PgDn page - / search "
                     "- m message - g graph - r refresh - ? help - q quit",
                     attr);
    } else {
        draw_segment(y, 0, COLS,
                     "j/k navigate - PgUp/PgDn page - / search - m message - "
                     "g graph - r refresh - ? help - q quit",
                     attr);
    }
}

static void draw_empty(App *app)
{
    int visible = content_height();
    const char *detail;

    if (visible <= 0) {
        return;
    }
    if (app->empty_repository) {
        detail = "This repository has no commits yet (unborn HEAD).";
    } else if (app->options.max_count == 0) {
        detail = "No commits were requested (-n 0).";
    } else {
        detail = "No commits match the current revision or pathspec.";
    }
    draw_segment(0, 0, COLS, "No commits found", A_BOLD);
    if (visible > 1) {
        draw_segment(1, 0, COLS, detail, (attr_t)A_DIM);
    }
    if (visible > 2) {
        draw_segment(2, 0, COLS, "Press r to refresh, or q to quit.",
                     (attr_t)A_DIM);
    }
}

static size_t help_line_count(const App *app)
{
    if (app->view == PG_VIEW_STATUS) {
        return sizeof(help_lines_status) / sizeof(help_lines_status[0]);
    }
    if (app->view == PG_VIEW_DIFF) {
        return sizeof(help_lines_diff) / sizeof(help_lines_diff[0]);
    }
    if (app->view == PG_VIEW_INSPECTOR) {
        return sizeof(help_lines_inspector) /
               sizeof(help_lines_inspector[0]);
    }
    return sizeof(help_lines_log) / sizeof(help_lines_log[0]);
}

static void draw_help(App *app)
{
    int visible = content_height();
    long long maximum;
    const char *const *lines = app->view == PG_VIEW_STATUS
                                   ? help_lines_status
                                   : app->view == PG_VIEW_DIFF
                                         ? help_lines_diff
                                         : app->view == PG_VIEW_INSPECTOR
                                               ? help_lines_inspector
                                               : help_lines_log;
    size_t count = help_line_count(app);
    long long index;
    int right = COLS;

    maximum = (long long)count - visible;
    if (maximum < 0) {
        maximum = 0;
    }
    if (app->help_scroll > maximum) {
        app->help_scroll = maximum;
    }
    if (app->help_scroll < 0) {
        app->help_scroll = 0;
    }
    if (COLS > 1 &&
        scrollbar_metrics((long long)count, visible, app->help_scroll,
                          NULL, NULL)) {
        right = COLS - 1;
    }
    for (index = 0; index < visible; index++) {
        long long line_index = app->help_scroll + index;
        attr_t attr = 0;
        if (line_index >= (long long)count) {
            break;
        }
        if (line_index == 0 ||
            (lines[line_index][0] != '\0' &&
             lines[line_index][0] != ' ')) {
            /* Title and section headings (unindented lines) are bold;
             * indented key/scope lines stay plain. */
            attr = (attr_t)A_BOLD;
        }
        draw_segment((int)index, 0, right, lines[line_index], attr);
    }
    draw_scrollbar_at(right, 0, visible, (long long)count, visible,
                      app->help_scroll);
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

static void draw_log(App *app)
{
    int visible = content_height();
    long long line = 0;
    int y = 0;
    size_t global = app->first_offset;
    size_t p;
    size_t r;
    const PgCommit *previous = NULL;
    int right;

    clamp_scroll(app);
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
                                 app->selection_custom
                                     ? pair_attr(app, PG_PAIR_GRAPH_LOG)
                                     : (pair_attr(app, PG_PAIR_GRAPH) |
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

static attr_t status_code_attr(const App *app, char code, int selected)
{
    attr_t semantic;

    switch (code) {
    case 'A':
        semantic = pair_attr(app, PG_PAIR_ADD);
        break;
    case 'D':
    case 'U':
        semantic = pair_attr(app, PG_PAIR_ERROR);
        break;
    case 'R':
    case 'C':
        semantic = pair_attr(app, PG_PAIR_GRAPH);
        break;
    case 'M':
    case 'T':
        semantic = pair_attr(app, PG_PAIR_WARN);
        break;
    case '?':
        semantic = (attr_t)A_DIM;
        break;
    default:
        return selected ? (attr_t)A_REVERSE : 0;
    }
    /* On a selected row the semantic colour is kept as a chip by
     * reversing it (coloured background, default foreground) instead
     * of dropping it to plain reverse. */
    return selected ? (semantic | (attr_t)A_REVERSE) : semantic;
}

static void draw_status(App *app)
{
    int visible = content_height();
    int top = status_top_lines(app);
    int rows_visible = status_visible_rows(app);
    int right = COLS;
    int y = 0;
    char *line = NULL;
    size_t row_index;

    clamp_status_scroll(app);
    if (visible <= 0) {
        return;
    }
    if (COLS > 1 &&
        scrollbar_metrics((long long)app->status_row_count, rows_visible,
                          app->status_scroll, NULL, NULL)) {
        right = COLS - 1;
    }
    /* Branch line. */
    if (app->status.detached) {
        char short_oid[16];
        const char *oid = app->status.oid ? app->status.oid : "";
        if (strcmp(oid, "(initial)") == 0) {
            line = dup_printf("Detached HEAD");
        } else {
            snprintf(short_oid, sizeof(short_oid), "%.12s", oid);
            line = dup_printf("Detached HEAD at %s", short_oid);
        }
    } else if (app->status.unborn) {
        line = dup_printf("No commits yet on %s",
                          app->status.head ? app->status.head : "?");
    } else if (app->status.head) {
        line = dup_printf("Branch %s", app->status.head);
    } else {
        line = dup_printf("Unknown branch");
    }
    if (line) {
        draw_segment(y, 0, COLS, line, (attr_t)A_BOLD);
        free(line);
        line = NULL;
    }
    y++;
    /* Upstream / ahead-behind line. */
    if (top > 1 && y < visible) {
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
            char *display_path = NULL;

            x = draw_segment(y, x, right - x, "  ", base);
            if (x < right) {
                char code_text[2];
                code_text[0] = entry->code;
                code_text[1] = '\0';
                x = draw_segment(y, x, right - x, code_text,
                                 status_code_attr(app, entry->code, 0) |
                                     (selected ? (attr_t)A_UNDERLINE : 0));
            }
            if (entry->orig_path) {
                display_path = dup_printf("%s -> %s", entry->orig_path,
                                          entry->path);
            }
            if (x < right) {
                x = draw_segment(y, x, right - x, "  ", base);
            }
            if (x < right) {
                const char *text =
                    display_path ? display_path : entry->path;

                if ((long long)pg_text_width(text) >
                    (long long)(right - x)) {
                    const char *slash = strrchr(entry->path, '/');
                    text = slash ? slash + 1 : entry->path;
                }
                draw_segment(y, x, right - x, text,
                             base | (entry->group == PG_STATUS_GROUP_UNTRACKED
                                         ? (attr_t)A_DIM
                                         : 0));
            }
            free(display_path);
        }
        y++;
    }
    draw_scrollbar_at(COLS - 1, top, rows_visible,
                      (long long)app->status_row_count, rows_visible,
                      app->status_scroll);
}

static char *dup_range_app(const char *start, size_t len)
{
    char *copy = malloc(len + 1);
    if (!copy) {
        return NULL;
    }
    memcpy(copy, start, len);
    copy[len] = '\0';
    return copy;
}

/* Plain-text attribute for a diff line background. Without colors this is
 * the caller's fallback (semantic foreground pair); with colors it is the
 * tinted-background pair. */
static attr_t diff_bg_plain_attr(const App *app, int bg, attr_t fallback)
{
    if (bg == PG_DIFF_BG_NORMAL || !app->colors_ready) {
        return fallback;
    }
    if (bg == PG_DIFF_BG_ADD) {
        return pair_attr(app, PG_PAIR_ADD_BG_PLAIN);
    }
    return pair_attr(app, app->diff_bg_custom ? PG_PAIR_DEL_BG_PLAIN
                                              : PG_PAIR_DEL_BG_BASIC);
}

/* Attribute for one syntax token on a given line background.
 * COLOR_PAIR values are bit fields: OR-ing two pairs would select a third,
 * unintended pair, so colored tokens always use exactly one pair. */
static attr_t syntax_token_attr(const App *app, PgTokenKind kind,
                                attr_t plain_attr, int bg)
{
    if (!app->colors_ready) {
        return plain_attr;
    }
    if (bg != PG_DIFF_BG_NORMAL && !app->diff_bg_custom) {
        /* Basic-color fallback: black on the bright green/red tint. */
        attr_t base = pair_attr(app, bg == PG_DIFF_BG_ADD
                                         ? PG_PAIR_ADD_BG_PLAIN
                                         : PG_PAIR_DEL_BG_BASIC);
        return kind == PG_TOK_COMMENT ? base | (attr_t)A_DIM : base;
    }
    if (bg != PG_DIFF_BG_NORMAL) {
        int base_pair = bg == PG_DIFF_BG_ADD ? PG_PAIR_ADD_BG_PLAIN
                                             : PG_PAIR_DEL_BG_PLAIN;
        switch (kind) {
        case PG_TOK_KEYWORD:
            return pair_attr(app, base_pair + 1);
        case PG_TOK_STRING:
            return pair_attr(app, base_pair + 2);
        case PG_TOK_NUMBER:
            return pair_attr(app, base_pair + 3);
        case PG_TOK_TYPE:
            return pair_attr(app, base_pair + 4);
        case PG_TOK_COMMENT:
            return pair_attr(app, base_pair) | (attr_t)A_DIM;
        default:
            return pair_attr(app, base_pair);
        }
    }
    switch (kind) {
    case PG_TOK_KEYWORD:
        return pair_attr(app, PG_PAIR_GRAPH);
    case PG_TOK_STRING:
        return pair_attr(app, PG_PAIR_WARN);
    case PG_TOK_COMMENT:
        return (attr_t)A_DIM;
    case PG_TOK_NUMBER:
        return pair_attr(app, PG_PAIR_HASH);
    case PG_TOK_TYPE:
        return pair_attr(app, PG_PAIR_SYNTAX_TYPE);
    default:
        return plain_attr;
    }
}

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
static size_t diff_line_hscroll_offset(App *app, const char *text,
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
static int draw_highlighted_text(App *app, int y, int x, int budget,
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
            char *segment = dup_range_app(clipped + cursor,
                                          tokens[i].start - cursor);
            if (segment) {
                cur_x = draw_segment(y, cur_x, budget - (cur_x - x), segment,
                                     plain_attr);
                free(segment);
            }
        }
        if (tokens[i].end > tokens[i].start) {
            char *segment = dup_range_app(clipped + tokens[i].start,
                                          tokens[i].end - tokens[i].start);
            if (segment) {
                cur_x = draw_segment(
                    y, cur_x, budget - (cur_x - x), segment,
                    syntax_token_attr(app, tokens[i].kind, plain_attr, bg));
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
static void lex_advance_discard(App *app, const char *text,
                                PgLexState *state)
{
    PgToken discard[32];

    if (app->diff_highlight && app->diff_lang != PG_LANG_PLAIN) {
        (void)pg_highlight_line(text, app->diff_lang, state, discard,
                                sizeof(discard) / sizeof(discard[0]));
    }
}

static int diff_highlight_active(App *app)
{
    return app->diff_highlight && app->diff_lang != PG_LANG_PLAIN &&
           app->diff_patch_loaded;
}

static void draw_diff_unified(App *app, int pane_x, int pane_w, int visible)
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
    for (i = 0; i < app->diff_patch.header_count; i++) {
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
        for (i = 0; i < app->diff_patch.line_count; i++) {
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
    for (i = 0; i < app->diff_patch.hunk_count; i++) {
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
        if (hunk_end_display < app->diff_scroll) {
            display += (long long)hunk->line_count;
            continue;
        }
        for (j = 0; j < hunk->line_count; j++) {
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
                    plain = pair_attr(app, PG_PAIR_ADD);
                } else if (line->kind == '-') {
                    plain = pair_attr(app, PG_PAIR_ERROR);
                } else if (line->kind == '\\') {
                    plain = (attr_t)A_DIM;
                }
                bg = diff_bg_for_kind(line->kind);
                text_plain = diff_bg_plain_attr(app, bg, plain);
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
static int draw_sbs_side(App *app, int y, int x, int width,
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
        attr_t text_plain = diff_bg_plain_attr(app, bg, plain);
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

static void draw_diff_sbs(App *app, int pane_x, int pane_w, int visible)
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
    for (i = 0; i < app->diff_patch.header_count; i++) {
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
    for (i = 0; i < app->diff_patch.hunk_count; i++) {
        const PgDiffHunk *hunk = &app->diff_patch.hunks[i];
        PgLexState old_state;
        PgLexState new_state;
        size_t idx = hunk->first_line;
        size_t end = hunk->first_line + hunk->line_count;
        long long hunk_rows = (long long)sbs_hunk_rows(&app->diff_patch, hunk);
        int last_old_end_x = -1;
        int last_new_end_x = -1;
        int last_old_y = -1;
        int last_new_y = -1;
        long long last_old_display = -1;
        long long last_new_display = -1;
        char last_kind = 0;

        pg_highlight_init_state(&old_state);
        pg_highlight_init_state(&new_state);
        if (display >= app->diff_scroll && y < visible) {
            draw_segment(y, pane_x, pane_w, hunk->header, (attr_t)A_DIM);
            y++;
        }
        display++;
        if (display + hunk_rows < app->diff_scroll) {
            display += hunk_rows;
            continue;
        }
        while (idx < end) {
            const PgDiffLine *line = &app->diff_patch.lines[idx];
            if (line->kind == PG_DIFF_LINE_CONTEXT) {
                PgLexState old_before = old_state;
                PgLexState new_before = new_state;
                int in_view = display >= app->diff_scroll && y < visible;

                lex_advance_discard(app, line->text, &old_state);
                lex_advance_discard(app, line->text, &new_state);
                if (in_view) {
                    last_old_end_x = draw_sbs_side(
                        app, y, pane_x, left_w, line->old_no, old_width, ' ',
                        line, diff_highlight_active(app) ? &old_before : NULL,
                        0, PG_DIFF_BG_NORMAL);
                    last_old_y = y;
                    last_new_end_x = draw_sbs_side(
                        app, y, right_x, right_w, line->new_no, new_width,
                        ' ', line,
                        diff_highlight_active(app) ? &new_before : NULL, 0,
                        PG_DIFF_BG_NORMAL);
                    last_new_y = y;
                    draw_segment(y, pane_x + left_w, 1, "\xE2\x94\x82",
                                 (attr_t)A_DIM);
                    y++;
                }
                last_old_display = display;
                last_new_display = display;
                last_kind = ' ';
                display++;
                idx++;
                continue;
            }
            if (line->kind == PG_DIFF_LINE_MARKER) {
                /* Attaches to the previous line's row on its side(s). */
                long long marker_row = last_kind == '-'
                                           ? last_old_display
                                           : last_kind == '+'
                                                 ? last_new_display
                                                 : last_old_display;
                if (marker_row >= app->diff_scroll &&
                    marker_row < app->diff_scroll + visible) {
                    int marker_y = (int)(marker_row - app->diff_scroll);
                    if ((last_kind == '-' || last_kind == ' ') &&
                        last_old_y == marker_y &&
                        last_old_end_x >= pane_x) {
                        draw_segment(marker_y, last_old_end_x,
                                     left_w - (last_old_end_x - pane_x),
                                     line->text, (attr_t)A_DIM);
                    }
                    if ((last_kind == '+' || last_kind == ' ') &&
                        last_new_y == marker_y &&
                        last_new_end_x >= right_x) {
                        draw_segment(marker_y, last_new_end_x,
                                     right_w - (last_new_end_x - right_x),
                                     line->text, (attr_t)A_DIM);
                    }
                }
                idx++;
                continue;
            }
            {
                /* A delete/add block aligned by ordinal. */
                size_t block_start = idx;
                size_t old_ord = 0;
                size_t new_ord = 0;
                size_t block_old = 0;
                size_t block_new = 0;
                size_t j;
                long long block_display = display;

                for (j = idx; j < end; j++) {
                    char k = app->diff_patch.lines[j].kind;
                    if (k == PG_DIFF_LINE_CONTEXT ||
                        k == PG_DIFF_LINE_MARKER) {
                        break;
                    }
                    if (k == PG_DIFF_LINE_DELETE) {
                        block_old++;
                    } else {
                        block_new++;
                    }
                }
                for (j = block_start; j < end; j++) {
                    const PgDiffLine *entry = &app->diff_patch.lines[j];
                    char kind = entry->kind;
                    size_t ord;
                    long long row_display;
                    int row_in_view;
                    int row_y;

                    if (kind == PG_DIFF_LINE_CONTEXT ||
                        kind == PG_DIFF_LINE_MARKER) {
                        break;
                    }
                    if (kind == PG_DIFF_LINE_DELETE) {
                        ord = old_ord++;
                        row_display = block_display + (long long)ord;
                        row_in_view = row_display >= app->diff_scroll &&
                                      (row_display - app->diff_scroll) <
                                          visible;
                        row_y = app->diff_top_offset +
                                (int)(row_display - app->diff_scroll);
                        {
                            PgLexState before = old_state;
                            lex_advance_discard(app, entry->text, &old_state);
                            last_old_display = row_display;
                            last_kind = '-';
                            if (row_in_view) {
                                fill_span(row_y, pane_x, left_w,
                                          diff_bg_plain_attr(
                                              app, PG_DIFF_BG_DELETE,
                                              pair_attr(app, PG_PAIR_ERROR)));
                                last_old_end_x = draw_sbs_side(
                                    app, row_y, pane_x, left_w, entry->old_no,
                                    old_width, '-', entry,
                                    diff_highlight_active(app) ? &before
                                                               : NULL,
                                    pair_attr(app, PG_PAIR_ERROR),
                                    PG_DIFF_BG_DELETE);
                                last_old_y = row_y;
                                draw_segment(row_y, pane_x + left_w, 1,
                                             "\xE2\x94\x82", (attr_t)A_DIM);
                            }
                        }
                    } else if (kind == PG_DIFF_LINE_ADD) {
                        ord = new_ord++;
                        row_display = block_display + (long long)ord;
                        row_in_view = row_display >= app->diff_scroll &&
                                      (row_display - app->diff_scroll) <
                                          visible;
                        row_y = app->diff_top_offset +
                                (int)(row_display - app->diff_scroll);
                        {
                            PgLexState before = new_state;
                            lex_advance_discard(app, entry->text, &new_state);
                            last_new_display = row_display;
                            last_kind = '+';
                            if (row_in_view) {
                                fill_span(row_y, right_x, right_w,
                                          diff_bg_plain_attr(
                                              app, PG_DIFF_BG_ADD,
                                              pair_attr(app, PG_PAIR_ADD)));
                                last_new_end_x = draw_sbs_side(
                                    app, row_y, right_x, right_w,
                                    entry->new_no, new_width, '+', entry,
                                    diff_highlight_active(app) ? &before
                                                               : NULL,
                                    pair_attr(app, PG_PAIR_ADD),
                                    PG_DIFF_BG_ADD);
                                last_new_y = row_y;
                                draw_segment(row_y, pane_x + left_w, 1,
                                             "\xE2\x94\x82", (attr_t)A_DIM);
                            }
                        }
                    }
                }
                display += (long long)(block_old > block_new ? block_old
                                                              : block_new);
                while (idx < end &&
                       app->diff_patch.lines[idx].kind !=
                           PG_DIFF_LINE_CONTEXT) {
                    idx++;
                }
                y = app->diff_top_offset +
                    (int)(display - app->diff_scroll);
                if (y < app->diff_top_offset) {
                    y = app->diff_top_offset;
                }
                if (y > visible) {
                    y = visible;
                }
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
        }
    }
}

static void draw_diff_file_list(App *app, int area_w)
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
                pair_attr(app, PG_PAIR_ADD) |
                    (app->diff_focus_file ? (attr_t)A_BOLD
                                          : (attr_t)A_DIM));
            if (header_x < eff_w) {
                draw_segment(y, header_x, eff_w - header_x, dels_text,
                             pair_attr(app, PG_PAIR_ERROR) |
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
                lrow->dir_len ? dup_range_app(lrow->dir, lrow->dir_len)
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
                code_attr = status_code_attr(app, entry->code, 0) |
                            (attr_t)A_UNDERLINE;
            } else if (entry->code == 'A') {
                code_attr = diff_bg_plain_attr(
                    app, PG_DIFF_BG_ADD, pair_attr(app, PG_PAIR_ADD));
            } else if (entry->code == 'D' || entry->code == 'U') {
                code_attr = diff_bg_plain_attr(
                    app, PG_DIFF_BG_DELETE, pair_attr(app, PG_PAIR_ERROR));
            } else {
                code_attr = status_code_attr(app, entry->code, 0);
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
                    char *dir = dup_range_app(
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
                             base | pair_attr(app, PG_PAIR_WARN));
            } else {
                /* Counts are foreground-only semantic colours (no
                 * tinted backgrounds); the cursor row underlines them. */
                attr_t adds_attr =
                    pair_attr(app, PG_PAIR_ADD) |
                    (cursor ? (attr_t)A_UNDERLINE : 0);
                attr_t dels_attr =
                    pair_attr(app, PG_PAIR_ERROR) |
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

static void draw_diff(App *app)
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

    clamp_diff_scrolls(app);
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
    if (app->diff_loading && app->diff_has_selection &&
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
                         pair_attr(app, PG_PAIR_ERROR));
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

static void draw_inspector_header(App *app)
{
    char short_hash[13];
    const char *hash_text;
    size_t hash_w;
    char relative[64];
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
                     (attr_t)A_BOLD | pair_attr(app, PG_PAIR_HASH));
    } else {
        draw_segment(0, 0, COLS, app->inspector.subject, (attr_t)A_BOLD);
    }
    if (content_height() <= 1) {
        return;
    }
    pg_format_relative_time(app->inspector.timestamp,
                            (long long)time(NULL), relative,
                            sizeof(relative));
    if (app->inspector.decorations && app->inspector.decorations[0] != '\0') {
        line = dup_printf("%s <%s> · %s · (%s)", app->inspector.author,
                          app->inspector.email, relative,
                          app->inspector.decorations);
    } else {
        line = dup_printf("%s <%s> · %s", app->inspector.author,
                          app->inspector.email, relative);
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

static void draw_inspector_message(App *app)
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

    clamp_message_scroll(app);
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
            char *segment = dup_range_app(message + pos, stored_len);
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

static void draw_frame(App *app)
{
    if (LINES <= 0 || COLS <= 0) {
        return;
    }
    werase(stdscr);
    if (app->help_mode) {
        draw_help(app);
    } else if (app->view == PG_VIEW_STATUS) {
        draw_status(app);
    } else if (app->view == PG_VIEW_INSPECTOR) {
        draw_inspector_header(app);
        if (app->message_mode) {
            draw_inspector_message(app);
        } else {
            draw_diff(app);
        }
    } else if (app->view == PG_VIEW_DIFF) {
        draw_diff(app);
    } else if (window_commit_total(app) == 0) {
        draw_empty(app);
    } else {
        draw_log(app);
    }
    draw_footer(app);
}

/* ------------------------------------------------------------------ */
/* Event handling                                                      */
/* ------------------------------------------------------------------ */

typedef struct {
    int x;
    int y0;
    int rows;
    long long total;
    long long visible;
    long long scroll;
} PgScrollbarPane;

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
        pane->y0 = 0;
        pane->rows = content_height();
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
    case PG_SB_HELP:
        pane->x = COLS - 1;
        pane->y0 = 0;
        pane->rows = content_height();
        pane->total = (long long)help_line_count(app);
        pane->visible = pane->rows;
        pane->scroll = app->help_scroll;
        break;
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
    int start;
    int len;

    if (event->type != PG_INPUT_MOUSE || event->mouse_wheel != 0) {
        return 0;
    }
    if (!scrollbar_pane(app, target, &pane)) {
        if (app->scrollbar_drag == target) {
            app->scrollbar_drag = PG_SB_NONE;
        }
        return 0;
    }
    if (!event->mouse_pressed) {
        if (event->mouse_button == 1 &&
            app->scrollbar_drag == target) {
            app->scrollbar_drag = PG_SB_NONE;
            return 1;
        }
        return 0;
    }
    if (event->mouse_button != 1) {
        return 0;
    }
    if (!scrollbar_metrics(pane.total, pane.visible, pane.scroll, &start,
                           &len)) {
        return 0;
    }
    if (app->scrollbar_drag == target) {
        long long track = pane.rows;
        long long max_scroll = pane.total - pane.visible;
        long long pos = (long long)event->mouse_y - pane.y0 -
                        app->scrollbar_grab_offset;
        long long scroll = 0;

        if (pos < 0) {
            pos = 0;
        }
        if (pos > track - len) {
            pos = track - len;
        }
        if (track > len && max_scroll > 0) {
            scroll = (pos * max_scroll) / (track - len);
        }
        scrollbar_set_scroll(app, target, scroll);
        clear_status(app);
        return 1;
    }
    if (event->mouse_x != pane.x || event->mouse_y < pane.y0 ||
        event->mouse_y >= pane.y0 + pane.rows) {
        return 0;
    }
    clear_status(app);
    if (event->mouse_y >= pane.y0 + start &&
        event->mouse_y < pane.y0 + start + len) {
        app->scrollbar_drag = target;
        app->scrollbar_grab_offset = event->mouse_y - (pane.y0 + start);
        return 1;
    }
    scrollbar_set_scroll(app, target,
                         pane.scroll + (event->mouse_y < pane.y0 + start
                                            ? -pane.visible
                                            : pane.visible));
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
            app, app->scroll_line + event->mouse_y);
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
        long long line = display_line_for_commit(app, (size_t)top_commit);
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
                    display_line_for_commit(app, (size_t)first);

                if (line > 0) {
                    long long header = line - 1;
                    long long visible = content_height();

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

static void refresh_diff(App *app)
{
    char *selected_path = NULL;
    int saved_focus = app->diff_focus_file;

    if (app->diff_options.mode == PG_DIFF_PREVIEW) {
        if (app->diff_has_selection) {
            start_diff_load_for_selected(app);
            set_status(app, "Refreshed");
        }
        return;
    }
    if (app->diff_has_selection &&
        app->diff_selected < app->diff_meta.count) {
        selected_path = strdup(app->diff_meta.files[app->diff_selected].path);
    }
    if (load_diff_metadata(app, selected_path)) {
        app->diff_focus_file = saved_focus;
        set_status(app, "Refreshed");
    }
    free(selected_path);
}

static int handle_diff_char(App *app, uint32_t cp)
{
    long long page_lines = content_height() > 0 ? content_height() : 1;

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
        refresh_diff(app);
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

static void handle_diff_special(App *app, PgSpecialKey special)
{
    long long page_lines = content_height() > 0 ? content_height() : 1;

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

static void handle_diff_mouse(App *app, const PgInputEvent *event)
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

static int handle_event(App *app, const PgInputEvent *event)
{
    if (app->help_mode) {
        return handle_help_event(app, event);
    }
    return handle_normal_event(app, event);
}

/* ------------------------------------------------------------------ */
/* Terminal setup and main loop                                        */
/* ------------------------------------------------------------------ */

/* Parse an OSC 11 reply "rgb:RR/GG/BB" (1-4 hex digits per component).
 * Returns 1 and sets *light_out when a response was parsed. */
static int parse_osc11_response(const char *buf, size_t len, int *light_out)
{
    size_t i;
    double components[3];
    int comp;

    for (i = 0; i + 4 <= len; i++) {
        if (memcmp(buf + i, "rgb:", 4) == 0) {
            size_t pos = i + 4;
            for (comp = 0; comp < 3; comp++) {
                long value = 0;
                int digits = 0;
                while (pos < len) {
                    char c = buf[pos];
                    int digit;
                    if (c >= '0' && c <= '9') {
                        digit = c - '0';
                    } else if (c >= 'a' && c <= 'f') {
                        digit = c - 'a' + 10;
                    } else if (c >= 'A' && c <= 'F') {
                        digit = c - 'A' + 10;
                    } else {
                        break;
                    }
                    value = value * 16 + digit;
                    digits++;
                    pos++;
                    if (digits > 4) {
                        return 0;
                    }
                }
                if (digits == 0) {
                    return 0;
                }
                components[comp] =
                    (double)value / (double)((1 << (4 * digits)) - 1);
                if (comp < 2) {
                    if (pos >= len || buf[pos] != '/') {
                        return 0;
                    }
                    pos++;
                }
            }
            {
                double luminance = 0.2126 * components[0] +
                                   0.7152 * components[1] +
                                   0.0722 * components[2];
                *light_out = luminance > 0.5;
            }
            return 1;
        }
    }
    return 0;
}

/* Best-effort light/dark terminal detection for diff background tints:
 * COLORFGBG first, then an OSC 11 background query (30 ms). Defaults to
 * dark when the terminal does not answer. Runs before initscr with the
 * tty briefly in raw mode; the original termios is always restored. */
static int terminal_is_light(void)
{
    const char *fgbg = getenv("COLORFGBG");
    struct termios original;
    struct termios raw;
    struct pollfd pfd;
    char buffer[128];
    ssize_t count;
    int light = 0;

    if (fgbg) {
        const char *separator = strrchr(fgbg, ';');
        if (separator) {
            long bg = strtol(separator + 1, NULL, 10);
            return bg == 7 || bg == 15;
        }
    }
    if (tcgetattr(STDIN_FILENO, &original) != 0) {
        return 0;
    }
    raw = original;
    cfmakeraw(&raw);
    if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) != 0) {
        return 0;
    }
    {
        static const char query[] = "\033]11;?\007";
        ssize_t written = write(STDOUT_FILENO, query, sizeof(query) - 1);
        (void)written;
    }
    pfd.fd = STDIN_FILENO;
    pfd.events = POLLIN;
    pfd.revents = 0;
    if (poll(&pfd, 1, 30) > 0 && (pfd.revents & POLLIN)) {
        count = read(STDIN_FILENO, buffer, sizeof(buffer) - 1);
        if (count > 0) {
            (void)parse_osc11_response(buffer, (size_t)count, &light);
        }
    }
    (void)tcsetattr(STDIN_FILENO, TCSANOW, &original);
    return light;
}

/* Request X10 + motion + SGR mouse reporting directly. ncurses' own
 * mousemask path is bypassed because the input parser above consumes raw
 * stdin and because macOS ncurses 6.0 drops wheel-down reports. */
static void terminal_mouse(int enable)
{
    const char *sequence = enable ? "\033[?1000h\033[?1002h\033[?1006h"
                                  : "\033[?1006l\033[?1002l\033[?1000l";
    fputs(sequence, stdout);
    fflush(stdout);
}

struct signal_state {
    struct sigaction stop_action;
    struct sigaction term_action;
    struct sigaction winch_action;
    struct sigaction pipe_action;
};

static void install_signals(struct signal_state *state)
{
    struct sigaction action;

    memset(&action, 0, sizeof(action));
    action.sa_handler = handle_stop_signal;
    sigemptyset(&action.sa_mask);
    action.sa_flags = 0; /* no SA_RESTART: poll/read must wake up */
    sigaction(SIGINT, &action, &state->stop_action);
    sigaction(SIGTERM, &action, &state->term_action);

    memset(&action, 0, sizeof(action));
    action.sa_handler = handle_resize_signal;
    sigemptyset(&action.sa_mask);
    action.sa_flags = 0;
    sigaction(SIGWINCH, &action, &state->winch_action);

    memset(&action, 0, sizeof(action));
    action.sa_handler = SIG_IGN;
    sigemptyset(&action.sa_mask);
    sigaction(SIGPIPE, &action, &state->pipe_action);
}

static void restore_signals(const struct signal_state *state)
{
    sigaction(SIGINT, &state->stop_action, NULL);
    sigaction(SIGTERM, &state->term_action, NULL);
    sigaction(SIGWINCH, &state->winch_action, NULL);
    sigaction(SIGPIPE, &state->pipe_action, NULL);
}

static void app_free(App *app)
{
    cancel_and_join_diff_worker(app);
    free_window_pages(app);
    free(app->confirmed_query);
    free(app->matches);
    free(app->status_message);
    pg_status_free(&app->status);
    free(app->status_rows);
    free(app->status_matches);
    free(app->diff_rows);
    {
        size_t i;

        for (i = 0; i < app->diff_collapsed_count; i++) {
            free(app->diff_collapsed_dirs[i]);
        }
    }
    free(app->diff_collapsed_dirs);
    pg_diff_meta_free(&app->diff_meta);
    pg_diff_patch_free(&app->diff_patch);
    free(app->diff_patch_path);
    free(app->diff_patch_error);
    free(app->diff_matches);
    free(app->diff_options.preview_path);
    free((void *)app->inspector_revisions);
    pg_commit_info_free(&app->inspector);
    if (app->diff_pipe[0] >= 0) {
        close(app->diff_pipe[0]);
    }
    if (app->diff_pipe[1] >= 0) {
        close(app->diff_pipe[1]);
    }
    pthread_mutex_destroy(&app->diff_mutex);
}

int pg_app_run(const PgAppConfig *config)
{
    App app;
    PgInputParser *parser;
    struct signal_state signals;
    int result = 0;

    memset(&app, 0, sizeof(app));
    app.diff_pipe[0] = -1;
    app.diff_pipe[1] = -1;
    pthread_mutex_init(&app.diff_mutex, NULL);
    if (pipe(app.diff_pipe) == 0) {
        int flags = fcntl(app.diff_pipe[0], F_GETFL, 0);
        if (flags >= 0) {
            (void)fcntl(app.diff_pipe[0], F_SETFL, flags | O_NONBLOCK);
        }
    } else {
        app.diff_pipe[0] = -1;
        app.diff_pipe[1] = -1;
    }
    app.diff_search_cursor = -1;
    app.diff_cursor_row = -1;
    if (config && config->log_options) {
        app.options = *config->log_options;
    } else {
        pg_log_options_init(&app.options);
    }
    if (config && config->diff_options) {
        app.diff_options = *config->diff_options;
    } else {
        pg_diff_options_init(&app.diff_options);
    }
    app.base_diff_options = app.diff_options;
    app.diff_highlight = !app.diff_options.no_highlight;
    app.diff_light_theme = terminal_is_light();
    app.view = config ? config->initial_view : PG_VIEW_LOG;
    app.empty_repository = config ? config->empty_repository : 0;

    /* Take ownership of the initial log page, if any. */
    if (config && config->initial_log_page) {
        PgPage *initial_page = config->initial_log_page;
        app.pages = malloc(sizeof(PgPage));
        if (app.pages) {
            app.pages[0] = *initial_page;
            app.page_count = 1;
            app.page_cap = 1;
            app.first_offset = 0;
            app.log_loaded = 1;
        } else {
            pg_page_free(initial_page);
        }
        memset(initial_page, 0, sizeof(*initial_page));
    }
    if (window_commit_total(&app) > 0) {
        app.has_selection = 1;
        app.selected = 0;
    }
    /* Take ownership of the initial status data, if any. */
    if (config && config->initial_status) {
        PgStatus *initial_status = config->initial_status;
        app.status = *initial_status;
        memset(initial_status, 0, sizeof(*initial_status));
        app.status_loaded = 1;
        if (!reserve_status_rows(&app, &app.status)) {
            fprintf(stderr, "Cannot allocate status rows\n");
            app_free(&app);
            return 1;
        }
        rebuild_status_rows(&app);
        if (app.status_row_count > 0) {
            app.status_has_selection = 1;
            app.status_selected_row = 0;
        }
    }
    /* Take ownership of the initial diff metadata, if any. */
    if (config && config->initial_diff_meta) {
        PgDiffMeta *initial_meta = config->initial_diff_meta;
        app.diff_meta = *initial_meta;
        memset(initial_meta, 0, sizeof(*initial_meta));
        app.diff_loaded = 1;
        app.diff_has_selection = app.diff_meta.count > 0;
        app.diff_selected = 0;
        if (!reserve_diff_rows(&app, &app.diff_meta)) {
            fprintf(stderr, "Cannot allocate diff rows\n");
            app_free(&app);
            return 1;
        }
        diff_rebuild_rows(&app);
        app.diff_cursor_row = diff_row_for_entry(&app, 0);
    }
    /* Take ownership of the initial inspector info, if any. */
    if (config && config->initial_inspector) {
        PgCommitInfo *initial_info = config->initial_inspector;
        app.inspector = *initial_info;
        memset(initial_info, 0, sizeof(*initial_info));
        app.inspector_has_info = 1;
        app.prev_view = PG_VIEW_LOG;
        build_inspector_diff_options(&app);
        app.diff_top_offset = 3;
    }
    if (config && config->initial_notice) {
        set_status_owned(&app, strdup(config->initial_notice), 1);
    }
    recompute_log_matches(&app);

    parser = calloc(1, sizeof(PgInputParser));
    if (!parser) {
        app_free(&app);
        return 1;
    }
    pg_input_parser_init(parser);

    if (!initscr()) {
        free(parser);
        app_free(&app);
        return 1;
    }
    install_signals(&signals);
    raw();
    noecho();
    keypad(stdscr, FALSE);
    curs_set(0);
    if (has_colors()) {
        start_color();
        use_default_colors();
        init_pair(PG_PAIR_HASH, COLOR_CYAN, -1);
        init_pair(PG_PAIR_GRAPH, COLOR_MAGENTA, -1);
        init_pair(PG_PAIR_ERROR, COLOR_RED, -1);
        init_pair(PG_PAIR_ADD, COLOR_GREEN, -1);
        init_pair(PG_PAIR_WARN, COLOR_YELLOW, -1);
        init_pair(PG_PAIR_SYNTAX_TYPE, COLOR_BLUE, -1);
        app.colors_ready = 1;
        /* Diff line backgrounds (see below for palette selection). */
        /* init_color takes 0-1000 per channel. Foregrounds are explicit
         * RGB values (palette indices 16+) because the named ANSI
         * white/black entries flip meaning between light and dark
         * terminal themes. The palette follows the detected theme:
         * pale tints with dark text on light themes, dark tints with
         * light text on dark themes. */
        {
            int light = app.diff_light_theme;
            int custom_ok = COLOR_PAIRS > PG_PAIR_DEL_BG_TYPE &&
                            can_change_color() &&
                            COLORS > PG_COLOR_FG_NUMBER &&
                            init_color(PG_COLOR_ADD_BG,
                                       light ? 730 : 140, light ? 900 : 360,
                                       light ? 730 : 140) == OK &&
                            init_color(PG_COLOR_DEL_BG,
                                       light ? 960 : 360, light ? 800 : 130,
                                       light ? 760 : 130) == OK &&
                            init_color(PG_COLOR_FG_PLAIN,
                                       light ? 160 : 950, light ? 160 : 950,
                                       light ? 160 : 950) == OK &&
                            init_color(PG_COLOR_FG_KEYWORD,
                                       light ? 670 : 1000, light ? 0 : 550,
                                       light ? 670 : 1000) == OK &&
                            init_color(PG_COLOR_FG_STRING,
                                       light ? 590 : 1000, light ? 450 : 1000,
                                       light ? 0 : 550) == OK &&
                            init_color(PG_COLOR_FG_TYPE,
                                       light ? 0 : 550, light ? 275 : 780,
                                       light ? 705 : 1000) == OK &&
                            init_color(PG_COLOR_FG_NUMBER,
                                       light ? 0 : 950, light ? 510 : 950,
                                       light ? 510 : 950) == OK;
            if (custom_ok) {
                app.diff_bg_custom = 1;
                init_pair(PG_PAIR_ADD_BG_PLAIN, PG_COLOR_FG_PLAIN,
                          PG_COLOR_ADD_BG);
                init_pair(PG_PAIR_ADD_BG_KEYWORD, PG_COLOR_FG_KEYWORD,
                          PG_COLOR_ADD_BG);
                init_pair(PG_PAIR_ADD_BG_STRING, PG_COLOR_FG_STRING,
                          PG_COLOR_ADD_BG);
                init_pair(PG_PAIR_ADD_BG_NUMBER, PG_COLOR_FG_NUMBER,
                          PG_COLOR_ADD_BG);
                init_pair(PG_PAIR_ADD_BG_TYPE, PG_COLOR_FG_TYPE,
                          PG_COLOR_ADD_BG);
                init_pair(PG_PAIR_DEL_BG_PLAIN, PG_COLOR_FG_PLAIN,
                          PG_COLOR_DEL_BG);
                init_pair(PG_PAIR_DEL_BG_KEYWORD, PG_COLOR_FG_KEYWORD,
                          PG_COLOR_DEL_BG);
                init_pair(PG_PAIR_DEL_BG_STRING, PG_COLOR_FG_STRING,
                          PG_COLOR_DEL_BG);
                init_pair(PG_PAIR_DEL_BG_NUMBER, PG_COLOR_FG_NUMBER,
                          PG_COLOR_DEL_BG);
                init_pair(PG_PAIR_DEL_BG_TYPE, PG_COLOR_FG_TYPE,
                          PG_COLOR_DEL_BG);
            }
            {
                /* Log-view palette: sky hashes/decorations, muted
                 * slate graph gutter, and a soft slate selection band
                 * instead of plain ANSI reverse. */
                int log_ok =
                    COLOR_PAIRS > PG_PAIR_GRAPH_LOG &&
                    can_change_color() &&
                    COLORS > PG_COLOR_GRAPH_LOG &&
                    init_color(PG_COLOR_HASH_FG, light ? 0 : 490,
                               light ? 412 : 827,
                               light ? 627 : 988) == OK &&
                    init_color(PG_COLOR_SELECT_BG, light ? 840 : 169,
                               light ? 867 : 200,
                               light ? 961 : 302) == OK &&
                    init_color(PG_COLOR_SELECT_FG, light ? 78 : 1000,
                               light ? 94 : 1000,
                               light ? 149 : 1000) == OK &&
                    init_color(PG_COLOR_SELECT_META, light ? 275 : 765,
                               light ? 314 : 812,
                               light ? 431 : 937) == OK &&
                    init_color(PG_COLOR_GRAPH_LOG, light ? 353 : 357,
                               light ? 392 : 420,
                               light ? 549 : 549) == OK;

                if (log_ok) {
                    app.selection_custom = 1;
                    init_pair(PG_PAIR_HASH, PG_COLOR_HASH_FG, -1);
                    init_pair(PG_PAIR_GRAPH_LOG, PG_COLOR_GRAPH_LOG, -1);
                    init_pair(PG_PAIR_SELECTED, PG_COLOR_SELECT_FG,
                              PG_COLOR_SELECT_BG);
                    init_pair(PG_PAIR_SELECTED_META, PG_COLOR_SELECT_META,
                              PG_COLOR_SELECT_BG);
                    init_pair(PG_PAIR_SELECTED_HASH, PG_COLOR_HASH_FG,
                              PG_COLOR_SELECT_BG);
                }
            }
        }
        if (!app.diff_bg_custom && COLOR_PAIRS > PG_PAIR_DEL_BG_BASIC) {
            init_pair(PG_PAIR_ADD_BG_PLAIN, COLOR_BLACK, COLOR_GREEN);
            init_pair(PG_PAIR_DEL_BG_BASIC, COLOR_WHITE, COLOR_RED);
        }
    }
    terminal_mouse(1);
    if (app.view == PG_VIEW_STATUS) {
        if (!app.status_loaded) {
            (void)load_status(&app);
        }
        ensure_status_selected_visible(&app);
    } else if (app.view == PG_VIEW_DIFF || app.view == PG_VIEW_INSPECTOR) {
        if (!app.diff_loaded) {
            (void)load_diff_metadata(&app, NULL);
        } else {
            app.diff_focus_file = COLS >= 80;
            if (app.diff_has_selection) {
                start_diff_load_for_selected(&app);
            }
        }
        if (app.view == PG_VIEW_INSPECTOR) {
            app.diff_focus_file = 0;
        }
        clamp_diff_scrolls(&app);
    } else {
        if (!app.log_loaded) {
            (void)ensure_log_loaded(&app);
        }
        ensure_selected_visible(&app);
    }

    while (!app.quit) {
        PgInputEvent event;

        if (stop_requested) {
            break;
        }
        if (resize_requested) {
            struct winsize ws;
            resize_requested = 0;
            /* Our SIGWINCH handler replaces ncurses' own, so query the
             * size explicitly instead of relying on resize_term(0, 0)
             * (which then does not pick up the new dimensions). */
            if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 &&
                ws.ws_col > 0 && ws.ws_row > 0) {
                resize_term(ws.ws_row, ws.ws_col);
            } else {
                resize_term(0, 0);
            }
            if (app.view == PG_VIEW_STATUS) {
                clamp_status_scroll(&app);
                ensure_status_selected_visible(&app);
            } else if (app.view == PG_VIEW_DIFF) {
                clamp_diff_scrolls(&app);
            } else {
                clamp_scroll(&app);
                ensure_selected_visible(&app);
            }
        }
        poll_diff_mailbox(&app);
        draw_frame(&app);
        refresh();

        if (pg_input_next(parser, &event)) {
            if (handle_event(&app, &event)) {
                break;
            }
            continue;
        }

        {
            struct pollfd pfds[2];
            /* 100 ms to reassemble a split escape sequence before treating
             * a lone ESC as the Esc key. */
            int timeout = pg_input_has_pending(parser) ? 100 : -1;
            int poll_result;

            pfds[0].fd = STDIN_FILENO;
            pfds[0].events = POLLIN;
            pfds[0].revents = 0;
            pfds[1].fd = app.diff_pipe[0];
            pfds[1].events = POLLIN;
            pfds[1].revents = 0;
            poll_result = poll(pfds, 2, timeout);
            if (poll_result < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }
            if (poll_result == 0) {
                pg_input_flush_timeout(parser);
                continue;
            }
            if (app.diff_pipe[0] >= 0 &&
                (pfds[1].revents & (POLLIN | POLLHUP | POLLERR))) {
                unsigned char drain[64];
                while (read(app.diff_pipe[0], drain, sizeof(drain)) > 0) {
                }
                poll_diff_mailbox(&app);
                continue;
            }
            if (pfds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
                unsigned char buffer[1024];
                ssize_t count = read(STDIN_FILENO, buffer, sizeof(buffer));
                if (count > 0) {
                    pg_input_feed(parser, buffer, (size_t)count);
                } else if (count == 0) {
                    break; /* stdin EOF: terminal went away */
                } else if (errno == EINTR) {
                    continue;
                } else if (errno == EIO) {
                    break;
                } else {
                    break;
                }
            }
        }
    }

    cancel_and_join_diff_worker(&app);
    terminal_mouse(0);
    endwin();
    restore_signals(&signals);
    free(parser);
    app_free(&app);
    return result;
}
