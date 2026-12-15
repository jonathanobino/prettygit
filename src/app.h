#ifndef PRETTYGIT_APP_H
#define PRETTYGIT_APP_H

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
    const PgLogOptions *log_options;
    const PgDiffOptions *diff_options;
    PgView initial_view;
    int empty_repository;
    const char *initial_notice;
    PgPage *initial_log_page;
    PgStatus *initial_status;
    PgDiffMeta *initial_diff_meta;
    PgCommitInfo *initial_inspector;
} PgAppConfig;

/* Run the interactive UI until 'q' or a termination signal.
 * Returns 0 on a clean exit. */
int pg_app_run(const PgAppConfig *config);

#endif
