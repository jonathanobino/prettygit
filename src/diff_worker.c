#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include "diff_worker.h"
#include "diff_layout.h"
#include "highlight.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void close_pipe(int fds[2])
{
    int i;

    for (i = 0; i < 2; i++) {
        if (fds[i] >= 0) {
            close(fds[i]);
            fds[i] = -1;
        }
    }
}

static int make_pipe(int fds[2])
{
    int i;

    if (pipe(fds) != 0) {
        fds[0] = fds[1] = -1;
        return 0;
    }
    for (i = 0; i < 2; i++) {
        if (fcntl(fds[i], F_SETFD, FD_CLOEXEC) < 0 ||
            fcntl(fds[i], F_SETFL, O_NONBLOCK) < 0) {
            close_pipe(fds);
            return 0;
        }
    }
    return 1;
}

static void drain_pipe(int fd)
{
    char buffer[64];
    int saved_errno = errno;

    if (fd < 0) {
        return;
    }
    while (read(fd, buffer, sizeof(buffer)) > 0) {
    }
    errno = saved_errno;
}

void pg_diff_worker_init(PgDiffWorker *worker)
{
    worker->job = NULL;
    worker->notify[0] = worker->notify[1] = -1;
    worker->wake[0] = worker->wake[1] = -1;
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
                                      &job->patch, &job->error, &job->cancel,
                                      job->cancel_fd);
    if (job->result == 0) {
        const char *sample = job->patch.line_count > 0
                                 ? job->patch.lines[0].text
                                 : NULL;
        PgLang lang = pg_highlight_detect(job->path, sample);

        /* Layout offsets/widths and bounded lexer checkpoints are derived
         * state owned by the patch; build them here in the worker so the
         * UI thread never scans a long patch. */
        pg_diff_prepare_patch(&job->patch, lang);
    }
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
        drain_pipe(worker->wake[0]);
        worker->job = NULL;
    }
    return job;
}

void pg_diff_worker_cancel(PgDiffWorker *worker)
{
    if (worker->job) {
        char wake = 'x';
        ssize_t ignored;

        atomic_store(&worker->job->cancel, 1);
        /* Wake a silent Git poll immediately; the periodic timeout remains
         * only as a fallback if the wake byte cannot be written. */
        if (worker->wake[1] >= 0) {
            do {
                ignored = write(worker->wake[1], &wake, 1);
            } while (ignored < 0 && errno == EINTR);
        }
        pg_diff_job_free(pg_diff_worker_take(worker));
    }
}

void pg_diff_worker_destroy(PgDiffWorker *worker)
{
    pg_diff_worker_cancel(worker);
    close_pipe(worker->notify);
    close_pipe(worker->wake);
    pg_diff_worker_init(worker);
}

int pg_diff_worker_start(PgDiffWorker *worker, const PgDiffOptions *options,
                         const PgDiffFileEntry *entry)
{
    PgDiffJob *job;

    /* One request at a time: starting a new one cancels and joins the
     * previous request (latest wins); no unbounded pending queue. */
    pg_diff_worker_cancel(worker);
    if (worker->notify[0] < 0 && !make_pipe(worker->notify)) {
        pg_diff_worker_init(worker);
        return 0;
    }
    if (worker->wake[0] < 0 && !make_pipe(worker->wake)) {
        pg_diff_worker_destroy(worker);
        return 0;
    }
    drain_pipe(worker->wake[0]);
    job = calloc(1, sizeof(*job));
    if (!job) {
        return 0;
    }
    job->options = *options;
    job->path = strdup(entry->path ? entry->path : "");
    job->orig_path = entry->orig_path ? strdup(entry->orig_path) : NULL;
    job->is_untracked = entry->code == '?';
    job->notify_fd = worker->notify[1];
    job->cancel_fd = worker->wake[0];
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
