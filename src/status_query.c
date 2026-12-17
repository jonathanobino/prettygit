#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700

#include "status_query.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "git_argv.h"
#include "git_error.h"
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
    pg_free_argv(argv, argc);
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
        pg_set_error(error_out, "out of memory");
        return -1;
    }
    git_status = pg_git_run(argv, PG_STATUS_MAX_OUTPUT_BYTES,
                            PG_STATUS_MAX_ERROR_BYTES, &result);
    pg_status_free_argv(argv, argc);
    if (git_status != PG_GIT_OK) {
        if (git_status == PG_GIT_OUTPUT_TOO_LARGE) {
            pg_set_error(error_out,
                      "git status output exceeded size limit (%u bytes)",
                      PG_STATUS_MAX_OUTPUT_BYTES);
        } else if (git_status == PG_GIT_OUT_OF_MEMORY) {
            pg_set_error(error_out, "out of memory while running git status");
        } else {
            pg_set_error(error_out, "could not run git (is git installed?)");
        }
        pg_git_result_free(&result);
        return -1;
    }
    if (!result.exit_code_valid || result.exit_code != 0 ||
        result.signal_number) {
        char *line = NULL;
        if (result.error_len > 0 && result.error_output) {
            line = pg_first_error_line(result.error_output, result.error_len);
        }
        if (result.signal_number) {
            pg_set_error(error_out, "git status terminated by signal %d", result.signal_number);
        } else if (line && line[0] != '\0') {
            pg_set_error(error_out, "%s", line);
        } else {
            pg_set_error(error_out, "git status failed (exit %d)",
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
        pg_set_error(error_out, "out of memory while parsing git status output");
        return -1;
    }
    if (parse_status == -3) {
        pg_status_free(status);
        pg_set_error(error_out, "git status has too many entries (limit %d)",
                  PG_STATUS_MAX_ENTRIES);
        return -1;
    }
    if (parse_status != 0) {
        pg_status_free(status);
        pg_set_error(error_out, "could not parse git status output");
        return -1;
    }
    return 0;
}

void pg_branch_fetch(PgStatus *branch)
{
    char *args[] = {"git", "--no-pager", "rev-parse", "HEAD",
                    "--symbolic-full-name", "HEAD", NULL};
    char *symbolic[] = {"git", "--no-pager", "symbolic-ref", "-q", "HEAD", NULL};
    PgGitResult result;
    const char *ref = NULL;

    pg_status_init(branch);
    /* Resolve the object and full ref together, without scanning the worktree.
     * Full refs avoid ambiguity when a tag has the same name as a branch. */
    if (pg_git_run(args, 8192, 4096, &result) == PG_GIT_OK &&
        result.exit_code_valid) {
        if (result.exit_code == 0) {
            char *end = strchr(result.output, '\n');
            if (end) {
                *end = '\0';
                ref = end + 1;
                if (strcmp(ref, "HEAD\n") == 0) {
                    branch->detached = 1;
                    branch->oid = strdup(result.output);
                }
            }
        } else {
            /* Unborn HEAD still has a symbolic target. */
            pg_git_result_free(&result);
            if (pg_git_run(symbolic, 8192, 4096, &result) == PG_GIT_OK &&
                result.exit_code_valid && result.exit_code == 0) {
                ref = result.output;
                branch->unborn = 1;
            }
        }
    }
    if (ref && strncmp(ref, "refs/heads/", 11) == 0) {
        ref += 11;
        branch->head = strndup(ref, strcspn(ref, "\n"));
    }
    pg_git_result_free(&result);
}
