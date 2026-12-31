#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700

#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "app.h"
#include "config.h"
#include "log_query.h"
#include "status_query.h"
#include "version.h"
#include "watch.h"

static void print_usage(FILE *stream)
{
    fprintf(stream,
            "PrettyGit %s - a read-only terminal Git viewer\n"
            "\n"
            "Usage:\n"
            "  prettygit [log] [options] [revision...] [-- pathspec...]\n"
            "  prettygit status [--config FILE] [--theme NAME]\n"
            "                     [--watch|--no-watch]\n"
            "  prettygit diff [options] [revision...] [-- pathspec...]\n"
            "  prettygit show [--config FILE] [--theme NAME] [revision]\n"
            "\n"
            "With no revision, history across all refs is shown newest-first\n"
            "(graph off, at most 500 commits initially; more load on demand).\n"
            "\n"
            "Log options:\n"
            "  --all              History across all refs (the default scope)\n"
            "  --graph            Show the commit graph\n"
            "  --no-graph         Hide the commit graph\n"
            "  -n <count>         At most <count> commits (also -n<count>,\n"
            "                     --max-count <count>, --max-count=<count>)\n"
            "  --no-merges        Exclude merge commits\n"
            "  --first-parent     Follow only first parents\n"
            "  --group-by-day     Group commits under local-date headers\n"
            "                     (on by default, toggle with 'd')\n"
            "  --no-group-by-day  Start without local-date headers\n"
            "                     (toggle with 'd')\n"
            "Diff options:\n"
            "  --staged, --cached Staged changes (with at most one revision)\n"
            "  --highlight        Enable syntax highlighting in diffs\n"
            "  --no-highlight     Disable syntax highlighting in diffs\n"
            "  --untracked        List untracked files as additions in the\n"
            "                     unstaged diff (on by default)\n"
            "  --no-untracked     Exclude untracked files from the unstaged\n"
            "                     diff (listed as additions by default)\n"
            "  --watch            Auto-refresh log, status or diff (~0.5 s\n"
            "                     after relevant local changes); off by\n"
            "                     default, no fetch. Falls back to manual r\n"
            "                     with a warning when notifications are\n"
            "                     unavailable.\n"
            "  --no-watch         Disable watch mode (overrides config)\n"
            "\n"
            "Theme options (accepted by log, status, diff and show):\n"
            "  --theme NAME       Startup theme. Families: system, catppuccin,\n"
            "                     solarized, gruvbox (light/dark variant follows\n"
            "                     the detected terminal background). Specific\n"
            "                     variants pin the palette regardless of the\n"
            "                     background: catppuccin-latte, catppuccin-mocha,\n"
            "                     solarized-light, solarized-dark, gruvbox-light,\n"
            "                     gruvbox-dark. CLI --theme overrides all theme\n"
            "                     config keys; default is system.\n"
            "\n"
            "  -h, --help         Show this help\n"
            "\n"
            "Revisions and ranges keep native Git semantics, for example:\n"
            "  prettygit log HEAD\n"
            "  prettygit log main..HEAD\n"
            "  prettygit log --all -- src/\n"
            "\n"
            "Other commands:\n"
            "  status             Show branch and working tree status\n"
            "  diff               Show unstaged changes + untracked files\n"
            "  show [revision]    Inspect a commit (default HEAD)\n"
            "  --version          Print the version\n"
            "\n"
            "Configuration:\n"
            "  Read once at startup from --config FILE when given, otherwise\n"
            "  from $XDG_CONFIG_HOME/prettygit/config when XDG_CONFIG_HOME is\n"
            "  non-empty and absolute, otherwise from ~/.config/prettygit/\n"
            "  config. --config FILE and --config=FILE are accepted by all\n"
            "  commands and replace the default path entirely. An unreadable\n"
            "  explicit FILE is a fatal startup error. INI format with sections\n"
            "  [general], [log] and [diff]; keys watch, theme, theme_light,\n"
            "  theme_dark, graph, group_by_day, highlight, untracked. Booleans\n"
            "  are lowercase true or false; theme names are lowercase families\n"
            "  (system, catppuccin, solarized, gruvbox) or variants\n"
            "  (catppuccin-latte, catppuccin-mocha, solarized-light,\n"
            "  solarized-dark, gruvbox-light, gruvbox-dark). A family follows\n"
            "  the detected terminal background; a variant as theme pins it.\n"
            "  theme_light/theme_dark override their side and may mix families\n"
            "  (variants must match their side). Command-line options override\n"
            "  the config file, which overrides built-in defaults; --theme\n"
            "  replaces all theme config keys. Unknown keys/sections and bad\n"
            "  values warn and are ignored per key; the file is never written\n"
            "  and in-app toggles are session-only. --help/--version are\n"
            "  unaffected.\n"
            "  Example:\n"
            "    [general]\n"
            "    watch = false\n"
            "    theme = system\n"
            "    [log]\n"
            "    graph = false\n"
            "    group_by_day = true\n"
            "    [diff]\n"
            "    highlight = true\n"
            "    untracked = true\n"
            "  Defaults: watch=false, theme=system, graph=false,\n"
            "  group_by_day=true, highlight=true, untracked=true.\n"
            "\n"
            "Interactively: 1/2/3 switch log/status/diff, j/k or arrows\n"
            "navigate or scroll, / searches the current view, g/d toggle log\n"
            "options, t/s/H toggle diff panes/layout/highlighting, r refreshes,\n"
            "? shows the full help for the current view, q quits.\n"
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

/* Extract --config FILE / --config=FILE for the manual status/show loops.
 * Advances *index past a separate value. Returns 1 when matched, -1 when
 * missing/empty, 0 otherwise. *path_out borrows from argv. */
static int read_config_option(int argc, char **argv, int *index,
                              const char **path_out)
{
    const char *arg = argv[*index];

    if (strcmp(arg, "--config") == 0) {
        if (*index + 1 >= argc || !argv[*index + 1] ||
            argv[*index + 1][0] == '\0') {
            return -1;
        }
        *path_out = argv[++(*index)];
        return 1;
    }
    if (strncmp(arg, "--config=", 9) == 0) {
        if (arg[9] == '\0') {
            return -1;
        }
        *path_out = arg + 9;
        return 1;
    }
    return 0;
}

/* Extract --theme NAME / --theme=NAME for the manual status/show loops.
 * Advances *index past a separate value. Returns 1 when matched, -2 when
 * missing/empty (*bad_out NULL), -3 when invalid (*bad_out borrows value),
 * 0 otherwise. */
static int read_theme_option(int argc, char **argv, int *index,
                             PgThemeName *out, const char **bad_out)
{
    const char *arg = argv[*index];
    const char *value;

    if (bad_out) {
        *bad_out = NULL;
    }
    if (strcmp(arg, "--theme") == 0) {
        if (*index + 1 >= argc || !argv[*index + 1] ||
            argv[*index + 1][0] == '\0') {
            return -2;
        }
        value = argv[++(*index)];
    } else if (strncmp(arg, "--theme=", 8) == 0) {
        if (arg[8] == '\0') {
            return -2;
        }
        value = arg + 8;
    } else {
        return 0;
    }
    if (!pg_theme_parse_name(value, out)) {
        if (bad_out) {
            *bad_out = value;
        }
        return -3;
    }
    return 1;
}

/* Load the persistent config once, after parsing/help validation. An
 * explicit path replaces the XDG/HOME default entirely; I/O failure is
 * fatal and reported before the TUI. Returns 0 on success (content warnings
 * stay in config->warning) or -1 after printing the error and freeing
 * config. */
static int load_persistent_config(PgConfig *config,
                                  const char *explicit_path)
{
    char *error = NULL;

    pg_config_init(config);
    if (explicit_path) {
        if (pg_config_load_explicit(config, explicit_path, &error) != 0) {
            fprintf(stderr, "prettygit: %s\n",
                    error ? error : "cannot read config file");
            free(error);
            pg_config_free(config);
            return -1;
        }
        return 0;
    }
    pg_config_load(config);
    return 0;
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
    int status_watch_flag = -1;
    const char *status_config_path = NULL;
    PgThemeName status_theme = {0};
    int status_theme_set = 0;
    int want_diff = 0;
    int want_show = 0;
    int app_result;
    PgConfig persisted;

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
        int i;

        want_status = 1;
        for (i = 2; i < argc; i++) {
            if (is_help_arg(argv[i])) {
                print_usage(stdout);
                return 0;
            }
            if (strcmp(argv[i], "--watch") == 0) {
                status_watch_flag = 1;
                continue;
            }
            if (strcmp(argv[i], "--no-watch") == 0) {
                status_watch_flag = 0;
                continue;
            }
            {
                int config_result = read_config_option(
                    argc, argv, &i, &status_config_path);
                if (config_result < 0) {
                    fprintf(stderr,
                            "prettygit status: option --config needs a "
                            "non-empty file path\n");
                    fprintf(stderr,
                            "Try 'prettygit --help' for the supported "
                            "commands.\n");
                    return 2;
                }
                if (config_result > 0) {
                    continue;
                }
            }
            {
                const char *bad_theme = NULL;
                int theme_result = read_theme_option(
                    argc, argv, &i, &status_theme, &bad_theme);
                if (theme_result == -2) {
                    fprintf(stderr,
                            "prettygit status: option --theme needs a "
                            "theme name\n");
                    fprintf(stderr,
                            "Try 'prettygit --help' for the supported "
                            "commands.\n");
                    return 2;
                }
                if (theme_result == -3) {
                    fprintf(stderr,
                            "prettygit status: option --theme: invalid "
                            "theme: %s\n",
                            bad_theme ? bad_theme : "?");
                    fprintf(stderr,
                            "Try 'prettygit --help' for the supported "
                            "commands.\n");
                    return 2;
                }
                if (theme_result > 0) {
                    status_theme_set = 1;
                    continue;
                }
            }
            fprintf(stderr,
                    "prettygit status: takes no arguments other than "
                    "--watch/--no-watch/--config FILE/--theme NAME\n");
            fprintf(stderr,
                    "Try 'prettygit --help' for the supported commands.\n");
            return 2;
        }
    } else if (argc > 1 && strcmp(argv[1], "diff") == 0) {
        want_diff = 1;
    } else if (argc > 1 && strcmp(argv[1], "show") == 0) {
        want_show = 1;
    } else if (argc > 1 && argv[1][0] != '-') {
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
        PgWatch *watch = NULL;
        int status_watch;

        if (load_persistent_config(&persisted, status_config_path) != 0) {
            return 1;
        }
        status_watch =
            status_watch_flag >= 0 ? status_watch_flag : persisted.watch;
        pg_log_options_init_with_config(&options, &persisted);
        if (!require_terminal()) {
            pg_config_free(&persisted);
            return 1;
        }
        if (status_watch) {
            watch = pg_watch_open();
        }
        if (pg_status_fetch(&initial_status, &error) != 0) {
            fprintf(stderr, "prettygit: %s\n",
                    error ? error : "git status failed");
            pg_watch_destroy(watch);
            free(error);
            pg_config_free(&persisted);
            return 1;
        }
        memset(&config, 0, sizeof(config));
        config.config = &persisted;
        config.theme_cli = status_theme;
        config.theme_cli_set = status_theme_set;
        config.log_options = &options;
        config.initial_view = PG_VIEW_STATUS;
        config.initial_status = &initial_status;
        config.initial_notice = persisted.warning;
        config.watch = watch;
        config.watch_requested = status_watch;
        config.watch_error =
            status_watch && !watch ? "out of memory" : NULL;
        app_result = pg_app_run(&config);
        pg_status_free(&initial_status); /* zeroed on transfer */
        pg_config_free(&persisted);
        return app_result;
    }

    if (want_diff) {
        PgDiffOptions diff_options;
        PgLogOptions log_options;
        PgDiffMeta initial_meta;
        PgAppConfig config;
        PgWatch *watch = NULL;
        const char *config_path;

        parse_result =
            pg_diff_parse_options(argc, argv, 2, &diff_options, &error);
        if (parse_result == 1) {
            pg_diff_options_free(&diff_options);
            print_usage(stdout);
            return 0;
        }
        if (parse_result != 0) {
            fprintf(stderr, "prettygit: %s\n",
                    error ? error : "invalid options");
            fprintf(stderr,
                    "Try 'prettygit --help' for the supported options.\n");
            free(error);
            return 2;
        }
        config_path = diff_options.config_path;
        pg_diff_options_free(&diff_options);
        if (load_persistent_config(&persisted, config_path) != 0) {
            return 1;
        }
        parse_result = pg_diff_parse_options_with_config(
            argc, argv, 2, &diff_options, &error, &persisted);
        if (parse_result == 1) {
            pg_diff_options_free(&diff_options);
            print_usage(stdout);
            pg_config_free(&persisted);
            return 0;
        }
        if (parse_result != 0) {
            fprintf(stderr, "prettygit: %s\n",
                    error ? error : "invalid options");
            fprintf(stderr,
                    "Try 'prettygit --help' for the supported options.\n");
            free(error);
            pg_config_free(&persisted);
            return 2;
        }
        pg_log_options_init_with_config(&log_options, &persisted);
        if (!require_terminal()) {
            pg_diff_options_free(&diff_options);
            pg_log_options_free(&log_options);
            pg_config_free(&persisted);
            return 1;
        }
        if (diff_options.watch) {
            watch = pg_watch_open();
        }
        if (pg_diff_fetch_metadata(&diff_options, &initial_meta, &error) != 0) {
            fprintf(stderr, "prettygit: %s\n",
                    error ? error : "git diff failed");
            pg_watch_destroy(watch);
            free(error);
            pg_diff_options_free(&diff_options);
            pg_log_options_free(&log_options);
            pg_config_free(&persisted);
            return 1;
        }
        memset(&config, 0, sizeof(config));
        config.config = &persisted;
        config.theme_cli = diff_options.theme;
        config.theme_cli_set = diff_options.theme_set;
        config.log_options = &log_options;
        config.diff_options = &diff_options;
        config.initial_view = PG_VIEW_DIFF;
        config.initial_diff_meta = &initial_meta;
        config.initial_notice = persisted.warning;
        config.watch = watch;
        config.watch_requested = diff_options.watch;
        config.watch_error =
            diff_options.watch && !watch ? "out of memory" : NULL;
        app_result = pg_app_run(&config);
        pg_diff_meta_free(&initial_meta); /* zeroed on transfer */
        pg_diff_options_free(&diff_options);
        pg_log_options_free(&log_options);
        pg_config_free(&persisted);
        return app_result;
    }

    if (want_show) {
        PgLogOptions log_options;
        PgDiffOptions diff_options;
        PgCommitInfo info;
        PgAppConfig config;
        const char *revision = "HEAD";
        const char *config_path = NULL;
        PgThemeName show_theme = {0};
        int show_theme_set = 0;
        int have_revision = 0;
        int i;

        for (i = 2; i < argc; i++) {
            int config_result;

            if (is_help_arg(argv[i])) {
                print_usage(stdout);
                return 0;
            }
            config_result =
                read_config_option(argc, argv, &i, &config_path);
            if (config_result < 0) {
                fprintf(stderr,
                        "prettygit show: option --config needs a "
                        "non-empty file path\n");
                fprintf(stderr, "Try 'prettygit --help' for usage.\n");
                return 2;
            }
            if (config_result > 0) {
                continue;
            }
            {
                const char *bad_theme = NULL;
                int theme_result = read_theme_option(
                    argc, argv, &i, &show_theme, &bad_theme);
                if (theme_result == -2) {
                    fprintf(stderr,
                            "prettygit show: option --theme needs a "
                            "theme name\n");
                    fprintf(stderr, "Try 'prettygit --help' for usage.\n");
                    return 2;
                }
                if (theme_result == -3) {
                    fprintf(stderr,
                            "prettygit show: option --theme: invalid "
                            "theme: %s\n",
                            bad_theme ? bad_theme : "?");
                    fprintf(stderr, "Try 'prettygit --help' for usage.\n");
                    return 2;
                }
                if (theme_result > 0) {
                    show_theme_set = 1;
                    continue;
                }
            }
            if (strcmp(argv[i], "--watch") == 0) {
                fprintf(stderr,
                        "prettygit show: --watch is not supported "
                        "(commit inspection does not auto-refresh)\n");
                fprintf(stderr,
                        "Try 'prettygit --help' for usage.\n");
                return 2;
            }
            if (have_revision) {
                fprintf(stderr,
                        "prettygit show: takes at most one revision\n");
                fprintf(stderr, "Try 'prettygit --help' for usage.\n");
                return 2;
            }
            revision = argv[i];
            have_revision = 1;
        }
        if (load_persistent_config(&persisted, config_path) != 0) {
            return 1;
        }
        pg_log_options_init_with_config(&log_options, &persisted);
        pg_diff_options_init_with_config(&diff_options, &persisted);
        /* Watch is ignored for commit inspection. */
        log_options.watch = 0;
        diff_options.watch = 0;
        if (!require_terminal()) {
            pg_diff_options_free(&diff_options);
            pg_log_options_free(&log_options);
            pg_config_free(&persisted);
            return 1;
        }
        if (pg_commit_info_fetch(revision, &info, &error) != 0) {
            fprintf(stderr, "prettygit: %s\n",
                    error ? error : "could not inspect commit");
            free(error);
            pg_diff_options_free(&diff_options);
            pg_log_options_free(&log_options);
            pg_config_free(&persisted);
            return 1;
        }
        memset(&config, 0, sizeof(config));
        config.config = &persisted;
        config.theme_cli = show_theme;
        config.theme_cli_set = show_theme_set;
        config.log_options = &log_options;
        config.diff_options = &diff_options;
        config.initial_view = PG_VIEW_INSPECTOR;
        config.initial_inspector = &info;
        config.initial_notice = persisted.warning;
        app_result = pg_app_run(&config);
        pg_commit_info_free(&info); /* zeroed on transfer */
        pg_diff_options_free(&diff_options);
        pg_log_options_free(&log_options);
        pg_config_free(&persisted);
        return app_result;
    }

    parse_result =
        pg_log_parse_options(argc, argv, start_index, &options, &error);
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
    {
        const char *config_path = options.config_path;

        pg_log_options_free(&options);
        if (load_persistent_config(&persisted, config_path) != 0) {
            return 1;
        }
    }
    parse_result = pg_log_parse_options_with_config(
        argc, argv, start_index, &options, &error, &persisted);
    if (parse_result == 1) {
        pg_log_options_free(&options);
        print_usage(stdout);
        pg_config_free(&persisted);
        return 0;
    }
    if (parse_result != 0) {
        fprintf(stderr, "prettygit: %s\n",
                error ? error : "invalid options");
        fprintf(stderr, "Try 'prettygit --help' for the supported options.\n");
        free(error);
        pg_config_free(&persisted);
        return 2;
    }

    if (!require_terminal()) {
        pg_log_options_free(&options);
        pg_config_free(&persisted);
        return 1;
    }

    {
        PgWatch *watch = NULL;

        if (options.watch) {
            watch = pg_watch_open();
        }
        if (pg_log_fetch_page(&options, 0, &initial_page, &error) != 0) {
            if (pg_log_repository_has_no_commits() == 1) {
                /* Useful empty state instead of a bare failure. */
                PgPage empty_page;
                PgAppConfig config;
                char *combined = NULL;
                pg_page_init(&empty_page);
                if (persisted.warning && error) {
                    size_t needed = strlen(persisted.warning) +
                                    strlen(error) + 3;
                    combined = malloc(needed);
                    if (combined) {
                        snprintf(combined, needed, "%s; %s",
                                 persisted.warning, error);
                    }
                }
                memset(&config, 0, sizeof(config));
                config.config = &persisted;
                config.theme_cli = options.theme;
                config.theme_cli_set = options.theme_set;
                config.log_options = &options;
                config.initial_view = PG_VIEW_LOG;
                config.empty_repository = 1;
                config.initial_notice = combined
                                            ? combined
                                            : (persisted.warning
                                                   ? persisted.warning
                                                   : error);
                config.initial_notice_is_error = 1;
                config.initial_log_page = &empty_page;
                config.watch = watch;
                config.watch_requested = options.watch;
                config.watch_error =
                    options.watch && !watch ? "out of memory" : NULL;
                app_result = pg_app_run(&config);
                pg_page_free(&empty_page);
                free(combined);
                free(error);
                pg_log_options_free(&options);
                pg_config_free(&persisted);
                return app_result;
            }
            fprintf(stderr, "prettygit: %s\n",
                    error ? error : "git log failed");
            pg_watch_destroy(watch);
            free(error);
            pg_log_options_free(&options);
            pg_config_free(&persisted);
            return 1;
        }
        {
            PgAppConfig config;
            memset(&config, 0, sizeof(config));
            config.config = &persisted;
            config.theme_cli = options.theme;
            config.theme_cli_set = options.theme_set;
            config.log_options = &options;
            config.initial_view = PG_VIEW_LOG;
            config.initial_log_page = &initial_page;
            config.initial_notice = persisted.warning;
            config.watch = watch;
            config.watch_requested = options.watch;
            config.watch_error =
                options.watch && !watch ? "out of memory" : NULL;
            app_result = pg_app_run(&config);
        }
    }
    pg_page_free(&initial_page); /* zeroed when ownership transferred */
    pg_log_options_free(&options);
    pg_config_free(&persisted);
    return app_result;
}
