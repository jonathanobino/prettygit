#ifndef PRETTYGIT_INSPECT_QUERY_H
#define PRETTYGIT_INSPECT_QUERY_H

#include <stddef.h>

/* Everything the inspector header needs about one commit. All strings and
 * the parents array are owned; free with pg_commit_info_free(). */
typedef struct {
    char *full_hash;
    char *subject;
    char *author;
    char *email;
    long long timestamp; /* committer timestamp (%ct) */
    char *decorations;
    char *message; /* full commit message (%B, trailing RS stripped) */
    char **parents;
    size_t parent_count;
} PgCommitInfo;

#define PG_INSPECT_MAX_OUTPUT_BYTES (4u * 1024u * 1024u)
#define PG_INSPECT_MAX_ERROR_BYTES (64u * 1024u)

void pg_commit_info_init(PgCommitInfo *info);
void pg_commit_info_free(PgCommitInfo *info);

/* Parse `git show -s --format=...` output (see .c for the field format).
 * Returns 0/-1 malformed/-2 OOM. Partial data may remain on failure. */
int pg_commit_info_parse_output(const char *data, size_t len,
                                PgCommitInfo *info);

/* Resolve a revision to its full object ID, then fetch its info.
 * Returns 0 or -1 with a newly allocated message in *error_out. */
int pg_commit_info_fetch(const char *revision, PgCommitInfo *info,
                         char **error_out);

char **pg_inspect_build_revparse_argv(const char *revision, size_t *argc_out);
char **pg_inspect_build_show_argv(const char *full_hash, size_t *argc_out);
void pg_inspect_free_argv(char **argv, size_t argc);

#endif
