#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700

#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "app.h"
#include "log_query.h"
#include "status_query.h"

#define PRETTYGIT_VERSION "0.2.0"

static void print_usage(FILE *stream)
{
    fprintf(stream,
            "PrettyGit %s - a read-only terminal Git viewer\n"
            "\n"
            "Usage:\n"
            "  prettygit [log] [options] [revision...] [-- pathspec...]\n"
            "  prettygit status\n"
            "\n"
            "With no revision, history across all refs is shown newest-first\n"
            "(graph off, at most 500 commits initially; more load on demand).\n"
            "\n"
            "Log options:\n"
            "  --all              History across all refs (the default scope)\n"
            "  --graph            Show the commit graph\n"
            "  -n <count>         At most <count> commits (also -n<count>,\n"
            "                     --max-count <count>, --max-count=<count>)\n"
            "  --no-merges        Exclude merge commits\n"
            "  --first-parent     Follow only first parents\n"
            "  --group-by-day     Group commits under local-date headers\n"
            "                     (display only; also toggled with 'd')\n"
            "  -h, --help         Show this help\n"
            "\n"
            "Revisions and ranges keep native Git semantics, for example:\n"
            "  prettygit log HEAD\n"
            "  prettygit log main..HEAD\n"
            "  prettygit log --all -- src/\n"
            "\n"
            "Other commands:\n"
            "  status             Show branch and working tree status\n"
            "  --version          Print the version\n"
            "\n"
            "Interactively: 1/2 switch log/status, j/k or arrows navigate,\n"
            "/ searches the current view, g toggles the graph, d toggles day\n"
            "grouping, r refreshes, ? shows help, q quits.\n"
            "PrettyGit is read-only and never modifies the repository.\n",
            PRETTYGIT_VERSION);
}

static int is_version_arg(const char *arg)
{
    return strcmp(arg, "--version") == 0 || strcmp(arg, "-V") == 0;
}

static int is_help_arg(const char *arg)
{
    return strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0;
}

static int require_terminal(void)
{
    const char *term;

    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        fprintf(stderr,
                "prettygit: requires an interactive terminal "
                "(stdin and stdout must be ttys)\n");
        return 0;
    }
    term = getenv("TERM");
    if (!term || term[0] == '\0' || strcmp(term, "dumb") == 0) {
        fprintf(stderr,
                "prettygit: TERM is unset or dumb; "
                "cannot start the terminal UI\n");
        return 0;
    }
    return 1;
}

int main(int argc, char **argv)
{
    PgLogOptions options;
    PgPage initial_page;
    char *error = NULL;
    int parse_result;
    int start_index = 1;
    int want_status = 0;
    int app_result;

    setlocale(LC_ALL, "");

    if (argc > 1 && is_help_arg(argv[1])) {
        if (argc != 2) {
            fprintf(stderr, "prettygit: %s takes no further arguments\n",
                    argv[1]);
            print_usage(stderr);
            return 2;
        }
        print_usage(stdout);
        return 0;
    }
    if (argc > 1 && is_version_arg(argv[1])) {
        if (argc != 2) {
            fprintf(stderr, "prettygit: %s takes no further arguments\n",
                    argv[1]);
            print_usage(stderr);
            return 2;
        }
        printf("prettygit %s\n", PRETTYGIT_VERSION);
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "log") == 0) {
        start_index = 2;
    } else if (argc > 1 && strcmp(argv[1], "status") == 0) {
        want_status = 1;
        if (argc == 3 && is_help_arg(argv[2])) {
            print_usage(stdout);
            return 0;
        }
        if (argc != 2) {
            fprintf(stderr,
                    "prettygit status: takes no arguments in this version\n");
            fprintf(stderr,
                    "Try 'prettygit --help' for the supported commands.\n");
            return 2;
        }
    } else if (argc > 1 && argv[1][0] != '-') {
        if (strcmp(argv[1], "diff") == 0 || strcmp(argv[1], "show") == 0) {
            fprintf(stderr,
                    "prettygit %s: not available in version %s "
                    "(the log and status views are implemented)\n",
                    argv[1], PRETTYGIT_VERSION);
            return 2;
        }
        fprintf(stderr, "prettygit: unknown command: %s\n", argv[1]);
        print_usage(stderr);
        return 2;
    }
    /* A leading option (other than --help/--version above) is shorthand for
     * the log view: `prettygit --graph` behaves like `prettygit log --graph`.
     * Unsupported options are rejected by the log option parser. */

    if (want_status) {
        PgAppConfig config;
        PgStatus initial_status;

        pg_log_options_init(&options);
        if (!require_terminal()) {
            return 1;
        }
        if (pg_status_fetch(&initial_status, &error) != 0) {
            fprintf(stderr, "prettygit: %s\n",
                    error ? error : "git status failed");
            free(error);
            return 1;
        }
        memset(&config, 0, sizeof(config));
        config.log_options = &options;
        config.initial_view = PG_VIEW_STATUS;
        config.initial_status = &initial_status;
        app_result = pg_app_run(&config);
        pg_status_free(&initial_status); /* zeroed on transfer */
        return app_result;
    }

    parse_result = pg_log_parse_options(argc, argv, start_index, &options,
                                        &error);
    if (parse_result == 1) {
        pg_log_options_free(&options);
        print_usage(stdout);
        return 0;
    }
    if (parse_result != 0) {
        fprintf(stderr, "prettygit: %s\n",
                error ? error : "invalid options");
        fprintf(stderr, "Try 'prettygit --help' for the supported options.\n");
        free(error);
        return 2;
    }

    if (!require_terminal()) {
        pg_log_options_free(&options);
        return 1;
    }

    if (pg_log_fetch_page(&options, 0, &initial_page, &error) != 0) {
        if (pg_log_repository_has_no_commits() == 1) {
            /* Useful empty state instead of a bare failure. */
            PgPage empty_page;
            PgAppConfig config;
            pg_page_init(&empty_page);
            memset(&config, 0, sizeof(config));
            config.log_options = &options;
            config.initial_view = PG_VIEW_LOG;
            config.empty_repository = 1;
            config.initial_notice = error;
            config.initial_log_page = &empty_page;
            app_result = pg_app_run(&config);
            pg_page_free(&empty_page);
            free(error);
            pg_log_options_free(&options);
            return app_result;
        }
        fprintf(stderr, "prettygit: %s\n", error ? error : "git log failed");
        free(error);
        pg_log_options_free(&options);
        return 1;
    }

    {
        PgAppConfig config;
        memset(&config, 0, sizeof(config));
        config.log_options = &options;
        config.initial_view = PG_VIEW_LOG;
        config.initial_log_page = &initial_page;
        app_result = pg_app_run(&config);
    }
    pg_page_free(&initial_page); /* zeroed when ownership transferred */
    pg_log_options_free(&options);
    return app_result;
}
