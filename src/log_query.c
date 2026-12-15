#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700

#include "log_query.h"

#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "git_process.h"
#include "text_util.h"

/* Field 4 is %ct (committer timestamp): relative dates and day-group
 * headers are based on it, matching SPEC section 5. */
#define PG_LOG_FORMAT \
    "--format=%x1e%H%x1f%h%x1f%an%x1f%ct%x1f%D%x1f%s"

void pg_log_options_init(PgLogOptions *options)
{
    memset(options, 0, sizeof(*options));
    options->max_count = -1;
}

void pg_log_options_free(PgLogOptions *options)
{
    if (!options) {
        return;
    }
    free((void *)options->revisions);
    free((void *)options->pathspecs);
    pg_log_options_init(options);
}

static void set_error(char **error_out, const char *format, ...)
{
    va_list args;
    va_list copy;
    int needed;
    char *buffer;

    if (!error_out) {
        return;
    }
    *error_out = NULL;
    va_start(args, format);
    va_copy(copy, args);
    needed = vsnprintf(NULL, 0, format, copy);
    va_end(copy);
    if (needed < 0) {
        va_end(args);
        return;
    }
    buffer = malloc((size_t)needed + 1);
    if (!buffer) {
        va_end(args);
        return;
    }
    vsnprintf(buffer, (size_t)needed + 1, format, args);
    va_end(args);
    *error_out = buffer;
}

/* Strict non-negative decimal integer (digits only). */
static int parse_count_value(const char *text, long long *out)
{
    long long value = 0;
    const char *p;

    if (!text || text[0] == '\0') {
        return -1;
    }
    for (p = text; *p; p++) {
        int digit;
        if (*p < '0' || *p > '9') {
            return -1;
        }
        digit = *p - '0';
        if (value > (LLONG_MAX - digit) / 10) {
            return -1;
        }
        value = value * 10 + digit;
    }
    *out = value;
    return 0;
}

static int revision_is_valid(const char *revision)
{
    const unsigned char *p;

    if (!revision || revision[0] == '\0' || revision[0] == '-') {
        return 0;
    }
    for (p = (const unsigned char *)revision; *p; p++) {
        if (*p <= 0x20 || *p == 0x7F) {
            return 0;
        }
    }
    return 1;
}

int pg_log_parse_options(int argc, char **argv, int start_index,
                         PgLogOptions *options, char **error_out)
{
    const char **revisions = NULL;
    const char **pathspecs = NULL;
    size_t capacity = argc > start_index ? (size_t)(argc - start_index) : 1;
    int pathspec_mode = 0;
    int i;

    if (error_out) {
        *error_out = NULL;
    }
    pg_log_options_init(options);
    revisions = calloc(capacity, sizeof(char *));
    pathspecs = calloc(capacity, sizeof(char *));
    if (!revisions || !pathspecs) {
        free(revisions);
        free(pathspecs);
        set_error(error_out, "out of memory");
        return -1;
    }
    options->revisions = revisions;
    options->pathspecs = pathspecs;

    for (i = start_index; i < argc; i++) {
        const char *arg = argv[i];
        long long value;

        if (!arg) {
            continue;
        }
        if (pathspec_mode) {
            if (arg[0] == '\0') {
                set_error(error_out, "empty pathspec");
                pg_log_options_free(options);
                return -1;
            }
            pathspecs[options->pathspec_count++] = arg;
            continue;
        }
        if (strcmp(arg, "--") == 0) {
            pathspec_mode = 1;
        } else if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            return 1;
        } else if (strcmp(arg, "--graph") == 0) {
            options->graph = 1;
        } else if (strcmp(arg, "--all") == 0) {
            options->all_flag = 1;
        } else if (strcmp(arg, "--no-merges") == 0) {
            options->no_merges = 1;
        } else if (strcmp(arg, "--first-parent") == 0) {
            options->first_parent = 1;
        } else if (strcmp(arg, "--group-by-day") == 0) {
            options->group_by_day = 1;
        } else if (strcmp(arg, "--max-count") == 0 ||
                   strcmp(arg, "-n") == 0) {
            if (i + 1 >= argc ||
                parse_count_value(argv[i + 1], &value) != 0) {
                set_error(error_out, "option %s needs a non-negative integer",
                          arg);
                pg_log_options_free(options);
                return -1;
            }
            options->max_count = value;
            i++;
        } else if (strncmp(arg, "--max-count=", 12) == 0) {
            if (parse_count_value(arg + 12, &value) != 0) {
                set_error(error_out,
                          "option --max-count needs a non-negative integer");
                pg_log_options_free(options);
                return -1;
            }
            options->max_count = value;
        } else if (strncmp(arg, "-n", 2) == 0 && arg[2] != '\0') {
            if (parse_count_value(arg + 2, &value) != 0) {
                set_error(error_out,
                          "option -n needs a non-negative integer");
                pg_log_options_free(options);
                return -1;
            }
            options->max_count = value;
        } else if (arg[0] == '-' && arg[1] != '\0') {
            set_error(error_out, "unsupported option: %s", arg);
            pg_log_options_free(options);
            return -1;
        } else {
            if (!revision_is_valid(arg)) {
                set_error(error_out, "invalid revision: %s", arg);
                pg_log_options_free(options);
                return -1;
            }
            revisions[options->revision_count++] = arg;
        }
    }
    return 0;
}

int pg_log_page_request(const PgLogOptions *options, size_t offset,
                        size_t *requested_out)
{
    if (options->max_count >= 0) {
        unsigned long long remaining;
        if ((unsigned long long)offset >= (unsigned long long)options->max_count) {
            return 0;
        }
        remaining = (unsigned long long)options->max_count - offset;
        *requested_out = remaining < PG_LOG_PAGE_SIZE
                             ? (size_t)remaining
                             : PG_LOG_PAGE_SIZE;
        return 1;
    }
    *requested_out = PG_LOG_PAGE_SIZE;
    return 1;
}

struct argv_builder {
    char **items;
    size_t count;
    size_t cap;
};

static int builder_push_owned(struct argv_builder *builder, char *string)
{
    if (!string) {
        return -1;
    }
    if (builder->count + 1 >= builder->cap) {
        size_t new_cap = builder->cap ? builder->cap * 2 : 16;
        char **new_items = realloc(builder->items, new_cap * sizeof(char *));
        if (!new_items) {
            free(string);
            return -1;
        }
        builder->items = new_items;
        builder->cap = new_cap;
    }
    builder->items[builder->count++] = string;
    return 0;
}

static int builder_push(struct argv_builder *builder, const char *string)
{
    return builder_push_owned(builder, strdup(string));
}

static int builder_push_printf(struct argv_builder *builder,
                               const char *format, ...)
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
        return -1;
    }
    buffer = malloc((size_t)needed + 1);
    if (!buffer) {
        va_end(args);
        return -1;
    }
    vsnprintf(buffer, (size_t)needed + 1, format, args);
    va_end(args);
    return builder_push_owned(builder, buffer);
}

/* Append the NULL terminator slot. */
static int builder_finish(struct argv_builder *builder)
{
    if (builder->count + 1 >= builder->cap) {
        size_t new_cap = builder->cap ? builder->cap * 2 : 16;
        char **new_items = realloc(builder->items, new_cap * sizeof(char *));
        if (!new_items) {
            return -1;
        }
        builder->items = new_items;
        builder->cap = new_cap;
    }
    builder->items[builder->count++] = NULL;
    return 0;
}

static void builder_free_all(struct argv_builder *builder)
{
    size_t i;
    for (i = 0; i < builder->count; i++) {
        free(builder->items[i]);
    }
    free(builder->items);
    builder->items = NULL;
    builder->count = 0;
    builder->cap = 0;
}

void pg_log_free_argv(char **argv, size_t argc)
{
    size_t i;
    if (!argv) {
        return;
    }
    for (i = 0; i < argc; i++) {
        free(argv[i]);
    }
    free(argv);
}

static int builder_push_scope(struct argv_builder *builder,
                              const PgLogOptions *options)
{
    size_t i;

    /* Default scope is all refs; explicit revisions restrict it unless
     * --all was also given (Git then unions both). */
    if (options->all_flag || options->revision_count == 0) {
        if (builder_push(builder, "--all") != 0) {
            return -1;
        }
    }
    if (options->no_merges && builder_push(builder, "--no-merges") != 0) {
        return -1;
    }
    if (options->first_parent &&
        builder_push(builder, "--first-parent") != 0) {
        return -1;
    }
    for (i = 0; i < options->revision_count; i++) {
        if (builder_push(builder, options->revisions[i]) != 0) {
            return -1;
        }
    }
    if (options->pathspec_count > 0) {
        if (builder_push(builder, "--") != 0) {
            return -1;
        }
        for (i = 0; i < options->pathspec_count; i++) {
            if (builder_push(builder, options->pathspecs[i]) != 0) {
                return -1;
            }
        }
    }
    return 0;
}

char **pg_log_build_argv(const PgLogOptions *options, size_t offset,
                         size_t requested, size_t *argc_out)
{
    struct argv_builder builder;

    memset(&builder, 0, sizeof(builder));
    if (builder_push(&builder, "git") != 0 ||
        builder_push(&builder, "--no-pager") != 0 ||
        builder_push(&builder, "log") != 0 ||
        builder_push(&builder, PG_LOG_FORMAT) != 0 ||
        builder_push(&builder, "--color=never") != 0 ||
        builder_push(&builder, "--no-ext-diff") != 0 ||
        builder_push(&builder, "--no-textconv") != 0 ||
        builder_push(&builder, "--encoding=UTF-8") != 0) {
        goto oom;
    }
    if (options->graph && builder_push(&builder, "--graph") != 0) {
        goto oom;
    }
    if (builder_push_printf(&builder, "--max-count=%zu", requested) != 0) {
        goto oom;
    }
    if (offset > 0 && builder_push_printf(&builder, "--skip=%zu", offset) != 0) {
        goto oom;
    }
    if (builder_push_scope(&builder, options) != 0) {
        goto oom;
    }
    if (builder_finish(&builder) != 0) {
        goto oom;
    }
    *argc_out = builder.count - 1;
    return builder.items;

oom:
    builder_free_all(&builder);
    return NULL;
}

char **pg_log_build_count_argv(const PgLogOptions *options, size_t *argc_out)
{
    struct argv_builder builder;

    memset(&builder, 0, sizeof(builder));
    if (builder_push(&builder, "git") != 0 ||
        builder_push(&builder, "--no-pager") != 0 ||
        builder_push(&builder, "rev-list") != 0 ||
        builder_push(&builder, "--count") != 0) {
        goto oom;
    }
    if (builder_push_scope(&builder, options) != 0) {
        goto oom;
    }
    if (builder_finish(&builder) != 0) {
        goto oom;
    }
    *argc_out = builder.count - 1;
    return builder.items;

oom:
    builder_free_all(&builder);
    return NULL;
}

/* First line of captured stderr, sanitized and clipped for display. */
static char *first_error_line(const char *error_output, size_t error_len)
{
    size_t length = 0;
    char *line;
    char *clean;

    while (length < error_len && error_output[length] != '\n') {
        length++;
    }
    line = malloc(length + 1);
    if (!line) {
        return NULL;
    }
    memcpy(line, error_output, length);
    line[length] = '\0';
    clean = pg_text_clip(line, 240);
    free(line);
    return clean;
}

static int run_and_report(char *const argv[], size_t max_output,
                          PgGitResult *result, const char *action,
                          char **error_out)
{
    int status = pg_git_run(argv, max_output, PG_LOG_MAX_ERROR_BYTES, result);

    if (status == PG_GIT_OK) {
        return 0;
    }
    if (status == PG_GIT_OUTPUT_TOO_LARGE) {
        set_error(error_out, "%s output exceeded size limit", action);
    } else if (status == PG_GIT_OUT_OF_MEMORY) {
        set_error(error_out, "out of memory while running %s", action);
    } else {
        set_error(error_out, "could not run git (is git installed?)");
    }
    return -1;
}

static int git_failure_message(const PgGitResult *result, const char *action,
                               char **error_out)
{
    char *line = NULL;

    if (result->error_output && result->error_len > 0) {
        line = first_error_line(result->error_output, result->error_len);
    }
    if (result->signal_number) {
        set_error(error_out, "%s terminated by signal %d%s%s", action,
                  result->signal_number, line ? ": " : "",
                  line ? line : "");
    } else if (line && line[0] != '\0') {
        set_error(error_out, "%s", line);
    } else {
        set_error(error_out, "%s failed (exit %d)", action,
                  result->exit_code);
    }
    free(line);
    return -1;
}

int pg_log_fetch_page(const PgLogOptions *options, size_t offset,
                      PgPage *page, char **error_out)
{
    size_t requested = 0;
    size_t argc = 0;
    char **argv;
    PgGitResult result;
    int status;

    pg_page_init(page);
    if (error_out) {
        *error_out = NULL;
    }
    if (!pg_log_page_request(options, offset, &requested)) {
        page->has_more = 0;
        return 0;
    }
    argv = pg_log_build_argv(options, offset, requested, &argc);
    if (!argv) {
        set_error(error_out, "out of memory");
        return -1;
    }
    status = run_and_report(argv, PG_LOG_MAX_OUTPUT_BYTES, &result,
                            "git log", error_out);
    pg_log_free_argv(argv, argc);
    if (status != 0) {
        pg_git_result_free(&result);
        return -1;
    }
    if (!result.exit_code_valid || result.exit_code != 0 ||
        result.signal_number) {
        int rc = git_failure_message(&result, "git log", error_out);
        pg_git_result_free(&result);
        return rc;
    }
    status = pg_log_parse_output(result.output, result.output_len,
                                 options->graph, page);
    pg_git_result_free(&result);
    if (status == -2) {
        pg_page_free(page);
        set_error(error_out, "out of memory while parsing git log output");
        return -1;
    }
    if (status != 0) {
        pg_page_free(page);
        set_error(error_out, "could not parse git log output");
        return -1;
    }
    if (page->commit_count == requested &&
        (options->max_count < 0 ||
         (long long)(offset + page->commit_count) < options->max_count)) {
        page->has_more = 1;
    } else {
        page->has_more = 0;
    }
    return 0;
}

int pg_log_count_commits(const PgLogOptions *options, long long *count_out,
                         char **error_out)
{
    size_t argc = 0;
    char **argv;
    PgGitResult result;
    int status;
    long long counted;

    if (error_out) {
        *error_out = NULL;
    }
    *count_out = 0;
    argv = pg_log_build_count_argv(options, &argc);
    if (!argv) {
        set_error(error_out, "out of memory");
        return -1;
    }
    status = run_and_report(argv, 4096, &result, "git rev-list", error_out);
    pg_log_free_argv(argv, argc);
    if (status != 0) {
        pg_git_result_free(&result);
        return -1;
    }
    if (!result.exit_code_valid || result.exit_code != 0 ||
        result.signal_number) {
        int rc = git_failure_message(&result, "git rev-list", error_out);
        pg_git_result_free(&result);
        return rc;
    }
    if (parse_count_value(result.output, &counted) != 0) {
        /* rev-list output ends with a newline; parse_count_value is strict,
         * so trim a single trailing newline first. */
        size_t length = result.output_len;
        char trimmed[64];
        if (length > 0 && result.output[length - 1] == '\n') {
            length--;
        }
        if (length == 0 || length >= sizeof(trimmed) ||
            parse_count_value((memcpy(trimmed, result.output, length),
                               trimmed[length] = '\0', trimmed),
                              &counted) != 0) {
            pg_git_result_free(&result);
            set_error(error_out, "could not parse git rev-list count");
            return -1;
        }
    }
    pg_git_result_free(&result);
    if (options->max_count >= 0 && counted > options->max_count) {
        counted = options->max_count;
    }
    *count_out = counted;
    return 0;
}

int pg_log_repository_has_no_commits(void)
{
    PgGitResult result;
    char *argv[] = {"git", "--no-pager", "rev-list", "--all", "-n", "1",
                    NULL};
    int status;
    int has_no_commits;

    status = pg_git_run(argv, 4096, PG_LOG_MAX_ERROR_BYTES, &result);
    if (status != PG_GIT_OK || !result.exit_code_valid ||
        result.exit_code != 0 || result.signal_number) {
        pg_git_result_free(&result);
        return -1;
    }
    has_no_commits = (result.output_len == 0);
    pg_git_result_free(&result);
    return has_no_commits ? 1 : 0;
}
