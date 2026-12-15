#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700

#include "inspect_query.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "git_process.h"
#include "text_util.h"

/* Show format fields (US-separated, RS-terminated):
 * %H %P %an %ae %ct %D %s then %B (the rest, may contain US/RS/newlines). */
#define PG_INSPECT_FORMAT \
    "--format=%H%x1f%P%x1f%an%x1f%ae%x1f%ct%x1f%D%x1f%s%x1f%B%x1e"

void pg_commit_info_init(PgCommitInfo *info)
{
    memset(info, 0, sizeof(*info));
}

void pg_commit_info_free(PgCommitInfo *info)
{
    size_t i;

    if (!info) {
        return;
    }
    free(info->full_hash);
    free(info->subject);
    free(info->author);
    free(info->email);
    free(info->decorations);
    free(info->message);
    for (i = 0; i < info->parent_count; i++) {
        free(info->parents[i]);
    }
    free(info->parents);
    pg_commit_info_init(info);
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

static char *dup_range(const char *start, size_t length)
{
    char *copy = malloc(length + 1);
    if (!copy) {
        return NULL;
    }
    memcpy(copy, start, length);
    copy[length] = '\0';
    return copy;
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
    if (builder->count + 2 >= builder->cap) {
        size_t new_cap = builder->cap ? builder->cap * 2 : 8;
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
    return builder_push_owned(builder, dup_string(string));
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

static char **builder_finish(struct argv_builder *builder, size_t *argc_out)
{
    if (builder->count + 1 >= builder->cap) {
        size_t new_cap = builder->cap ? builder->cap * 2 : 8;
        char **new_items = realloc(builder->items, new_cap * sizeof(char *));
        if (!new_items) {
            builder_free_all(builder);
            return NULL;
        }
        builder->items = new_items;
        builder->cap = new_cap;
    }
    builder->items[builder->count] = NULL;
    *argc_out = builder->count;
    return builder->items;
}

void pg_inspect_free_argv(char **argv, size_t argc)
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

char **pg_inspect_build_revparse_argv(const char *revision, size_t *argc_out)
{
    struct argv_builder builder;
    char *target;
    size_t revision_len = strlen(revision);
    int fail = 0;

    memset(&builder, 0, sizeof(builder));
    target = malloc(revision_len + sizeof("^{commit}"));
    if (!target) {
        return NULL;
    }
    memcpy(target, revision, revision_len);
    memcpy(target + revision_len, "^{commit}",
           sizeof("^{commit}"));
    fail |= builder_push(&builder, "git") != 0;
    fail |= builder_push(&builder, "--no-pager") != 0;
    fail |= builder_push(&builder, "rev-parse") != 0;
    fail |= builder_push(&builder, "--verify") != 0;
    fail |= builder_push(&builder, "--quiet") != 0;
    fail |= builder_push_owned(&builder, target) != 0;
    if (fail) {
        builder_free_all(&builder);
        return NULL;
    }
    return builder_finish(&builder, argc_out);
}

char **pg_inspect_build_show_argv(const char *full_hash, size_t *argc_out)
{
    struct argv_builder builder;
    int fail = 0;

    memset(&builder, 0, sizeof(builder));
    fail |= builder_push(&builder, "git") != 0;
    fail |= builder_push(&builder, "--no-pager") != 0;
    fail |= builder_push(&builder, "show") != 0;
    fail |= builder_push(&builder, "-s") != 0;
    fail |= builder_push(&builder, "--no-ext-diff") != 0;
    fail |= builder_push(&builder, "--no-textconv") != 0;
    fail |= builder_push(&builder, "--color=never") != 0;
    fail |= builder_push(&builder, PG_INSPECT_FORMAT) != 0;
    fail |= builder_push(&builder, full_hash) != 0;
    if (fail) {
        builder_free_all(&builder);
        return NULL;
    }
    return builder_finish(&builder, argc_out);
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

static int parse_timestamp_field(const char *start, size_t length,
                                  long long *out)
{
    char buffer[32];
    char *end = NULL;
    long long value;
    size_t i;

    if (length == 0 || length >= sizeof(buffer)) {
        return -1;
    }
    memcpy(buffer, start, length);
    buffer[length] = '\0';
    i = buffer[0] == '-' ? 1 : 0;
    if (buffer[i] == '\0') {
        return -1;
    }
    for (; buffer[i] != '\0'; i++) {
        if (buffer[i] < '0' || buffer[i] > '9') {
            return -1;
        }
    }
    errno = 0;
    value = strtoll(buffer, &end, 10);
    if (errno != 0 || !end || *end != '\0') {
        return -1;
    }
    *out = value;
    return 0;
}

int pg_commit_info_parse_output(const char *data, size_t len,
                                PgCommitInfo *info)
{
    const char *field_starts[7];
    size_t field_lengths[7];
    size_t field_count = 0;
    size_t segment_start = 0;
    size_t end = len;
    size_t i;
    const char *message_start;
    size_t message_len;

    if (!data || !info) {
        return -1;
    }
    pg_commit_info_init(info);
    /* Strip one trailing newline, then the RS record terminator. */
    if (end > 0 && data[end - 1] == '\n') {
        end--;
    }
    if (end == 0 || data[end - 1] != '\x1e') {
        return -1;
    }
    end--;
    for (i = 0; i <= end; i++) {
        if (i == end || data[i] == '\x1f') {
            if (field_count >= 7) {
                break;
            }
            field_starts[field_count] = data + segment_start;
            field_lengths[field_count] = i - segment_start;
            field_count++;
            segment_start = i + 1;
        }
    }
    if (field_count != 7) {
        return -1;
    }
    message_start = data + segment_start;
    message_len = end - segment_start;
    if (field_lengths[0] == 0 ||
        parse_timestamp_field(field_starts[4], field_lengths[4],
                              &info->timestamp) != 0) {
        pg_commit_info_free(info);
        return -1;
    }
    info->full_hash = dup_range(field_starts[0], field_lengths[0]);
    info->author = dup_range(field_starts[2], field_lengths[2]);
    info->email = dup_range(field_starts[3], field_lengths[3]);
    info->decorations = dup_range(field_starts[5], field_lengths[5]);
    info->subject = dup_range(field_starts[6], field_lengths[6]);
    info->message = dup_range(message_start, message_len);
    if (!info->full_hash || !info->author || !info->email ||
        !info->decorations || !info->subject || !info->message) {
        pg_commit_info_free(info);
        return -2;
    }
    /* Field 1 is the space-separated parent list (possibly empty). */
    if (field_lengths[1] > 0) {
        const char *pos = field_starts[1];
        size_t remaining = field_lengths[1];
        while (remaining > 0) {
            const char *space = memchr(pos, ' ', remaining);
            size_t token_len = space ? (size_t)(space - pos) : remaining;
            char **new_parents;
            if (token_len == 0) {
                pg_commit_info_free(info);
                return -1;
            }
            new_parents = realloc(info->parents,
                                  (info->parent_count + 1) * sizeof(char *));
            if (!new_parents) {
                pg_commit_info_free(info);
                return -2;
            }
            info->parents = new_parents;
            info->parents[info->parent_count] =
                dup_range(pos, token_len);
            if (!info->parents[info->parent_count]) {
                pg_commit_info_free(info);
                return -2;
            }
            info->parent_count++;
            if (!space) {
                break;
            }
            pos = space + 1;
            remaining -= token_len + 1;
        }
    }
    return 0;
}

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

int pg_commit_info_fetch(const char *revision, PgCommitInfo *info,
                         char **error_out)
{
    size_t argc = 0;
    char **argv;
    PgGitResult result;
    int status;
    char *full_hash;
    size_t hash_len;

    pg_commit_info_init(info);
    if (error_out) {
        *error_out = NULL;
    }
    if (!revision_is_valid(revision)) {
        set_error(error_out, "invalid revision");
        return -1;
    }
    argv = pg_inspect_build_revparse_argv(revision, &argc);
    if (!argv) {
        set_error(error_out, "out of memory");
        return -1;
    }
    status = pg_git_run(argv, 4096, PG_INSPECT_MAX_ERROR_BYTES, &result);
    pg_inspect_free_argv(argv, argc);
    if (status != PG_GIT_OK) {
        pg_git_result_free(&result);
        set_error(error_out, status == PG_GIT_OUT_OF_MEMORY
                                 ? "out of memory"
                                 : "could not run git (is git installed?)");
        return -1;
    }
    if (!result.exit_code_valid || result.exit_code != 0 ||
        result.signal_number || result.output_len == 0) {
        /* --quiet suppresses rev-parse's own message; keep this generic
         * (and free of untrusted revision text). */
        set_error(error_out, "unknown revision");
        pg_git_result_free(&result);
        return -1;
    }
    hash_len = result.output_len;
    while (hash_len > 0 && (result.output[hash_len - 1] == '\n' ||
                            result.output[hash_len - 1] == '\r')) {
        hash_len--;
    }
    full_hash = dup_range(result.output, hash_len);
    pg_git_result_free(&result);
    if (!full_hash) {
        set_error(error_out, "out of memory");
        return -1;
    }
    if (hash_len == 0 || memchr(full_hash, ' ', hash_len) != NULL) {
        free(full_hash);
        set_error(error_out, "unknown revision");
        return -1;
    }

    argv = pg_inspect_build_show_argv(full_hash, &argc);
    if (!argv) {
        free(full_hash);
        set_error(error_out, "out of memory");
        return -1;
    }
    status = pg_git_run(argv, PG_INSPECT_MAX_OUTPUT_BYTES,
                        PG_INSPECT_MAX_ERROR_BYTES, &result);
    pg_inspect_free_argv(argv, argc);
    if (status != PG_GIT_OK) {
        free(full_hash);
        pg_git_result_free(&result);
        if (status == PG_GIT_OUTPUT_TOO_LARGE) {
            set_error(error_out, "commit message too large to display");
        } else if (status == PG_GIT_OUT_OF_MEMORY) {
            set_error(error_out, "out of memory");
        } else {
            set_error(error_out, "could not run git (is git installed?)");
        }
        return -1;
    }
    if (!result.exit_code_valid || result.exit_code != 0 ||
        result.signal_number) {
        char *line = NULL;
        if (result.error_len > 0 && result.error_output) {
            line = first_error_line(result.error_output, result.error_len);
        }
        if (line && line[0] != '\0') {
            set_error(error_out, "%s", line);
        } else {
            set_error(error_out, "could not inspect commit");
        }
        free(line);
        free(full_hash);
        pg_git_result_free(&result);
        return -1;
    }
    status = pg_commit_info_parse_output(result.output, result.output_len,
                                         info);
    pg_git_result_free(&result);
    free(full_hash);
    if (status == -2) {
        pg_commit_info_free(info);
        set_error(error_out, "out of memory");
        return -1;
    }
    if (status != 0) {
        pg_commit_info_free(info);
        set_error(error_out, "could not parse commit information");
        return -1;
    }
    return 0;
}
