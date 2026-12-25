#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include "watch_internal.h"

#include <dirent.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "git_process.h"

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

void pg_watch_set_error(PgWatch *watch, const char *message)
{
    if (!watch) {
        return;
    }
    free(watch->last_error);
    watch->last_error = message ? strdup(message) : NULL;
}

static char *dup_printf_watch(const char *format, ...)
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

/* ------------------------------------------------------------------ */
/* Path helpers                                                        */
/* ------------------------------------------------------------------ */

int pg_watch_path_within(const char *path, const char *root,
                         const char **suffix_out)
{
    size_t root_len;
    size_t path_len;

    if (!path || !root || root[0] != '/' || path[0] != '/') {
        return 0;
    }
    root_len = strlen(root);
    while (root_len > 1 && root[root_len - 1] == '/') {
        root_len--;
    }
    path_len = strlen(path);
    while (path_len > 1 && path[path_len - 1] == '/') {
        path_len--;
    }
    if (root_len == 1) {
        if (suffix_out) {
            *suffix_out = path + 1;
        }
        return 1;
    }
    if (path_len < root_len || memcmp(path, root, root_len) != 0) {
        return 0;
    }
    if (path_len == root_len) {
        if (suffix_out) {
            *suffix_out = path + path_len;
        }
        return 1;
    }
    if (path[root_len] != '/') {
        return 0;
    }
    if (suffix_out) {
        *suffix_out = path + root_len;
    }
    return 1;
}

static size_t effective_length(const char *path)
{
    size_t length = strlen(path);

    while (length > 1 && path[length - 1] == '/') {
        length--;
    }
    return length;
}

static int basename_is_lock(const char *path, size_t path_len)
{
    size_t i = path_len;

    while (i > 0 && path[i - 1] != '/') {
        i--;
    }
    {
        const char *name = path + i;
        size_t name_len = path_len - i;

        return name_len > 5 &&
               memcmp(name + name_len - 5, ".lock", 5) == 0;
    }
}

static unsigned classify_git_metadata(const char *suffix)
{
    if (suffix[0] == '\0') {
        /* Notification for the git directory itself is ambiguous. */
        return PG_WATCH_METADATA;
    }
    if (strcmp(suffix, "/objects") == 0 ||
        strncmp(suffix, "/objects/", 9) == 0) {
        return PG_WATCH_NONE;
    }
    if (strcmp(suffix, "/HEAD") == 0 ||
        strcmp(suffix, "/logs/HEAD") == 0) {
        return PG_WATCH_HEAD;
    }
    if (strcmp(suffix, "/packed-refs") == 0 ||
        strcmp(suffix, "/refs") == 0 ||
        strncmp(suffix, "/refs/", 6) == 0 ||
        strcmp(suffix, "/logs") == 0 ||
        strncmp(suffix, "/logs/", 6) == 0) {
        return PG_WATCH_REFS;
    }
    /* Other files in the git directory (config, COMMIT_EDITMSG, hooks,
     * unrelated names such as refs2/) do not invalidate the displayed
     * views. */
    return PG_WATCH_NONE;
}

unsigned pg_watch_classify_path(const PgWatchPaths *paths, const char *path)
{
    const char *suffix = NULL;
    size_t path_len;
    size_t raw_len;
    char normalized[PATH_MAX];
    int is_lock;

    if (!paths || !path || path[0] != '/') {
        return PG_WATCH_NONE;
    }
    raw_len = strlen(path);
    path_len = effective_length(path);
    if (path_len != raw_len) {
        if (path_len >= sizeof(normalized)) {
            return PG_WATCH_NONE;
        }
        memcpy(normalized, path, path_len);
        normalized[path_len] = '\0';
        path = normalized;
    }
    is_lock = basename_is_lock(path, path_len);
    if (paths->index && paths->index[0] == '/') {
        size_t index_len = effective_length(paths->index);

        if (path_len == index_len &&
            memcmp(path, paths->index, index_len) == 0) {
            return PG_WATCH_INDEX;
        }
    }
    if (pg_watch_path_within(path, paths->git_dir, &suffix)) {
        return is_lock ? PG_WATCH_NONE : classify_git_metadata(suffix);
    }
    if (pg_watch_path_within(path, paths->common_dir, &suffix)) {
        return is_lock ? PG_WATCH_NONE : classify_git_metadata(suffix);
    }
    if (pg_watch_path_within(path, paths->worktree, NULL)) {
        return PG_WATCH_WORKTREE;
    }
    return PG_WATCH_NONE;
}

unsigned pg_watch_classify_event_path(const PgWatchPaths *paths,
                                      const char *path)
{
    char resolved[PATH_MAX];

    if (pg_watch_resolve_event_path(path, resolved, sizeof(resolved))) {
        return pg_watch_classify_path(paths, resolved);
    }
    return pg_watch_classify_path(paths, path);
}

int pg_watch_resolve_event_path(const char *path, char *out, size_t out_size)
{
    char trimmed[PATH_MAX];
    char parent[PATH_MAX];
    char resolved_parent[PATH_MAX];
    const char *slash;
    size_t length;
    size_t parent_len;

    if (!path || path[0] == '\0' || out_size < PATH_MAX) {
        return 0;
    }
    length = strlen(path);
    while (length > 1 && path[length - 1] == '/') {
        length--;
    }
    if (length == 0 || length >= sizeof(trimmed)) {
        return 0;
    }
    memcpy(trimmed, path, length);
    trimmed[length] = '\0';
    if (realpath(trimmed, out)) {
        return 1;
    }
    slash = strrchr(trimmed, '/');
    if (!slash || slash == trimmed) {
        return 0;
    }
    parent_len = (size_t)(slash - trimmed);
    if (parent_len >= sizeof(parent)) {
        return 0;
    }
    memcpy(parent, trimmed, parent_len);
    parent[parent_len] = '\0';
    if (!realpath(parent, resolved_parent)) {
        return 0;
    }
    if (snprintf(out, out_size, "%s/%s",
                 strcmp(resolved_parent, "/") == 0 ? "" : resolved_parent,
                 slash + 1) >= (int)out_size) {
        return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* Git ignore/tracked oracle and directory scan                        */
/* ------------------------------------------------------------------ */

static char *join_child_path(const char *dir, const char *name)
{
    size_t dir_len = strlen(dir);
    size_t name_len = strlen(name);
    int root = dir_len == 1 && dir[0] == '/';
    size_t length = dir_len + (root ? 0 : 1) + name_len + 1;
    char *result = malloc(length);

    if (!result) {
        return NULL;
    }
    memcpy(result, dir, dir_len);
    if (!root) {
        result[dir_len] = '/';
        memcpy(result + dir_len + 1, name, name_len + 1);
    } else {
        memcpy(result + 1, name, name_len + 1);
    }
    return result;
}

static const char *relative_under(const char *worktree, const char *path)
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

static int path_in_dirs(const char *path, const char *git_dir,
                        const char *common_dir)
{
    return pg_watch_path_within(path, git_dir, NULL) ||
           pg_watch_path_within(path, common_dir, NULL);
}

/* Batch check-ignore for relative directory paths. Sets ignored_out[i].
 * Returns 1 on success, 0 on Git failure/OOM. */
static int query_ignored_dirs(const char *worktree,
                              const char *const *rel_paths, size_t count,
                              unsigned char *ignored_out)
{
    size_t index = 0;

    if (count == 0) {
        return 1;
    }
    memset(ignored_out, 0, count);
    while (index < count) {
        size_t chunk_start = index;
        size_t chunk_bytes = 0;
        char *input;
        size_t cursor = 0;
        char *argv[] = {"git", "--no-pager", "-C", (char *)worktree,
                        "check-ignore", "--no-index", "-z", "--stdin", NULL};
        PgGitResult result;
        int status;
        size_t i;
        size_t out_pos = 0;

        while (index < count) {
            size_t len = strlen(rel_paths[index]);

            if (index > chunk_start &&
                (chunk_bytes + len + 1 > 65536 ||
                 index - chunk_start >= 1024)) {
                break;
            }
            if (len + 1 > 65536) {
                return 0;
            }
            chunk_bytes += len + 1;
            index++;
        }
        input = malloc(chunk_bytes);
        if (!input) {
            return 0;
        }
        for (i = chunk_start; i < index; i++) {
            size_t len = strlen(rel_paths[i]);

            memcpy(input + cursor, rel_paths[i], len);
            cursor += len;
            input[cursor++] = '\0';
        }
        status = pg_git_run_with_input(argv, input, cursor, chunk_bytes + 1,
                                       4096, &result);
        free(input);
        if (status != PG_GIT_OK || !result.exit_code_valid ||
            (result.exit_code != 0 && result.exit_code != 1) ||
            result.signal_number) {
            pg_git_result_free(&result);
            return 0;
        }
        if (result.exit_code == 0 && result.output && result.output_len > 0) {
            while (out_pos < result.output_len) {
                const char *token = result.output + out_pos;
                size_t token_len = 0;

                while (out_pos + token_len < result.output_len &&
                       token[token_len] != '\0') {
                    token_len++;
                }
                for (i = chunk_start; i < index; i++) {
                    size_t len = strlen(rel_paths[i]);

                    if (len == token_len &&
                        memcmp(rel_paths[i], token, len) == 0) {
                        ignored_out[i] = 1;
                        break;
                    }
                }
                out_pos += token_len + 1;
            }
        }
        pg_git_result_free(&result);
    }
    return 1;
}

#define PG_WATCH_LS_FILES_MAX_PATHS 64u
#define PG_WATCH_LS_FILES_MAX_ARG_BYTES 32768u
#define PG_WATCH_LS_FILES_MAX_OUTPUT (64u * 1024u)

/* Returns 1 when Git reports any tracked index entries under the paths.
 * Batches at most 64 literal pathspecs per spawn; on output-cap failure the
 * whole batch is conservatively treated as containing tracked entries. */
static int query_tracked_dirs(const char *worktree,
                              const char *const *rel_paths, size_t count,
                              unsigned char *tracked_out)
{
    size_t start = 0;

    if (count == 0) {
        return 1;
    }
    memset(tracked_out, 0, count);
    while (start < count) {
        size_t end = start;
        size_t arg_bytes = 0;
        size_t chunk;
        size_t i;
        char **argv;
        PgGitResult result;
        int status;

        while (end < count) {
            size_t len = strlen(":(literal)") + strlen(rel_paths[end]) + 1;

            if (end > start &&
                (end - start >= PG_WATCH_LS_FILES_MAX_PATHS ||
                 arg_bytes + len > PG_WATCH_LS_FILES_MAX_ARG_BYTES)) {
                break;
            }
            arg_bytes += len;
            end++;
        }
        chunk = end - start;
        argv = calloc(chunk + 8, sizeof(*argv));
        if (!argv) {
            return 0;
        }
        argv[0] = "git";
        argv[1] = "--no-pager";
        argv[2] = "-C";
        argv[3] = (char *)worktree;
        argv[4] = "ls-files";
        argv[5] = "-z";
        argv[6] = "--";
        for (i = 0; i < chunk; i++) {
            size_t rel_len = strlen(rel_paths[start + i]);
            size_t needed = strlen(":(literal)") + rel_len + 1;
            char *spec = malloc(needed);

            if (!spec) {
                size_t j;

                for (j = 0; j < i; j++) {
                    free(argv[7 + j]);
                }
                free(argv);
                return 0;
            }
            snprintf(spec, needed, ":(literal)%s", rel_paths[start + i]);
            argv[7 + i] = spec;
        }
        argv[7 + chunk] = NULL;
        status = pg_git_run(argv, PG_WATCH_LS_FILES_MAX_OUTPUT, 4096, &result);
        for (i = 0; i < chunk; i++) {
            free(argv[7 + i]);
        }
        free(argv);
        if (status == PG_GIT_OUTPUT_TOO_LARGE) {
            /* Cannot attribute the bounded output safely: veto pruning for
             * every directory in this batch. */
            for (i = 0; i < chunk; i++) {
                tracked_out[start + i] = 1;
            }
            pg_git_result_free(&result);
            start = end;
            continue;
        }
        if (status != PG_GIT_OK || !result.exit_code_valid ||
            result.exit_code != 0 || result.signal_number) {
            pg_git_result_free(&result);
            memset(tracked_out, 0, count);
            return 0;
        }
        if (result.output && result.output_len > 0) {
            size_t pos = 0;

            while (pos < result.output_len) {
                const char *token = result.output + pos;
                size_t token_len = 0;

                while (pos + token_len < result.output_len &&
                       token[token_len] != '\0') {
                    token_len++;
                }
                for (i = 0; i < chunk; i++) {
                    const char *rel = rel_paths[start + i];
                    size_t rel_len = strlen(rel);

                    if (token_len >= rel_len &&
                        memcmp(token, rel, rel_len) == 0 &&
                        (token_len == rel_len || token[rel_len] == '/')) {
                        tracked_out[start + i] = 1;
                    }
                }
                pos += token_len + 1;
            }
        }
        pg_git_result_free(&result);
        start = end;
    }
    return 1;
}

int pg_watch_query_prunable_dirs(const char *worktree,
                                 const char *const *rel_paths, size_t count,
                                 unsigned char *prune_out)
{
    unsigned char *ignored;
    size_t ignored_count = 0;
    const char **ignored_rels;
    unsigned char *tracked;
    size_t i;
    size_t j;

    if (count == 0) {
        return 1;
    }
    memset(prune_out, 0, count);
    ignored = malloc(count);
    if (!ignored) {
        return 0;
    }
    if (!query_ignored_dirs(worktree, rel_paths, count, ignored)) {
        free(ignored);
        memset(prune_out, 0, count);
        return 0;
    }
    for (i = 0; i < count; i++) {
        if (ignored[i]) {
            ignored_count++;
        }
    }
    if (ignored_count == 0) {
        free(ignored);
        return 1;
    }
    ignored_rels = malloc(ignored_count * sizeof(*ignored_rels));
    tracked = calloc(ignored_count, sizeof(*tracked));
    if (!ignored_rels || !tracked) {
        free(ignored);
        free(ignored_rels);
        free(tracked);
        return 0;
    }
    j = 0;
    for (i = 0; i < count; i++) {
        if (ignored[i]) {
            ignored_rels[j++] = rel_paths[i];
        }
    }
    if (!query_tracked_dirs(worktree, ignored_rels, ignored_count, tracked)) {
        free(ignored);
        free(ignored_rels);
        free(tracked);
        memset(prune_out, 0, count);
        return 0;
    }
    j = 0;
    for (i = 0; i < count; i++) {
        if (ignored[i]) {
            prune_out[i] =
                (unsigned char)pg_watch_dir_is_prunable(1, tracked[j++]);
        }
    }
    free(ignored);
    free(ignored_rels);
    free(tracked);
    return 1;
}

int pg_watch_query_tracked_abs(const char *worktree,
                               char *const *abs_paths, size_t count,
                               unsigned char *tracked_out)
{
    const char **rels;
    size_t i;
    int ok;

    if (count == 0) {
        return 1;
    }
    memset(tracked_out, 0, count);
    rels = malloc(count * sizeof(*rels));
    if (!rels) {
        return 0;
    }
    for (i = 0; i < count; i++) {
        const char *rel = relative_under(worktree, abs_paths[i]);

        if (!rel) {
            free(rels);
            return 0;
        }
        rels[i] = rel;
    }
    ok = query_tracked_dirs(worktree, rels, count, tracked_out);
    free(rels);
    if (!ok) {
        memset(tracked_out, 0, count);
    }
    return ok;
}

int pg_watch_prune_dir_query(const char *worktree, const char *rel_path)
{
    unsigned char prunable = 0;
    const char *paths[1];

    if (!worktree || !rel_path || rel_path[0] == '\0') {
        return -1;
    }
    paths[0] = rel_path;
    if (!pg_watch_query_prunable_dirs(worktree, paths, 1, &prunable)) {
        return -1;
    }
    return prunable ? 1 : 0;
}

typedef struct {
    char **items;
    size_t count;
    size_t cap;
    size_t bytes;
} PathVec;

static void pathvec_free(PathVec *vec)
{
    size_t i;

    for (i = 0; i < vec->count; i++) {
        free(vec->items[i]);
    }
    free(vec->items);
    memset(vec, 0, sizeof(*vec));
}

static int pathvec_push_owned(PathVec *vec, char *path)
{
    size_t length = strlen(path) + 1;

    if (vec->count == vec->cap) {
        size_t new_cap = vec->cap ? vec->cap * 2 : 32;
        char **fresh = realloc(vec->items, new_cap * sizeof(*fresh));

        if (!fresh) {
            return 0;
        }
        vec->items = fresh;
        vec->cap = new_cap;
    }
    vec->items[vec->count++] = path;
    vec->bytes += length;
    return 1;
}

void pg_watch_free_prefixes(char **paths, size_t count)
{
    size_t i;

    for (i = 0; i < count; i++) {
        free(paths[i]);
    }
    free(paths);
}

static int prefix_compare(const void *left, const void *right)
{
    const char *const *a = left;
    const char *const *b = right;

    return strcmp(*a, *b);
}

int pg_watch_scan_pruned_dirs(const char *worktree, const char *git_dir,
                              const char *common_dir, const char *root_abs,
                              char ***paths_out, size_t *count_out,
                              size_t *bytes_out)
{
    PathVec frontier;
    PathVec next;
    PathVec pruned;
    size_t visited = 0;
    int disabled = 0;
    char *root_copy;

    if (paths_out) {
        *paths_out = NULL;
    }
    if (count_out) {
        *count_out = 0;
    }
    if (bytes_out) {
        *bytes_out = 0;
    }
    if (!worktree || !git_dir || !common_dir || !root_abs) {
        return 1;
    }
    memset(&frontier, 0, sizeof(frontier));
    memset(&next, 0, sizeof(next));
    memset(&pruned, 0, sizeof(pruned));
    root_copy = strdup(root_abs);
    if (!root_copy || !pathvec_push_owned(&frontier, root_copy)) {
        free(root_copy);
        return 1;
    }

    while (frontier.count > 0 && !disabled) {
        size_t i;

        /* Expand the current level into candidate child directories. */
        for (i = 0; i < frontier.count && !disabled; i++) {
            const char *dir = frontier.items[i];
            DIR *handle;

            visited++;
            if (visited > PG_WATCH_MAX_SCAN_DIRS) {
                disabled = 1;
                break;
            }
            handle = opendir(dir);
            if (!handle) {
                continue;
            }
            for (;;) {
                struct dirent *entry = readdir(handle);
                char *child;
                struct stat info;
                size_t child_len;

                if (!entry) {
                    break;
                }
                if (strcmp(entry->d_name, ".") == 0 ||
                    strcmp(entry->d_name, "..") == 0) {
                    continue;
                }
                child = join_child_path(dir, entry->d_name);
                if (!child) {
                    disabled = 1;
                    break;
                }
                if (lstat(child, &info) != 0 || !S_ISDIR(info.st_mode)) {
                    free(child);
                    continue;
                }
                if (path_in_dirs(child, git_dir, common_dir)) {
                    free(child);
                    continue;
                }
                child_len = strlen(child) + 1;
                if (frontier.bytes + next.bytes + pruned.bytes + child_len >
                    PG_WATCH_MAX_SCAN_BYTES) {
                    free(child);
                    disabled = 1;
                    break;
                }
                if (!pathvec_push_owned(&next, child)) {
                    free(child);
                    disabled = 1;
                    break;
                }
            }
            closedir(handle);
        }
        pathvec_free(&frontier);

        if (next.count > 0 && !disabled) {
            char **rel_paths;
            unsigned char *prune_flags;
            size_t j;

            rel_paths = malloc(next.count * sizeof(*rel_paths));
            prune_flags = calloc(next.count, sizeof(*prune_flags));
            if (!rel_paths || !prune_flags) {
                free(rel_paths);
                free(prune_flags);
                disabled = 1;
                break;
            }
            for (j = 0; j < next.count; j++) {
                const char *rel = relative_under(worktree, next.items[j]);

                if (!rel) {
                    disabled = 1;
                    break;
                }
                rel_paths[j] = (char *)rel;
            }
            if (!disabled &&
                !pg_watch_query_prunable_dirs(
                    worktree, (const char *const *)rel_paths, next.count,
                    prune_flags)) {
                disabled = 1;
            }
            free(rel_paths);
            if (!disabled) {
                for (j = 0; j < next.count; j++) {
                    char *item = next.items[j];
                    size_t len = strlen(item) + 1;

                    next.items[j] = NULL;
                    if (next.bytes >= len) {
                        next.bytes -= len;
                    }
                    if (prune_flags[j]) {
                        if (pruned.count >= PG_WATCH_MAX_PRUNED_DIRS ||
                            pruned.bytes > PG_WATCH_MAX_PRUNED_BYTES - len) {
                            free(item);
                            disabled = 1;
                            break;
                        }
                        if (!pathvec_push_owned(&pruned, item)) {
                            free(item);
                            disabled = 1;
                            break;
                        }
                    } else {
                        if (!pathvec_push_owned(&frontier, item)) {
                            free(item);
                            disabled = 1;
                            break;
                        }
                    }
                }
            }
            free(prune_flags);
        }
        {
            size_t j;

            for (j = 0; j < next.count; j++) {
                free(next.items[j]);
            }
            next.count = 0;
            next.bytes = 0;
        }
    }
    pathvec_free(&frontier);
    pathvec_free(&next);
    if (disabled) {
        pathvec_free(&pruned);
        return 1;
    }
    if (pruned.count > 1) {
        qsort(pruned.items, pruned.count, sizeof(*pruned.items),
              prefix_compare);
    }
    if (paths_out) {
        *paths_out = pruned.items;
    } else {
        pg_watch_free_prefixes(pruned.items, pruned.count);
        pruned.items = NULL;
    }
    if (count_out) {
        *count_out = pruned.count;
    }
    if (bytes_out) {
        *bytes_out = pruned.bytes;
    }
    if (!paths_out) {
        return 0;
    }
    return 0;
}

static char *canonicalize_root(const char *path)
{
    char *resolved;
    char *slash;
    char *result;
    char parent[PATH_MAX];
    size_t parent_len;

    if (!path || path[0] == '\0') {
        return NULL;
    }
    resolved = realpath(path, NULL);
    if (resolved) {
        size_t length = strlen(resolved);

        while (length > 1 && resolved[length - 1] == '/') {
            resolved[--length] = '\0';
        }
        return resolved;
    }
    /* Missing leaf (for example an unborn repository's index): resolve
     * its parent and reattach the basename. */
    if (path[0] != '/') {
        return strdup(path);
    }
    slash = strrchr(path, '/');
    if (!slash || slash == path) {
        return strdup(path);
    }
    parent_len = (size_t)(slash - path);
    if (parent_len >= sizeof(parent)) {
        return strdup(path);
    }
    memcpy(parent, path, parent_len);
    parent[parent_len] = '\0';
    resolved = realpath(parent, NULL);
    if (!resolved) {
        return strdup(path);
    }
    if (strcmp(resolved, "/") == 0) {
        result = dup_printf_watch("/%s", slash + 1);
    } else {
        result = dup_printf_watch("%s/%s", resolved, slash + 1);
    }
    free(resolved);
    return result;
}

/* ------------------------------------------------------------------ */
/* Repository discovery                                                */
/* ------------------------------------------------------------------ */

static char *run_rev_parse(const char *const *args, size_t arg_count,
                           char **error_out)
{
    char *argv[8];
    PgGitResult result;
    int status;
    size_t i;
    char *output = NULL;

    if (arg_count > 4) {
        if (error_out) {
            *error_out = strdup("too many rev-parse arguments");
        }
        return NULL;
    }
    argv[0] = "git";
    argv[1] = "--no-pager";
    argv[2] = "rev-parse";
    for (i = 0; i < arg_count; i++) {
        argv[3 + i] = (char *)args[i];
    }
    argv[3 + arg_count] = NULL;

    status = pg_git_run(argv, 4096, 4096, &result);
    if (status != PG_GIT_OK || !result.exit_code_valid ||
        result.exit_code != 0 || result.signal_number) {
        if (error_out) {
            char *line = NULL;

            if (status == PG_GIT_SPAWN_FAILED ||
                status == PG_GIT_OUT_OF_MEMORY ||
                status == PG_GIT_OUTPUT_TOO_LARGE) {
                *error_out = strdup(status == PG_GIT_SPAWN_FAILED
                                        ? "could not run git (is git installed?)"
                                        : "could not query repository paths");
            } else {
                if (result.error_output && result.error_len > 0) {
                    line = (char *)result.error_output;
                }
                if (line) {
                    size_t length = strcspn(line, "\r\n");
                    char saved = line[length];
                    line[length] = '\0';
                    *error_out = dup_printf_watch("cannot locate repository: %s",
                                                  line);
                    line[length] = saved;
                } else {
                    *error_out = strdup("cannot locate repository");
                }
            }
        }
        pg_git_result_free(&result);
        return NULL;
    }
    output = strdup(result.output ? result.output : "");
    pg_git_result_free(&result);
    if (!output) {
        if (error_out) {
            *error_out = strdup("out of memory");
        }
        return NULL;
    }
    {
        size_t length = strlen(output);
        size_t original = length;

        while (length > 0 &&
               (output[length - 1] == '\n' || output[length - 1] == '\r')) {
            output[--length] = '\0';
        }
        if (length == 0 && original != 0) {
            free(output);
            if (error_out) {
                *error_out = strdup("cannot locate repository");
            }
            return NULL;
        }
    }
    return output;
}

static int discover_paths(PgWatch *watch)
{
    static const char *const toplevel[] = {"--show-toplevel"};
    static const char *const gitdir[] = {"--absolute-git-dir"};
    static const char *const commondir[] = {"--path-format=absolute",
                                            "--git-common-dir"};
    static const char *const indexpath[] = {"--path-format=absolute",
                                            "--git-path", "index"};
    char *error = NULL;
    char *raw_worktree;
    char *raw_gitdir;
    char *raw_commondir;
    char *raw_index;
    char *worktree;
    char *git_dir;
    char *common_dir;
    char *index;

    raw_worktree = run_rev_parse(toplevel, 1, &error);
    if (!raw_worktree) {
        goto fail;
    }
    raw_gitdir = run_rev_parse(gitdir, 1, &error);
    if (!raw_gitdir) {
        free(raw_worktree);
        goto fail;
    }
    raw_commondir = run_rev_parse(commondir, 2, &error);
    if (!raw_commondir) {
        free(raw_worktree);
        free(raw_gitdir);
        goto fail;
    }
    raw_index = run_rev_parse(indexpath, 3, &error);
    if (!raw_index) {
        free(raw_worktree);
        free(raw_gitdir);
        free(raw_commondir);
        goto fail;
    }
    worktree = canonicalize_root(raw_worktree);
    git_dir = canonicalize_root(raw_gitdir);
    common_dir = canonicalize_root(raw_commondir);
    index = canonicalize_root(raw_index);
    free(raw_worktree);
    free(raw_gitdir);
    free(raw_commondir);
    free(raw_index);
    if (!worktree || !git_dir || !common_dir || !index) {
        free(worktree);
        free(git_dir);
        free(common_dir);
        free(index);
        pg_watch_set_error(watch, "out of memory");
        return 0;
    }
    watch->paths.worktree = worktree;
    watch->paths.git_dir = git_dir;
    watch->paths.common_dir = common_dir;
    watch->paths.index = index;
    return 1;

fail:
    pg_watch_set_error(watch,
                       error ? error : "cannot locate repository paths");
    free(error);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Coalescer                                                           */
/* ------------------------------------------------------------------ */

void pg_watch_coalescer_init(PgWatchCoalescer *coalescer)
{
    memset(coalescer, 0, sizeof(*coalescer));
}

void pg_watch_coalescer_offer(PgWatchCoalescer *coalescer, unsigned mask,
                              long long now_ms)
{
    if (!coalescer || mask == PG_WATCH_NONE) {
        return;
    }
    if (!coalescer->pending) {
        coalescer->pending = 1;
        coalescer->mask = mask;
    } else {
        coalescer->mask |= mask;
    }
    coalescer->last_ms = now_ms;
}

int pg_watch_coalescer_timeout_ms(const PgWatchCoalescer *coalescer,
                                  long long now_ms)
{
    long long remaining;

    if (!coalescer || !coalescer->pending) {
        return -1;
    }
    remaining = coalescer->last_ms + PG_WATCH_DEBOUNCE_MS - now_ms;
    if (remaining < 0) {
        remaining = 0;
    }
    if (remaining > PG_WATCH_DEBOUNCE_MS) {
        remaining = PG_WATCH_DEBOUNCE_MS;
    }
    return (int)remaining;
}

unsigned pg_watch_coalescer_take(PgWatchCoalescer *coalescer,
                                 long long now_ms)
{
    unsigned mask;

    if (!coalescer || !coalescer->pending ||
        now_ms < coalescer->last_ms + PG_WATCH_DEBOUNCE_MS) {
        return PG_WATCH_NONE;
    }
    mask = coalescer->mask;
    coalescer->mask = PG_WATCH_NONE;
    coalescer->last_ms = 0;
    coalescer->pending = 0;
    return mask;
}

/* ------------------------------------------------------------------ */
/* Pure pruning / trigger decisions                                    */
/* ------------------------------------------------------------------ */

int pg_watch_dir_is_prunable(int ignored, int has_tracked)
{
    return ignored && !has_tracked;
}

int pg_watch_path_matches_prefix(const char *path, const char *prefix)
{
    return pg_watch_path_within(path, prefix, NULL);
}

static int slice_equals_prefix(const char *path, size_t len,
                               const char *prefix)
{
    size_t prefix_len = effective_length(prefix);

    return prefix_len == len && memcmp(prefix, path, len) == 0;
}

/* Exact ancestor check at component boundaries. Unlike a single binary search
 * for the lexicographic predecessor, neighboring prefixes such as
 * "/repo/out-old" can sort between "/repo/out" and "/repo/out/x" because
 * '-' sorts before '/'. Walk the path's component boundaries instead and
 * look each ancestor up exactly. */
int pg_watch_path_in_prefixes(const char *const *sorted_prefixes,
                              size_t count, const char *path)
{
    size_t cut;

    if (!sorted_prefixes || count == 0 || !path || path[0] != '/') {
        return 0;
    }
    cut = effective_length(path);
    while (cut > 0) {
        size_t low = 0;
        size_t high = count;

        while (low < high) {
            size_t middle = low + (high - low) / 2;
            const char *prefix = sorted_prefixes[middle];
            size_t prefix_len = effective_length(prefix);
            size_t common = cut < prefix_len ? cut : prefix_len;
            int cmp = memcmp(path, prefix, common);

            if (cmp == 0) {
                cmp = cut < prefix_len ? -1 : (cut > prefix_len ? 1 : 0);
            }
            if (cmp == 0) {
                if (slice_equals_prefix(path, cut, prefix)) {
                    return 1;
                }
                break;
            }
            if (cmp < 0) {
                high = middle;
            } else {
                low = middle + 1;
            }
        }
        if (cut == 1) {
            break;
        }
        {
            size_t slash = cut;

            while (slash > 0 && path[slash - 1] != '/') {
                slash--;
            }
            cut = slash <= 1 ? 1 : slash - 1;
        }
    }
    return 0;
}

static int basename_is_gitignore(const char *path)
{
    const char *slash = strrchr(path, '/');
    const char *name = slash ? slash + 1 : path;

    return strcmp(name, ".gitignore") == 0;
}

static int path_equals_joined(const char *path, const char *root,
                              const char *suffix)
{
    size_t root_len;
    size_t path_len;

    if (!root || !path) {
        return 0;
    }
    root_len = effective_length(root);
    if (root_len == 1 && root[0] == '/') {
        root_len = 0;
    }
    path_len = effective_length(path);
    if (path_len != root_len + strlen(suffix)) {
        return 0;
    }
    if (root_len > 0 && memcmp(path, root, root_len) != 0) {
        return 0;
    }
    return memcmp(path + root_len, suffix, strlen(suffix)) == 0;
}

unsigned pg_watch_rebuild_trigger_mask(const PgWatchPaths *paths,
                                       const char *path)
{
    size_t path_len;
    size_t raw_len;
    char normalized[PATH_MAX];

    if (!paths || !path || path[0] != '/') {
        return PG_WATCH_NONE;
    }
    raw_len = strlen(path);
    path_len = effective_length(path);
    if (path_len != raw_len) {
        if (path_len >= sizeof(normalized)) {
            return PG_WATCH_NONE;
        }
        memcpy(normalized, path, path_len);
        normalized[path_len] = '\0';
        path = normalized;
    }
    if (paths->index && paths->index[0] == '/') {
        size_t index_len = effective_length(paths->index);

        if (path_len == index_len &&
            memcmp(path, paths->index, index_len) == 0) {
            return PG_WATCH_INDEX;
        }
    }
    if (path_equals_joined(path, paths->git_dir, "/info/exclude") ||
        path_equals_joined(path, paths->common_dir, "/info/exclude")) {
        return PG_WATCH_WORKTREE;
    }
    if (pg_watch_path_within(path, paths->worktree, NULL) &&
        !pg_watch_path_within(path, paths->git_dir, NULL) &&
        !pg_watch_path_within(path, paths->common_dir, NULL) &&
        basename_is_gitignore(path)) {
        return PG_WATCH_WORKTREE;
    }
    return PG_WATCH_NONE;
}

/* ------------------------------------------------------------------ */
/* View mapping                                                        */
/* ------------------------------------------------------------------ */

unsigned pg_watch_refresh_mask(PgWatchTarget target, PgDiffMode diff_mode,
                               size_t diff_revision_count)
{
    switch (target) {
    case PG_WATCH_TARGET_LOG:
        return PG_WATCH_HEAD | PG_WATCH_REFS;
    case PG_WATCH_TARGET_STATUS:
        return PG_WATCH_ALL;
    case PG_WATCH_TARGET_DIFF:
        switch (diff_mode) {
        case PG_DIFF_UNSTAGED:
            return PG_WATCH_WORKTREE | PG_WATCH_INDEX;
        case PG_DIFF_STAGED:
            return PG_WATCH_INDEX | PG_WATCH_HEAD | PG_WATCH_REFS;
        case PG_DIFF_REVISIONS:
            /* One endpoint is compared against the working tree; two
             * endpoints compare stored trees only. */
            return PG_WATCH_HEAD | PG_WATCH_REFS |
                   (diff_revision_count <= 1 ? PG_WATCH_WORKTREE
                                            : PG_WATCH_NONE);
        case PG_DIFF_STAGED_REVISION:
            return PG_WATCH_INDEX | PG_WATCH_HEAD | PG_WATCH_REFS;
        case PG_DIFF_PREVIEW:
            return PG_WATCH_WORKTREE;
        case PG_DIFF_COMMIT:
            return PG_WATCH_NONE;
        }
        return PG_WATCH_NONE;
    case PG_WATCH_TARGET_INSPECTOR:
        return PG_WATCH_NONE;
    }
    return PG_WATCH_NONE;
}

/* ------------------------------------------------------------------ */
/* Public lifecycle                                                    */
/* ------------------------------------------------------------------ */

PgWatch *pg_watch_open(void)
{
    PgWatch *watch = calloc(1, sizeof(*watch));
    const char *forced;
    char *error = NULL;

    if (!watch) {
        return NULL;
    }
    watch->fd = -1;
    /* Test-only injection: forces the graceful manual-refresh fallback. */
    forced = getenv("PRETTYGIT_TEST_WATCH_UNAVAILABLE");
    if (forced && strcmp(forced, "1") == 0) {
        pg_watch_set_error(watch, "forced unavailable");
        return watch;
    }
    if (!discover_paths(watch)) {
        return watch;
    }
    if (pg_watch_backend_open(watch, &error) != 0) {
        watch->fd = -1;
        watch->backend = NULL;
        pg_watch_set_error(watch, error ? error
                                        : "filesystem notifications unavailable");
        free(error);
    }
    return watch;
}

void pg_watch_destroy(PgWatch *watch)
{
    if (!watch) {
        return;
    }
    if (watch->backend) {
        pg_watch_backend_destroy(watch);
    }
    free((void *)watch->paths.worktree);
    free((void *)watch->paths.git_dir);
    free((void *)watch->paths.common_dir);
    free((void *)watch->paths.index);
    free(watch->last_error);
    free(watch);
}

int pg_watch_fd(const PgWatch *watch)
{
    return watch ? watch->fd : -1;
}

unsigned pg_watch_drain(PgWatch *watch)
{
    if (!watch || watch->fd < 0 || !watch->backend) {
        return PG_WATCH_NONE;
    }
    return pg_watch_backend_drain(watch);
}

const char *pg_watch_last_error(const PgWatch *watch)
{
    return watch ? watch->last_error : NULL;
}
