#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include "watch_internal.h"

#include <CoreServices/CoreServices.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define FS_REVALIDATE_REQUEST (1u << 29)
#define FS_REBUILD_REQUEST (1u << 30)

typedef struct {
    PgWatch *watch;
    FSEventStreamRef stream;
    dispatch_queue_t queue;
    int pipefd[2];
    _Atomic unsigned pending;
    _Atomic int fatal;
    char **prefixes;
    size_t prefix_count;
    size_t prefix_bytes;
    pthread_mutex_t prefix_lock;
} FsBackend;

static void noop_on_queue(void *context)
{
    (void)context;
}

static int make_wake_pipe(int fds[2])
{
    int i;

    if (pipe(fds) != 0) {
        return -1;
    }
    for (i = 0; i < 2; i++) {
        int flags = fcntl(fds[i], F_GETFL, 0);
        int fdflags = fcntl(fds[i], F_GETFD, 0);

        if (flags < 0 || fdflags < 0 ||
            fcntl(fds[i], F_SETFL, flags | O_NONBLOCK) < 0 ||
            fcntl(fds[i], F_SETFD, fdflags | FD_CLOEXEC) < 0) {
            close(fds[0]);
            close(fds[1]);
            fds[0] = fds[1] = -1;
            return -1;
        }
    }
    return 0;
}

static void refresh_prefixes(PgWatch *watch, FsBackend *backend)
{
    char **fresh = NULL;
    size_t count = 0;
    size_t bytes = 0;
    char **old;
    size_t old_count;
    int rc;

    rc = pg_watch_scan_pruned_dirs(
        watch->paths.worktree, watch->paths.git_dir, watch->paths.common_dir,
        watch->paths.worktree, &fresh, &count, &bytes);
    if (rc != 0) {
        if (fresh) {
            pg_watch_free_prefixes(fresh, count);
        }
        fresh = NULL;
        count = 0;
        bytes = 0;
    }
    pthread_mutex_lock(&backend->prefix_lock);
    old = backend->prefixes;
    old_count = backend->prefix_count;
    backend->prefixes = fresh;
    backend->prefix_count = count;
    backend->prefix_bytes = bytes;
    pthread_mutex_unlock(&backend->prefix_lock);
    if (old) {
        pg_watch_free_prefixes(old, old_count);
    }
}

/* INDEX-triggered targeted revalidation: drop prefixes that now contain
 * tracked entries instead of rescanning the worktree. */
static void revalidate_prefixes(PgWatch *watch, FsBackend *backend)
{
    char **old = backend->prefixes;
    size_t old_count = backend->prefix_count;
    char **fresh = NULL;
    size_t fresh_count = 0;
    size_t fresh_bytes = 0;

    if (old && old_count > 0) {
        unsigned char *tracked = calloc(old_count, sizeof(*tracked));

        if (tracked &&
            pg_watch_query_tracked_abs(watch->paths.worktree, old,
                                       old_count, tracked)) {
            size_t keep = 0;
            size_t i;

            for (i = 0; i < old_count; i++) {
                if (!tracked[i]) {
                    keep++;
                }
            }
            if (keep > 0) {
                fresh = calloc(keep, sizeof(*fresh));
                if (fresh) {
                    size_t k = 0;
                    size_t bytes = 0;

                    for (i = 0; i < old_count; i++) {
                        if (tracked[i]) {
                            continue;
                        }
                        fresh[k] = strdup(old[i]);
                        if (!fresh[k]) {
                            size_t j;

                            for (j = 0; j < k; j++) {
                                free(fresh[j]);
                            }
                            free(fresh);
                            fresh = NULL;
                            k = 0;
                            bytes = 0;
                            break;
                        }
                        bytes += strlen(old[i]) + 1;
                        k++;
                    }
                    fresh_count = k;
                    fresh_bytes = bytes;
                }
            }
        }
        free(tracked);
    }
    pthread_mutex_lock(&backend->prefix_lock);
    old = backend->prefixes;
    old_count = backend->prefix_count;
    backend->prefixes = fresh;
    backend->prefix_count = fresh_count;
    backend->prefix_bytes = fresh_bytes;
    pthread_mutex_unlock(&backend->prefix_lock);
    if (old) {
        pg_watch_free_prefixes(old, old_count);
    }
}

static void fsevents_callback(ConstFSEventStreamRef stream, void *info,
                              size_t num_events, void *event_paths,
                              const FSEventStreamEventFlags event_flags[],
                              const FSEventStreamEventId event_ids[])
{
    FsBackend *backend = info;
    char **paths = event_paths;
    unsigned mask = PG_WATCH_NONE;
    int rebuild = 0;
    int revalidate = 0;
    size_t i;
    char byte = 1;
    ssize_t ignored;

    (void)stream;
    (void)event_ids;

    for (i = 0; i < num_events; i++) {
        FSEventStreamEventFlags flags = event_flags ? event_flags[i] : 0;
        char resolved[PATH_MAX];
        const char *check;
        unsigned event_mask;
        unsigned trigger;
        int filtered;

        if (flags & kFSEventStreamEventFlagRootChanged) {
            atomic_store(&backend->fatal, 1);
            ignored = write(backend->pipefd[1], &byte, 1);
            (void)ignored;
            return;
        }
        if (flags & (kFSEventStreamEventFlagMustScanSubDirs |
                     kFSEventStreamEventFlagUserDropped |
                     kFSEventStreamEventFlagKernelDropped |
                     kFSEventStreamEventFlagEventIdsWrapped)) {
            mask = PG_WATCH_ALL;
            rebuild = 1;
            break;
        }
        if (!paths || !paths[i]) {
            continue;
        }
        check = pg_watch_resolve_event_path(paths[i], resolved,
                                            sizeof(resolved))
                    ? resolved
                    : paths[i];
        pthread_mutex_lock(&backend->prefix_lock);
        filtered = backend->prefix_count > 0 &&
                   pg_watch_path_in_prefixes(
                       (const char *const *)backend->prefixes,
                       backend->prefix_count, check);
        pthread_mutex_unlock(&backend->prefix_lock);
        if (filtered) {
            continue; /* pruned ignored directory: no pending/debounce */
        }
        event_mask = pg_watch_classify_path(&backend->watch->paths, check);
        trigger =
            pg_watch_rebuild_trigger_mask(&backend->watch->paths, check);
        if (trigger != PG_WATCH_NONE) {
            if (trigger & PG_WATCH_WORKTREE) {
                rebuild = 1; /* .gitignore / info/exclude change */
            }
            if (trigger & PG_WATCH_INDEX) {
                revalidate = 1;
            }
            event_mask |= trigger;
        }
        mask |= event_mask;
    }
    if (mask == PG_WATCH_NONE && !rebuild && !revalidate) {
        return;
    }
    atomic_fetch_or(&backend->pending,
                    mask | (rebuild ? FS_REBUILD_REQUEST : 0) |
                        (revalidate ? FS_REVALIDATE_REQUEST : 0));
    /* One wake byte is enough; EAGAIN means the main loop is already due
     * to wake and the atomic pending mask still holds every category. */
    ignored = write(backend->pipefd[1], &byte, 1);
    (void)ignored;
}

static void release_backend(PgWatch *watch, FsBackend *backend)
{
    if (!backend) {
        return;
    }
    if (backend->stream) {
        FSEventStreamStop(backend->stream);
        FSEventStreamInvalidate(backend->stream);
        FSEventStreamRelease(backend->stream);
        backend->stream = NULL;
    }
    if (backend->queue) {
        /* Wait for any callback already queued on the serial queue before
         * closing the pipe or freeing the backend context. */
        dispatch_sync_f(backend->queue, NULL, noop_on_queue);
#if !OS_OBJECT_USE_OBJC
        dispatch_release(backend->queue);
#endif
        backend->queue = NULL;
    }
    if (backend->prefixes) {
        pg_watch_free_prefixes(backend->prefixes, backend->prefix_count);
        backend->prefixes = NULL;
    }
    pthread_mutex_destroy(&backend->prefix_lock);
    if (backend->pipefd[0] >= 0) {
        close(backend->pipefd[0]);
        backend->pipefd[0] = -1;
    }
    if (backend->pipefd[1] >= 0) {
        close(backend->pipefd[1]);
        backend->pipefd[1] = -1;
    }
    free(backend);
    watch->backend = NULL;
    watch->fd = -1;
}

static int path_within_any(const char *path, const char *const *roots,
                           size_t root_count)
{
    size_t i;

    for (i = 0; i < root_count; i++) {
        if (pg_watch_path_within(path, roots[i], NULL)) {
            return 1;
        }
    }
    return 0;
}

int pg_watch_backend_open(PgWatch *watch, char **error_out)
{
    FsBackend *backend;
    CFMutableArrayRef cf_paths = NULL;
    FSEventStreamContext context;
    const char *dirs[4];
    const char *roots[3];
    size_t dir_count = 0;
    size_t root_count = 0;
    size_t i;
    char *parent = NULL;

    backend = calloc(1, sizeof(*backend));
    if (!backend) {
        if (error_out) {
            *error_out = strdup("out of memory");
        }
        return -1;
    }
    if (pthread_mutex_init(&backend->prefix_lock, NULL) != 0) {
        free(backend);
        if (error_out) {
            *error_out = strdup("cannot initialize watcher lock");
        }
        return -1;
    }
    backend->watch = watch;
    backend->pipefd[0] = backend->pipefd[1] = -1;
    atomic_init(&backend->pending, 0);
    atomic_init(&backend->fatal, 0);

    dirs[dir_count++] = watch->paths.worktree;
    dirs[dir_count++] = watch->paths.git_dir;
    dirs[dir_count++] = watch->paths.common_dir;
    /* Deduplicate exact roots (git_dir and common_dir usually coincide in
     * the main worktree). */
    {
        size_t out = 0;

        for (i = 0; i < dir_count; i++) {
            size_t j;

            for (j = 0; j < out; j++) {
                if (strcmp(dirs[j], dirs[i]) == 0) {
                    break;
                }
            }
            if (j == out) {
                dirs[out++] = dirs[i];
            }
        }
        dir_count = out;
    }
    if (watch->paths.index && watch->paths.index[0] == '/') {
        roots[0] = watch->paths.worktree;
        roots[1] = watch->paths.git_dir;
        roots[2] = watch->paths.common_dir;
        root_count = 3;
        if (!path_within_any(watch->paths.index, roots, root_count)) {
            const char *slash = strrchr(watch->paths.index, '/');

            if (slash && slash != watch->paths.index) {
                size_t length = (size_t)(slash - watch->paths.index);

                parent = malloc(length + 1);
                if (!parent) {
                    release_backend(watch, backend);
                    if (error_out) {
                        *error_out = strdup("out of memory");
                    }
                    return -1;
                }
                memcpy(parent, watch->paths.index, length);
                parent[length] = '\0';
                if (dir_count < sizeof(dirs) / sizeof(dirs[0])) {
                    dirs[dir_count++] = parent;
                }
            }
        }
    }

    if (make_wake_pipe(backend->pipefd) != 0) {
        free(parent);
        release_backend(watch, backend);
        if (error_out) {
            *error_out = strdup("cannot create watcher wake pipe");
        }
        return -1;
    }
    cf_paths = CFArrayCreateMutable(kCFAllocatorDefault, (CFIndex)dir_count,
                                    &kCFTypeArrayCallBacks);
    if (!cf_paths) {
        release_backend(watch, backend);
        free(parent);
        if (error_out) {
            *error_out = strdup("cannot create filesystem event path list");
        }
        return -1;
    }
    for (i = 0; i < dir_count; i++) {
        CFStringRef path_string =
            CFStringCreateWithCString(kCFAllocatorDefault, dirs[i],
                                      kCFStringEncodingUTF8);

        if (!path_string) {
            CFRelease(cf_paths);
            release_backend(watch, backend);
            free(parent);
            if (error_out) {
                *error_out = strdup("cannot encode filesystem event path");
            }
            return -1;
        }
        CFArrayAppendValue(cf_paths, path_string);
        CFRelease(path_string);
    }
    free(parent);
    parent = NULL;

    memset(&context, 0, sizeof(context));
    context.info = backend;
    backend->stream = FSEventStreamCreate(
        kCFAllocatorDefault, fsevents_callback, &context, cf_paths,
        kFSEventStreamEventIdSinceNow, 0.10,
        kFSEventStreamCreateFlagFileEvents | kFSEventStreamCreateFlagWatchRoot |
            kFSEventStreamCreateFlagNoDefer);
    CFRelease(cf_paths);
    if (!backend->stream) {
        release_backend(watch, backend);
        if (error_out) {
            *error_out = strdup("cannot create filesystem event stream");
        }
        return -1;
    }
    backend->queue = dispatch_queue_create("prettygit.watch",
                                           DISPATCH_QUEUE_SERIAL);
    if (!backend->queue) {
        release_backend(watch, backend);
        if (error_out) {
            *error_out = strdup("cannot create filesystem event queue");
        }
        return -1;
    }
    FSEventStreamSetDispatchQueue(backend->stream, backend->queue);
    /* Build the ignored-directory prefix set before events can arrive.
     * Exceeding caps or an oracle failure disables filtering only; the
     * watch itself keeps working conservatively. */
    refresh_prefixes(watch, backend);
    if (!FSEventStreamStart(backend->stream)) {
        release_backend(watch, backend);
        if (error_out) {
            *error_out = strdup("cannot start filesystem event stream");
        }
        return -1;
    }
    watch->backend = backend;
    watch->fd = backend->pipefd[0];
    return 0;
}

void pg_watch_backend_destroy(PgWatch *watch)
{
    release_backend(watch, watch->backend);
}

unsigned pg_watch_backend_drain(PgWatch *watch)
{
    FsBackend *backend = watch->backend;
    char buffer[256];
    unsigned combined;
    unsigned mask;
    int rebuild;

    if (!backend) {
        return PG_WATCH_NONE;
    }
    for (;;) {
        ssize_t count = read(backend->pipefd[0], buffer, sizeof(buffer));

        if (count > 0) {
            continue;
        }
        if (count < 0 && errno == EINTR) {
            continue;
        }
        break;
    }
    combined = atomic_exchange(&backend->pending, 0);
    if (atomic_exchange(&backend->fatal, 0) != 0) {
        pg_watch_set_error(watch,
                           "repository moved; live refresh disabled");
        return PG_WATCH_ALL;
    }
    rebuild = (combined & FS_REBUILD_REQUEST) != 0;
    mask = combined & PG_WATCH_ALL;
    if (rebuild) {
        refresh_prefixes(watch, backend);
    } else if (combined & FS_REVALIDATE_REQUEST) {
        revalidate_prefixes(watch, backend);
    }
    return mask;
}
