#ifndef PRETTYGIT_APP_H
#define PRETTYGIT_APP_H

#include "log_query.h"

/* Run the interactive log view until 'q' or a termination signal.
 * Takes ownership of *initial_page (it is reset to zero). options and
 * initial_notice are borrowed and must outlive the call.
 * Returns 0 on a clean exit. */
int pg_app_run(const PgLogOptions *options, int empty_repository,
               const char *initial_notice, PgPage *initial_page);

#endif
