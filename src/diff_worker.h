#ifndef PRETTYGIT_DIFF_WORKER_H
#define PRETTYGIT_DIFF_WORKER_H

#include <pthread.h>
#include "diff_query.h"

typedef struct {
    PgDiffOptions options;
    char *path;
    char *orig_path;
    int is_untracked;
    atomic_bool cancel;
    int notify_fd;
    int cancel_fd;
    PgDiffPatch patch;
    char *error;
    int result;
} PgDiffJob;

typedef struct {
    pthread_t thread;
    int notify[2];
    int wake[2]; /* UI -> worker cancellation wakeup (self-pipe) */
    PgDiffJob *job;
} PgDiffWorker;

void pg_diff_worker_init(PgDiffWorker *worker);
/* Replaces any running/pending job (one job slot, latest wins), waking and
 * joining the previous worker promptly before starting the new one. Option
 * storage is borrowed until take/cancel. */
int pg_diff_worker_start(PgDiffWorker *worker, const PgDiffOptions *options,
                         const PgDiffFileEntry *entry);
/* After notify[0] becomes readable, join and transfer ownership. */
PgDiffJob *pg_diff_worker_take(PgDiffWorker *worker);
void pg_diff_job_free(PgDiffJob *job);
void pg_diff_worker_cancel(PgDiffWorker *worker);
void pg_diff_worker_destroy(PgDiffWorker *worker);

#endif
