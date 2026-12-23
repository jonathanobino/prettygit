#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include "app_internal.h"
#include "status_query.h"

#include <stdlib.h>
#include <string.h>

#include <ncurses.h>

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

long long window_display_lines(const App *app)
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
const PgCommit *commit_at(const App *app, size_t global_index)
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

long long display_line_for_commit(const App *app, size_t global_index,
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
long long commit_at_display_line(const App *app, long long target_line)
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

void update_branch(App *app, const PgStatus *status)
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

void clamp_scroll(App *app)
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

void ensure_selected_visible(App *app)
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

void recompute_log_matches(App *app)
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

void show_log_search_status(App *app)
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

void free_window_pages(App *app)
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
int reload_window(App *app)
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
    app->dirty_views &= ~(1u << PG_VIEW_LOG);
    ensure_selected_visible(app);
    return 1;
}

/* ------------------------------------------------------------------ */
/* Navigation                                                          */
/* ------------------------------------------------------------------ */

void move_selection_by(App *app, long long delta)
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

void go_home(App *app)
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

void go_end(App *app)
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

long long visible_commit_count(App *app)
{
    int visible = log_height() / 2;
    (void)app;
    return visible > 0 ? visible : 1;
}

void wheel_scroll(App *app, long long delta)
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

void search_confirm_log(App *app)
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

void search_jump_log(App *app, int forward)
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
