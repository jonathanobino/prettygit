#ifndef PRETTYGIT_WATCH_INTERNAL_H
#define PRETTYGIT_WATCH_INTERNAL_H

#include "watch.h"

struct PgWatch {
    PgWatchPaths paths;
    void *backend;
    int fd;
    char *last_error;
};

/* Shared helpers (watch.c). */
void pg_watch_set_error(PgWatch *watch, const char *message);
int pg_watch_path_within(const char *path, const char *root,
                         const char **suffix_out);
/* Canonicalize an event path (resolving symlinked parents and missing
 * leaves). Returns 1 when out was filled, 0 on failure. out_size must be
 * at least PATH_MAX. */
int pg_watch_resolve_event_path(const char *path, char *out, size_t out_size);

/* Git-backed directory pruning oracle. Scans worktree subtrees for ignored
 * directories that contain no tracked index entries. Returns 0 with a
 * sorted absolute prefix list (possibly empty), or 1 when filtering must be
 * disabled conservatively (caps exceeded, Git failure or OOM). */
int pg_watch_scan_pruned_dirs(const char *worktree, const char *git_dir,
                              const char *common_dir, const char *root_abs,
                              char ***paths_out, size_t *count_out,
                              size_t *bytes_out);
void pg_watch_free_prefixes(char **paths, size_t count);
/* 1 prunable, 0 not prunable, -1 when the Git oracle failed. */
int pg_watch_prune_dir_query(const char *worktree, const char *rel_path);
/* Batched directory prune query: check-ignore then chunked tracked veto. */
int pg_watch_query_prunable_dirs(const char *worktree,
                                 const char *const *rel_paths, size_t count,
                                 unsigned char *prune_out);
/* Chunked tracked-descendant veto for absolute directories under worktree. */
int pg_watch_query_tracked_abs(const char *worktree, char *const *abs_paths,
                               size_t count, unsigned char *tracked_out);

/* Platform backend hooks (watch_fsevents.c, watch_inotify.c, watch_stub.c).
 * On success open sets watch->backend and watch->fd and returns 0.
 * On failure it leaves watch->backend NULL, watch->fd -1 and returns -1
 * with a newly allocated reason in *error_out. */
int pg_watch_backend_open(PgWatch *watch, char **error_out);
void pg_watch_backend_destroy(PgWatch *watch);
unsigned pg_watch_backend_drain(PgWatch *watch);

#endif
