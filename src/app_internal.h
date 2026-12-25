#ifndef PRETTYGIT_APP_INTERNAL_H
#define PRETTYGIT_APP_INTERNAL_H

/* Private to the UI controller and views. App owns all view storage. */
#include "app.h"
#include "diff_worker.h"
#include "event_input.h"
#include "scrollbar.h"
#include "theme.h"
#include "watch.h"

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
 * dir/dir_len point into diff_meta paths. For a header they are the
 * node's full prefix (identity for collapse); label bytes are
 * dir[label_off..dir_len]. For a file they are its immediate parent.
 * entry_index is valid when !is_header; group counts and totals are
 * valid when is_header. */
typedef struct {
    int is_header;
    size_t entry_index;
    const char *dir;
    size_t dir_len;
    size_t label_off;
    int depth;
    size_t group_count;
    long long group_adds, group_dels;
} PgDiffListRow;

/* Identity of diff content: the comparison options plus the selected file
 * entry (entry fields are NULL/0 for a metadata comparison identity). */
typedef struct {
    int valid;
    PgDiffMode mode;
    int include_untracked;
    size_t revision_count;
    char *revision[2];
    size_t pathspec_count;
    char **pathspecs;
    char *path;
    char *orig_path;
    char code;
    char *preview_path;
} DiffIdentity;

typedef struct {
    const PgConfig *config; /* borrowed from PgAppConfig */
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
    char *branch_header;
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
    long long diff_total_adds;
    long long diff_total_dels;
    char **diff_collapsed_dirs;
    size_t diff_collapsed_count;
    size_t diff_collapsed_cap;
    long long diff_file_scroll;
    long long diff_scroll;
    long long diff_hscroll;
    size_t diff_max_line_width;
    int diff_focus_file;
    int diff_scroll_restore_pending;
    int diff_tree_visible;
    int diff_tree_manual;
    int diff_sidebar_w_override;
    int diff_layout_sbs_pref;
    int diff_layout_manual;
    int diff_highlight;
    PgTheme theme;
    PgDiffPatch diff_patch;
    int diff_patch_loaded;
    char *diff_patch_path;
    char *diff_patch_error;
    DiffIdentity diff_meta_identity;
    DiffIdentity diff_patch_identity;
    DiffIdentity diff_pending_identity;
    /* Absolute worktree root resolved lazily for untracked previews. */
    char *worktree_root;
    PgLang diff_lang;
    PgDiffWorker worker;
    int diff_pending_bottom;
    DiffMatch *diff_matches;
    size_t diff_match_count;
    size_t diff_match_cap;
    long long diff_search_cursor;

    char *status_message;
    int status_is_error;

    /* Transient toast (bottom-right, auto-dismisses). */
    char *toast_message;
    long long toast_deadline_ms;

    /* Opt-in live refresh (--watch). */
    PgWatch *watch;
    int watch_requested;
    int watch_warned;
    PgWatchCoalescer watch_coalescer;
    unsigned dirty_views; /* bit per PgView, for inactive primary views */

    int help_mode;
    long long help_scroll;
    PgScrollbarDrag drag;
    long long log_total_rows;
    long long diff_total_rows;
    long long diff_cached_total[2]; /* unified and side-by-side, per patch */
    long long message_total_rows;

    int quit;
} App;

char *dup_printf(const char *format, ...);
int content_height(void);
int branch_rows(void);
int log_height(void);
size_t window_commit_total(const App *app);
int commit_starts_day_group(const App *app, const PgCommit *commit,
                            const PgCommit *previous);
const char *status_group_name(PgStatusGroup group);
int status_top_lines(const App *app);
int status_visible_rows(const App *app);
void diff_geometry(const App *app, int *sidebar_w, int *diff_x,
                   int *diff_w, int *tree_visible, int *sbs);
int diff_dir_is_collapsed(const App *app, const char *dir, size_t len);
int is_standard_diff_header(const char *line);

/* Status message helpers (app.c). */
void set_status_owned(App *app, char *message, int is_error);
void set_status(App *app, const char *message);
void set_status_error_owned(App *app, char *message);
void clear_status(App *app);

/* Toast helpers (app.c): a transient bottom-right notice that
 * auto-dismisses after ~2s and is dropped by the next key or click. */
void show_toast_owned(App *app, char *message);
void clear_toast(App *app);
int toast_poll_timeout(const App *app); /* ms until expiry, or -1 */

/* Log view (app_log.c). */
void update_branch(App *app, const PgStatus *status);
void clamp_scroll(App *app);
void ensure_selected_visible(App *app);
long long window_display_lines(const App *app);
const PgCommit *commit_at(const App *app, size_t global_index);
long long display_line_for_commit(const App *app, size_t global_index,
                                  int *has_header);
long long commit_at_display_line(const App *app, long long target_line);
void recompute_log_matches(App *app);
void show_log_search_status(App *app);
void free_window_pages(App *app);
int reload_window(App *app);
void move_selection_by(App *app, long long delta);
void go_home(App *app);
void go_end(App *app);
long long visible_commit_count(App *app);
void wheel_scroll(App *app, long long delta);
void search_confirm_log(App *app);
void search_jump_log(App *app, int forward);

/* Search helpers (app.c). */
void encode_utf8(uint32_t cp, char *out, size_t *length);
void cancel_search_edit(App *app);
void search_start(App *app);
void search_clear(App *app);
void show_current_search_status(App *app);
void search_confirm_current(App *app);
void search_jump_current(App *app, int forward);

/* Status view (app_status.c). */
void clamp_status_scroll(App *app);
void ensure_status_selected_visible(App *app);
void accumulate_diff_counts(const PgDiffFileEntry *file,
                            long long *adds, long long *dels);
int reserve_status_rows(App *app, const PgStatus *fresh);
void rebuild_status_rows(App *app);
void show_status_search_status(App *app);
int load_status(App *app);
int ensure_log_loaded(App *app);
void switch_view(App *app, PgView target);
void search_confirm_status(App *app);
void search_jump_status(App *app, int forward);
int handle_status_char(App *app, uint32_t cp);
void handle_status_special(App *app, PgSpecialKey special);
void handle_status_mouse(App *app, const PgInputEvent *event);

/* Diff view (app_diff.c). */
void install_diff_job(App *app, PgDiffJob *job);
void start_diff_load_for_selected(App *app);
void diff_cancel_pending(App *app);
void diff_identity_clear(DiffIdentity *identity);
void diff_clear_identities(App *app);
int diff_patch_matches_selection(const App *app);
int diff_metadata_matches_options(const App *app);
int diff_metadata_set_identity(App *app);
int diff_tree_effective(const App *app);
int diff_sbs_preference(const App *app);
long long diff_display_total(App *app, int sbs);
const char *diff_entry_parent(const PgDiffFileEntry *entry, size_t *len);
int reserve_diff_rows(App *app, const PgDiffMeta *fresh);
void diff_rebuild_rows(App *app);
long long diff_row_for_entry(App *app, size_t entry);
void clamp_diff_scrolls(App *app);
void diff_ensure_cursor_visible(App *app);
long long diff_selection_target_row(App *app);
long long ensure_diff_file_visible_ex(App *app, int expand);
void diff_toggle_directory(App *app, const char *dir, size_t len);
void show_diff_search_status(App *app);
void select_diff_entry(App *app, size_t index);
long long diff_max_scroll(App *app);
void diff_cross_to_next_file(App *app);
void diff_cross_to_prev_file(App *app);
void diff_go_to_last_file(App *app);
void diff_go_to_first_file(App *app);
void jump_diff_hunk(App *app, int forward);
void search_confirm_diff(App *app);
void search_jump_diff(App *app, int forward);
int load_diff_metadata(App *app, const char *select_path);
int load_diff_metadata_ex(App *app, const char *select_path,
                          int expand_selected);
void clear_search_silent(App *app);
int open_diff_for_status_entry(App *app, const PgStatusEntry *entry);

/* Commit inspector (app.c). */
int open_inspector_for_hash(App *app, const char *rev_or_hash);
long long inspector_message_line_count(const App *app);
void clamp_message_scroll(App *app);
int handle_inspector_char(App *app, uint32_t cp);
void handle_inspector_special(App *app, PgSpecialKey special);
void handle_inspector_mouse(App *app, const PgInputEvent *event);

/* Events (app_events.c). */
int refresh_diff_ex(App *app, int announce);
int handle_diff_char(App *app, uint32_t cp);
void handle_diff_special(App *app, PgSpecialKey special);
void handle_diff_mouse(App *app, const PgInputEvent *event);
void apply_watch_refresh(App *app, unsigned mask);
int handle_event(App *app, const PgInputEvent *event);

void draw_log(const App *app);
void draw_view_header(const App *app);
void draw_status(const App *app);
void draw_diff(const App *app);
void draw_inspector_header(App *app);
void draw_inspector_message(App *app);
void draw_footer(App *app);
void draw_toast(const App *app);
void draw_help(App *app);
void draw_empty(App *app);
size_t help_line_count(const App *app);
/* Modal box geometry, shared by draw_help and the help scrollbar
 * hit-testing. Returns 0 when the terminal is too small. */
int help_modal_geometry(const App *app, int *x_out, int *box_w_out,
                        int *top_out, int *rows_out, int *scroll_col_out);

#endif
