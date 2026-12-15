#ifndef PRETTYGIT_STATUS_MODEL_H
#define PRETTYGIT_STATUS_MODEL_H

#include <stddef.h>

/* Display order: conflicts first, then staged, unstaged, untracked. */
typedef enum {
    PG_STATUS_GROUP_CONFLICTED = 0,
    PG_STATUS_GROUP_STAGED,
    PG_STATUS_GROUP_UNSTAGED,
    PG_STATUS_GROUP_UNTRACKED,
    PG_STATUS_GROUP_COUNT
} PgStatusGroup;

/* One grouped status entry. A changed file may produce two entries (one
 * staged, one unstaged) when its index and worktree codes differ. */
typedef struct {
    PgStatusGroup group;
    char code;        /* staged X, unstaged Y, '?' untracked, 'U' conflicted */
    char conflict_x;  /* conflicted entries only */
    char conflict_y;
    char *path;
    char *orig_path;  /* rename/copy source, staged entries only */
} PgStatusEntry;

typedef struct {
    char *oid;      /* commit id, or "(initial)" when unborn */
    char *head;     /* branch name, or raw detached marker text */
    char *upstream; /* upstream ref name or NULL */
    long long ahead;
    long long behind;
    int has_upstream;
    int has_ab;
    int detached;
    int unborn;
    PgStatusEntry *entries;
    size_t entry_count;
    size_t entry_cap;
} PgStatus;

/* Hard bound on grouped entries retained from one status query. */
#define PG_STATUS_MAX_ENTRIES 250000

void pg_status_init(PgStatus *status);
void pg_status_free(PgStatus *status);

/* Parse `git status --porcelain=v2 -z --branch` output (NUL-separated
 * records; rename records consume a following orig-path field).
 * Returns 0 on success, -1 malformed, -2 OOM, -3 entry limit exceeded.
 * On failure partial data may be present; caller must pg_status_free. */
int pg_status_parse_output(const char *data, size_t len, PgStatus *status);

/* Search scope for the status view: paths (and rename sources). */
int pg_status_entry_matches_query(const PgStatusEntry *entry,
                                  const char *query);

#endif
