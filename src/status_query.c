#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700

#include "status_query.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "git_process.h"
#include "text_util.h"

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

char **pg_status_build_argv(size_t *argc_out)
{
    static const char *const args[] = {
        "git",          "--no-pager",       "status",
        "--porcelain=v2", "-z",             "--branch",
        "--untracked-files=normal", "--renames",
    };
    size_t count = sizeof(args) / sizeof(args[0]);
    char **argv = calloc(count + 1, sizeof(char *));
    size_t i;

    if (!argv) {
        return NULL;
    }
    for (i = 0; i < count; i++) {
        argv[i] = dup_string(args[i]);
        if (!argv[i]) {
            pg_status_free_argv(argv, count);
            return NULL;
        }
    }
    argv[count] = NULL;
    *argc_out = count;
    return argv;
}

void pg_status_free_argv(char **argv, size_t argc)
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

int pg_status_fetch(PgStatus *status, char **error_out)
{
    size_t argc = 0;
    char **argv;
    PgGitResult result;
    int git_status;
    int parse_status;

    pg_status_init(status);
    if (error_out) {
        *error_out = NULL;
    }
    argv = pg_status_build_argv(&argc);
    if (!argv) {
        set_error(error_out, "out of memory");
        return -1;
    }
    git_status = pg_git_run(argv, PG_STATUS_MAX_OUTPUT_BYTES,
                            PG_STATUS_MAX_ERROR_BYTES, &result);
    pg_status_free_argv(argv, argc);
    if (git_status != PG_GIT_OK) {
        if (git_status == PG_GIT_OUTPUT_TOO_LARGE) {
            set_error(error_out,
                      "git status output exceeded size limit (%u bytes)",
                      PG_STATUS_MAX_OUTPUT_BYTES);
        } else if (git_status == PG_GIT_OUT_OF_MEMORY) {
            set_error(error_out, "out of memory while running git status");
        } else {
            set_error(error_out, "could not run git (is git installed?)");
        }
        pg_git_result_free(&result);
        return -1;
    }
    if (!result.exit_code_valid || result.exit_code != 0 ||
        result.signal_number) {
        char *line = NULL;
        if (result.error_len > 0 && result.error_output) {
            line = first_error_line(result.error_output, result.error_len);
        }
        if (result.signal_number) {
            set_error(error_out, "git status terminated by signal %d", result.signal_number);
        } else if (line && line[0] != '\0') {
            set_error(error_out, "%s", line);
        } else {
            set_error(error_out, "git status failed (exit %d)",
                      result.exit_code);
        }
        free(line);
        pg_git_result_free(&result);
        return -1;
    }
    parse_status = pg_status_parse_output(result.output, result.output_len,
                                          status);
    pg_git_result_free(&result);
    if (parse_status == -2) {
        pg_status_free(status);
        set_error(error_out, "out of memory while parsing git status output");
        return -1;
    }
    if (parse_status == -3) {
        pg_status_free(status);
        set_error(error_out, "git status has too many entries (limit %d)",
                  PG_STATUS_MAX_ENTRIES);
        return -1;
    }
    if (parse_status != 0) {
        pg_status_free(status);
        set_error(error_out, "could not parse git status output");
        return -1;
    }
    return 0;
}
