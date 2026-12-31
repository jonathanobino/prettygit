#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include "diff_query.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "git_argv.h"
#include "git_error.h"
#include "git_process.h"
#include "text_util.h"

/* ------------------------------------------------------------------ */
/* Options                                                             */
/* ------------------------------------------------------------------ */

void pg_diff_options_init(PgDiffOptions *options)
{
    pg_diff_options_init_with_config(options, NULL);
}

void pg_diff_options_init_with_config(PgDiffOptions *options,
                                      const PgConfig *config)
{
    memset(options, 0, sizeof(*options));
    options->mode = PG_DIFF_UNSTAGED;
    options->include_untracked =
        config && config->untracked_set ? config->untracked : 1;
    options->no_highlight =
        config && config->highlight_set ? !config->highlight : 0;
    options->watch = config && config->watch_set ? config->watch : 0;
}

void pg_diff_options_free(PgDiffOptions *options)
{
    if (!options) {
        return;
    }
    free((void *)options->revisions);
    free((void *)options->pathspecs);
    free(options->preview_path);
    pg_diff_options_init(options);
}

void pg_diff_options_for_preview(PgDiffOptions *options, const char *path)
{
    pg_diff_options_init(options);
    options->mode = PG_DIFF_PREVIEW;
    options->preview_path = path ? strdup(path) : NULL;
}

static char *dup_string(const char *text)
{
    size_t len = strlen(text);
    char *copy = malloc(len + 1);
    if (!copy) {
        return NULL;
    }
    memcpy(copy, text, len + 1);
    return copy;
}

static char *format_alloc(const char *format, ...)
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

int pg_diff_parse_options(int argc, char **argv, int start_index,
                          PgDiffOptions *options, char **error_out)
{
    return pg_diff_parse_options_with_config(argc, argv, start_index, options,
                                             error_out, NULL);
}

int pg_diff_parse_options_with_config(int argc, char **argv, int start_index,
                                      PgDiffOptions *options,
                                      char **error_out,
                                      const PgConfig *config)
{
    const char **revisions;
    const char **pathspecs;
    size_t capacity =
        argc > start_index ? (size_t)(argc - start_index) : 1;
    int pathspec_mode = 0;
    int staged_flag = 0;
    const char *untracked_option = NULL;
    int i;

    if (error_out) {
        *error_out = NULL;
    }
    pg_diff_options_init_with_config(options, config);
    revisions = calloc(capacity, sizeof(char *));
    pathspecs = calloc(capacity, sizeof(char *));
    if (!revisions || !pathspecs) {
        free(revisions);
        free(pathspecs);
        pg_set_error(error_out, "out of memory");
        return -1;
    }
    options->revisions = revisions;
    options->pathspecs = pathspecs;

    for (i = start_index; i < argc; i++) {
        const char *arg = argv[i];

        if (!arg) {
            continue;
        }
        if (pathspec_mode) {
            if (arg[0] == '\0') {
                pg_set_error(error_out, "empty pathspec");
                pg_diff_options_free(options);
                return -1;
            }
            pathspecs[options->pathspec_count++] = arg;
            continue;
        }
        if (strcmp(arg, "--") == 0) {
            pathspec_mode = 1;
        } else if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            pg_diff_options_free(options);
            return 1;
        } else if (strcmp(arg, "--staged") == 0 ||
                   strcmp(arg, "--cached") == 0) {
            staged_flag = 1;
        } else if (strcmp(arg, "--highlight") == 0) {
            options->no_highlight = 0;
        } else if (strcmp(arg, "--no-highlight") == 0) {
            options->no_highlight = 1;
        } else if (strcmp(arg, "--untracked") == 0) {
            options->include_untracked = 1;
            untracked_option = "--untracked";
        } else if (strcmp(arg, "--no-untracked") == 0) {
            options->include_untracked = 0;
            untracked_option = "--no-untracked";
        } else if (strcmp(arg, "--watch") == 0) {
            options->watch = 1;
        } else if (strcmp(arg, "--no-watch") == 0) {
            options->watch = 0;
        } else if (strcmp(arg, "--config") == 0) {
            if (i + 1 >= argc || !argv[i + 1] ||
                argv[i + 1][0] == '\0') {
                pg_set_error(error_out,
                             "option --config needs a non-empty file path");
                pg_diff_options_free(options);
                return -1;
            }
            options->config_path = argv[++i];
        } else if (strncmp(arg, "--config=", 9) == 0) {
            if (arg[9] == '\0') {
                pg_set_error(error_out,
                             "option --config needs a non-empty file path");
                pg_diff_options_free(options);
                return -1;
            }
            options->config_path = arg + 9;
        } else if (strcmp(arg, "--theme") == 0) {
            const char *value;
            if (i + 1 >= argc || !argv[i + 1] ||
                argv[i + 1][0] == '\0') {
                pg_set_error(error_out,
                             "option --theme needs a theme name");
                pg_diff_options_free(options);
                return -1;
            }
            value = argv[++i];
            if (!pg_theme_parse_name(value, &options->theme)) {
                pg_set_error(error_out, "option --theme: invalid theme: %s", value);
                pg_diff_options_free(options);
                return -1;
            }
            options->theme_set = 1;
        } else if (strncmp(arg, "--theme=", 8) == 0) {
            if (arg[8] == '\0') {
                pg_set_error(error_out,
                             "option --theme needs a theme name");
                pg_diff_options_free(options);
                return -1;
            }
            if (!pg_theme_parse_name(arg + 8, &options->theme)) {
                pg_set_error(error_out, "option --theme: invalid theme: %s", arg + 8);
                pg_diff_options_free(options);
                return -1;
            }
            options->theme_set = 1;
        } else if (arg[0] == '-' && arg[1] != '\0') {
            pg_set_error(error_out, "unsupported option: %s", arg);
            pg_diff_options_free(options);
            return -1;
        } else {
            if (!pg_revision_is_valid(arg)) {
                pg_set_error(error_out, "invalid revision: %s", arg);
                pg_diff_options_free(options);
                return -1;
            }
            revisions[options->revision_count++] = arg;
        }
    }

    if (staged_flag && options->revision_count > 1) {
        pg_set_error(error_out,
                  "--staged/--cached accepts at most one revision");
        pg_diff_options_free(options);
        return -1;
    }
    if (options->revision_count > 2) {
        pg_set_error(error_out, "diff accepts at most two revisions");
        pg_diff_options_free(options);
        return -1;
    }
    if (untracked_option &&
        (staged_flag || options->revision_count > 0)) {
        pg_set_error(error_out,
                     "%s only applies to the unstaged diff",
                     untracked_option);
        pg_diff_options_free(options);
        return -1;
    }
    if (staged_flag && options->revision_count == 1) {
        options->mode = PG_DIFF_STAGED_REVISION;
    } else if (staged_flag) {
        options->mode = PG_DIFF_STAGED;
    } else if (options->revision_count > 0) {
        options->mode = PG_DIFF_REVISIONS;
    } else {
        options->mode = PG_DIFF_UNSTAGED;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Argv construction                                                   */
/* ------------------------------------------------------------------ */

static int builder_push_literal(struct argv_builder *builder,
                                const char *path)
{
    static const char prefix[] = ":(top,literal)";
    size_t path_len = strlen(path);
    char *string = malloc(sizeof(prefix) - 1 + path_len + 1);

    if (!string) {
        return -1;
    }
    memcpy(string, prefix, sizeof(prefix) - 1);
    memcpy(string + sizeof(prefix) - 1, path, path_len + 1);
    return pg_builder_push_owned(builder, string);
}

void pg_diff_free_argv(char **argv, size_t argc)
{
    pg_free_argv(argv, argc);
}

enum DiffArgvKind { DIFF_ARGV_NAME_STATUS, DIFF_ARGV_NUMSTAT, DIFF_ARGV_PATCH };

static char **build_diff_argv(const PgDiffOptions *options,
                              enum DiffArgvKind kind, const char *path,
                              const char *orig_path, size_t *argc_out)
{
    struct argv_builder builder;
    size_t i;
    int fail = 0;
    /* Root commits have no parent endpoint: use diff-tree --root (Git's
     * own root handling) instead of a hardcoded empty-tree ID. */
    int use_diff_tree = options->mode == PG_DIFF_COMMIT &&
                        options->revision_count == 1;

    memset(&builder, 0, sizeof(builder));
    fail |= pg_builder_push(&builder, "git") != 0;
    fail |= pg_builder_push(&builder, "--no-pager") != 0;
    /* Keep names and patch headers root-relative even from a subdirectory
     * and regardless of diff.relative configuration. -c works on older Git
     * versions where --no-relative is unavailable. */
    fail |= pg_builder_push(&builder, "-c") != 0;
    fail |= pg_builder_push(&builder, "diff.relative=false") != 0;
    fail |= pg_builder_push(&builder, use_diff_tree ? "diff-tree" : "diff") != 0;
    fail |= pg_builder_push(&builder, "--no-ext-diff") != 0;
    fail |= pg_builder_push(&builder, "--no-textconv") != 0;
    fail |= pg_builder_push(&builder, "--color=never") != 0;
    fail |= pg_builder_push(&builder, "--find-renames") != 0;
    if (use_diff_tree) {
        fail |= pg_builder_push(&builder, "--root") != 0;
        fail |= pg_builder_push(&builder, "--no-commit-id") != 0;
        fail |= pg_builder_push(&builder, "-r") != 0;
    }
    switch (kind) {
    case DIFF_ARGV_NAME_STATUS:
        fail |= pg_builder_push(&builder, "--name-status") != 0;
        fail |= pg_builder_push(&builder, "-z") != 0;
        break;
    case DIFF_ARGV_NUMSTAT:
        fail |= pg_builder_push(&builder, "--numstat") != 0;
        fail |= pg_builder_push(&builder, "-z") != 0;
        break;
    case DIFF_ARGV_PATCH:
        fail |= pg_builder_push(&builder, use_diff_tree ? "-p" : "-U3") != 0;
        break;
    }
    if (options->mode == PG_DIFF_STAGED ||
        options->mode == PG_DIFF_STAGED_REVISION) {
        fail |= pg_builder_push(&builder, "--cached") != 0;
    }
    if (!fail && options->mode == PG_DIFF_STAGED_REVISION) {
        fail |= pg_builder_push(&builder, options->revisions[0]) != 0;
    }
    if (!fail && (options->mode == PG_DIFF_REVISIONS ||
                  options->mode == PG_DIFF_COMMIT)) {
        for (i = 0; i < options->revision_count; i++) {
            fail |= pg_builder_push(&builder, options->revisions[i]) != 0;
            if (fail) {
                break;
            }
        }
    }
    if (!fail) {
        if (kind == DIFF_ARGV_PATCH) {
            fail |= pg_builder_push(&builder, "--") != 0;
            if (orig_path) {
                fail |= builder_push_literal(&builder, orig_path) != 0;
            }
            fail |= builder_push_literal(&builder, path) != 0;
        } else if (options->pathspec_count > 0) {
            fail |= pg_builder_push(&builder, "--") != 0;
            for (i = 0; i < options->pathspec_count && !fail; i++) {
                fail |= pg_builder_push(&builder, options->pathspecs[i]) != 0;
            }
        }
    }
    if (fail) {
        pg_builder_free_all(&builder);
        return NULL;
    }
    return pg_builder_finish(&builder, argc_out);
}

char **pg_diff_build_name_status_argv(const PgDiffOptions *options,
                                      size_t *argc_out)
{
    return build_diff_argv(options, DIFF_ARGV_NAME_STATUS, NULL, NULL,
                           argc_out);
}

char **pg_diff_build_numstat_argv(const PgDiffOptions *options,
                                  size_t *argc_out)
{
    return build_diff_argv(options, DIFF_ARGV_NUMSTAT, NULL, NULL, argc_out);
}

char **pg_diff_build_patch_argv(const PgDiffOptions *options,
                                const char *path, const char *orig_path,
                                size_t *argc_out)
{
    return build_diff_argv(options, DIFF_ARGV_PATCH, path, orig_path,
                           argc_out);
}

char **pg_diff_build_untracked_argv(const PgDiffOptions *options,
                                    size_t *argc_out)
{
    /* Read-only enumeration of untracked, non-ignored files. This never
     * touches the index (unlike `git add -N`, which we must not use). */
    static const char *const args[] = {
        "git", "--no-pager", "ls-files", "--others", "--exclude-standard",
        "--full-name", "-z",
    };
    struct argv_builder builder;
    size_t i;
    int fail = 0;

    memset(&builder, 0, sizeof(builder));
    for (i = 0; i < sizeof(args) / sizeof(args[0]) && !fail; i++) {
        fail |= pg_builder_push(&builder, args[i]) != 0;
    }
    if (!fail) {
        fail |= pg_builder_push(&builder, "--") != 0;
        if (options->pathspec_count > 0) {
            /* Explicit user pathspecs keep their current-directory
             * semantics; --full-name still reports root-relative names. */
            for (i = 0; i < options->pathspec_count && !fail; i++) {
                fail |= pg_builder_push(&builder, options->pathspecs[i]) != 0;
            }
        } else if (!fail) {
            /* Without a user filter, enumerate the whole worktree relative
             * to its root instead of only the current subdirectory. */
            fail |= pg_builder_push(&builder, ":(top)") != 0;
        }
    }
    if (fail) {
        pg_builder_free_all(&builder);
        return NULL;
    }
    return pg_builder_finish(&builder, argc_out);
}

/* ------------------------------------------------------------------ */
/* Running git and reporting                                           */
/* ------------------------------------------------------------------ */

static int git_failure_message(const PgGitResult *result, const char *action,
                               char **error_out)
{
    char *line = NULL;

    if (result->error_output && result->error_len > 0) {
        line = pg_first_error_line(result->error_output, result->error_len);
    }
    if (result->signal_number) {
        pg_set_error(error_out, "%s terminated by signal %d", action,
                  result->signal_number);
    } else if (line && line[0] != '\0') {
        pg_set_error(error_out, "%s", line);
    } else {
        pg_set_error(error_out, "%s failed (exit %d)", action,
                  result->exit_code);
    }
    free(line);
    return -1;
}

/* Run argv; on success return 0 and keep the result for the caller to
 * free. On failure set *error_out and return -1 or 1 (cancelled). */
static int run_git(char *const argv[], size_t max_output,
                   PgGitResult *result, const char *action,
                   char **error_out, const atomic_bool *cancel,
                   int cancel_fd)
{
    int status = pg_git_run_cancelable_wake(argv, max_output,
                                            PG_DIFF_MAX_ERROR_BYTES, result,
                                            cancel, cancel_fd);

    if (status == PG_GIT_CANCELLED) {
        return 1;
    }
    if (status == PG_GIT_OK) {
        if (!result->exit_code_valid || result->exit_code != 0 ||
            result->signal_number) {
            return git_failure_message(result, action, error_out);
        }
        return 0;
    }
    if (status == PG_GIT_OUTPUT_TOO_LARGE) {
        pg_set_error(error_out, "%s output exceeded size limit (%u bytes)",
                  action, (unsigned)max_output);
    } else if (status == PG_GIT_OUT_OF_MEMORY) {
        pg_set_error(error_out, "out of memory while running %s", action);
    } else {
        pg_set_error(error_out, "could not run git (is git installed?)");
    }
    return -1;
}

int pg_diff_resolve_worktree_root(char **root_out, char **error_out)
{
    char *const argv[] = {"git", "--no-pager", "rev-parse",
                          "--show-toplevel", NULL};
    PgGitResult result;
    char *root;
    size_t length;
    int rc;

    if (root_out) {
        *root_out = NULL;
    }
    if (error_out) {
        *error_out = NULL;
    }
    rc = run_git(argv, 8192, &result, "git rev-parse", error_out, NULL, -1);
    if (rc != 0) {
        pg_git_result_free(&result);
        return -1;
    }
    length = result.output_len;
    while (length > 0 && (result.output[length - 1] == '\n' ||
                          result.output[length - 1] == '\r')) {
        length--;
    }
    if (length == 0 || memchr(result.output, '\0', length) != NULL) {
        pg_git_result_free(&result);
        pg_set_error(error_out, "could not determine worktree root");
        return -1;
    }
    root = malloc(length + 1);
    if (!root) {
        pg_git_result_free(&result);
        pg_set_error(error_out, "out of memory");
        return -1;
    }
    memcpy(root, result.output, length);
    root[length] = '\0';
    pg_git_result_free(&result);
    if (root_out) {
        *root_out = root;
    } else {
        free(root);
    }
    return 0;
}

int pg_diff_fetch_metadata(const PgDiffOptions *options, PgDiffMeta *meta,
                           char **error_out)
{
    size_t argc = 0;
    char **argv;
    PgGitResult result;
    int rc;

    pg_diff_meta_init(meta);
    if (error_out) {
        *error_out = NULL;
    }
    argv = pg_diff_build_name_status_argv(options, &argc);
    if (!argv) {
        pg_set_error(error_out, "out of memory");
        return -1;
    }
    rc = run_git(argv, PG_DIFF_MAX_METADATA_BYTES, &result, "git diff",
                 error_out, NULL, -1);
    pg_diff_free_argv(argv, argc);
    if (rc != 0) {
        pg_git_result_free(&result);
        return -1;
    }
    rc = pg_diff_parse_name_status(result.output, result.output_len, meta);
    pg_git_result_free(&result);
    if (rc == -2) {
        pg_diff_meta_free(meta);
        pg_set_error(error_out, "out of memory while parsing git diff output");
        return -1;
    }
    if (rc == -3) {
        pg_diff_meta_free(meta);
        pg_set_error(error_out, "too many changed files (limit %d)",
                  250000);
        return -1;
    }
    if (rc != 0) {
        pg_diff_meta_free(meta);
        pg_set_error(error_out, "could not parse git diff output");
        return -1;
    }

    /* Counts are optional metadata: failures here do not fail the view. */
    argv = pg_diff_build_numstat_argv(options, &argc);
    if (argv) {
        char *ignored_error = NULL;
        rc = run_git(argv, PG_DIFF_MAX_METADATA_BYTES, &result, "git diff",
                     &ignored_error, NULL, -1);
        pg_diff_free_argv(argv, argc);
        if (rc == 0) {
            pg_diff_apply_numstat(meta, result.output, result.output_len);
        }
        free(ignored_error);
        pg_git_result_free(&result);
    }

    if (options->include_untracked &&
        options->mode == PG_DIFF_UNSTAGED) {
        argv = pg_diff_build_untracked_argv(options, &argc);
        if (!argv) {
            pg_diff_meta_free(meta);
            pg_set_error(error_out, "out of memory");
            return -1;
        }
        rc = run_git(argv, PG_DIFF_MAX_METADATA_BYTES, &result,
                     "git ls-files", error_out, NULL, -1);
        pg_diff_free_argv(argv, argc);
        if (rc != 0) {
            pg_git_result_free(&result);
            pg_diff_meta_free(meta);
            return -1;
        }
        rc = pg_diff_parse_untracked_list(result.output, result.output_len,
                                          meta);
        pg_git_result_free(&result);
        if (rc != 0) {
            pg_diff_meta_free(meta);
            pg_set_error(error_out, rc == -2 ? "out of memory"
                                          : "could not parse untracked "
                                            "file list");
            return -1;
        }
    }
    pg_diff_sort_meta(meta);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Untracked preview                                                   */
/* ------------------------------------------------------------------ */

static int preview_append_header(PgDiffPatch *patch, const char *text)
{
    char *copy;

    if (patch->header_count >= PG_DIFF_MAX_HEADER_LINES) {
        return -1;
    }
    if (patch->header_count == patch->header_cap) {
        size_t new_cap = patch->header_cap ? patch->header_cap * 2 : 8;
        char **new_data =
            realloc(patch->header_lines, new_cap * sizeof(char *));
        if (!new_data) {
            return -1;
        }
        patch->header_lines = new_data;
        patch->header_cap = new_cap;
    }
    copy = dup_string(text);
    if (!copy) {
        return -1;
    }
    patch->header_lines[patch->header_count++] = copy;
    return 0;
}

static int preview_append_line(PgDiffPatch *patch, const char *start,
                               size_t len)
{
    PgDiffLine line;

    if (patch->line_count >= PG_DIFF_PREVIEW_MAX_LINES) {
        return 1; /* truncated */
    }
    if (patch->line_count == patch->line_cap) {
        size_t new_cap = patch->line_cap ? patch->line_cap * 2 : 128;
        PgDiffLine *new_data =
            realloc(patch->lines, new_cap * sizeof(PgDiffLine));
        if (!new_data) {
            return -1;
        }
        patch->lines = new_data;
        patch->line_cap = new_cap;
    }
    memset(&line, 0, sizeof(line));
    line.kind = PG_DIFF_LINE_CONTEXT;
    line.new_no = (long long)patch->line_count + 1;
    line.text = malloc(len + 1);
    if (!line.text) {
        return -1;
    }
    memcpy(line.text, start, len);
    line.text[len] = '\0';
    patch->lines[patch->line_count++] = line;
    return 0;
}

static int compare_strings(const void *a, const void *b)
{
    const char *const *sa = a;
    const char *const *sb = b;
    return strcmp(*sa, *sb);
}

static int preview_not_regular(const char *path, PgDiffPatch *patch,
                               char **error_out)
{
    if (preview_append_header(patch, "Untracked file (preview)") != 0 ||
        preview_append_header(patch, path) != 0 ||
        preview_append_header(patch, "Not a regular file") != 0) {
        pg_diff_patch_free(patch);
        pg_set_error(error_out, "out of memory");
        return -1;
    }
    patch->binary = 1;
    return 0;
}

static int preview_load_symlink(const char *path, PgDiffPatch *patch,
                                char **error_out)
{
    size_t cap = 256;
    const size_t max_cap = PG_DIFF_MAX_LINE_STORAGE_BYTES;
    char *raw = NULL;
    char *clean;
    ssize_t got;
    int truncated = 0;
    int rc;

    for (;;) {
        char *grown = realloc(raw, cap + 1);

        if (!grown) {
            free(raw);
            pg_diff_patch_free(patch);
            pg_set_error(error_out, "out of memory");
            return -1;
        }
        raw = grown;
        do {
            got = readlink(path, raw, cap);
        } while (got < 0 && errno == EINTR);
        if (got < 0) {
            int saved = errno;
            free(raw);
            pg_diff_patch_free(patch);
            pg_set_error(error_out, "could not read '%s': %s", path,
                         strerror(saved));
            return -1;
        }
        if ((size_t)got < cap) {
            break;
        }
        if (cap >= max_cap) {
            truncated = 1;
            break;
        }
        cap *= 2;
        if (cap > max_cap) {
            cap = max_cap;
        }
    }
    raw[got] = '\0';
    clean = pg_text_sanitize(raw);
    free(raw);
    if (!clean) {
        pg_diff_patch_free(patch);
        pg_set_error(error_out, "out of memory");
        return -1;
    }
    if (preview_append_header(patch, "Untracked symbolic link (preview)") != 0 ||
        preview_append_header(patch, path) != 0) {
        free(clean);
        pg_diff_patch_free(patch);
        pg_set_error(error_out, "out of memory");
        return -1;
    }
    rc = preview_append_line(patch, clean, strlen(clean));
    free(clean);
    if (rc < 0) {
        pg_diff_patch_free(patch);
        pg_set_error(error_out, "out of memory");
        return -1;
    }
    if (truncated &&
        preview_append_header(patch, "Preview truncated") != 0) {
        pg_diff_patch_free(patch);
        pg_set_error(error_out, "out of memory");
        return -1;
    }
    return 0;
}

static int preview_load_directory(const char *path, PgDiffPatch *patch,
                                  char **error_out)
{
    int fd;
    struct stat fst;
    DIR *dir;
    char **names = NULL;
    size_t name_count = 0;
    size_t name_cap = 0;
    struct dirent *entry;
    int truncated = 0;
    size_t i;

    fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC |
                       O_NONBLOCK);
    if (fd < 0) {
        pg_diff_patch_free(patch);
        pg_set_error(error_out, "could not read '%s': %s", path,
                     strerror(errno));
        return -1;
    }
    if (fstat(fd, &fst) != 0) {
        int saved = errno;
        close(fd);
        pg_diff_patch_free(patch);
        pg_set_error(error_out, "could not read '%s': %s", path,
                     strerror(saved));
        return -1;
    }
    if (!S_ISDIR(fst.st_mode)) {
        close(fd);
        pg_diff_patch_free(patch);
        pg_set_error(error_out, "could not read '%s': Not a directory", path);
        return -1;
    }
    dir = fdopendir(fd);
    if (!dir) {
        int saved = errno;
        close(fd);
        pg_diff_patch_free(patch);
        pg_set_error(error_out, "could not read '%s': %s", path,
                     strerror(saved));
        return -1;
    }
    if (preview_append_header(patch, "Untracked directory (preview)") != 0 ||
        preview_append_header(patch, path) != 0) {
        closedir(dir);
        pg_diff_patch_free(patch);
        pg_set_error(error_out, "out of memory");
        return -1;
    }
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        if (name_count == name_cap) {
            size_t new_cap = name_cap ? name_cap * 2 : 32;
            char **new_data = realloc(names, new_cap * sizeof(char *));
            if (!new_data) {
                break;
            }
            names = new_data;
            name_cap = new_cap;
        }
        names[name_count] = dup_string(entry->d_name);
        if (!names[name_count]) {
            break;
        }
        name_count++;
        if (name_count >= PG_DIFF_PREVIEW_MAX_LINES) {
            truncated = 1;
            break;
        }
    }
    closedir(dir);
    if (name_count > 1) {
        qsort(names, name_count, sizeof(char *), compare_strings);
    }
    for (i = 0; i < name_count; i++) {
        if (preview_append_line(patch, names[i], strlen(names[i])) < 0) {
            truncated = -1;
        }
        free(names[i]);
    }
    free(names);
    if (truncated < 0) {
        pg_diff_patch_free(patch);
        pg_set_error(error_out, "out of memory");
        return -1;
    }
    if (truncated > 0) {
        (void)preview_append_header(patch, "Preview truncated");
    }
    return 0;
}

int pg_diff_load_preview(const char *path, PgDiffPatch *patch,
                         char **error_out)
{
    struct stat lst;
    struct stat fst;
    int fd;
    char *content = NULL;
    size_t content_len = 0;
    size_t content_cap = 0;
    int truncated = 0;
    int read_failed = 0;
    int saved_errno = 0;
    size_t i;

    pg_diff_patch_init(patch);
    if (error_out) {
        *error_out = NULL;
    }
    if (!path) {
        pg_set_error(error_out, "could not read '?'");
        return -1;
    }
    if (lstat(path, &lst) != 0) {
        pg_set_error(error_out, "could not read '%s': %s", path,
                     strerror(errno));
        return -1;
    }
    if (S_ISLNK(lst.st_mode)) {
        return preview_load_symlink(path, patch, error_out);
    }
    if (S_ISDIR(lst.st_mode)) {
        return preview_load_directory(path, patch, error_out);
    }
    if (!S_ISREG(lst.st_mode)) {
        return preview_not_regular(path, patch, error_out);
    }

    /* O_NOFOLLOW + O_NONBLOCK keep a last-moment symlink/FIFO swap from
     * following or blocking; the opened descriptor is type-checked again. */
    fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        pg_set_error(error_out, "could not read '%s': %s", path,
                     strerror(errno));
        return -1;
    }
    if (fstat(fd, &fst) != 0) {
        saved_errno = errno;
        close(fd);
        pg_set_error(error_out, "could not read '%s': %s", path,
                     strerror(saved_errno));
        return -1;
    }
    if (!S_ISREG(fst.st_mode)) {
        close(fd);
        return preview_not_regular(path, patch, error_out);
    }
    for (;;) {
        char chunk[8192];
        size_t want = sizeof(chunk);
        ssize_t got;

        if (content_len >= PG_DIFF_PREVIEW_MAX_BYTES) {
            char probe;
            ssize_t extra;

            do {
                extra = read(fd, &probe, 1);
            } while (extra < 0 && errno == EINTR);
            if (extra > 0) {
                truncated = 1;
            } else if (extra < 0) {
                read_failed = 1;
                saved_errno = errno;
            }
            break;
        }
        if (content_len + want > PG_DIFF_PREVIEW_MAX_BYTES) {
            want = PG_DIFF_PREVIEW_MAX_BYTES - content_len;
        }
        do {
            got = read(fd, chunk, want);
        } while (got < 0 && errno == EINTR);
        if (got < 0) {
            read_failed = 1;
            saved_errno = errno;
            break;
        }
        if (got == 0) {
            break;
        }
        if (content_len + (size_t)got + 1 > content_cap) {
            size_t new_cap = content_cap ? content_cap * 2 : 16384;
            char *new_data;
            while (new_cap < content_len + (size_t)got + 1) {
                new_cap *= 2;
            }
            new_data = realloc(content, new_cap);
            if (!new_data) {
                close(fd);
                free(content);
                pg_diff_patch_free(patch);
                pg_set_error(error_out, "out of memory");
                return -1;
            }
            content = new_data;
            content_cap = new_cap;
        }
        memcpy(content + content_len, chunk, (size_t)got);
        content_len += (size_t)got;
    }
    close(fd);
    if (read_failed) {
        free(content);
        pg_diff_patch_free(patch);
        pg_set_error(error_out, "could not read '%s': %s", path,
                     strerror(saved_errno));
        return -1;
    }

    {
        int is_binary = 0;
        size_t sample = content_len < 8192 ? content_len : 8192;
        for (i = 0; i < sample; i++) {
            if (content[i] == '\0') {
                is_binary = 1;
                break;
            }
        }
        if (preview_append_header(patch, "Untracked file (preview)") != 0 ||
            preview_append_header(patch, path) != 0) {
            free(content);
            pg_diff_patch_free(patch);
            pg_set_error(error_out, "out of memory");
            return -1;
        }
        if (is_binary) {
            char size_text[64];
            snprintf(size_text, sizeof(size_text), "%lld bytes",
                     (long long)fst.st_size);
            patch->binary = 1;
            if (preview_append_header(patch, "Binary file") != 0 ||
                preview_append_header(patch, size_text) != 0) {
                free(content);
                pg_diff_patch_free(patch);
                pg_set_error(error_out, "out of memory");
                return -1;
            }
            free(content);
            return 0;
        }
    }
    {
        size_t start = 0;
        for (i = 0; i <= content_len; i++) {
            if (i < content_len && content[i] != '\n') {
                continue;
            }
            if (i == content_len && start == content_len) {
                break;
            }
            {
                size_t line_len = i - start;
                int rc;
                if (line_len > 0 && content[start + line_len - 1] == '\r') {
                    line_len--;
                }
                rc = preview_append_line(patch, content + start, line_len);
                if (rc < 0) {
                    free(content);
                    pg_diff_patch_free(patch);
                    pg_set_error(error_out, "out of memory");
                    return -1;
                }
                if (rc > 0) {
                    truncated = 1;
                    break;
                }
            }
            start = i + 1;
        }
    }
    if (truncated &&
        preview_append_header(patch, "Preview truncated") != 0) {
        free(content);
        pg_diff_patch_free(patch);
        pg_set_error(error_out, "out of memory");
        return -1;
    }
    free(content);
    return 0;
}

/* Turn a bounded untracked preview into an added-file patch (all lines
 * '+', one synthetic hunk) so it renders like a normal addition. */
static int make_added_patch(const char *path, PgDiffPatch *patch,
                            char **error_out)
{
    int was_truncated = 0;
    int was_symlink = 0;
    size_t i;
    char *line;

    for (i = 0; i < patch->header_count; i++) {
        if (strcmp(patch->header_lines[i], "Preview truncated") == 0) {
            was_truncated = 1;
        } else if (strcmp(patch->header_lines[i],
                          "Untracked symbolic link (preview)") == 0) {
            was_symlink = 1;
        }
        free(patch->header_lines[i]);
    }
    free(patch->header_lines);
    patch->header_lines = NULL;
    patch->header_count = 0;
    patch->header_cap = 0;

    line = format_alloc("diff --git a/%s b/%s", path, path);
    if (!line || preview_append_header(patch, line) != 0) {
        free(line);
        pg_set_error(error_out, "out of memory");
        return -1;
    }
    free(line);
    if (was_symlink &&
        preview_append_header(patch, "new file mode 120000") != 0) {
        pg_set_error(error_out, "out of memory");
        return -1;
    }
    if (patch->binary) {
        line = format_alloc("Binary files /dev/null and b/%s differ", path);
        if (!line || preview_append_header(patch, line) != 0) {
            free(line);
            pg_set_error(error_out, "out of memory");
            return -1;
        }
        free(line);
        return 0;
    }
    if (preview_append_header(patch, "--- /dev/null") != 0) {
        pg_set_error(error_out, "out of memory");
        return -1;
    }
    line = format_alloc("+++ b/%s", path);
    if (!line || preview_append_header(patch, line) != 0) {
        free(line);
        pg_set_error(error_out, "out of memory");
        return -1;
    }
    free(line);
    for (i = 0; i < patch->line_count; i++) {
        patch->lines[i].kind = PG_DIFF_LINE_ADD;
        patch->lines[i].old_no = 0;
    }
    patch->hunks = calloc(1, sizeof(PgDiffHunk));
    if (!patch->hunks) {
        pg_set_error(error_out, "out of memory");
        return -1;
    }
    patch->hunk_count = 1;
    patch->hunk_cap = 1;
    patch->hunks[0].old_start = 0;
    patch->hunks[0].old_count = 0;
    patch->hunks[0].new_start = 1;
    patch->hunks[0].new_count = (long long)patch->line_count;
    patch->hunks[0].first_line = 0;
    patch->hunks[0].line_count = patch->line_count;
    line = format_alloc("@@ -0,0 +1,%zu @@", patch->line_count);
    if (!line) {
        pg_set_error(error_out, "out of memory");
        return -1;
    }
    patch->hunks[0].header = line;
    if (was_truncated &&
        preview_append_header(patch, "Preview truncated") != 0) {
        pg_set_error(error_out, "out of memory");
        return -1;
    }
    return 0;
}

static char *preview_path_with_root(const PgDiffOptions *options,
                                    const char *path)
{
    const char *root;
    size_t root_len;
    size_t path_len;
    int need_slash;
    char *result;

    if (!path) {
        return NULL;
    }
    root = options ? options->worktree_root : NULL;
    if (path[0] == '/' || !root || root[0] == '\0') {
        return dup_string(path);
    }
    root_len = strlen(root);
    path_len = strlen(path);
    need_slash = root[root_len - 1] != '/';
    result = malloc(root_len + (size_t)need_slash + path_len + 1);
    if (!result) {
        return NULL;
    }
    memcpy(result, root, root_len);
    if (need_slash) {
        result[root_len] = '/';
    }
    memcpy(result + root_len + need_slash, path, path_len + 1);
    return result;
}

int pg_diff_fetch_patch(const PgDiffOptions *options, const char *path,
                        const char *orig_path, int is_untracked,
                        PgDiffPatch *patch, char **error_out,
                        const atomic_bool *cancel, int cancel_fd)
{
    size_t argc = 0;
    char **argv;
    PgGitResult result;
    char *preview_path;
    int rc;

    pg_diff_patch_init(patch);
    if (error_out) {
        *error_out = NULL;
    }
    if (options->mode == PG_DIFF_PREVIEW) {
        preview_path =
            preview_path_with_root(options, options->preview_path);
        if (!preview_path) {
            if (!options->preview_path) {
                pg_set_error(error_out, "could not read '?'");
            } else {
                pg_set_error(error_out, "out of memory");
            }
            return -1;
        }
        rc = pg_diff_load_preview(preview_path, patch, error_out);
        free(preview_path);
        return rc == 0 ? 0 : -1;
    }
    if (is_untracked) {
        preview_path = preview_path_with_root(options, path);
        if (!preview_path) {
            pg_set_error(error_out, "out of memory");
            return -1;
        }
        rc = pg_diff_load_preview(preview_path, patch, error_out);
        free(preview_path);
        if (rc != 0) {
            return -1;
        }
        return make_added_patch(path, patch, error_out);
    }
    argv = pg_diff_build_patch_argv(options, path, orig_path, &argc);
    if (!argv) {
        pg_set_error(error_out, "out of memory");
        return -1;
    }
    rc = run_git(argv, PG_DIFF_MAX_PATCH_BYTES, &result, "git diff",
                error_out, cancel, cancel_fd);
    pg_diff_free_argv(argv, argc);
    if (rc != 0) {
        pg_git_result_free(&result);
        return rc;
    }
    rc = pg_diff_parse_patch(result.output, result.output_len, patch);
    pg_git_result_free(&result);
    if (rc == -2) {
        pg_diff_patch_free(patch);
        pg_set_error(error_out, "out of memory while parsing patch");
        return -1;
    }
    if (rc == -3) {
        pg_diff_patch_free(patch);
        pg_set_error(error_out, "patch too large to display");
        return -1;
    }
    if (rc != 0) {
        pg_diff_patch_free(patch);
        pg_set_error(error_out, "could not parse patch");
        return -1;
    }
    return 0;
}
