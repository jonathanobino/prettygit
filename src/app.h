#ifndef PRETTYGIT_APP_H
#define PRETTYGIT_APP_H

#include "config.h"
#include "diff_model.h"
#include "diff_query.h"
#include "inspect_query.h"
#include "log_query.h"
#include "status_model.h"

typedef enum {
    PG_VIEW_LOG = 0,
    PG_VIEW_STATUS,
    PG_VIEW_DIFF,
    PG_VIEW_INSPECTOR
} PgView;

/* Run parameters. Borrowed: log_options, initial_notice. Ownership of
 * initial_log_page / initial_status is transferred (reset to zero).
 * The initial view's data should be preloaded by the caller when non-NULL;
 * the other view loads lazily on first switch. */
typedef struct {
    const PgConfig *config; /* borrowed startup config, may be NULL */
    /* CLI theme selector from the active command; overrides config keys. */
    PgThemeName theme_cli;
    int theme_cli_set;
    const PgLogOptions *log_options;
    const PgDiffOptions *diff_options;
    PgView initial_view;
    int empty_repository;
    const char *initial_notice;
    int initial_notice_is_error; /* error styling; config warnings are 0 */
    PgPage *initial_log_page;
    PgStatus *initial_status;
    PgDiffMeta *initial_diff_meta;
    PgCommitInfo *initial_inspector;
    /* Optional opt-in live refresh watcher created by the caller before
     * preloads. Ownership transfers to the app (destroyed on exit). A
     * non-NULL handle may be disabled (pg_watch_fd() -1), in which case the
     * app shows the fallback warning and keeps manual refresh working. */
    struct PgWatch *watch;
    int watch_requested;
    const char *watch_error; /* borrowed fallback when watch is NULL */
} PgAppConfig;

/* Run the interactive UI until 'q' or a termination signal.
 * Returns 0 on a clean exit. */
int pg_app_run(const PgAppConfig *config);

#endif
