#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include "app_internal.h"

#include <errno.h>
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

#include <ncurses.h>

#include "diff_query.h"
#include "draw.h"
#include "event_input.h"
#include "git_process.h"
#include "inspect_query.h"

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

void set_status_owned(App *app, char *message, int is_error)
{
    free(app->status_message);
    app->status_message = message;
    app->status_is_error = is_error;
}

void set_status(App *app, const char *message)
{
    set_status_owned(app, message ? strdup(message) : NULL, 0);
}

void set_status_error_owned(App *app, char *message)
{
    set_status_owned(app, message, 1);
}

void clear_status(App *app)
{
    free(app->status_message);
    app->status_message = NULL;
    app->status_is_error = 0;
}

/* ------------------------------------------------------------------ */
/* Toast                                                               */
/* ------------------------------------------------------------------ */

#define PG_TOAST_MS 2000

static long long now_monotonic_ms(void)
{
    struct timespec now;

    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
        return 0;
    }
    return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

void show_toast_owned(App *app, char *message)
{
    free(app->toast_message);
    if (message) {
        app->toast_message = message;
        app->toast_deadline_ms = now_monotonic_ms() + PG_TOAST_MS;
    } else {
        app->toast_message = NULL;
    }
}

void clear_toast(App *app)
{
    free(app->toast_message);
    app->toast_message = NULL;
}

int toast_poll_timeout(const App *app)
{
    long long remaining;

    if (!app->toast_message) {
        return -1;
    }
    remaining = app->toast_deadline_ms - now_monotonic_ms();
    if (remaining < 0) {
        remaining = 0;
    }
    if (remaining > PG_TOAST_MS) {
        remaining = PG_TOAST_MS;
    }
    return (int)remaining;
}

/* ------------------------------------------------------------------ */
/* Search actions                                                      */
/* ------------------------------------------------------------------ */

void encode_utf8(uint32_t cp, char *out, size_t *length)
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

void cancel_search_edit(App *app)
{
    app->search_editing = 0;
    app->edit_length = 0;
    app->edit_buffer[0] = '\0';
}

void search_start(App *app)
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

void search_clear(App *app)
{
    free(app->confirmed_query);
    app->confirmed_query = NULL;
    app->match_count = 0;
    app->status_match_count = 0;
    app->diff_match_count = 0;
    app->diff_search_cursor = -1;
    set_status(app, "Search cleared");
}

void show_current_search_status(App *app)
{
    if (app->view == PG_VIEW_STATUS) {
        show_status_search_status(app);
    } else if (app->view == PG_VIEW_DIFF) {
        show_diff_search_status(app);
    } else {
        show_log_search_status(app);
    }
}

void search_confirm_current(App *app)
{
    if (app->view == PG_VIEW_STATUS) {
        search_confirm_status(app);
    } else if (app->view == PG_VIEW_DIFF) {
        search_confirm_diff(app);
    } else {
        search_confirm_log(app);
    }
}

void search_jump_current(App *app, int forward)
{
    if (app->view == PG_VIEW_STATUS) {
        search_jump_status(app, forward);
    } else if (app->view == PG_VIEW_DIFF) {
        search_jump_diff(app, forward);
    } else {
        search_jump_log(app, forward);
    }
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
    pg_diff_options_init_with_config(&app->diff_options, app->config);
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
    diff_cancel_pending(app);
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

int open_inspector_for_hash(App *app, const char *rev_or_hash)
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
        show_toast_owned(app,
                         dup_printf("Copied %.12s",
                                    app->inspector.full_hash));
    } else {
        set_status_error_owned(
            app, dup_printf("Clipboard unavailable (pbcopy/xclip/xsel/"
                            "wl-copy not found)"));
    }
}

long long inspector_message_line_count(const App *app)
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

void clamp_message_scroll(App *app)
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

int handle_inspector_char(App *app, uint32_t cp)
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
            (void)refresh_diff_ex(app, 1);
        }
        return 0;
    }
    return handle_diff_char(app, cp);
}

void handle_inspector_special(App *app, PgSpecialKey special)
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

void handle_inspector_mouse(App *app, const PgInputEvent *event)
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
    static int last_log_scroll = -1;
    static size_t last_first_offset = (size_t)-1;

    if (LINES <= 0 || COLS <= 0) {
        return;
    }
    if (app->toast_message && now_monotonic_ms() >= app->toast_deadline_ms) {
        clear_toast(app);
    }
    werase(stdscr);
    if (app->view != PG_VIEW_INSPECTOR && branch_rows()) {
        draw_view_header(app);
    }
    if (app->view == PG_VIEW_STATUS) {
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
        if (app->scroll_line != last_log_scroll ||
            app->first_offset != last_first_offset) {
            /* Subject text can contain glyphs whose width ncurses and
             * the terminal disagree on (emoji on macOS), so the
             * physical screen can drift from curscr while scrolling
             * or across page reloads. Force a full repaint when the
             * content moves. */
            clearok(curscr, TRUE);
            last_log_scroll = app->scroll_line;
            last_first_offset = app->first_offset;
        }
        draw_log(app);
    }
    draw_footer(app);
    if (app->help_mode) {
        draw_help(app); /* centered modal over the view */
    }
    draw_toast(app);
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

static char *watch_unavailable_message(const char *reason)
{
    if (!reason || reason[0] == '\0') {
        reason = "filesystem notifications unavailable";
    }
    return dup_printf("Live refresh unavailable: %s; press r to refresh",
                      reason);
}

/* Replace the footer with a watch warning while preserving any existing
 * notice (config warning or empty-repository explanation), e.g.
 * "Live refresh unavailable: ...; config: line ...". Takes ownership of
 * watch_message (which may be NULL on allocation failure). */
static void set_watch_error_owned(App *app, char *watch_message)
{
    char *combined;

    if (!watch_message) {
        return;
    }
    if (!app->status_message) {
        set_status_error_owned(app, watch_message);
        return;
    }
    combined = dup_printf("%s; %s", watch_message, app->status_message);
    if (combined) {
        set_status_error_owned(app, combined);
        free(watch_message);
    } else {
        set_status_error_owned(app, watch_message);
    }
}

static void warn_watch_if_disabled(App *app)
{
    if (!app->watch || app->watch_warned) {
        return;
    }
    if (pg_watch_fd(app->watch) >= 0) {
        return;
    }
    set_watch_error_owned(
        app, watch_unavailable_message(pg_watch_last_error(app->watch)));
    app->watch_warned = 1;
}

static void app_free(App *app)
{
    pg_watch_destroy(app->watch);
    app->watch = NULL;
    pg_diff_worker_destroy(&app->worker);
    diff_clear_identities(app);
    free_window_pages(app);
    free(app->confirmed_query);
    free(app->matches);
    free(app->status_message);
    free(app->toast_message);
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
    free(app->worktree_root);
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
    pg_watch_coalescer_init(&app.watch_coalescer);
    pg_diff_worker_init(&app.worker);
    app.diff_search_cursor = -1;
    app.diff_cursor_row = -1;
    app.config = config ? config->config : NULL;
    app.watch = config ? (PgWatch *)config->watch : NULL;
    app.watch_requested = config ? config->watch_requested : 0;
    if (config && config->log_options) {
        app.options = *config->log_options;
    } else {
        pg_log_options_init_with_config(&app.options, app.config);
    }
    if (config && config->diff_options) {
        app.diff_options = *config->diff_options;
    } else {
        pg_diff_options_init_with_config(&app.diff_options, app.config);
    }
    app.base_diff_options = app.diff_options;
    app.diff_highlight = !app.diff_options.no_highlight;
    {
        PgThemePlan plan;
        PgThemeName cli;
        int cli_set = config ? config->theme_cli_set : 0;
        const PgConfig *cfg = app.config;

        if (cli_set && config) {
            cli = config->theme_cli;
        } else {
            memset(&cli, 0, sizeof(cli));
        }
        pg_theme_resolve(
            cli_set ? &cli : NULL, cli_set,
            cfg ? &cfg->theme : NULL, cfg ? cfg->theme_set : 0,
            cfg ? &cfg->theme_light : NULL, cfg ? cfg->theme_light_set : 0,
            cfg ? &cfg->theme_dark : NULL, cfg ? cfg->theme_dark_set : 0,
            &plan);
        app.theme.light_id = plan.light_id;
        app.theme.dark_id = plan.dark_id;
        app.theme.pinned = plan.pinned;
        app.theme.active_id = terminal_is_light() ? plan.light_id
                                                  : plan.dark_id;
        app.theme.diff_light_theme = pg_theme_is_light(app.theme.active_id);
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
        if (!reserve_diff_rows(&app, &app.diff_meta) ||
            diff_metadata_set_identity(&app) != 0) {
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
        set_status_owned(&app, strdup(config->initial_notice),
                         config->initial_notice_is_error);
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
    pg_theme_apply(&app.theme, app.theme.active_id);
    terminal_mouse(1);
    if (app.watch) {
        if (pg_watch_fd(app.watch) >= 0) {
            show_toast_owned(&app, strdup("Live refresh enabled"));
        } else {
            set_watch_error_owned(
                &app,
                watch_unavailable_message(pg_watch_last_error(app.watch)));
            app.watch_warned = 1;
        }
    } else if (app.watch_requested) {
        const char *reason =
            config && config->watch_error
                ? config->watch_error
                : "filesystem notifications unavailable";

        set_watch_error_owned(&app, watch_unavailable_message(reason));
        app.watch_warned = 1;
    }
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
            /* resize_term cannot erase physical rows below the new
             * height, so force a full repaint of the real screen. */
            clearok(curscr, TRUE);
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
        {
            sigset_t winch_mask, old_mask;

            /* A SIGWINCH interrupting the update stream leaves the
             * terminal mid-escape-sequence while ncurses believes the
             * physical screen is current. Block the signal across the
             * whole repaint; it is delivered right after, and the check
             * below restarts the loop. */
            sigemptyset(&winch_mask);
            sigaddset(&winch_mask, SIGWINCH);
            sigprocmask(SIG_BLOCK, &winch_mask, &old_mask);
            draw_frame(&app);
            draw_refresh();
            sigprocmask(SIG_SETMASK, &old_mask, NULL);
        }
        /* A signal during a repaint cannot interrupt the next blocking poll. */
        if (stop_requested || resize_requested) {
            continue;
        }

        if (pg_input_next(parser, &event)) {
            /* A key or click drops the toast immediately; the copy action
             * itself then shows a fresh one. */
            if (event.type == PG_INPUT_CHAR || event.type == PG_SPECIAL ||
                (event.type == PG_INPUT_MOUSE && event.mouse_pressed)) {
                clear_toast(&app);
            }
            if (handle_event(&app, &event)) {
                break;
            }
            continue;
        }

        {
            struct pollfd pfds[3];
            /* Wake on input, worker completion, watcher readability, or the
             * earliest of: pending escape-sequence timeout, toast expiry,
             * coalesced watch batch deadline. -1 blocks until an event. */
            long long now_ms = now_monotonic_ms();
            int timeout = -1;
            int candidate;
            int poll_result;

            candidate = pg_input_has_pending(parser) ? 100 : -1;
            if (candidate >= 0) {
                timeout = candidate;
            }
            candidate = toast_poll_timeout(&app);
            if (candidate >= 0 && (timeout < 0 || candidate < timeout)) {
                timeout = candidate;
            }
            candidate =
                pg_watch_coalescer_timeout_ms(&app.watch_coalescer, now_ms);
            if (candidate >= 0 && (timeout < 0 || candidate < timeout)) {
                timeout = candidate;
            }

            pfds[0].fd = STDIN_FILENO;
            pfds[0].events = POLLIN;
            pfds[0].revents = 0;
            pfds[1].fd = app.worker.notify[0];
            pfds[1].events = POLLIN;
            pfds[1].revents = 0;
            pfds[2].fd = app.watch ? pg_watch_fd(app.watch) : -1;
            pfds[2].events = POLLIN;
            pfds[2].revents = 0;
            poll_result = poll(pfds, 3, timeout);
            if (poll_result < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }
            if (poll_result == 0) {
                pg_input_flush_timeout(parser);
            } else {
                if (pfds[1].revents & (POLLIN | POLLHUP | POLLERR)) {
                    PgDiffJob *job = pg_diff_worker_take(&app.worker);
                    if (job) {
                        install_diff_job(&app, job);
                    }
                }
                if (pfds[2].fd >= 0 &&
                    (pfds[2].revents & (POLLIN | POLLHUP | POLLERR))) {
                    unsigned mask = pg_watch_drain(app.watch);

                    if (app.watch &&
                        pg_watch_last_error(app.watch) != NULL) {
                        if (!app.watch_warned) {
                            set_watch_error_owned(
                                &app,
                                watch_unavailable_message(
                                    pg_watch_last_error(app.watch)));
                            app.watch_warned = 1;
                        }
                        pg_watch_destroy(app.watch);
                        app.watch = NULL;
                    }
                    if (mask != PG_WATCH_NONE) {
                        pg_watch_coalescer_offer(&app.watch_coalescer, mask,
                                                 now_monotonic_ms());
                    }
                }
                if (pfds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
                    unsigned char buffer[1024];
                    ssize_t count =
                        read(STDIN_FILENO, buffer, sizeof(buffer));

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
        {
            unsigned ready_mask = pg_watch_coalescer_take(
                &app.watch_coalescer, now_monotonic_ms());

            if (ready_mask != PG_WATCH_NONE) {
                apply_watch_refresh(&app, ready_mask);
            }
            warn_watch_if_disabled(&app);
        }
    }

    terminal_mouse(0);
    endwin();
    restore_signals(&signals);
    free(parser);
    app_free(&app);
    return result;
}
