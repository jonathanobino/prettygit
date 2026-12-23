#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include "watch_internal.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#define PG_INOTIFY_MAX_WATCHES 4096u
#define PG_INOTIFY_MAX_PATH_BYTES (2u * 1024u * 1024u)
#define PG_INOTIFY_BUFFER_BYTES (64u * 1024u)
#define PG_INOTIFY_WATCH_MASK                                                  \
    (IN_MODIFY | IN_CLOSE_WRITE | IN_ATTRIB | IN_CREATE | IN_DELETE |         \
     IN_MOVED_FROM | IN_MOVED_TO | IN_DELETE_SELF | IN_MOVE_SELF)

typedef struct {
    int wd;
    char *path;
    size_t path_len;
} InotifyWatch;

typedef struct {
    int fd;
    InotifyWatch *watches;
    size_t watch_count;
    size_t watch_cap;
    size_t path_bytes;
    char **pruned;
    size_t pruned_count;
    size_t pruned_bytes;
    char *external_index_parent; /* watched parent outside repository roots */
} InotifyBackend;

typedef struct {
    char **paths;
    size_t count;
    size_t cap;
    size_t bytes;
} DirStack;

typedef struct {
    char *path;
    int is_create;
    int is_delete;
} PendingDir;

typedef struct {
    PendingDir *items;
    size_t count;
    size_t cap;
    size_t bytes;
} PendingDirList;

static char *format_error(const char *format, ...)
{
    va_list args;
    va_list copy;
    int needed;
    char *buffer;

    va_start(args, format);
    va_copy(copy, args);
    needed = vsnprintf(NULL, 0, format, copy);
    va_end(copy);
    if (needed < 0) {
        va_end(args);
        return NULL;
    }
    buffer = malloc((size_t)needed + 1);
    if (!buffer) {
        va_end(args);
        return NULL;
    }
    vsnprintf(buffer, (size_t)needed + 1, format, args);
    va_end(args);
    return buffer;
}

static char *join_path(const char *base, const char *name)
{
    size_t base_len = strlen(base);
    size_t name_len = strlen(name);
    int root = base_len == 1 && base[0] == '/';
    size_t length = base_len + (root ? 0 : 1) + name_len + 1;
    char *result = malloc(length);

    if (!result) {
        return NULL;
    }
    memcpy(result, base, base_len);
    if (!root) {
        result[base_len] = '/';
        memcpy(result + base_len + 1, name, name_len + 1);
    } else {
        memcpy(result + 1, name, name_len + 1);
    }
    return result;
}

static const char *relative_to_worktree(const char *worktree,
                                        const char *path)
{
    const char *suffix = NULL;

    if (!pg_watch_path_within(path, worktree, &suffix) || !suffix) {
        return NULL;
    }
    while (*suffix == '/') {
        suffix++;
    }
    return suffix[0] != '\0' ? suffix : NULL;
}

static void inotify_free_pruned(InotifyBackend *ctx)
{
    if (ctx->pruned) {
        pg_watch_free_prefixes(ctx->pruned, ctx->pruned_count);
    }
    ctx->pruned = NULL;
    ctx->pruned_count = 0;
    ctx->pruned_bytes = 0;
}

static void inotify_clear_watches(InotifyBackend *ctx)
{
    size_t i;

    for (i = 0; i < ctx->watch_count; i++) {
        free(ctx->watches[i].path);
    }
    ctx->watch_count = 0;
    ctx->path_bytes = 0;
}

static void inotify_release_state(InotifyBackend *ctx)
{
    inotify_clear_watches(ctx);
    free(ctx->watches);
    ctx->watches = NULL;
    ctx->watch_cap = 0;
    inotify_free_pruned(ctx);
    free(ctx->external_index_parent);
    ctx->external_index_parent = NULL;
}

static void inotify_close_fd(PgWatch *watch, InotifyBackend *ctx)
{
    if (ctx->fd >= 0) {
        close(ctx->fd);
        ctx->fd = -1;
    }
    watch->fd = -1;
}

static void inotify_disable(PgWatch *watch, InotifyBackend *ctx,
                            char *reason)
{
    inotify_close_fd(watch, ctx);
    inotify_release_state(ctx);
    if (reason) {
        pg_watch_set_error(watch, reason);
        free(reason);
    } else {
        pg_watch_set_error(watch, "filesystem watcher stopped");
    }
}

/* Sorted, prefix-free pruned-directory list management. */
static int pruned_add(InotifyBackend *ctx, const char *path,
                      char **error_out)
{
    size_t len;
    size_t i;
    size_t pos;
    char **fresh;
    char *copy;

    if (error_out) {
        *error_out = NULL;
    }
    if (!path || path[0] == '\0') {
        return 0;
    }
    if (ctx->pruned_count > 0 &&
        pg_watch_path_in_prefixes((const char *const *)ctx->pruned,
                                  ctx->pruned_count, path)) {
        return 0; /* already covered by a pruned ancestor */
    }
    i = 0;
    while (i < ctx->pruned_count) {
        if (pg_watch_path_within(ctx->pruned[i], path, NULL)) {
            size_t entry_len = strlen(ctx->pruned[i]) + 1;

            free(ctx->pruned[i]);
            if (entry_len <= ctx->pruned_bytes) {
                ctx->pruned_bytes -= entry_len;
            } else {
                ctx->pruned_bytes = 0;
            }
            if (i + 1 < ctx->pruned_count) {
                memmove(&ctx->pruned[i], &ctx->pruned[i + 1],
                        (ctx->pruned_count - i - 1) *
                            sizeof(ctx->pruned[0]));
            }
            ctx->pruned_count--;
        } else {
            i++;
        }
    }
    len = strlen(path) + 1;
    if (ctx->pruned_count >= PG_WATCH_MAX_PRUNED_DIRS) {
        if (error_out) {
            *error_out = format_error(
                "ignored directory limit reached (%u); live refresh disabled",
                (unsigned)PG_WATCH_MAX_PRUNED_DIRS);
        }
        return -1;
    }
    if (ctx->pruned_bytes > PG_WATCH_MAX_PRUNED_BYTES - len) {
        if (error_out) {
            *error_out = format_error(
                "ignored directory storage limit reached (%u bytes); "
                "live refresh disabled",
                (unsigned)PG_WATCH_MAX_PRUNED_BYTES);
        }
        return -1;
    }
    fresh = malloc((ctx->pruned_count + 1) * sizeof(*fresh));
    copy = malloc(len);
    if (!fresh || !copy) {
        free(fresh);
        free(copy);
        if (error_out) {
            *error_out = strdup("out of memory");
        }
        return -1;
    }
    memcpy(copy, path, len);
    pos = 0;
    while (pos < ctx->pruned_count &&
           strcmp(ctx->pruned[pos], copy) < 0) {
        pos++;
    }
    if (pos > 0) {
        memcpy(fresh, ctx->pruned, pos * sizeof(*fresh));
    }
    fresh[pos] = copy;
    if (pos < ctx->pruned_count) {
        memcpy(&fresh[pos + 1], &ctx->pruned[pos],
               (ctx->pruned_count - pos) * sizeof(*fresh));
    }
    free(ctx->pruned);
    ctx->pruned = fresh;
    ctx->pruned_count++;
    ctx->pruned_bytes += len;
    return 0;
}

static void pruned_remove_under(InotifyBackend *ctx, const char *path)
{
    size_t i = 0;

    while (i < ctx->pruned_count) {
        if (pg_watch_path_within(ctx->pruned[i], path, NULL)) {
            size_t len = strlen(ctx->pruned[i]) + 1;

            free(ctx->pruned[i]);
            if (len <= ctx->pruned_bytes) {
                ctx->pruned_bytes -= len;
            } else {
                ctx->pruned_bytes = 0;
            }
            if (i + 1 < ctx->pruned_count) {
                memmove(&ctx->pruned[i], &ctx->pruned[i + 1],
                        (ctx->pruned_count - i - 1) *
                            sizeof(ctx->pruned[0]));
            }
            ctx->pruned_count--;
        } else {
            i++;
        }
    }
}

static int inotify_find_path(const InotifyBackend *ctx, const char *path)
{
    size_t i;

    for (i = 0; i < ctx->watch_count; i++) {
        if (strcmp(ctx->watches[i].path, path) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static int inotify_find_wd(const InotifyBackend *ctx, int wd)
{
    size_t i;

    for (i = 0; i < ctx->watch_count; i++) {
        if (ctx->watches[i].wd == wd) {
            return (int)i;
        }
    }
    return -1;
}

static int inotify_reserve(InotifyBackend *ctx)
{
    InotifyWatch *fresh;
    size_t new_cap;

    if (ctx->watch_count < ctx->watch_cap) {
        return 1;
    }
    new_cap = ctx->watch_cap ? ctx->watch_cap * 2 : 64;
    if (new_cap > PG_INOTIFY_MAX_WATCHES) {
        new_cap = PG_INOTIFY_MAX_WATCHES;
    }
    fresh = realloc(ctx->watches, new_cap * sizeof(*fresh));
    if (!fresh) {
        return 0;
    }
    ctx->watches = fresh;
    ctx->watch_cap = new_cap;
    return 1;
}

/* Returns 0 when watched (or already watched), 1 when the path vanished or
 * cannot be watched as a directory, -1 on budget/system failure. */
static int inotify_add_path(PgWatch *watch, InotifyBackend *ctx,
                            const char *path, char **error_out)
{
    size_t path_len = strlen(path);
    int wd;
    char *copy;

    (void)watch;
    if (error_out) {
        *error_out = NULL;
    }
    if (path_len == 0 || path_len > PATH_MAX) {
        return 1;
    }
    if (inotify_find_path(ctx, path) >= 0) {
        return 0;
    }
    if (ctx->watch_count >= PG_INOTIFY_MAX_WATCHES) {
        if (error_out) {
            *error_out =
                format_error("too many directories to watch (limit %u)",
                             (unsigned)PG_INOTIFY_MAX_WATCHES);
        }
        return -1;
    }
    if (ctx->path_bytes > PG_INOTIFY_MAX_PATH_BYTES - (path_len + 1)) {
        if (error_out) {
            *error_out = format_error(
                "watched path storage limit reached (%u bytes)",
                (unsigned)PG_INOTIFY_MAX_PATH_BYTES);
        }
        return -1;
    }
    wd = inotify_add_watch(ctx->fd, path,
                           PG_INOTIFY_WATCH_MASK | IN_ONLYDIR |
                               IN_DONT_FOLLOW);
    if (wd < 0) {
        if (errno == ENOENT || errno == ENOTDIR || errno == ELOOP ||
            errno == ENAMETOOLONG) {
            return 1;
        }
        if (error_out) {
            *error_out = format_error("cannot add filesystem watch: %s",
                                      strerror(errno));
        }
        return -1;
    }
    if (inotify_find_wd(ctx, wd) >= 0) {
        return 0; /* same inode already tracked under another name */
    }
    if (!inotify_reserve(ctx)) {
        int ignored = inotify_rm_watch(ctx->fd, wd);
        (void)ignored;
        if (error_out) {
            *error_out = strdup("out of memory");
        }
        return -1;
    }
    copy = malloc(path_len + 1);
    if (!copy) {
        int ignored = inotify_rm_watch(ctx->fd, wd);
        (void)ignored;
        if (error_out) {
            *error_out = strdup("out of memory");
        }
        return -1;
    }
    memcpy(copy, path, path_len + 1);
    ctx->watches[ctx->watch_count].wd = wd;
    ctx->watches[ctx->watch_count].path = copy;
    ctx->watches[ctx->watch_count].path_len = path_len;
    ctx->watch_count++;
    ctx->path_bytes += path_len + 1;
    return 0;
}

/* Pending traversal entries are bounded by the same watch/path budgets as
 * installed watches; a repository fitting those caps cannot exceed them. */
static int dir_stack_push(DirStack *stack, const char *path, char **error_out)
{
    size_t len = strlen(path) + 1;
    char *copy;

    if (error_out) {
        *error_out = NULL;
    }
    if (stack->count >= PG_INOTIFY_MAX_WATCHES) {
        if (error_out) {
            *error_out = format_error(
                "pending directory queue limit reached (%u)",
                (unsigned)PG_INOTIFY_MAX_WATCHES);
        }
        return -1;
    }
    if (stack->bytes > PG_INOTIFY_MAX_PATH_BYTES - len) {
        if (error_out) {
            *error_out = format_error(
                "pending directory path storage limit reached (%u bytes)",
                (unsigned)PG_INOTIFY_MAX_PATH_BYTES);
        }
        return -1;
    }
    if (stack->count == stack->cap) {
        size_t new_cap = stack->cap ? stack->cap * 2 : 32;
        char **fresh;

        if (new_cap > PG_INOTIFY_MAX_WATCHES) {
            new_cap = PG_INOTIFY_MAX_WATCHES;
        }
        fresh = realloc(stack->paths, new_cap * sizeof(*fresh));
        if (!fresh) {
            if (error_out) {
                *error_out = strdup("out of memory");
            }
            return -1;
        }
        stack->paths = fresh;
        stack->cap = new_cap;
    }
    copy = malloc(len);
    if (!copy) {
        if (error_out) {
            *error_out = strdup("out of memory");
        }
        return -1;
    }
    memcpy(copy, path, len);
    stack->paths[stack->count++] = copy;
    stack->bytes += len;
    return 0;
}

static char *dir_stack_pop(DirStack *stack)
{
    char *path;
    size_t len;

    if (stack->count == 0) {
        return NULL;
    }
    path = stack->paths[--stack->count];
    len = strlen(path) + 1;
    if (len <= stack->bytes) {
        stack->bytes -= len;
    } else {
        stack->bytes = 0;
    }
    return path;
}

static void dir_stack_free(DirStack *stack)
{
    size_t i;

    for (i = 0; i < stack->count; i++) {
        free(stack->paths[i]);
    }
    free(stack->paths);
    stack->paths = NULL;
    stack->count = 0;
    stack->cap = 0;
    stack->bytes = 0;
}

static int path_in_git_dirs(const PgWatch *watch, const char *path)
{
    return pg_watch_path_within(path, watch->paths.git_dir, NULL) ||
           pg_watch_path_within(path, watch->paths.common_dir, NULL);
}

/* Iteratively add a watch for every directory in root's subtree, skipping
 * git dirs and/or pruned ignored-directory prefixes as requested. */
static int inotify_add_tree(PgWatch *watch, InotifyBackend *ctx,
                            const char *root, int skip_git_dirs,
                            int skip_pruned, char **error_out)
{
    DirStack stack;
    int result = 0;

    memset(&stack, 0, sizeof(stack));
    if (skip_pruned && ctx->pruned_count > 0 &&
        pg_watch_path_in_prefixes((const char *const *)ctx->pruned,
                                  ctx->pruned_count, root)) {
        return 0;
    }
    if (dir_stack_push(&stack, root, error_out) != 0) {
        return -1;
    }
    while (stack.count > 0) {
        char *dir = dir_stack_pop(&stack);
        int rc;

        if (skip_pruned && ctx->pruned_count > 0 &&
            pg_watch_path_in_prefixes((const char *const *)ctx->pruned,
                                      ctx->pruned_count, dir)) {
            free(dir);
            continue;
        }
        rc = inotify_add_path(watch, ctx, dir, error_out);
        if (rc < 0) {
            free(dir);
            result = -1;
            break;
        }
        if (rc == 0) {
            DIR *handle = opendir(dir);

            if (handle) {
                struct dirent *entry;

                while ((entry = readdir(handle)) != NULL) {
                    char *child;
                    struct stat info;

                    if (strcmp(entry->d_name, ".") == 0 ||
                        strcmp(entry->d_name, "..") == 0) {
                        continue;
                    }
                    child = join_path(dir, entry->d_name);
                    if (!child) {
                        if (error_out) {
                            *error_out = strdup("out of memory");
                        }
                        closedir(handle);
                        free(dir);
                        result = -1;
                        break;
                    }
                    if (lstat(child, &info) != 0 || !S_ISDIR(info.st_mode) ||
                        (skip_git_dirs &&
                         path_in_git_dirs(watch, child)) ||
                        (skip_pruned && ctx->pruned_count > 0 &&
                         pg_watch_path_in_prefixes(
                             (const char *const *)ctx->pruned,
                             ctx->pruned_count, child))) {
                        free(child);
                        continue;
                    }
                    if (dir_stack_push(&stack, child, error_out) != 0) {
                        free(child);
                        closedir(handle);
                        free(dir);
                        result = -1;
                        break;
                    }
                    free(child);
                }
                closedir(handle);
            }
        }
        free(dir);
        if (result != 0) {
            break;
        }
    }
    dir_stack_free(&stack);
    return result;
}

/* Scan worktree descendants for prunable ignored dirs and merge them into
 * the persistent sorted prefix list. */
static int inotify_scan_merge_pruned(PgWatch *watch, InotifyBackend *ctx,
                                     const char *root, char **error_out)
{
    char **fresh = NULL;
    size_t count = 0;
    size_t bytes = 0;
    size_t i;

    if (pg_watch_scan_pruned_dirs(watch->paths.worktree,
                                  watch->paths.git_dir,
                                  watch->paths.common_dir, root, &fresh,
                                  &count, &bytes) != 0) {
        /* Conservative fallback disables pruning for this subtree. */
        if (fresh) {
            pg_watch_free_prefixes(fresh, count);
        }
        return 0;
    }
    for (i = 0; i < count; i++) {
        if (pruned_add(ctx, fresh[i], error_out) != 0) {
            pg_watch_free_prefixes(fresh, count);
            return -1;
        }
    }
    pg_watch_free_prefixes(fresh, count);
    return 0;
}

static int inotify_add_worktree_subtree(PgWatch *watch, InotifyBackend *ctx,
                                        const char *root, char **error_out)
{
    if (inotify_scan_merge_pruned(watch, ctx, root, error_out) != 0) {
        return -1;
    }
    return inotify_add_tree(watch, ctx, root, 1, 1, error_out);
}

static void inotify_remove_at(PgWatch *watch, InotifyBackend *ctx, size_t index)
{
    int wd = ctx->watches[index].wd;
    size_t len = ctx->watches[index].path_len;

    if (ctx->fd >= 0 && wd >= 0) {
        int ignored = inotify_rm_watch(ctx->fd, wd);
        (void)ignored;
    }
    free(ctx->watches[index].path);
    if (len + 1 <= ctx->path_bytes) {
        ctx->path_bytes -= len + 1;
    } else {
        ctx->path_bytes = 0;
    }
    if (index + 1 < ctx->watch_count) {
        memmove(&ctx->watches[index], &ctx->watches[index + 1],
                (ctx->watch_count - index - 1) * sizeof(ctx->watches[0]));
    }
    ctx->watch_count--;
    (void)watch;
}

static void inotify_remove_subtree(PgWatch *watch, InotifyBackend *ctx,
                                   const char *path)
{
    size_t i = 0;

    while (i < ctx->watch_count) {
        if (pg_watch_path_within(ctx->watches[i].path, path, NULL)) {
            inotify_remove_at(watch, ctx, i);
        } else {
            i++;
        }
    }
}

/* Should a newly appeared directory get a recursive watch, and does that
 * subtree need to skip the git directories? */
static int needs_recursive_watch(const PgWatch *watch, const char *path,
                                 int *skip_git_out)
{
    const char *suffix = NULL;
    const PgWatchPaths *paths = &watch->paths;

    if (pg_watch_path_within(path, paths->worktree, NULL) &&
        !pg_watch_path_within(path, paths->git_dir, NULL) &&
        !pg_watch_path_within(path, paths->common_dir, NULL)) {
        *skip_git_out = 1;
        return 1;
    }
    if (pg_watch_path_within(path, paths->git_dir, &suffix) ||
        pg_watch_path_within(path, paths->common_dir, &suffix)) {
        if (strcmp(suffix, "/refs") == 0 ||
            strncmp(suffix, "/refs/", 6) == 0 ||
            strcmp(suffix, "/logs") == 0 ||
            strncmp(suffix, "/logs/", 6) == 0 ||
            strcmp(suffix, "/info") == 0 ||
            strncmp(suffix, "/info/", 6) == 0) {
            *skip_git_out = 0;
            return 1;
        }
    }
    return 0;
}

static int is_root_watch_path(const PgWatch *watch, const InotifyBackend *ctx,
                              const char *path)
{
    return (watch->paths.worktree &&
            strcmp(path, watch->paths.worktree) == 0) ||
           (watch->paths.git_dir &&
            strcmp(path, watch->paths.git_dir) == 0) ||
           (watch->paths.common_dir &&
            strcmp(path, watch->paths.common_dir) == 0) ||
           (ctx->external_index_parent &&
            strcmp(path, ctx->external_index_parent) == 0);
}

static int pending_dir_push(PendingDirList *list, const char *path,
                            int is_create, int is_delete)
{
    size_t len = strlen(path) + 1;
    char *copy;

    if (list->count >= PG_INOTIFY_MAX_WATCHES ||
        list->bytes > PG_INOTIFY_MAX_PATH_BYTES - len) {
        return 0;
    }
    if (list->count == list->cap) {
        size_t new_cap = list->cap ? list->cap * 2 : 16;
        PendingDir *fresh;

        if (new_cap > PG_INOTIFY_MAX_WATCHES) {
            new_cap = PG_INOTIFY_MAX_WATCHES;
        }
        fresh = realloc(list->items, new_cap * sizeof(*fresh));
        if (!fresh) {
            return 0;
        }
        list->items = fresh;
        list->cap = new_cap;
    }
    copy = malloc(len);
    if (!copy) {
        return 0;
    }
    memcpy(copy, path, len);
    list->items[list->count].path = copy;
    list->items[list->count].is_create = is_create;
    list->items[list->count].is_delete = is_delete;
    list->count++;
    list->bytes += len;
    return 1;
}

static void pending_dir_list_free(PendingDirList *list)
{
    size_t i;

    for (i = 0; i < list->count; i++) {
        free(list->items[i].path);
    }
    free(list->items);
    memset(list, 0, sizeof(*list));
}

static int inotify_revalidate_pruned(PgWatch *watch, InotifyBackend *ctx,
                                     char **error_out)
{
    size_t count = ctx->pruned_count;
    unsigned char *tracked;
    char **kept;
    char **unpruned;
    size_t kept_count = 0;
    size_t unpruned_count = 0;
    size_t kept_bytes = 0;
    size_t i;

    if (error_out) {
        *error_out = NULL;
    }
    if (count == 0) {
        return 0;
    }
    tracked = calloc(count, sizeof(*tracked));
    kept = calloc(count, sizeof(*kept));
    unpruned = calloc(count, sizeof(*unpruned));
    if (!tracked || !kept || !unpruned) {
        free(tracked);
        free(kept);
        free(unpruned);
        if (error_out) {
            *error_out = strdup("out of memory");
        }
        return -1;
    }
    if (!pg_watch_query_tracked_abs(watch->paths.worktree, ctx->pruned,
                                    count, tracked)) {
        free(tracked);
        free(kept);
        free(unpruned);
        if (error_out) {
            *error_out = strdup(
                "cannot revalidate tracked files; live refresh disabled");
        }
        return -1;
    }
    for (i = 0; i < count; i++) {
        if (tracked[i]) {
            unpruned[unpruned_count++] = ctx->pruned[i];
        } else {
            kept[kept_count++] = ctx->pruned[i];
            kept_bytes += strlen(ctx->pruned[i]) + 1;
        }
    }
    free(tracked);
    free(ctx->pruned);
    if (kept_count == 0) {
        free(kept);
        kept = NULL;
    }
    ctx->pruned = kept;
    ctx->pruned_count = kept_count;
    ctx->pruned_bytes = kept_bytes;
    for (i = 0; i < unpruned_count; i++) {
        char *dir = unpruned[i];
        size_t j;

        if (inotify_add_worktree_subtree(watch, ctx, dir, error_out) != 0) {
            free(dir);
            for (j = i + 1; j < unpruned_count; j++) {
                free(unpruned[j]);
            }
            free(unpruned);
            return -1;
        }
        free(dir);
    }
    free(unpruned);
    return 0;
}

static int inotify_build(PgWatch *watch, InotifyBackend *ctx,
                         char **error_out)
{
    const PgWatchPaths *paths = &watch->paths;
    const char *bases[2];
    size_t base_count = 0;
    size_t base_index;
    int fd;
    int rc;
    char *error = NULL;
    char **fresh_pruned = NULL;
    size_t fresh_count = 0;
    size_t fresh_bytes = 0;

    fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (fd < 0) {
        if (error_out) {
            *error_out = format_error("cannot initialize filesystem "
                                      "notifications: %s",
                                      strerror(errno));
        }
        return -1;
    }
    ctx->fd = fd;
    watch->fd = fd;
    inotify_free_pruned(ctx);
    free(ctx->external_index_parent);
    ctx->external_index_parent = NULL;

    if (pg_watch_scan_pruned_dirs(paths->worktree, paths->git_dir,
                                  paths->common_dir, paths->worktree,
                                  &fresh_pruned, &fresh_count,
                                  &fresh_bytes) != 0) {
        if (fresh_pruned) {
            pg_watch_free_prefixes(fresh_pruned, fresh_count);
        }
        fresh_pruned = NULL;
        fresh_count = 0;
        fresh_bytes = 0;
    }
    ctx->pruned = fresh_pruned;
    ctx->pruned_count = fresh_count;
    ctx->pruned_bytes = fresh_bytes;

    rc = inotify_add_tree(watch, ctx, paths->worktree, 1, 1, &error);
    if (rc == 0) {
        rc = inotify_add_path(watch, ctx, paths->git_dir, &error);
    }
    if (rc == 0 && strcmp(paths->common_dir, paths->git_dir) != 0) {
        rc = inotify_add_path(watch, ctx, paths->common_dir, &error);
    }
    if (rc == 0) {
        bases[base_count++] = paths->git_dir;
        if (strcmp(paths->common_dir, paths->git_dir) != 0) {
            bases[base_count++] = paths->common_dir;
        }
    }
    for (base_index = 0; rc == 0 && base_index < base_count; base_index++) {
        const char *names[2] = {"refs", "logs"};
        size_t n;

        for (n = 0; n < 2 && rc == 0; n++) {
            char *sub = join_path(bases[base_index], names[n]);

            if (!sub) {
                free(error);
                error = strdup("out of memory");
                rc = -1;
                break;
            }
            rc = inotify_add_tree(watch, ctx, sub, 0, 0, &error);
            free(sub);
        }
        if (rc == 0) {
            char *info_dir = join_path(bases[base_index], "info");

            if (!info_dir) {
                free(error);
                error = strdup("out of memory");
                rc = -1;
            } else {
                rc = inotify_add_path(watch, ctx, info_dir, &error);
                free(info_dir);
                if (rc == 1) {
                    rc = 0;
                }
            }
        }
    }
    if (rc == 0 && paths->index && paths->index[0] == '/') {
        if (!path_in_git_dirs(watch, paths->index) &&
            !pg_watch_path_within(paths->index, paths->worktree, NULL)) {
            const char *slash = strrchr(paths->index, '/');

            if (slash && slash != paths->index) {
                size_t length = (size_t)(slash - paths->index);
                char *parent = malloc(length + 1);

                if (!parent) {
                    free(error);
                    error = strdup("out of memory");
                    rc = -1;
                } else {
                    int existing_root;

                    memcpy(parent, paths->index, length);
                    parent[length] = '\0';
                    existing_root =
                        strcmp(parent, paths->worktree) == 0 ||
                        strcmp(parent, paths->git_dir) == 0 ||
                        strcmp(parent, paths->common_dir) == 0;
                    rc = inotify_add_path(watch, ctx, parent, &error);
                    if (rc == 0 && !existing_root) {
                        char *copy = strdup(parent);

                        if (!copy) {
                            free(error);
                            error = strdup("out of memory");
                            rc = -1;
                        } else {
                            free(ctx->external_index_parent);
                            ctx->external_index_parent = copy;
                        }
                    }
                    free(parent);
                    if (rc == 1) {
                        rc = 0;
                    }
                }
            }
        }
    }
    if (rc < 0) {
        inotify_close_fd(watch, ctx);
        inotify_release_state(ctx);
        if (error_out) {
            *error_out = error ? error : strdup("filesystem watcher failed");
        } else {
            free(error);
        }
        return -1;
    }
    return 0;
}

int pg_watch_backend_open(PgWatch *watch, char **error_out)
{
    InotifyBackend *ctx = calloc(1, sizeof(*ctx));
    char *error = NULL;

    if (!ctx) {
        if (error_out) {
            *error_out = strdup("out of memory");
        }
        return -1;
    }
    ctx->fd = -1;
    if (inotify_build(watch, ctx, &error) != 0) {
        inotify_release_state(ctx);
        free(ctx);
        if (error_out) {
            *error_out = error ? error
                               : strdup("filesystem notifications unavailable");
        } else {
            free(error);
        }
        return -1;
    }
    watch->backend = ctx;
    return 0;
}

void pg_watch_backend_destroy(PgWatch *watch)
{
    InotifyBackend *ctx = watch->backend;

    if (!ctx) {
        return;
    }
    inotify_close_fd(watch, ctx);
    inotify_release_state(ctx);
    free(ctx);
    watch->backend = NULL;
}

unsigned pg_watch_backend_drain(PgWatch *watch)
{
    InotifyBackend *ctx = watch->backend;
    unsigned mask = PG_WATCH_NONE;
    char buffer[PG_INOTIFY_BUFFER_BYTES];
    int full_rebuild = 0;
    int revalidate_needed = 0;
    int fatal = 0;

    if (!ctx || ctx->fd < 0) {
        return PG_WATCH_NONE;
    }
    while (!fatal && !full_rebuild) {
        ssize_t count;
        PendingDirList dirs;
        int dir_batch_overflow = 0;
        int buffer_fatal = 0;
        size_t offset = 0;

        do {
            count = read(ctx->fd, buffer, sizeof(buffer));
        } while (count < 0 && errno == EINTR);
        if (count < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }
            inotify_disable(
                watch, ctx,
                format_error("filesystem notification read failed: %s",
                             strerror(errno)));
            mask |= PG_WATCH_ALL;
            fatal = 1;
            break;
        }
        if (count == 0) {
            break;
        }
        memset(&dirs, 0, sizeof(dirs));
        while (offset + sizeof(struct inotify_event) <= (size_t)count) {
            struct inotify_event *event =
                (struct inotify_event *)(buffer + offset);
            int found;
            size_t index;
            const char *base;
            size_t base_len;
            size_t name_len;
            char full[PATH_MAX + 256];
            int is_dir;
            unsigned trigger;

            if (event->len >
                (size_t)count - offset - sizeof(struct inotify_event)) {
                break;
            }
            offset += sizeof(struct inotify_event) + event->len;

            if (event->mask & IN_Q_OVERFLOW) {
                mask |= PG_WATCH_ALL;
                full_rebuild = 1;
                continue;
            }
            found = inotify_find_wd(ctx, event->wd);
            if (found < 0) {
                continue;
            }
            index = (size_t)found;
            base = ctx->watches[index].path;
            base_len = ctx->watches[index].path_len;
            name_len = 0;
            if (event->len > 0) {
                name_len = strnlen(event->name, event->len);
            }
            if (name_len > 0) {
                int root = base_len == 1 && base[0] == '/';
                size_t needed = base_len + (root ? 0 : 1) + name_len + 1;

                if (needed > sizeof(full)) {
                    continue;
                }
                memcpy(full, base, base_len);
                if (root) {
                    memcpy(full + 1, event->name, name_len);
                    full[1 + name_len] = '\0';
                } else {
                    full[base_len] = '/';
                    memcpy(full + base_len + 1, event->name, name_len);
                    full[base_len + 1 + name_len] = '\0';
                }
            } else {
                if (base_len + 1 > sizeof(full)) {
                    continue;
                }
                memcpy(full, base, base_len + 1);
            }

            if (event->mask & IN_IGNORED) {
                inotify_remove_at(watch, ctx, index);
                continue;
            }
            trigger = pg_watch_rebuild_trigger_mask(&watch->paths, full);
            if (trigger != PG_WATCH_NONE) {
                if (trigger & PG_WATCH_WORKTREE) {
                    full_rebuild = 1;
                }
                if (trigger & PG_WATCH_INDEX) {
                    revalidate_needed = 1;
                }
                mask |= trigger;
                continue;
            }
            is_dir = (event->mask & IN_ISDIR) != 0;
            if (event->mask & (IN_DELETE_SELF | IN_MOVE_SELF)) {
                if (is_root_watch_path(watch, ctx, full)) {
                    inotify_disable(
                        watch, ctx,
                        strdup("repository moved; live refresh disabled"));
                    mask |= PG_WATCH_ALL;
                    fatal = 1;
                    buffer_fatal = 1;
                    break;
                }
                mask |= PG_WATCH_ALL;
                mask |= pg_watch_classify_path(&watch->paths, full);
                inotify_remove_subtree(watch, ctx, full);
                continue;
            }
            if (event->mask &
                (IN_MODIFY | IN_CLOSE_WRITE | IN_ATTRIB | IN_CREATE |
                 IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO)) {
                if (is_dir) {
                    int is_create =
                        (event->mask & (IN_CREATE | IN_MOVED_TO)) != 0;
                    int is_delete =
                        (event->mask & (IN_DELETE | IN_MOVED_FROM)) != 0;
                    int worktree_only =
                        pg_watch_path_within(full,
                                             watch->paths.worktree, NULL) &&
                        !path_in_git_dirs(watch, full);

                    if (worktree_only) {
                        if (!pending_dir_push(&dirs, full, is_create,
                                              is_delete)) {
                            dir_batch_overflow = 1;
                            full_rebuild = 1;
                            mask |= PG_WATCH_ALL;
                        }
                        continue;
                    }
                    mask |= pg_watch_classify_path(&watch->paths, full);
                    if (is_delete) {
                        inotify_remove_subtree(watch, ctx, full);
                    }
                    if (is_create) {
                        int skip_git = 0;

                        if (needs_recursive_watch(watch, full, &skip_git)) {
                            char *error = NULL;

                            if (inotify_add_tree(watch, ctx, full, skip_git,
                                                 0, &error) != 0) {
                                inotify_disable(watch, ctx, error);
                                mask |= PG_WATCH_ALL;
                                fatal = 1;
                                buffer_fatal = 1;
                                break;
                            }
                        }
                    }
                    continue;
                }
                mask |= pg_watch_classify_path(&watch->paths, full);
            }
        }
        if (buffer_fatal) {
            pending_dir_list_free(&dirs);
            break;
        }
        if (dirs.count > 0) {
            const char **rels = NULL;
            unsigned char *prune = NULL;

            if (!dir_batch_overflow) {
                size_t i;
                int all_rel = 1;

                rels = malloc(dirs.count * sizeof(*rels));
                prune = calloc(dirs.count, sizeof(*prune));
                if (!rels || !prune) {
                    dir_batch_overflow = 1;
                    full_rebuild = 1;
                    mask |= PG_WATCH_ALL;
                } else {
                    for (i = 0; i < dirs.count; i++) {
                        rels[i] = relative_to_worktree(
                            watch->paths.worktree, dirs.items[i].path);
                        if (!rels[i]) {
                            all_rel = 0;
                            break;
                        }
                    }
                    if (all_rel) {
                        if (!pg_watch_query_prunable_dirs(
                                watch->paths.worktree, rels, dirs.count,
                                prune)) {
                            memset(prune, 0, dirs.count);
                        }
                    } else {
                        memset(prune, 0, dirs.count);
                    }
                }
            }
            free(rels);
            if (prune) {
                size_t i;

                for (i = 0; i < dirs.count && !fatal; i++) {
                    if (prune[i]) {
                        if (dirs.items[i].is_delete) {
                            pruned_remove_under(ctx, dirs.items[i].path);
                            inotify_remove_subtree(watch, ctx,
                                                   dirs.items[i].path);
                        }
                        if (dirs.items[i].is_create) {
                            char *error = NULL;

                            if (pruned_add(ctx, dirs.items[i].path,
                                           &error) != 0) {
                                inotify_disable(watch, ctx, error);
                                mask |= PG_WATCH_ALL;
                                fatal = 1;
                                break;
                            }
                        }
                        continue;
                    }
                    mask |= pg_watch_classify_path(&watch->paths,
                                                   dirs.items[i].path);
                    if (dirs.items[i].is_delete) {
                        pruned_remove_under(ctx, dirs.items[i].path);
                        inotify_remove_subtree(watch, ctx,
                                               dirs.items[i].path);
                    }
                    if (dirs.items[i].is_create) {
                        char *error = NULL;

                        if (inotify_add_worktree_subtree(
                                watch, ctx, dirs.items[i].path,
                                &error) != 0) {
                            inotify_disable(watch, ctx, error);
                            mask |= PG_WATCH_ALL;
                            fatal = 1;
                            break;
                        }
                    }
                }
                free(prune);
            }
            pending_dir_list_free(&dirs);
        }
        if (fatal) {
            break;
        }
        if (full_rebuild) {
            break;
        }
    }
    if (!fatal && full_rebuild && watch->fd >= 0) {
        char *error = NULL;

        inotify_close_fd(watch, ctx);
        inotify_clear_watches(ctx);
        inotify_free_pruned(ctx);
        if (inotify_build(watch, ctx, &error) != 0) {
            inotify_disable(watch, ctx, error);
        }
        /* Queued events may have been discarded while closing/rebuilding. */
        mask |= PG_WATCH_ALL;
    }
    if (!fatal && !full_rebuild && revalidate_needed && watch->fd >= 0) {
        char *error = NULL;

        if (inotify_revalidate_pruned(watch, ctx, &error) != 0) {
            inotify_disable(watch, ctx, error);
            mask |= PG_WATCH_ALL;
        }
    }
    return mask;
}
