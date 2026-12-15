#ifndef PRETTYGIT_GIT_PROCESS_H
#define PRETTYGIT_GIT_PROCESS_H

#include <stddef.h>

typedef struct {
    char *output;       /* NUL-terminated stdout capture */
    size_t output_len;
    char *error_output; /* NUL-terminated stderr capture (bounded) */
    size_t error_len;
    int exit_code;      /* valid when spawn succeeded and exit_code_valid */
    int exit_code_valid;
    int signal_number;  /* nonzero when terminated by a signal */
    int error_truncated;
} PgGitResult;

enum PgGitStatus {
    PG_GIT_OK = 0,            /* process ran (inspect exit_code) */
    PG_GIT_SPAWN_FAILED = 1,  /* posix_spawnp failed (e.g. git missing) */
    PG_GIT_OUTPUT_TOO_LARGE = 2,
    PG_GIT_OUT_OF_MEMORY = 3
};

/* Run argv (argv[0] is searched in PATH) without a shell, capturing stdout
 * up to max_output bytes and stderr up to max_error bytes. Both streams are
 * drained concurrently with poll() so a chatty child cannot deadlock.
 * The child environment forces read-only Git behaviour: optional locks off,
 * no terminal prompts, no lazy fetch.
 * On entry *result is zeroed by this function; free with pg_git_result_free. */
int pg_git_run(char *const argv[], size_t max_output, size_t max_error,
               PgGitResult *result);

void pg_git_result_init(PgGitResult *result);
void pg_git_result_free(PgGitResult *result);

#endif
