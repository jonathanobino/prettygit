#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include "app_internal.h"
#include "diff_layout.h"
#include "diff_query.h"
#include "highlight.h"
#include "text_util.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include <ncurses.h>

/* ------------------------------------------------------------------ */
/* Diff view: async patch loading, navigation, search                  */
/* ------------------------------------------------------------------ */

static int recompute_diff_matches(App *app);

static int strings_equal(const char *a, const char *b)
{
    if (!a || !b) {
        return a == b;
    }
    return strcmp(a, b) == 0;
}

void diff_identity_clear(DiffIdentity *identity)
{
    size_t i;

    if (!identity) {
        return;
    }
    for (i = 0; i < sizeof(identity->revision) / sizeof(identity->revision[0]);
         i++) {
        free(identity->revision[i]);
    }
    for (i = 0; i < identity->pathspec_count; i++) {
        free(identity->pathspecs[i]);
    }
    free(identity->pathspecs);
    free(identity->path);
    free(identity->orig_path);
    free(identity->preview_path);
    memset(identity, 0, sizeof(*identity));
}

void diff_clear_identities(App *app)
{
    diff_identity_clear(&app->diff_meta_identity);
    diff_identity_clear(&app->diff_patch_identity);
    diff_identity_clear(&app->diff_pending_identity);
}

static int identity_set_string(char **dst, const char *src)
{
    *dst = NULL;
    if (!src) {
        return 0;
    }
    *dst = strdup(src);
    return *dst ? 0 : -1;
}

static int diff_identity_build(DiffIdentity *identity,
                               const PgDiffOptions *options,
                               const PgDiffFileEntry *entry)
{
    size_t i;

    diff_identity_clear(identity);
    if (options->revision_count > 2 ||
        (options->revision_count > 0 && !options->revisions) ||
        (options->pathspec_count > 0 && !options->pathspecs)) {
        return -1;
    }
    identity->mode = options->mode;
    identity->include_untracked = options->include_untracked ? 1 : 0;
    identity->revision_count = options->revision_count;
    for (i = 0; i < options->revision_count; i++) {
        if (identity_set_string(&identity->revision[i],
                                options->revisions[i]) != 0) {
            diff_identity_clear(identity);
            return -1;
        }
    }
    if (options->pathspec_count > 0) {
        identity->pathspecs =
            calloc(options->pathspec_count, sizeof(char *));
        if (!identity->pathspecs) {
            diff_identity_clear(identity);
            return -1;
        }
        identity->pathspec_count = options->pathspec_count;
        for (i = 0; i < options->pathspec_count; i++) {
            if (identity_set_string(&identity->pathspecs[i],
                                    options->pathspecs[i]) != 0) {
                diff_identity_clear(identity);
                return -1;
            }
        }
    }
    if (identity_set_string(&identity->preview_path,
                            options->preview_path) != 0 ||
        (entry &&
         (identity_set_string(&identity->path,
                              entry->path ? entry->path : "") != 0 ||
          identity_set_string(&identity->orig_path,
                              entry->orig_path) != 0))) {
        diff_identity_clear(identity);
        return -1;
    }
    if (entry) {
        identity->code = entry->code;
    }
    identity->valid = 1;
    return 0;
}

static int diff_identity_matches_options(const DiffIdentity *identity,
                                         const PgDiffOptions *options)
{
    size_t i;

    if (!identity->valid || identity->mode != options->mode ||
        identity->include_untracked != (options->include_untracked ? 1 : 0) ||
        identity->revision_count != options->revision_count ||
        identity->pathspec_count != options->pathspec_count ||
        !strings_equal(identity->preview_path, options->preview_path)) {
        return 0;
    }
    for (i = 0; i < options->revision_count; i++) {
        const char *revision =
            options->revisions ? options->revisions[i] : NULL;

        if (!strings_equal(identity->revision[i], revision)) {
            return 0;
        }
    }
    for (i = 0; i < options->pathspec_count; i++) {
        const char *pathspec =
            options->pathspecs ? options->pathspecs[i] : NULL;

        if (!strings_equal(identity->pathspecs[i], pathspec)) {
            return 0;
        }
    }
    return 1;
}

static int diff_identity_matches_entry(const DiffIdentity *identity,
                                       const App *app)
{
    const PgDiffFileEntry *entry;

    if (!app->diff_has_selection || app->diff_selected >= app->diff_meta.count) {
        return 0;
    }
    entry = &app->diff_meta.files[app->diff_selected];
    return identity->code == entry->code &&
           strings_equal(identity->path, entry->path ? entry->path : "") &&
           strings_equal(identity->orig_path, entry->orig_path);
}

int diff_metadata_matches_options(const App *app)
{
    return app->diff_loaded && app->diff_meta_identity.valid &&
           diff_identity_matches_options(&app->diff_meta_identity,
                                         &app->diff_options);
}

int diff_metadata_set_identity(App *app)
{
    DiffIdentity identity;

    memset(&identity, 0, sizeof(identity));
    if (diff_identity_build(&identity, &app->diff_options, NULL) != 0) {
        return -1;
    }
    diff_identity_clear(&app->diff_meta_identity);
    app->diff_meta_identity = identity;
    return 0;
}

int diff_patch_matches_selection(const App *app)
{
    return app->diff_patch_identity.valid &&
           diff_identity_matches_options(&app->diff_patch_identity,
                                         &app->diff_options) &&
           diff_identity_matches_entry(&app->diff_patch_identity, app);
}

void diff_cancel_pending(App *app)
{
    pg_diff_worker_cancel(&app->worker);
    diff_identity_clear(&app->diff_pending_identity);
}

static void reset_diff_patch_state(App *app)
{
    pg_diff_patch_free(&app->diff_patch);
    free(app->diff_patch_path);
    app->diff_patch_path = NULL;
    free(app->diff_patch_error);
    app->diff_patch_error = NULL;
    diff_identity_clear(&app->diff_patch_identity);
    app->diff_patch_loaded = 0;
    app->diff_cached_total[0] = app->diff_cached_total[1] = -1;
    app->diff_lang = PG_LANG_PLAIN;
    app->diff_scroll_restore_pending = 0;
}

void install_diff_job(App *app, PgDiffJob *job)
{
    DiffIdentity accepted;
    int accept = 0;

    memset(&accepted, 0, sizeof(accepted));
    if (app->diff_pending_identity.valid &&
        diff_identity_matches_options(&app->diff_pending_identity,
                                      &app->diff_options) &&
        diff_identity_matches_entry(&app->diff_pending_identity, app)) {
        accepted = app->diff_pending_identity;
        memset(&app->diff_pending_identity, 0,
               sizeof(app->diff_pending_identity));
        if (strings_equal(accepted.path, job->path ? job->path : "") &&
            strings_equal(accepted.orig_path, job->orig_path)) {
            accept = 1;
        }
    }
    if (!accept) {
        diff_identity_clear(&accepted);
        diff_identity_clear(&app->diff_pending_identity);
        pg_diff_job_free(job);
        return;
    }
    if (app->diff_patch_identity.valid &&
        !strings_equal(app->diff_patch_identity.path, accepted.path)) {
        app->diff_hscroll = 0;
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
        app->diff_patch_identity = accepted;
        memset(&accepted, 0, sizeof(accepted));
        if (app->diff_patch.line_count > 0) {
            sample = app->diff_patch.lines[0].text;
        }
        app->diff_lang = pg_highlight_detect(app->diff_patch_path, sample);
        if (!app->diff_patch.layout_ready) {
            pg_diff_prepare_patch(&app->diff_patch, app->diff_lang);
        }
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
        app->diff_patch_identity = accepted;
        memset(&accepted, 0, sizeof(accepted));
        clamp_diff_scrolls(app);
    }
    diff_identity_clear(&accepted);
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
    const PgDiffFileEntry *entry;
    DiffIdentity identity;

    if (!app->diff_loaded || !app->diff_has_selection ||
        app->diff_selected >= app->diff_meta.count) {
        return;
    }
    entry = &app->diff_meta.files[app->diff_selected];
    memset(&identity, 0, sizeof(identity));
    if (diff_identity_build(&identity, &app->diff_options, entry) != 0) {
        diff_cancel_pending(app);
        reset_diff_patch_state(app);
        recompute_diff_matches(app);
        set_status_error_owned(app, strdup("out of memory"));
        return;
    }
    if (app->diff_patch_identity.valid && !diff_patch_matches_selection(app)) {
        reset_diff_patch_state(app);
        recompute_diff_matches(app);
    }
    if (!app->worktree_root &&
        (entry->code == '?' ||
         app->diff_options.mode == PG_DIFF_PREVIEW)) {
        char *root = NULL;
        char *root_error = NULL;

        if (pg_diff_resolve_worktree_root(&root, &root_error) == 0) {
            app->worktree_root = root;
        }
        free(root_error);
    }
    app->diff_options.worktree_root = app->worktree_root;
    diff_cancel_pending(app);
    if (!pg_diff_worker_start(&app->worker, &app->diff_options,
                              entry)) {
        diff_identity_clear(&identity);
        reset_diff_patch_state(app);
        recompute_diff_matches(app);
        set_status_error_owned(app, strdup("Cannot start diff worker"));
        return;
    }
    app->diff_pending_identity = identity;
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
    if (app->diff_patch.hunk_count > 0) {
        if (app->diff_patch.layout_ready) {
            total += sbs ? app->diff_patch.sbs_rows
                         : app->diff_patch.unified_rows;
        } else {
            for (i = 0; i < app->diff_patch.hunk_count; i++) {
                const PgDiffHunk *hunk = &app->diff_patch.hunks[i];

                total += 1 + (long long)(sbs
                    ? pg_diff_sbs_rows(&app->diff_patch, hunk)
                    : hunk->line_count);
            }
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
 * node then requires no allocation for rows. A compressed tree over
 * count entries has at most 2*count+1 nodes including Root, so
 * 3*count+1 bounds the total rows. */
int reserve_diff_rows(App *app, const PgDiffMeta *fresh)
{
    PgDiffListRow *rows;
    size_t needed;
    size_t runs = 0;
    long long adds = 0, dels = 0;
    int show_headers;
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

    show_headers = runs > 1;
    if (show_headers) {
        if (fresh->count > (SIZE_MAX - 1) / 3) {
            return 0;
        }
        needed = fresh->count * 3 + 1;
    } else {
        needed = fresh->count;
    }
    if (needed > SIZE_MAX / sizeof(*rows)) {
        return 0;
    }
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
    app->diff_show_headers = show_headers;
    return 1;
}

typedef struct {
    size_t files;
    long long adds;
    long long dels;
} DiffTreeAgg;

static void diff_agg_add(DiffTreeAgg *total, const DiffTreeAgg *part)
{
    if (part->adds > 0 && part->adds <= LLONG_MAX - total->adds) {
        total->adds += part->adds;
    }
    if (part->dels > 0 && part->dels <= LLONG_MAX - total->dels) {
        total->dels += part->dels;
    }
    total->files += part->files;
}

/* Never write past the reserved row capacity. */
static void diff_row_push(App *app, const PgDiffListRow *row)
{
    if (app->diff_row_count < app->diff_row_cap) {
        app->diff_rows[app->diff_row_count++] = *row;
    }
}

static DiffTreeAgg diff_emit_file_row(App *app, size_t entry, int depth)
{
    const PgDiffFileEntry *file = &app->diff_meta.files[entry];
    size_t dir_len;
    const char *dir = diff_entry_parent(file, &dir_len);
    PgDiffListRow row;
    DiffTreeAgg agg = {1, 0, 0};

    memset(&row, 0, sizeof(row));
    row.entry_index = entry;
    row.dir = dir;
    row.dir_len = dir_len;
    row.depth = depth;
    diff_row_push(app, &row);
    accumulate_diff_counts(file, &agg.adds, &agg.dels);
    return agg;
}

/* End of the contiguous subdirectory group starting at start. */
static size_t diff_child_group_end(const App *app, size_t start, size_t end,
                                   size_t comp_end)
{
    const char *first = app->diff_meta.files[start].path;
    size_t j = start + 1;

    while (j < end) {
        const char *q = app->diff_meta.files[j].path;
        size_t q_len = strlen(q);

        if (q_len <= comp_end || q[comp_end] != '/' ||
            memcmp(q, first, comp_end + 1) != 0) {
            break;
        }
        j++;
    }
    return j;
}

/* Extend a node prefix while the candidate has no direct files and
 * exactly one child directory group. Entries are sorted, so the first
 * and last paths sharing the next component prefix means every entry
 * in the range shares it. */
static size_t diff_compress_node(const App *app, size_t start, size_t end,
                                 size_t node_len)
{
    const char *first = app->diff_meta.files[start].path;
    const char *last = app->diff_meta.files[end - 1].path;
    size_t first_len = strlen(first);
    size_t last_len = strlen(last);

    while (node_len < first_len && first[node_len] == '/') {
        const char *next_slash = strchr(first + node_len + 1, '/');
        size_t next_len;

        if (!next_slash) {
            break; /* The first entry is a direct file of this node. */
        }
        next_len = (size_t)(next_slash - first);
        if (last_len <= next_len || last[next_len] != '/' ||
            memcmp(last + node_len, first + node_len,
                   next_len - node_len) != 0) {
            break; /* Another child directory or direct file diverges. */
        }
        node_len = next_len;
    }
    return node_len;
}

static DiffTreeAgg diff_emit_directory(App *app, size_t start, size_t end,
                                       size_t prefix_len, size_t label_off,
                                       int depth);

static DiffTreeAgg diff_emit_children(App *app, size_t start, size_t end,
                                      size_t parent_len, int depth)
{
    DiffTreeAgg total = {0, 0, 0};
    size_t i = start;

    while (i < end) {
        const char *path = app->diff_meta.files[i].path;
        const char *slash;
        size_t path_len = strlen(path);

        if (parent_len >= path_len || path[parent_len] != '/') {
            i++;
            continue;
        }
        slash = strchr(path + parent_len + 1, '/');
        if (!slash) {
            DiffTreeAgg file = diff_emit_file_row(app, i, depth);
            diff_agg_add(&total, &file);
            i++;
        } else {
            size_t comp_end = (size_t)(slash - path);
            size_t j = diff_child_group_end(app, i, end, comp_end);
            size_t node_len = diff_compress_node(app, i, j, comp_end);
            DiffTreeAgg sub = diff_emit_directory(app, i, j, node_len,
                                                  parent_len + 1, depth);
            diff_agg_add(&total, &sub);
            i = j;
        }
    }
    return total;
}

static DiffTreeAgg diff_emit_directory(App *app, size_t start, size_t end,
                                       size_t prefix_len, size_t label_off,
                                       int depth)
{
    const char *prefix = app->diff_meta.files[start].path;
    PgDiffListRow row;
    DiffTreeAgg agg = {0, 0, 0};
    size_t header_pos;

    memset(&row, 0, sizeof(row));
    row.is_header = 1;
    row.entry_index = start;
    row.dir = prefix;
    row.dir_len = prefix_len;
    row.label_off = label_off;
    row.depth = depth;
    if (diff_dir_is_collapsed(app, prefix, prefix_len)) {
        size_t k;

        agg.files = end - start;
        for (k = start; k < end; k++) {
            accumulate_diff_counts(&app->diff_meta.files[k],
                                   &agg.adds, &agg.dels);
        }
        row.group_count = agg.files;
        row.group_adds = agg.adds;
        row.group_dels = agg.dels;
        diff_row_push(app, &row);
        return agg;
    }
    header_pos = app->diff_row_count;
    diff_row_push(app, &row);
    agg = diff_emit_children(app, start, end, prefix_len, depth + 1);
    if (header_pos < app->diff_row_count) {
        app->diff_rows[header_pos].group_count = agg.files;
        app->diff_rows[header_pos].group_adds = agg.adds;
        app->diff_rows[header_pos].group_dels = agg.dels;
    }
    return agg;
}

static DiffTreeAgg diff_emit_virtual_children(App *app, int depth)
{
    DiffTreeAgg total = {0, 0, 0};
    size_t count = app->diff_meta.count;
    size_t i = 0;

    while (i < count) {
        const char *path = app->diff_meta.files[i].path;
        const char *slash = strchr(path, '/');

        if (!slash) {
            DiffTreeAgg file = diff_emit_file_row(app, i, depth);

            diff_agg_add(&total, &file);
            i++;
        } else {
            size_t comp_end = (size_t)(slash - path);
            size_t j = diff_child_group_end(app, i, count, comp_end);
            size_t node_len = diff_compress_node(app, i, j, comp_end);
            DiffTreeAgg sub =
                diff_emit_directory(app, i, j, node_len, 0, depth);

            diff_agg_add(&total, &sub);
            i = j;
        }
    }
    return total;
}

void diff_rebuild_rows(App *app)
{
    size_t count = app->diff_meta.count;
    size_t i;
    int has_root_files = 0;

    app->diff_row_count = 0;
    if (!app->diff_show_headers) {
        for (i = 0; i < count; i++) {
            size_t len;
            const char *dir =
                diff_entry_parent(&app->diff_meta.files[i], &len);
            PgDiffListRow row;

            memset(&row, 0, sizeof(row));
            row.entry_index = i;
            row.dir = dir;
            row.dir_len = len;
            row.group_count = count;
            diff_row_push(app, &row);
        }
        return;
    }
    for (i = 0; i < count; i++) {
        if (strchr(app->diff_meta.files[i].path, '/') == NULL) {
            has_root_files = 1;
            break;
        }
    }
    if (!has_root_files) {
        (void)diff_emit_virtual_children(app, 0);
        return;
    }
    {
        PgDiffListRow root;
        DiffTreeAgg agg = {0, 0, 0};
        size_t root_pos;

        memset(&root, 0, sizeof(root));
        root.is_header = 1;
        root.entry_index = 0;
        root.dir = app->diff_meta.files[0].path; /* empty prefix identity */
        root.dir_len = 0;
        root.label_off = 0;
        root.depth = 0;
        if (diff_dir_is_collapsed(app, root.dir, 0)) {
            for (i = 0; i < count; i++) {
                accumulate_diff_counts(&app->diff_meta.files[i],
                                       &agg.adds, &agg.dels);
            }
            agg.files = count;
            root.group_count = agg.files;
            root.group_adds = agg.adds;
            root.group_dels = agg.dels;
            diff_row_push(app, &root);
            return;
        }
        root_pos = app->diff_row_count;
        diff_row_push(app, &root);
        agg = diff_emit_virtual_children(app, 1);
        if (root_pos < app->diff_row_count) {
            app->diff_rows[root_pos].group_count = agg.files;
            app->diff_rows[root_pos].group_adds = agg.adds;
            app->diff_rows[root_pos].group_dels = agg.dels;
        }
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
    size_t pos;
    const char *dir;
    int changed = 0;

    if (entry >= app->diff_meta.count) {
        return 0;
    }
    dir = diff_entry_parent(&app->diff_meta.files[entry], &len);
    for (pos = 0; pos <= len; pos++) {
        if ((pos == 0 || pos == len || dir[pos] == '/') &&
            diff_dir_is_collapsed(app, dir, pos)) {
            diff_dir_set_collapsed(app, dir, pos, 0);
            changed = 1;
        }
    }
    if (changed) {
        diff_rebuild_rows(app);
    }
    return changed;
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

static long long diff_header_row_for_dir(const App *app, const char *dir,
                                         size_t len)
{
    size_t i;

    for (i = 0; i < app->diff_row_count; i++) {
        const PgDiffListRow *row = &app->diff_rows[i];

        if (row->is_header && row->dir_len == len &&
            memcmp(row->dir, dir, len) == 0) {
            return (long long)i;
        }
    }
    return -1;
}

/* Deepest visible header whose directory prefix contains entry. */
static long long diff_ancestor_header_row(const App *app, size_t entry)
{
    const char *dir;
    size_t dir_len;
    size_t i;
    long long best = -1;
    size_t best_len = 0;

    if (entry >= app->diff_meta.count) {
        return -1;
    }
    dir = diff_entry_parent(&app->diff_meta.files[entry], &dir_len);
    for (i = 0; i < app->diff_row_count; i++) {
        const PgDiffListRow *row = &app->diff_rows[i];

        if (!row->is_header || row->dir_len > dir_len) {
            continue;
        }
        if (row->dir_len == 0) {
            /* Root covers every entry. */
        } else if (memcmp(row->dir, dir, row->dir_len) != 0 ||
                   (row->dir_len < dir_len && dir[row->dir_len] != '/')) {
            continue;
        }
        if (best < 0 || row->dir_len > best_len) {
            best = (long long)i;
            best_len = row->dir_len;
        }
    }
    return best;
}

/* Selected file row when visible, else its deepest visible ancestor
 * header; -1 when there is no selection. */
long long diff_selection_target_row(App *app)
{
    long long row;

    if (!app->diff_has_selection || app->diff_selected >= app->diff_meta.count) {
        return -1;
    }
    row = diff_row_for_entry(app, app->diff_selected);
    if (row < 0) {
        row = diff_ancestor_header_row(app, app->diff_selected);
    }
    return row;
}

long long ensure_diff_file_visible_ex(App *app, int expand)
{
    long long visible = content_height() - app->diff_top_offset - 1;
    long long row;

    if (!app->diff_has_selection) {
        clamp_diff_scrolls(app);
        return -1;
    }
    if (visible <= 0) {
        clamp_diff_scrolls(app);
        row = diff_row_for_entry(app, app->diff_selected);
        if (row < 0 && !expand) {
            row = diff_ancestor_header_row(app, app->diff_selected);
        }
        return row;
    }
    /* Landing on a file (search, status, cross-file navigation) expands
     * its directory groups; refresh keeps collapsed nodes collapsed. */
    if (expand) {
        (void)diff_expand_entry_group(app, app->diff_selected);
    }
    row = expand ? diff_row_for_entry(app, app->diff_selected)
                 : diff_selection_target_row(app);
    if (row < 0) {
        clamp_diff_scrolls(app);
        return -1;
    }
    if (row < app->diff_file_scroll) {
        app->diff_file_scroll = row;
    } else if (row >= app->diff_file_scroll + visible) {
        app->diff_file_scroll = row - visible + 1;
    }
    clamp_diff_scrolls(app);
    return row;
}

static void ensure_diff_file_visible(App *app)
{
    (void)ensure_diff_file_visible_ex(app, 1);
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
    int hid_selection = 0;

    diff_dir_set_collapsed(app, dir, len, !was_collapsed);
    diff_rebuild_rows(app);
    if (!was_collapsed && app->diff_has_selection &&
        diff_row_for_entry(app, app->diff_selected) < 0) {
        hid_selection = 1;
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
    } else if (hid_selection) {
        long long header_row = diff_header_row_for_dir(app, dir, len);

        if (header_row >= 0) {
            app->diff_cursor_row = header_row;
            diff_ensure_cursor_visible(app);
        } else {
            clamp_diff_scrolls(app);
        }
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
    if (app->diff_patch_loaded && diff_patch_matches_selection(app)) {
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

        if (line_index >= hunk->first_line && line_index < end) {
            PgDiffLayout layout = {0};

            if (app->diff_patch.layout_ready) {
                PgLexState old_state;
                PgLexState new_state;

                pg_diff_sbs_state_at(&app->diff_patch, hunk,
                                     line_index + 1, PG_LANG_PLAIN,
                                     &layout, &old_state, &new_state);
                return (long long)diff_rendered_header_count(app) +
                       hunk->sbs_offset + 1 + (long long)layout.last;
            }
            for (size_t i = hunk->first_line; i <= line_index; i++) {
                pg_diff_layout_step(&layout, app->diff_patch.lines[i].kind);
            }
            return total + 1 + (long long)layout.last;
        }
        total += 1 + (long long)(app->diff_patch.layout_ready
                                     ? hunk->sbs_rows
                                     : pg_diff_sbs_rows(&app->diff_patch,
                                                        hunk));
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
        /* The old patch belongs to another file; discard it before the
         * replacement request starts so a refresh failure cannot leave it
         * visible under the new selection. */
        diff_cancel_pending(app);
        reset_diff_patch_state(app);
        app->diff_scroll = 0;
        app->diff_hscroll = 0;
        app->diff_pending_bottom = 0;
        app->diff_scroll_restore_pending = 0;
        recompute_diff_matches(app);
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
        total += 1 + (long long)(sbs
                        ? (app->diff_patch.layout_ready
                               ? hunk->sbs_rows
                               : pg_diff_sbs_rows(&app->diff_patch, hunk))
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

int load_diff_metadata_ex(App *app, const char *select_path,
                          int expand_selected)
{
    PgDiffMeta fresh;
    char *error = NULL;
    DiffIdentity current_identity;
    int same_comparison;
    size_t i;
    long long selected_row;

    memset(&current_identity, 0, sizeof(current_identity));
    if (diff_identity_build(&current_identity, &app->diff_options,
                            NULL) != 0) {
        set_status_error_owned(app, strdup("out of memory"));
        return 0;
    }
    same_comparison = diff_metadata_matches_options(app);
    if (!same_comparison) {
        /* A different comparison invalidates both metadata and patch:
         * even if the new metadata query fails, old content must not
         * masquerade under the new scope. */
        diff_cancel_pending(app);
        reset_diff_patch_state(app);
        diff_identity_clear(&app->diff_meta_identity);
        pg_diff_meta_free(&app->diff_meta);
        app->diff_loaded = 0;
        app->diff_has_selection = 0;
        app->diff_selected = 0;
        app->diff_row_count = 0;
        app->diff_cursor_row = -1;
        app->diff_file_scroll = 0;
        app->diff_scroll = 0;
        app->diff_hscroll = 0;
        app->diff_pending_bottom = 0;
        app->diff_scroll_restore_pending = 0;
        recompute_diff_matches(app);
    } else {
        diff_cancel_pending(app);
    }
    if (pg_diff_fetch_metadata(&app->diff_options, &fresh, &error) != 0) {
        diff_identity_clear(&current_identity);
        set_status_error_owned(app, error);
        return 0;
    }
    if (!reserve_diff_rows(app, &fresh)) {
        pg_diff_meta_free(&fresh);
        diff_identity_clear(&current_identity);
        set_status_error_owned(app, strdup("Cannot allocate diff rows"));
        return 0;
    }
    pg_diff_meta_free(&app->diff_meta);
    app->diff_meta = fresh;
    app->diff_loaded = 1;
    diff_identity_clear(&app->diff_meta_identity);
    app->diff_meta_identity = current_identity;
    memset(&current_identity, 0, sizeof(current_identity));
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
    selected_row = ensure_diff_file_visible_ex(app, expand_selected);
    app->diff_cursor_row =
        app->diff_has_selection ? selected_row : -1;
    recompute_diff_matches(app);
    if (app->diff_has_selection) {
        start_diff_load_for_selected(app);
    }
    app->dirty_views &= ~(1u << PG_VIEW_DIFF);
    return 1;
}

int load_diff_metadata(App *app, const char *select_path)
{
    return load_diff_metadata_ex(app, select_path, 1);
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
    diff_cancel_pending(app);
    keep_no_highlight = app->diff_options.no_highlight;
    free(app->diff_options.preview_path);
    pg_diff_options_init_with_config(&app->diff_options, app->config);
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
