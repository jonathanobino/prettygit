#ifndef PRETTYGIT_APP_INTERNAL_H
#define PRETTYGIT_APP_INTERNAL_H

/* Private to the UI controller and views. App owns all view storage. */
#include "app.h"
#include "diff_worker.h"
#include "scrollbar.h"
#include "theme.h"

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
    long long group_adds, group_dels;
} PgDiffListRow;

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
    PgLang diff_lang;
    PgDiffWorker worker;
    int diff_pending_bottom;
    DiffMatch *diff_matches;
    size_t diff_match_count;
    size_t diff_match_cap;
    long long diff_search_cursor;

    char *status_message;
    int status_is_error;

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

void draw_log(const App *app);
void draw_status(const App *app);
void draw_diff(const App *app);
void draw_inspector_header(App *app);
void draw_inspector_message(App *app);
void draw_footer(App *app);
void draw_help(App *app);
void draw_empty(App *app);
size_t help_line_count(const App *app);

#endif
