#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include "diff_worker.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

void pg_diff_worker_init(PgDiffWorker *worker)
{
    worker->job = NULL;
    worker->notify[0] = worker->notify[1] = -1;
}

void pg_diff_job_free(PgDiffJob *job)
{
    pg_diff_patch_free(&job->patch);
    free(job->error);
    free(job->path);
    free(job->orig_path);
    free(job);
}

static void *load_patch(void *arg)
{
    PgDiffJob *job = arg;

    job->result = pg_diff_fetch_patch(&job->options, job->path,
                                      job->orig_path, job->is_untracked,
                                      &job->patch, &job->error, &job->cancel);
    /* One byte per request, always consumed before starting another. */
    while (write(job->notify_fd, "x", 1) < 0 && errno == EINTR) {
    }
    return NULL;
}

PgDiffJob *pg_diff_worker_take(PgDiffWorker *worker)
{
    PgDiffJob *job = worker->job;
    char byte;

    if (job) {
        pthread_join(worker->thread, NULL);
        while (read(worker->notify[0], &byte, 1) < 0 && errno == EINTR) {
        }
        worker->job = NULL;
    }
    return job;
}

void pg_diff_worker_cancel(PgDiffWorker *worker)
{
    if (worker->job) {
        atomic_store(&worker->job->cancel, 1);
        pg_diff_job_free(pg_diff_worker_take(worker));
    }
}

void pg_diff_worker_destroy(PgDiffWorker *worker)
{
    pg_diff_worker_cancel(worker);
    if (worker->notify[0] >= 0) {
        close(worker->notify[0]);
        close(worker->notify[1]);
        pg_diff_worker_init(worker);
    }
}

int pg_diff_worker_start(PgDiffWorker *worker, const PgDiffOptions *options,
                         const PgDiffFileEntry *entry)
{
    PgDiffJob *job;

    pg_diff_worker_cancel(worker);
    if (worker->notify[0] < 0) {
        if (pipe(worker->notify) != 0) {
            pg_diff_worker_init(worker);
            return 0;
        }
        for (int i = 0; i < 2; i++) {
            if (fcntl(worker->notify[i], F_SETFD, FD_CLOEXEC) < 0 ||
                fcntl(worker->notify[i], F_SETFL, O_NONBLOCK) < 0) {
                pg_diff_worker_destroy(worker);
                return 0;
            }
        }
    }
    job = calloc(1, sizeof(*job));
    if (!job) {
        return 0;
    }
    job->options = *options;
    job->path = strdup(entry->path ? entry->path : "");
    job->orig_path = entry->orig_path ? strdup(entry->orig_path) : NULL;
    job->is_untracked = entry->code == '?';
    job->notify_fd = worker->notify[1];
    atomic_init(&job->cancel, 0);
    pg_diff_patch_init(&job->patch);
    if (!job->path || (entry->orig_path && !job->orig_path) ||
        pthread_create(&worker->thread, NULL, load_patch, job) != 0) {
        pg_diff_job_free(job);
        return 0;
    }
    worker->job = job;
    return 1;
}
