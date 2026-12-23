#ifndef PRETTYGIT_WATCH_H
#define PRETTYGIT_WATCH_H

#include <stddef.h>

#include "diff_query.h"

/* Filesystem event categories reported by the watcher. */
#define PG_WATCH_NONE 0u
#define PG_WATCH_WORKTREE (1u << 0)
#define PG_WATCH_INDEX (1u << 1)
#define PG_WATCH_HEAD (1u << 2)
#define PG_WATCH_REFS (1u << 3)
/* Conservative metadata mask for ambiguous git-dir notifications. */
#define PG_WATCH_METADATA (PG_WATCH_HEAD | PG_WATCH_REFS | PG_WATCH_INDEX)
#define PG_WATCH_ALL (PG_WATCH_WORKTREE | PG_WATCH_METADATA)

/* Normalized absolute paths used to classify event paths. Each path has no
 * trailing slash except root "/". Strings are borrowed. */
typedef struct {
    const char *worktree;
    const char *git_dir;
    const char *common_dir;
    const char *index;
} PgWatchPaths;

/* Pure classification (no allocation or filesystem access). Paths are
 * expected to be normalized absolute paths. Returns a PG_WATCH_* mask. */
unsigned pg_watch_classify_path(const PgWatchPaths *paths, const char *path);

/* Incoming event classification used by backends: handles paths that may
 * differ from the canonical roots only through symlinked parents (for
 * example /var vs /private/var on macOS). */
unsigned pg_watch_classify_event_path(const PgWatchPaths *paths,
                                      const char *path);

/* Coalescer: fixed trailing debounce after the last relevant event.
 * Ignored/filtered events never reach the coalescer. */
#define PG_WATCH_DEBOUNCE_MS 500

typedef struct {
    unsigned mask;
    long long last_ms;
    int pending;
} PgWatchCoalescer;

void pg_watch_coalescer_init(PgWatchCoalescer *coalescer);
void pg_watch_coalescer_offer(PgWatchCoalescer *coalescer, unsigned mask,
                              long long now_ms);
/* Milliseconds until the pending batch is due (500 ms after the last
 * relevant event); -1 when idle. */
int pg_watch_coalescer_timeout_ms(const PgWatchCoalescer *coalescer,
                                  long long now_ms);
/* Return and clear the batch mask when due, otherwise 0. */
unsigned pg_watch_coalescer_take(PgWatchCoalescer *coalescer,
                                 long long now_ms);

/* Pure directory-pruning decisions. */
int pg_watch_dir_is_prunable(int ignored, int has_tracked);
/* Path equals prefix or lies below it (boundary-aware). */
int pg_watch_path_matches_prefix(const char *path, const char *prefix);
/* Sorted, normalized prefix array membership test. */
int pg_watch_path_in_prefixes(const char *const *sorted_prefixes,
                              size_t count, const char *path);
/* Event mask for paths that require rebuilding ignore/index watch filters:
 * worktree .gitignore, actual/common git dir info/exclude, and the index. */
unsigned pg_watch_rebuild_trigger_mask(const PgWatchPaths *paths,
                                       const char *path);

/* Bounds for ignored-directory scans and Linux watches. */
#define PG_WATCH_MAX_PRUNED_DIRS 4096u
#define PG_WATCH_MAX_PRUNED_BYTES (2u * 1024u * 1024u)
#define PG_WATCH_MAX_SCAN_DIRS 65536u
#define PG_WATCH_MAX_SCAN_BYTES (8u * 1024u * 1024u)

/* Which event categories affect a view. For the diff view the category
 * set depends on the comparison mode; one-endpoint revision comparisons
 * also read the working tree. */
typedef enum {
    PG_WATCH_TARGET_LOG = 0,
    PG_WATCH_TARGET_STATUS,
    PG_WATCH_TARGET_DIFF,
    PG_WATCH_TARGET_INSPECTOR
} PgWatchTarget;

unsigned pg_watch_refresh_mask(PgWatchTarget target, PgDiffMode diff_mode,
                               size_t diff_revision_count);

/* Watcher lifecycle. pg_watch_open always returns a handle on allocation
 * success; when notifications are unavailable or fail to start, the
 * handle stays disabled (pg_watch_fd() returns -1) and
 * pg_watch_last_error() explains why. Returns NULL only on out-of-memory. */
typedef struct PgWatch PgWatch;

PgWatch *pg_watch_open(void);
void pg_watch_destroy(PgWatch *watch);
/* Pollable read end of the wake pipe/descriptor, or -1 when disabled. */
int pg_watch_fd(const PgWatch *watch);
/* Non-blocking: drain pending notifications and return their PG_WATCH_*
 * mask (possibly 0). No queueing of individual events beyond this mask.
 * On trigger events the backend may perform bounded Git-oracle/scan work
 * (startup/full ignore rebuild or targeted index-triggered revalidation),
 * capped by the documented watch/scan budgets; it never waits for future
 * events or polls. */
unsigned pg_watch_drain(PgWatch *watch);
/* Failure reason when disabled, otherwise NULL. Borrowed. */
const char *pg_watch_last_error(const PgWatch *watch);

#endif
