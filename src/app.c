#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include "app.h"

#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>

#include <ncurses.h>

#include "event_input.h"
#include "status_query.h"
#include "text_util.h"

#define PG_PAIR_HASH 1
#define PG_PAIR_GRAPH 2
#define PG_PAIR_ERROR 3
#define PG_PAIR_ADD 4
#define PG_PAIR_WARN 5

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

typedef struct {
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

    char *status_message;
    int status_is_error;

    int help_mode;
    long long help_scroll;

    int colors_ready;
    int quit;
} App;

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

static int append_status_row(App *app, PgStatusRow *row)
{
    if (app->status_row_count == app->status_row_cap) {
        size_t new_cap = app->status_row_cap ? app->status_row_cap * 2 : 64;
        PgStatusRow *new_data =
            realloc(app->status_rows, new_cap * sizeof(PgStatusRow));
        if (!new_data) {
            return -1;
        }
        app->status_rows = new_data;
        app->status_row_cap = new_cap;
    }
    app->status_rows[app->status_row_count++] = *row;
    return 0;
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
        if (append_status_row(app, &header) != 0) {
            return;
        }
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
            if (append_status_row(app, &row) != 0) {
                return;
            }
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
            return; /* stay in log; footer holds the error */
        }
    } else if (!ensure_log_loaded(app)) {
        return; /* stay in status; footer holds the error */
    }
    /* Search is scoped to the current view. */
    free(app->confirmed_query);
    app->confirmed_query = NULL;
    app->search_editing = 0;
    app->match_count = 0;
    app->status_match_count = 0;
    app->view = target;
    clear_status(app);
    if (target == PG_VIEW_LOG) {
        ensure_selected_visible(app);
    } else {
        ensure_status_selected_visible(app);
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
            set_status(app, "Diff view arrives in v0.3");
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
static int draw_segment(int y, int x, int max_width, const char *text,
                        attr_t attr)
{
    char *clipped;
    wchar_t *wide;
    size_t width;

    if (!text || max_width <= 0 || y < 0 || x < 0 || COLS <= 0) {
        return x;
    }
    clipped = pg_text_clip(text, (size_t)max_width);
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

static void fill_line(int y, int width, attr_t attr)
{
    wchar_t *spaces;
    int i;

    if (y < 0 || width <= 0) {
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
    move(y, 0);
    waddwstr(stdscr, spaces);
    wattroff(stdscr, attr);
    free(spaces);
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
                             const char *graph, int selected)
{
    int x = 0;
    attr_t base = selected ? (attr_t)A_REVERSE : 0;
    size_t hash_width = pg_text_width(commit->short_hash);
    int remaining;
    int subject_budget;

    if (selected) {
        fill_line(y, COLS, base);
    }
    if (graph && graph[0] != '\0') {
        x = draw_segment(y, x, COLS - x, graph,
                         base | pair_attr(app, PG_PAIR_GRAPH));
        if (x < COLS) {
            x = draw_segment(y, x, COLS - x, " ",
                             base | pair_attr(app, PG_PAIR_GRAPH));
        }
    }
    remaining = COLS - x;
    if (remaining <= 0) {
        return;
    }
    subject_budget = remaining - (int)hash_width - 2;
    if (subject_budget >= 8) {
        draw_segment(y, x, subject_budget, commit->subject, base);
        draw_segment(y, COLS - (int)hash_width, (int)hash_width,
                     commit->short_hash,
                     base | pair_attr(app, PG_PAIR_HASH));
    } else {
        draw_segment(y, x, remaining, commit->subject, base);
    }
}

static void draw_commit_line2(App *app, int y, const PgCommit *commit,
                             const char *graph, int selected)
{
    int x = 0;
    attr_t base = selected ? (attr_t)A_REVERSE : 0;
    attr_t meta = base | (attr_t)A_DIM;
    char relative[64];

    if (selected) {
        fill_line(y, COLS, base);
    }
    if (graph && graph[0] != '\0') {
        char *continuation = graph_continuation(graph);
        x = draw_segment(y, x, COLS - x, continuation,
                         base | pair_attr(app, PG_PAIR_GRAPH));
        free(continuation);
        if (x < COLS) {
            x = draw_segment(y, x, COLS - x, " ",
                             base | pair_attr(app, PG_PAIR_GRAPH));
        }
    } else {
        x = draw_segment(y, x, COLS - x, "  ", meta);
    }
    if (x >= COLS) {
        return;
    }
    x = draw_segment(y, x, COLS - x, commit->author, meta);
    if (x >= COLS) {
        return;
    }
    x = draw_segment(y, x, COLS - x, " · ", meta);
    if (x >= COLS) {
        return;
    }
    pg_format_relative_time(commit->timestamp, (long long)time(NULL),
                            relative, sizeof(relative));
    x = draw_segment(y, x, COLS - x, relative, meta);
    if (x >= COLS) {
        return;
    }
    if (commit->decorations && commit->decorations[0] != '\0') {
        x = draw_segment(y, x, COLS - x, " · (", meta);
        if (x >= COLS) {
            return;
        }
        x = draw_segment(y, x, COLS - x, commit->decorations, meta);
        if (x >= COLS) {
            return;
        }
        draw_segment(y, x, COLS - x, ")", meta);
    }
}

static const char *const help_lines_log[] = {
    "PrettyGit 0.2.0 - log view",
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
    "  Enter                   Commit inspector (later milestone)",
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
    "  3                       Diff (later milestone)",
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
    "PrettyGit 0.2.0 - status view",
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
    "  Enter on a file         Diff view (later milestone)",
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
    "  3                       Diff (later milestone)",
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
        char *prompt = dup_printf("/%s (loaded metadata)  Esc cancel",
                                  app->edit_buffer);
        draw_segment(y, 0, COLS, prompt, attr);
        free(prompt);
    } else if (app->help_mode) {
        draw_segment(y, 0, COLS, "Help - j/k scroll - Esc back - q quit",
                     attr);
    } else if (app->status_message) {
        draw_segment(y, 0, COLS, app->status_message, attr);
    } else if (app->confirmed_query) {
        char *footer;
        if (app->view == PG_VIEW_STATUS) {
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
    } else if (app->options.graph) {
        draw_segment(y, 0, COLS,
                     "graph on - j/k navigate - PgUp/PgDn page - / search "
                     "- g graph - r refresh - ? help - q quit",
                     attr);
    } else {
        draw_segment(y, 0, COLS,
                     "j/k navigate - PgUp/PgDn page - / search - g graph - "
                     "r refresh - ? help - q quit",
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

static void draw_help(App *app)
{
    int visible = content_height();
    long long maximum;
    const char *const *lines = app->view == PG_VIEW_STATUS
                                   ? help_lines_status
                                   : help_lines_log;
    size_t count = app->view == PG_VIEW_STATUS
                       ? sizeof(help_lines_status) /
                             sizeof(help_lines_status[0])
                       : sizeof(help_lines_log) /
                             sizeof(help_lines_log[0]);
    long long index;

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
    for (index = 0; index < visible; index++) {
        long long line_index = app->help_scroll + index;
        attr_t attr = 0;
        if (line_index >= (long long)count) {
            break;
        }
        if (line_index == 0) {
            attr = (attr_t)A_BOLD;
        }
        draw_segment((int)index, 0, COLS, lines[line_index], attr);
    }
}

static void draw_day_header(int y, const PgCommit *commit)
{
    char date[32];

    pg_format_local_date(commit->timestamp, date, sizeof(date));
    draw_segment(y, 0, COLS, date, (attr_t)A_BOLD);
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

    clamp_scroll(app);
    for (p = 0; p < app->page_count; p++) {
        for (r = 0; r < app->pages[p].row_count; r++) {
            PgLogRow *row = &app->pages[p].rows[r];
            if (!row->is_commit) {
                if (line >= app->scroll_line && y < visible) {
                    draw_segment(y, 0, COLS, row->graph,
                                 pair_attr(app, PG_PAIR_GRAPH));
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
                        draw_day_header(y, commit);
                        y++;
                    }
                    line++;
                }
                if (line >= app->scroll_line && y < visible) {
                    draw_commit_line1(app, y, commit, row->graph, selected);
                    y++;
                }
                line++;
                if (line >= app->scroll_line && y < visible) {
                    draw_commit_line2(app, y, commit, row->graph, selected);
                    y++;
                }
                line++;
                previous = commit;
                global++;
                if (y >= visible) {
                    return;
                }
            }
        }
    }
}

static attr_t status_code_attr(const App *app, char code, int selected)
{
    attr_t base = selected ? (attr_t)A_REVERSE : 0;

    if (selected) {
        return base;
    }
    switch (code) {
    case 'A':
        return base | pair_attr(app, PG_PAIR_ADD);
    case 'D':
    case 'U':
        return base | pair_attr(app, PG_PAIR_ERROR);
    case 'R':
    case 'C':
        return base | pair_attr(app, PG_PAIR_GRAPH);
    case 'M':
    case 'T':
        return base | pair_attr(app, PG_PAIR_WARN);
    case '?':
        return base | (attr_t)A_DIM;
    default:
        return base;
    }
}

static void draw_status(App *app)
{
    int visible = content_height();
    int top = status_top_lines(app);
    int y = 0;
    char *line = NULL;
    size_t row_index;

    clamp_status_scroll(app);
    if (visible <= 0) {
        return;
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
            if (selected) {
                fill_line(y, COLS, (attr_t)A_REVERSE);
            }
            draw_segment(y, 0, COLS, header,
                         (selected ? (attr_t)A_REVERSE : (attr_t)A_BOLD));
            free(header);
        } else {
            const PgStatusEntry *entry =
                &app->status.entries[row->entry_index];
            attr_t base = selected ? (attr_t)A_REVERSE : 0;
            int x = 0;
            char *display_path = NULL;

            if (selected) {
                fill_line(y, COLS, base);
            }
            x = draw_segment(y, x, COLS - x, "  ", base);
            if (x < COLS) {
                char code_text[2];
                code_text[0] = entry->code;
                code_text[1] = '\0';
                x = draw_segment(y, x, COLS - x, code_text,
                                 status_code_attr(app, entry->code,
                                                  selected));
            }
            if (entry->orig_path) {
                display_path = dup_printf("%s -> %s", entry->orig_path,
                                          entry->path);
            }
            if (x < COLS) {
                x = draw_segment(y, x, COLS - x, "  ", base);
            }
            if (x < COLS) {
                draw_segment(y, x, COLS - x,
                             display_path ? display_path : entry->path,
                             base | (entry->group == PG_STATUS_GROUP_UNTRACKED
                                         ? (attr_t)A_DIM
                                         : 0));
            }
            free(display_path);
        }
        y++;
    }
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
            clear_status(app);
            app->selected = (size_t)global;
            app->has_selection = 1;
            ensure_selected_visible(app);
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
        if (event->mouse_wheel != 0) {
            handle_help_scroll(app, event->mouse_wheel > 0 ? 3 : -3);
        }
        return;
    }
    if (app->view == PG_VIEW_STATUS) {
        handle_status_mouse(app, event);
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
    if (app->has_selection) {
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
            set_status(app, "Diff view arrives in v0.3");
            return 0;
        }
        if (app->view == PG_VIEW_STATUS) {
            return handle_status_char(app, cp);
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
            set_status(app, "Commit inspector arrives in v0.4");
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
    free_window_pages(app);
    free(app->confirmed_query);
    free(app->matches);
    free(app->status_message);
    pg_status_free(&app->status);
    free(app->status_rows);
    free(app->status_matches);
}

int pg_app_run(const PgAppConfig *config)
{
    App app;
    PgInputParser *parser;
    struct signal_state signals;
    int result = 0;

    memset(&app, 0, sizeof(app));
    if (config && config->log_options) {
        app.options = *config->log_options;
    } else {
        pg_log_options_init(&app.options);
    }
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
        rebuild_status_rows(&app);
        if (app.status_row_count > 0) {
            app.status_has_selection = 1;
            app.status_selected_row = 0;
        }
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
        app.colors_ready = 1;
    }
    terminal_mouse(1);
    if (app.view == PG_VIEW_STATUS) {
        if (!app.status_loaded) {
            (void)load_status(&app);
        }
        ensure_status_selected_visible(&app);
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
            resize_requested = 0;
            resize_term(0, 0);
            if (app.view == PG_VIEW_STATUS) {
                clamp_status_scroll(&app);
                ensure_status_selected_visible(&app);
            } else {
                clamp_scroll(&app);
                ensure_selected_visible(&app);
            }
        }
        draw_frame(&app);
        refresh();

        if (pg_input_next(parser, &event)) {
            if (handle_event(&app, &event)) {
                break;
            }
            continue;
        }

        {
            struct pollfd pfd;
            /* 100 ms to reassemble a split escape sequence before treating
             * a lone ESC as the Esc key. */
            int timeout = pg_input_has_pending(parser) ? 100 : -1;
            int poll_result;

            pfd.fd = STDIN_FILENO;
            pfd.events = POLLIN;
            pfd.revents = 0;
            poll_result = poll(&pfd, 1, timeout);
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
            if (pfd.revents & (POLLIN | POLLHUP | POLLERR)) {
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

    terminal_mouse(0);
    endwin();
    restore_signals(&signals);
    free(parser);
    app_free(&app);
    return result;
}
