#ifndef PRETTYGIT_DIFF_MODEL_H
#define PRETTYGIT_DIFF_MODEL_H

#include <stddef.h>

/* One changed file from `git diff --name-status -z`. path is the new
 * destination for renames/copies; orig_path is the source (or NULL). */
typedef struct {
    char code; /* A, M, D, R, C, T, U, ... */
    int score; /* rename/copy similarity score, else 0 */
    long long adds;
    long long dels;
    int has_counts;
    int binary_counts;
    char *path;
    char *orig_path;
} PgDiffFileEntry;

typedef struct {
    PgDiffFileEntry *files;
    size_t count;
    size_t cap;
} PgDiffMeta;

void pg_diff_meta_init(PgDiffMeta *meta);
void pg_diff_meta_free(PgDiffMeta *meta);

/* Parse `git diff --name-status -z --find-renames` output.
 * Returns 0, -1 malformed, -2 OOM, -3 limit exceeded. */
int pg_diff_parse_name_status(const char *data, size_t len, PgDiffMeta *meta);

/* Parse `git ls-files --others --exclude-standard -z` output and append
 * each path as an untracked ('?') entry. Returns 0/-1/-2/-3 as above. */
int pg_diff_parse_untracked_list(const char *data, size_t len,
                                 PgDiffMeta *meta);

/* Sort entries by path (used after merging untracked entries). */
void pg_diff_sort_meta(PgDiffMeta *meta);

/* Best-effort merge of `git diff --numstat -z` counts into meta entries
 * (matched by destination+source path, in output order). Malformed or
 * unmatched numstat records are ignored: counts are optional metadata. */
void pg_diff_apply_numstat(PgDiffMeta *meta, const char *data, size_t len);

typedef enum {
    PG_DIFF_LINE_CONTEXT = ' ',
    PG_DIFF_LINE_ADD = '+',
    PG_DIFF_LINE_DELETE = '-',
    PG_DIFF_LINE_MARKER = '\\'
} PgDiffLineKind;

typedef struct {
    char kind; /* PgDiffLineKind */
    long long old_no; /* 0 when not applicable */
    long long new_no;
    char *text; /* content after the diff prefix char (may be truncated) */
} PgDiffLine;

typedef struct {
    long long old_start;
    long long old_count;
    long long new_start;
    long long new_count;
    size_t first_line;
    size_t line_count;
    char *header; /* full @@ line */
    /* Derived by pg_diff_prepare_patch (diff_layout.c): */
    long long unified_offset; /* header row offset inside hunk section */
    long long sbs_offset;     /* header row offset inside hunk section */
    size_t sbs_rows;          /* side-by-side rows below the hunk header */
} PgDiffHunk;

struct PgDiffLexCheckpoint;

typedef struct {
    char **header_lines;
    size_t header_count;
    size_t header_cap;
    PgDiffHunk *hunks;
    size_t hunk_count;
    size_t hunk_cap;
    PgDiffLine *lines;
    size_t line_count;
    size_t line_cap;
    int binary;
    int truncated_line;
    int unsupported_combined;
    /* Derived render state populated once per patch by
     * pg_diff_prepare_patch (diff_layout.c). */
    int layout_ready;
    int unified_old_width;
    int unified_new_width;
    int sbs_num_width;
    long long unified_rows; /* all hunk sections including hunk headers */
    long long sbs_rows;
    struct PgDiffLexCheckpoint *lex_checkpoints;
    size_t lex_checkpoint_count;
    size_t lex_checkpoint_interval;
} PgDiffPatch;

/* Stored line text is capped at this many bytes (SPEC section 10 renders
 * at most 64 KiB of any input line); longer lines are truncated. */
#define PG_DIFF_MAX_LINE_STORAGE_BYTES 65536
#define PG_DIFF_MAX_LINES 600000
#define PG_DIFF_MAX_HEADER_LINES 10000

void pg_diff_patch_init(PgDiffPatch *patch);
void pg_diff_patch_free(PgDiffPatch *patch);

/* Parse a unified diff for one file. Returns 0, -1 malformed, -2 OOM,
 * -3 limit exceeded. */
int pg_diff_parse_patch(const char *data, size_t len, PgDiffPatch *patch);

#endif
