#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include "app_internal.h"

#include <errno.h>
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
#include "diff_layout.h"
#include "draw.h"
#include "event_input.h"
#include "git_process.h"
#include "highlight.h"
#include "inspect_query.h"
#include "status_query.h"
#include "text_util.h"

static int load_diff_metadata(App *app, const char *select_path);
static int open_diff_for_status_entry(App *app, const PgStatusEntry *entry);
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

char *dup_printf(const char *format, ...)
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

size_t window_commit_total(const App *app)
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
int commit_starts_day_group(const App *app, const PgCommit *commit,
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

static long long display_line_for_commit(const App *app, size_t global_index,
                                         int *has_header)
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
            int header = commit_starts_day_group(app, commit, previous);
            line += header;
            if (global == global_index) {
                if (has_header) {
                    *has_header = header;
                }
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

int content_height(void)
{
    if (LINES > 1) {
        return LINES - 1;
    }
    return 0;
}

int branch_rows(void)
{
    return LINES >= 6 && COLS >= 12;
}

int log_height(void)
{
    return content_height() - branch_rows();
}

static char *branch_label(const PgStatus *status)
{
    if (status->detached) {
        return status->oid ? dup_printf("Detached HEAD at %.12s", status->oid)
                           : strdup("Detached HEAD");
    }
    if (!status->head) {
        return strdup("Unknown branch");
    }
    return dup_printf(status->unborn ? "No commits yet on %s" : "Branch %s",
                      status->head);
}

static void update_branch(App *app, const PgStatus *status)
{
    PgStatus branch;
    char *label;

    if (status) {
        label = branch_label(status);
    } else {
        pg_branch_fetch(&branch);
        label = branch_label(&branch);
        pg_status_free(&branch);
        /* Reload status lazily if its upstream belongs to another branch. */
        if (app->status_loaded && label && app->branch_header &&
            strcmp(label, app->branch_header) != 0) {
            app->status_loaded = 0;
        }
    }
    free(app->branch_header);
    app->branch_header = label;
}

static void clamp_scroll(App *app)
{
    long long total = window_display_lines(app);
    long long maximum = total - log_height();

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
    long long top;
    int has_header;
    int visible = log_height();
    int commit_rows = visible >= 2 ? 2 : 1;

    if (!app->has_selection || visible <= 0) {
        return;
    }
    line = display_line_for_commit(app, app->selected, &has_header);
    if (line < 0) {
        return;
    }
    /* Keep a group's first commit with its header whenever both fit. */
    top = line - (has_header && visible >= 3);
    if (top < app->scroll_line) {
        app->scroll_line = top;
    } else if (line + commit_rows > app->scroll_line + visible) {
        app->scroll_line = line + commit_rows - visible;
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

/* Select the oldest loaded commit when the window is known to end at
 * the true end of the history (last page has has_more == 0). */
static void select_last_loaded_commit(App *app)
{
    app->selected = app->first_offset + window_commit_total(app) - 1;
    app->has_selection = 1;
    ensure_selected_visible(app);
}

static void go_end(App *app)
{
    long long count = 0;
    char *error = NULL;
    unsigned long long target;
    int result;

    clear_status(app);
    if (app->page_count > 0 && window_commit_total(app) > 0 &&
        !app->pages[app->page_count - 1].has_more) {
        /* The window already ends at the oldest commit. This stays
         * correct when history only grows at the newest end (the
         * oldest commit cannot move); a rewritten history is refreshed
         * manually with r. */
        select_last_loaded_commit(app);
        return;
    }
    if (app->page_count > 0 && app->page_count < PG_LOG_WINDOW_PAGES) {
        /* Probe one page before counting: when the probe completes the
         * history, the oldest commit is reached with a single Git query.
         * Only probe while the window can absorb the page without
         * evicting its first page: a probe followed by a failed count
         * must not leave the selection or scroll referring to rows that
         * were just evicted, so keep the mutation strictly additive. */
        result = load_next_page(app, NULL);
        if (result == LOAD_FAILED) {
            return; /* status already reports the failure */
        }
        if (result == LOAD_OK && window_commit_total(app) > 0 &&
            !app->pages[app->page_count - 1].has_more) {
            select_last_loaded_commit(app);
            return;
        }
        /* A full-window probe is skipped and a probe that did not reach
         * the end falls through: both count the history instead. */
    }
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
        select_last_loaded_commit(app);
        set_status(app, "History changed; showing the last loaded commit");
    }
}

static long long visible_commit_count(App *app)
{
    int visible = log_height() / 2;
    (void)app;
    return visible > 0 ? visible : 1;
}

static void wheel_scroll(App *app, long long delta)
{
    long long maximum;
    long long desired;

    clear_status(app);
    if (delta > 0) {
        maximum = window_display_lines(app) - log_height();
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

static void accumulate_diff_counts(const PgDiffFileEntry *file,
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
            pg_diff_worker_cancel(&app->worker);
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
}

static void install_diff_job(App *app, PgDiffJob *job)
{
    {
        int same_path = app->diff_patch_loaded && app->diff_patch_path &&
                        job->path &&
                        strcmp(app->diff_patch_path, job->path) == 0;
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
            clamp_diff_scrolls(app);
        }
    } else if (job->result != 1) {
        app->diff_patch_path = job->path ? strdup(job->path) : NULL;
        app->diff_patch_error = job->error;
        job->error = NULL;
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

static void start_diff_load_for_selected(App *app)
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

static int diff_tree_effective(const App *app)
{
    if (app->diff_tree_manual) {
        return app->diff_tree_visible;
    }
    return COLS >= 80;
}

static int diff_sbs_preference(const App *app)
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

static long long diff_display_total(App *app, int sbs)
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
static int reserve_diff_rows(App *app, const PgDiffMeta *fresh)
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

static void search_confirm_diff(App *app)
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

static int load_diff_metadata(App *app, const char *select_path)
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
    pg_diff_worker_cancel(&app->worker);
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

static void draw_frame(App *app)
{
    if (LINES <= 0 || COLS <= 0) {
        return;
    }
    werase(stdscr);
    if (!app->help_mode && app->view != PG_VIEW_INSPECTOR && branch_rows()) {
        draw_segment(0, 0, COLS, app->branch_header, A_BOLD);
    }
    if (app->help_mode) {
        draw_help(app);
    } else if (app->view == PG_VIEW_STATUS) {
        clamp_status_scroll(app);
        draw_status(app);
    } else if (app->view == PG_VIEW_INSPECTOR) {
        draw_inspector_header(app);
        if (app->message_mode) {
            clamp_message_scroll(app);
            draw_inspector_message(app);
        } else {
            clamp_diff_scrolls(app);
            draw_diff(app);
        }
    } else if (app->view == PG_VIEW_DIFF) {
        clamp_diff_scrolls(app);
        draw_diff(app);
    } else if (window_commit_total(app) == 0) {
        draw_empty(app);
    } else {
        clamp_scroll(app);
        draw_log(app);
    }
    draw_footer(app);
}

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

static int diff_page_lines(const App *app)
{
    int rows = content_height() - app->diff_top_offset - app->diff_focus_file;
    return rows > 0 ? rows : 1;
}

static int handle_diff_char(App *app, uint32_t cp)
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
    if (event->type == PG_INPUT_BACKGROUND) {
        if (event->light_background != app->theme.diff_light_theme) {
            app->theme = (PgTheme){.diff_light_theme = event->light_background};
            pg_theme_init(&app->theme);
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
    pg_diff_worker_destroy(&app->worker);
    free_window_pages(app);
    free(app->confirmed_query);
    free(app->matches);
    free(app->status_message);
    pg_status_free(&app->status);
    free(app->branch_header);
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
}

int pg_app_run(const PgAppConfig *config)
{
    App app;
    PgInputParser *parser;
    struct signal_state signals;
    int result = 0;

    memset(&app, 0, sizeof(app));
    pg_diff_worker_init(&app.worker);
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
    app.theme.diff_light_theme = terminal_is_light();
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
    request_terminal_background();
    pg_theme_init(&app.theme);
    terminal_mouse(1);
    if (app.view != PG_VIEW_INSPECTOR) {
        app.diff_top_offset = branch_rows();
        update_branch(&app, app.status_loaded ? &app.status : NULL);
    }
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
            if (app.view != PG_VIEW_INSPECTOR) {
                app.diff_top_offset = branch_rows();
            }
            if (app.view == PG_VIEW_STATUS) {
                clamp_status_scroll(&app);
                ensure_status_selected_visible(&app);
            } else if (app.view == PG_VIEW_DIFF) {
                diff_ensure_cursor_visible(&app);
            } else {
                clamp_scroll(&app);
                ensure_selected_visible(&app);
            }
        }
        draw_frame(&app);
        draw_refresh();
        /* A signal during a repaint cannot interrupt the next blocking poll. */
        if (stop_requested || resize_requested) {
            continue;
        }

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
            pfds[1].fd = app.worker.notify[0];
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
            if (pfds[1].revents & (POLLIN | POLLHUP | POLLERR)) {
                PgDiffJob *job = pg_diff_worker_take(&app.worker);
                if (job) {
                    install_diff_job(&app, job);
                }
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

    terminal_mouse(0);
    endwin();
    restore_signals(&signals);
    free(parser);
    app_free(&app);
    return result;
}
