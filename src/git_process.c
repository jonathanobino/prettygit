#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700

#include "git_process.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

static const char *const forced_env[] = {
    "GIT_OPTIONAL_LOCKS=0",
    "GIT_TERMINAL_PROMPT=0",
    "GIT_NO_LAZY_FETCH=1",
    "GIT_PAGER=cat",
};

static int env_name_matches(const char *entry, const char *name)
{
    size_t name_len = strlen(name);
    return strncmp(entry, name, name_len) == 0 && entry[name_len] == '=';
}

/* Build an environment array: inherited variables except the forced names,
 * followed by the forced values. Only the array is allocated. */
static char **build_child_env(size_t *count_out)
{
    static const char *const forced_names[] = {
        "GIT_OPTIONAL_LOCKS", "GIT_TERMINAL_PROMPT", "GIT_NO_LAZY_FETCH",
        "GIT_PAGER",
    };
    size_t inherited = 0;
    size_t total;
    size_t i;
    size_t out_index = 0;
    char **env;

    while (environ && environ[inherited]) {
        inherited++;
    }
    total = inherited + (sizeof(forced_env) / sizeof(forced_env[0])) + 1;
    env = malloc(total * sizeof(char *));
    if (!env) {
        return NULL;
    }
    for (i = 0; i < inherited; i++) {
        size_t n;
        int skip = 0;
        for (n = 0; n < sizeof(forced_names) / sizeof(forced_names[0]); n++) {
            if (env_name_matches(environ[i], forced_names[n])) {
                skip = 1;
                break;
            }
        }
        if (!skip) {
            env[out_index++] = environ[i];
        }
    }
    for (i = 0; i < sizeof(forced_env) / sizeof(forced_env[0]); i++) {
        env[out_index++] = (char *)forced_env[i];
    }
    env[out_index] = NULL;
    *count_out = out_index;
    return env;
}

struct capture {
    char *data;
    size_t len;
    size_t cap;
};

/* Append; returns 0 or -1 on OOM. */
static int capture_append(struct capture *capture, const char *bytes,
                          size_t count)
{
    if (capture->len + count + 1 > capture->cap) {
        size_t new_cap = capture->cap ? capture->cap : 256;
        char *new_data;
        while (new_cap < capture->len + count + 1) {
            if (new_cap > (size_t)-1 / 2) {
                return -1;
            }
            new_cap *= 2;
        }
        new_data = realloc(capture->data, new_cap);
        if (!new_data) {
            return -1;
        }
        capture->data = new_data;
        capture->cap = new_cap;
    }
    memcpy(capture->data + capture->len, bytes, count);
    capture->len += count;
    capture->data[capture->len] = '\0';
    return 0;
}

static void close_fd(int fd)
{
    if (fd >= 0) {
        close(fd);
    }
}

/* Keep pipe/device descriptors out of concurrent child processes: another
 * worker thread may posix_spawn while a parent thread is between pipe() and
 * posix_spawn(), and would otherwise inherit our pipe ends (holding them
 * open after the intended child exits). */
static int mark_cloexec(int fd)
{
    int flags = fcntl(fd, F_GETFD);

    if (flags < 0 || fcntl(fd, F_SETFD, flags | FD_CLOEXEC) < 0) {
        return -1;
    }
    return 0;
}

static int mark_pipe_cloexec(int pipe_fds[2])
{
    return mark_cloexec(pipe_fds[0]) == 0 && mark_cloexec(pipe_fds[1]) == 0
               ? 0
               : -1;
}

void pg_git_result_init(PgGitResult *result)
{
    memset(result, 0, sizeof(*result));
}

void pg_git_result_free(PgGitResult *result)
{
    if (!result) {
        return;
    }
    free(result->output);
    free(result->error_output);
    pg_git_result_init(result);
}

static int run_process(char *const argv[], const char *input,
                       size_t input_len, size_t max_output,
                       size_t max_error, PgGitResult *result,
                       const atomic_bool *cancel, int cancel_fd)
{
    int output_pipe[2] = {-1, -1};
    int error_pipe[2] = {-1, -1};
    int input_pipe[2] = {-1, -1};
    posix_spawn_file_actions_t actions;
    char **child_env = NULL;
    size_t child_env_count = 0;
    pid_t pid = 0;
    int spawn_status;
    struct capture out_capture;
    struct capture err_capture;
    int out_open = 1;
    int err_open = 1;
    int in_open = 0;
    size_t input_written = 0;
    int too_large = 0;
    int out_of_memory = 0;
    int io_error = 0;
    int cancelled = 0;
    struct sigaction old_pipe_action;
    int pipe_ignored = 0;
    char chunk[8192];

    pg_git_result_init(result);
    out_capture.data = NULL;
    out_capture.len = 0;
    out_capture.cap = 0;
    err_capture.data = NULL;
    err_capture.len = 0;
    err_capture.cap = 0;

    if (!argv || !argv[0]) {
        return PG_GIT_SPAWN_FAILED;
    }
    if (!input) {
        input_len = 0;
    }
    if (pipe(output_pipe) != 0 || pipe(error_pipe) != 0 ||
        mark_pipe_cloexec(output_pipe) != 0 ||
        mark_pipe_cloexec(error_pipe) != 0) {
        close_fd(output_pipe[0]);
        close_fd(output_pipe[1]);
        close_fd(error_pipe[0]);
        close_fd(error_pipe[1]);
        return PG_GIT_SPAWN_FAILED;
    }
    if (input_len > 0 &&
        (pipe(input_pipe) != 0 || mark_pipe_cloexec(input_pipe) != 0)) {
        close_fd(output_pipe[0]);
        close_fd(output_pipe[1]);
        close_fd(error_pipe[0]);
        close_fd(error_pipe[1]);
        close_fd(input_pipe[0]);
        close_fd(input_pipe[1]);
        return PG_GIT_SPAWN_FAILED;
    }

    child_env = build_child_env(&child_env_count);
    if (!child_env) {
        close_fd(output_pipe[0]);
        close_fd(output_pipe[1]);
        close_fd(error_pipe[0]);
        close_fd(error_pipe[1]);
        close_fd(input_pipe[0]);
        close_fd(input_pipe[1]);
        return PG_GIT_OUT_OF_MEMORY;
    }

    if (posix_spawn_file_actions_init(&actions) != 0) {
        free(child_env);
        close_fd(output_pipe[0]);
        close_fd(output_pipe[1]);
        close_fd(error_pipe[0]);
        close_fd(error_pipe[1]);
        close_fd(input_pipe[0]);
        close_fd(input_pipe[1]);
        return PG_GIT_SPAWN_FAILED;
    }
    posix_spawn_file_actions_adddup2(&actions, output_pipe[1], STDOUT_FILENO);
    posix_spawn_file_actions_adddup2(&actions, error_pipe[1], STDERR_FILENO);
    if (input_len > 0) {
        posix_spawn_file_actions_adddup2(&actions, input_pipe[0],
                                         STDIN_FILENO);
    }
    if (output_pipe[0] > STDERR_FILENO) {
        posix_spawn_file_actions_addclose(&actions, output_pipe[0]);
    }
    if (output_pipe[1] > STDERR_FILENO) {
        posix_spawn_file_actions_addclose(&actions, output_pipe[1]);
    }
    if (error_pipe[0] > STDERR_FILENO) {
        posix_spawn_file_actions_addclose(&actions, error_pipe[0]);
    }
    if (error_pipe[1] > STDERR_FILENO) {
        posix_spawn_file_actions_addclose(&actions, error_pipe[1]);
    }
    if (input_pipe[0] > STDERR_FILENO) {
        posix_spawn_file_actions_addclose(&actions, input_pipe[0]);
    }
    if (input_pipe[1] > STDERR_FILENO) {
        posix_spawn_file_actions_addclose(&actions, input_pipe[1]);
    }
    spawn_status = posix_spawnp(&pid, argv[0], &actions, NULL, argv, child_env);
    posix_spawn_file_actions_destroy(&actions);
    free(child_env);
    close_fd(output_pipe[1]);
    close_fd(error_pipe[1]);
    if (input_len > 0) {
        close_fd(input_pipe[0]);
        input_pipe[0] = -1;
    }
    if (spawn_status != 0) {
        close_fd(output_pipe[0]);
        close_fd(error_pipe[0]);
        close_fd(input_pipe[1]);
        return PG_GIT_SPAWN_FAILED;
    }
    if (input_len > 0) {
        int flags = fcntl(input_pipe[1], F_GETFL, 0);

        if (flags < 0 ||
            fcntl(input_pipe[1], F_SETFL, flags | O_NONBLOCK) < 0) {
            io_error = 1;
            close_fd(input_pipe[1]);
            input_pipe[1] = -1;
        } else {
            struct sigaction ignore_action;

            memset(&ignore_action, 0, sizeof(ignore_action));
            ignore_action.sa_handler = SIG_IGN;
            sigemptyset(&ignore_action.sa_mask);
            sigaction(SIGPIPE, &ignore_action, &old_pipe_action);
            pipe_ignored = 1;
            in_open = 1;
        }
    }

    while (out_open || err_open || in_open) {
        struct pollfd fds[4];
        nfds_t nfds = 0;
        size_t out_index = 0;
        size_t err_index = 0;
        size_t in_index = 0;
        int wake_index = -1;
        int poll_status;

        if (in_open && input_written >= input_len) {
            close_fd(input_pipe[1]);
            input_pipe[1] = -1;
            in_open = 0;
        }
        if (cancel && atomic_load(cancel)) {
            kill(pid, SIGKILL);
            cancelled = 1;
            break;
        }
        if (out_open) {
            out_index = nfds;
            fds[nfds].fd = output_pipe[0];
            fds[nfds].events = POLLIN;
            fds[nfds].revents = 0;
            nfds++;
        }
        if (err_open) {
            err_index = nfds;
            fds[nfds].fd = error_pipe[0];
            fds[nfds].events = POLLIN;
            fds[nfds].revents = 0;
            nfds++;
        }
        if (in_open) {
            in_index = nfds;
            fds[nfds].fd = input_pipe[1];
            fds[nfds].events = POLLOUT;
            fds[nfds].revents = 0;
            nfds++;
        }
        if (cancel && cancel_fd >= 0) {
            wake_index = (int)nfds;
            fds[nfds].fd = cancel_fd;
            fds[nfds].events = POLLIN;
            fds[nfds].revents = 0;
            nfds++;
        }
        if (nfds == 0) {
            break;
        }
        poll_status = poll(fds, nfds, cancel ? 100 : -1);
        if (poll_status < 0) {
            if (errno == EINTR) {
                continue;
            }
            io_error = 1;
            kill(pid, SIGKILL);
            break;
        }
        if (wake_index >= 0 &&
            (fds[wake_index].revents & (POLLIN | POLLHUP | POLLERR))) {
            char drain[64];
            ssize_t ignored = read(cancel_fd, drain, sizeof(drain));
            (void)ignored;
        }
        if (cancel && atomic_load(cancel)) {
            kill(pid, SIGKILL);
            cancelled = 1;
            break;
        }
        if (in_open && (fds[in_index].revents &
                        (POLLOUT | POLLERR | POLLHUP | POLLNVAL))) {
            int revents = fds[in_index].revents;
            size_t remaining = input_len - input_written;
            ssize_t written = -1;
            int write_error = 0;

            if (revents & POLLOUT) {
                written = write(input_pipe[1], input + input_written,
                                remaining);
                if (written < 0) {
                    write_error = errno;
                }
            }
            if (written > 0) {
                input_written += (size_t)written;
            } else if (revents & (POLLERR | POLLHUP | POLLNVAL)) {
                /* Reader closed or pipe is invalid: never reuse stale errno
                 * from a previous operation to decide whether to retry. */
                close_fd(input_pipe[1]);
                input_pipe[1] = -1;
                in_open = 0;
            } else if (written == 0) {
                close_fd(input_pipe[1]);
                input_pipe[1] = -1;
                in_open = 0;
            } else if (write_error == EINTR) {
                /* retry on the next poll */
            } else if (write_error == EAGAIN ||
                       write_error == EWOULDBLOCK) {
                /* pipe full: wait for POLLOUT again */
            } else if (write_error == EPIPE) {
                close_fd(input_pipe[1]);
                input_pipe[1] = -1;
                in_open = 0;
            } else {
                io_error = 1;
                close_fd(input_pipe[1]);
                input_pipe[1] = -1;
                in_open = 0;
            }
        }
        if (out_open && (fds[out_index].revents & (POLLIN | POLLHUP | POLLERR))) {
            ssize_t count = read(output_pipe[0], chunk, sizeof(chunk));
            if (count > 0) {
                if (!too_large && !out_of_memory) {
                    if (out_capture.len + (size_t)count > max_output) {
                        too_large = 1;
                        kill(pid, SIGKILL);
                    } else if (capture_append(&out_capture, chunk,
                                               (size_t)count) != 0) {
                        out_of_memory = 1;
                        kill(pid, SIGKILL);
                    }
                }
            } else if (count == 0) {
                out_open = 0;
                close_fd(output_pipe[0]);
                output_pipe[0] = -1;
            } else if (errno != EINTR) {
                out_open = 0;
                close_fd(output_pipe[0]);
                output_pipe[0] = -1;
                io_error = 1;
            }
        }
        if (err_open && (fds[err_index].revents & (POLLIN | POLLHUP | POLLERR))) {
            ssize_t count = read(error_pipe[0], chunk, sizeof(chunk));
            if (count > 0) {
                if (!out_of_memory && err_capture.len < max_error) {
                    size_t room = max_error - err_capture.len;
                    size_t take = (size_t)count < room ? (size_t)count : room;
                    if (capture_append(&err_capture, chunk, take) != 0) {
                        out_of_memory = 1;
                        kill(pid, SIGKILL);
                    }
                    if ((size_t)count > room) {
                        result->error_truncated = 1;
                    }
                } else {
                    result->error_truncated = 1;
                }
            } else if (count == 0) {
                err_open = 0;
                close_fd(error_pipe[0]);
                error_pipe[0] = -1;
            } else if (errno != EINTR) {
                err_open = 0;
                close_fd(error_pipe[0]);
                error_pipe[0] = -1;
                io_error = 1;
            }
        }
    }
    close_fd(output_pipe[0]);
    close_fd(error_pipe[0]);
    close_fd(input_pipe[1]);
    if (pipe_ignored) {
        sigaction(SIGPIPE, &old_pipe_action, NULL);
    }

    {
        int status = 0;
        pid_t waited;
        do {
            waited = waitpid(pid, &status, 0);
        } while (waited < 0 && errno == EINTR);
        if (waited == pid) {
            if (WIFEXITED(status)) {
                result->exit_code = WEXITSTATUS(status);
                result->exit_code_valid = 1;
            } else if (WIFSIGNALED(status)) {
                result->signal_number = WTERMSIG(status);
            }
        }
    }

    /* Guarantee NUL-terminated captures even when nothing was read. */
    if (!out_capture.data) {
        out_capture.data = malloc(1);
        if (out_capture.data) {
            out_capture.data[0] = '\0';
        } else if (!too_large) {
            out_of_memory = 1;
        }
    }
    if (!err_capture.data) {
        err_capture.data = malloc(1);
        if (err_capture.data) {
            err_capture.data[0] = '\0';
        } else if (!too_large) {
            out_of_memory = 1;
        }
    }
    result->output = too_large ? NULL : out_capture.data;
    if (too_large) {
        free(out_capture.data);
        result->output_len = 0;
    } else {
        result->output_len = out_capture.len;
    }
    result->error_output = err_capture.data;
    result->error_len = err_capture.len;

    if (cancelled) {
        return PG_GIT_CANCELLED;
    }
    if (out_of_memory) {
        return PG_GIT_OUT_OF_MEMORY;
    }
    if (too_large) {
        return PG_GIT_OUTPUT_TOO_LARGE;
    }
    if (io_error && !result->exit_code_valid && !result->signal_number) {
        return PG_GIT_SPAWN_FAILED;
    }
    return PG_GIT_OK;
}

int pg_git_run(char *const argv[], size_t max_output, size_t max_error,
               PgGitResult *result)
{
    return run_process(argv, NULL, 0, max_output, max_error, result, NULL, -1);
}

int pg_git_run_with_input(char *const argv[], const char *input,
                          size_t input_len, size_t max_output,
                          size_t max_error, PgGitResult *result)
{
    return run_process(argv, input, input_len, max_output, max_error, result,
                       NULL, -1);
}

int pg_git_run_cancelable(char *const argv[], size_t max_output,
                          size_t max_error, PgGitResult *result,
                          const atomic_bool *cancel)
{
    return run_process(argv, NULL, 0, max_output, max_error, result, cancel,
                       -1);
}

int pg_git_run_cancelable_wake(char *const argv[], size_t max_output,
                               size_t max_error, PgGitResult *result,
                               const atomic_bool *cancel, int cancel_fd)
{
    return run_process(argv, NULL, 0, max_output, max_error, result, cancel,
                       cancel_fd);
}

int pg_process_write_stdin(char *const argv[], const char *input,
                           size_t input_len, int *exit_code)
{
    int input_pipe[2] = {-1, -1};
    int devnull = -1;
    posix_spawn_file_actions_t actions;
    pid_t pid = 0;
    int spawn_status;
    size_t written = 0;
    int io_error = 0;
    struct sigaction old_pipe_action;
    struct sigaction ignore_action;
    int status = 0;
    pid_t waited;

    if (exit_code) {
        *exit_code = -1;
    }
    if (!argv || !argv[0]) {
        return PG_PROCESS_SPAWN_FAILED;
    }
    if (pipe(input_pipe) != 0 || mark_pipe_cloexec(input_pipe) != 0) {
        close_fd(input_pipe[0]);
        close_fd(input_pipe[1]);
        return PG_PROCESS_SPAWN_FAILED;
    }
    devnull = open("/dev/null", O_WRONLY | O_CLOEXEC);
    if (devnull < 0) {
        close_fd(input_pipe[0]);
        close_fd(input_pipe[1]);
        return PG_PROCESS_SPAWN_FAILED;
    }
    if (posix_spawn_file_actions_init(&actions) != 0) {
        close_fd(input_pipe[0]);
        close_fd(input_pipe[1]);
        close_fd(devnull);
        return PG_PROCESS_SPAWN_FAILED;
    }
    posix_spawn_file_actions_adddup2(&actions, input_pipe[0], STDIN_FILENO);
    posix_spawn_file_actions_adddup2(&actions, devnull, STDOUT_FILENO);
    posix_spawn_file_actions_adddup2(&actions, devnull, STDERR_FILENO);
    if (input_pipe[0] > STDERR_FILENO) {
        posix_spawn_file_actions_addclose(&actions, input_pipe[0]);
    }
    if (input_pipe[1] > STDERR_FILENO) {
        posix_spawn_file_actions_addclose(&actions, input_pipe[1]);
    }
    if (devnull > STDERR_FILENO) {
        posix_spawn_file_actions_addclose(&actions, devnull);
    }
    spawn_status = posix_spawnp(&pid, argv[0], &actions, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&actions);
    close_fd(input_pipe[0]);
    close_fd(devnull);
    if (spawn_status != 0) {
        close_fd(input_pipe[1]);
        return PG_PROCESS_SPAWN_FAILED;
    }

    memset(&ignore_action, 0, sizeof(ignore_action));
    ignore_action.sa_handler = SIG_IGN;
    sigemptyset(&ignore_action.sa_mask);
    sigaction(SIGPIPE, &ignore_action, &old_pipe_action);
    while (written < input_len) {
        ssize_t count = write(input_pipe[1], input + written,
                              input_len - written);
        if (count > 0) {
            written += (size_t)count;
        } else if (count < 0 && errno == EINTR) {
            continue;
        } else {
            io_error = 1;
            break;
        }
    }
    close_fd(input_pipe[1]);
    sigaction(SIGPIPE, &old_pipe_action, NULL);

    do {
        waited = waitpid(pid, &status, 0);
    } while (waited < 0 && errno == EINTR);
    if (waited != pid) {
        return PG_PROCESS_IO_ERROR;
    }
    if (WIFEXITED(status)) {
        if (exit_code) {
            *exit_code = WEXITSTATUS(status);
        }
        if (WEXITSTATUS(status) != 0) {
            return PG_PROCESS_EXIT_NONZERO;
        }
    } else {
        return PG_PROCESS_EXIT_NONZERO;
    }
    return io_error ? PG_PROCESS_IO_ERROR : PG_PROCESS_OK;
}

int pg_clipboard_copy(const char *text)
{
#if defined(__APPLE__)
    static const char *const pbcopy_argv[] = {"pbcopy", NULL};
#else
    static const char *const wl_copy_argv[] = {"wl-copy", NULL};
    static const char *const xclip_argv[] = {"xclip", "-selection",
                                              "clipboard", NULL};
    static const char *const xsel_argv[] = {"xsel", "--clipboard", "--input",
                                            NULL};
#endif
    const char *const *candidates[4];
    size_t candidate_count = 0;
    size_t i;

    if (!text) {
        return -1;
    }
#if defined(__APPLE__)
    candidates[candidate_count++] = pbcopy_argv;
#else
    if (getenv("WAYLAND_DISPLAY")) {
        candidates[candidate_count++] = wl_copy_argv;
    }
    candidates[candidate_count++] = xclip_argv;
    candidates[candidate_count++] = xsel_argv;
#endif
    for (i = 0; i < candidate_count; i++) {
        int exit_code = -1;
        int status = pg_process_write_stdin((char *const *)candidates[i],
                                            text, strlen(text), &exit_code);
        if (status == PG_PROCESS_OK) {
            return 0;
        }
    }
    return -1;
}
