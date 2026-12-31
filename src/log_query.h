#ifndef PRETTYGIT_LOG_QUERY_H
#define PRETTYGIT_LOG_QUERY_H

#include <stddef.h>

#include "config.h"
#include "log_model.h"

/* Initial page size and the bounded retained window (pages x commits). */
#define PG_LOG_PAGE_SIZE 500
#define PG_LOG_WINDOW_PAGES 4
#define PG_LOG_MAX_OUTPUT_BYTES (8u * 1024u * 1024u)
#define PG_LOG_MAX_ERROR_BYTES (64u * 1024u)

/* Parsed `log` options. revision/pathspec pointers borrow argv strings;
 * the pointer arrays themselves are owned and freed by
 * pg_log_options_free(). */
typedef struct {
    int graph;
    int all_flag;
    int no_merges;
    int first_parent;
    int group_by_day; /* display-only; never passed to Git */
    int watch;        /* opt-in filesystem live refresh */
    /* Last --config path, borrowed from argv (never freed; main-only). */
    const char *config_path;
    /* Last valid --theme selector from argv, applied over config. */
    PgThemeName theme;
    int theme_set;
    long long max_count; /* -1 when unset, otherwise >= 0 */
    const char *const *revisions;
    size_t revision_count;
    const char *const *pathspecs;
    size_t pathspec_count;
} PgLogOptions;

/* Parse argv[start_index..argc). Returns 0 on success, 1 when --help/-h was
 * given, -1 on error (*error_out is a newly allocated message or NULL). On
 * non-zero return options is freed and reinitialized (freeing again is
 * harmless); only success transfers ownership to the caller. */
int pg_log_parse_options(int argc, char **argv, int start_index,
                         PgLogOptions *options, char **error_out);
/* Same as pg_log_parse_options, applying valid config values below argv.
 * config may be NULL for the built-in defaults. */
int pg_log_parse_options_with_config(int argc, char **argv, int start_index,
                                     PgLogOptions *options, char **error_out,
                                     const PgConfig *config);
void pg_log_options_init(PgLogOptions *options);
void pg_log_options_init_with_config(PgLogOptions *options,
                                     const PgConfig *config);
void pg_log_options_free(PgLogOptions *options);

/* Commits to request for the page at `offset`. Returns 1 and sets
 * *requested_out when more history may exist under the options, else 0. */
int pg_log_page_request(const PgLogOptions *options, size_t offset,
                        size_t *requested_out);

/* Build a NULL-terminated git argv for one log page (owned strings).
 * Free with pg_log_free_argv(). */
char **pg_log_build_argv(const PgLogOptions *options, size_t offset,
                         size_t requested, size_t *argc_out);
char **pg_log_build_count_argv(const PgLogOptions *options, size_t *argc_out);
void pg_log_free_argv(char **argv, size_t argc);

/* Fetch one page: pg_page_init'd page is filled (and pg_page_free-able).
 * Returns 0 on success (page may be empty), -1 on error with a newly
 * allocated message in *error_out. */
int pg_log_fetch_page(const PgLogOptions *options, size_t offset,
                      PgPage *page, char **error_out);

/* Total commit count under the options (rev-list --count semantics mirror
 * log traversal), capped by an explicit -n. Returns 0 or -1 with message. */
int pg_log_count_commits(const PgLogOptions *options, long long *count_out,
                         char **error_out);

/* 1 when the repository has no commits on any ref, 0 when it has some,
 * -1 when the probe itself failed. */
int pg_log_repository_has_no_commits(void);

#endif
