#ifndef PRETTYGIT_DIFF_QUERY_H
#define PRETTYGIT_DIFF_QUERY_H

#include <stddef.h>
#include <stdatomic.h>

#include "config.h"
#include "diff_model.h"

#define PG_DIFF_MAX_METADATA_BYTES (16u * 1024u * 1024u)
#define PG_DIFF_MAX_PATCH_BYTES (16u * 1024u * 1024u)
#define PG_DIFF_MAX_ERROR_BYTES (64u * 1024u)
#define PG_DIFF_PREVIEW_MAX_BYTES (1024u * 1024u)
#define PG_DIFF_PREVIEW_MAX_LINES 100000

typedef enum {
    PG_DIFF_UNSTAGED = 0,       /* worktree vs index (default) */
    PG_DIFF_STAGED,             /* index vs HEAD */
    PG_DIFF_REVISIONS,          /* one or two endpoints / ranges */
    PG_DIFF_STAGED_REVISION,    /* --cached with one revision */
    PG_DIFF_PREVIEW,            /* untracked file preview (no git) */
    PG_DIFF_COMMIT              /* inspector: commit vs first parent/root */
} PgDiffMode;

typedef struct {
    PgDiffMode mode;
    int no_highlight;
    int include_untracked; /* unstaged mode only: list untracked as additions
                              (on by default) */
    int watch;             /* opt-in filesystem live refresh */
    /* Last --config path, borrowed from argv (never freed; main-only). */
    const char *config_path;
    /* Last valid --theme selector from argv, applied over config. */
    PgThemeName theme;
    int theme_set;
    const char *const *revisions; /* borrowed argv strings */
    size_t revision_count;
    const char *const *pathspecs; /* borrowed argv strings */
    size_t pathspec_count;
    char *preview_path; /* owned; PG_DIFF_PREVIEW only */
    /* Borrowed absolute worktree root used to resolve relative preview
     * paths (untracked entries are root-relative). NULL keeps the legacy
     * current-directory base for direct library callers. */
    const char *worktree_root;
} PgDiffOptions;

/* Parse argv[start_index..argc). Returns 0, 1 for --help, -1 on error
 * (*error_out newly allocated or NULL). On non-zero return options is freed
 * and reinitialized (freeing again is harmless); only success transfers
 * ownership to the caller. */
int pg_diff_parse_options(int argc, char **argv, int start_index,
                          PgDiffOptions *options, char **error_out);
/* Same as pg_diff_parse_options, applying valid config values below argv.
 * config may be NULL for the built-in defaults. */
int pg_diff_parse_options_with_config(int argc, char **argv, int start_index,
                                      PgDiffOptions *options,
                                      char **error_out,
                                      const PgConfig *config);
void pg_diff_options_init(PgDiffOptions *options);
void pg_diff_options_init_with_config(PgDiffOptions *options,
                                      const PgConfig *config);
void pg_diff_options_free(PgDiffOptions *options);

/* Construct preview-mode options owning a copy of path. */
void pg_diff_options_for_preview(PgDiffOptions *options, const char *path);

/* Resolve the absolute worktree root (git rev-parse --show-toplevel).
 * Returns 0 with a newly allocated path in *root_out or -1 with a newly
 * allocated message in *error_out. */
int pg_diff_resolve_worktree_root(char **root_out, char **error_out);

char **pg_diff_build_name_status_argv(const PgDiffOptions *options,
                                      size_t *argc_out);
char **pg_diff_build_numstat_argv(const PgDiffOptions *options,
                                  size_t *argc_out);
/* Patch argv for one file (orig_path non-NULL for rename/copy entries:
 * both paths are passed as literal pathspecs so Git can detect the
 * rename). pg_diff_free_argv() frees. */
char **pg_diff_build_patch_argv(const PgDiffOptions *options,
                                const char *path, const char *orig_path,
                                size_t *argc_out);
char **pg_diff_build_untracked_argv(const PgDiffOptions *options,
                                    size_t *argc_out);
void pg_diff_free_argv(char **argv, size_t argc);

/* Fetch file metadata (name-status merged with numstat counts).
 * Returns 0 or -1 with a newly allocated message. */
int pg_diff_fetch_metadata(const PgDiffOptions *options, PgDiffMeta *meta,
                           char **error_out);

/* Load the patch (or untracked preview) for one file.
 * Returns 0 on success, 1 when cancelled via *cancel, -1 on error with a
 * newly allocated message. Patch is pg_diff_patch_init'd by caller. */
int pg_diff_fetch_patch(const PgDiffOptions *options, const char *path,
                        const char *orig_path, int is_untracked,
                        PgDiffPatch *patch, char **error_out,
                        const atomic_bool *cancel, int cancel_fd);

/* Bounded read-only preview of an untracked file or directory. */
int pg_diff_load_preview(const char *path, PgDiffPatch *patch,
                         char **error_out);

#endif
