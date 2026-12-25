#ifndef PRETTYGIT_GIT_PROCESS_H
#define PRETTYGIT_GIT_PROCESS_H

#include <stddef.h>
#include <stdatomic.h>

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
    PG_GIT_OUT_OF_MEMORY = 3,
    PG_GIT_CANCELLED = 4      /* *cancel was set; child killed and reaped */
};

/* Run argv (argv[0] is searched in PATH) without a shell, capturing stdout
 * up to max_output bytes and stderr up to max_error bytes. Both streams are
 * drained concurrently with poll() so a chatty child cannot deadlock.
 * The child environment forces read-only Git behaviour: optional locks off,
 * no terminal prompts, no lazy fetch.
 * On entry *result is zeroed by this function; free with pg_git_result_free. */
int pg_git_run(char *const argv[], size_t max_output, size_t max_error,
               PgGitResult *result);

/* As pg_git_run, also feeding input_len bytes to the child's stdin while
 * draining stdout/stderr (non-blocking, bounded by the caller's input). */
int pg_git_run_with_input(char *const argv[], const char *input,
                          size_t input_len, size_t max_output,
                          size_t max_error, PgGitResult *result);

/* As pg_git_run, but polls with a short timeout and kills/reaps the child
 * promptly when *cancel becomes nonzero. Used by the diff worker so the UI
 * stays responsive and superseded requests can be discarded. */
int pg_git_run_cancelable(char *const argv[], size_t max_output,
                          size_t max_error, PgGitResult *result,
                          const atomic_bool *cancel);

/* As pg_git_run_cancelable, also including a nonblocking wake fd in poll().
 * Writing a byte to its peer wakes a silent child immediately on cancel
 * instead of waiting for the periodic timeout; the fd is drained when
 * readable. Pass -1 for no wake fd. */
int pg_git_run_cancelable_wake(char *const argv[], size_t max_output,
                               size_t max_error, PgGitResult *result,
                               const atomic_bool *cancel, int cancel_fd);

void pg_git_result_init(PgGitResult *result);
void pg_git_result_free(PgGitResult *result);

/* Spawn argv with stdin fed from input (stdout/stderr to /dev/null) and
 * reap it. Returns PG_GIT_OK on exit 0, PG_GIT_SPAWN_FAILED when the
 * program cannot be started, PG_GIT_EXIT_NONZERO via *exit_code when it
 * exits nonzero or by signal. */
enum PgProcessStatus {
    PG_PROCESS_OK = 0,
    PG_PROCESS_SPAWN_FAILED = 1,
    PG_PROCESS_EXIT_NONZERO = 2,
    PG_PROCESS_IO_ERROR = 3
};
int pg_process_write_stdin(char *const argv[], const char *input,
                           size_t input_len, int *exit_code);

/* Copy text to the system clipboard (pbcopy on macOS; wl-copy/xclip/xsel
 * on Linux, in that order by availability). Returns 0 on success. */
int pg_clipboard_copy(const char *text);

#endif
