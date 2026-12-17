#ifndef PRETTYGIT_STATUS_QUERY_H
#define PRETTYGIT_STATUS_QUERY_H

#include <stddef.h>

#include "status_model.h"

/* Byte cap for one `git status` capture. With PG_STATUS_MAX_ENTRIES this
 * bounds the retained status model; larger outputs fail visibly. */
#define PG_STATUS_MAX_OUTPUT_BYTES (16u * 1024u * 1024u)
#define PG_STATUS_MAX_ERROR_BYTES (64u * 1024u)

/* Build the git argv for the status query (owned strings, NULL-terminated).
 * Free with pg_status_free_argv(). */
char **pg_status_build_argv(size_t *argc_out);
void pg_status_free_argv(char **argv, size_t argc);

/* Fetch and parse the current status into a pg_status_init'd struct.
 * Returns 0 on success, -1 with a newly allocated message on failure.
 * git is run read-only (see git_process.c): no index writes, no fetch. */
int pg_status_fetch(PgStatus *status, char **error_out);

/* Fetch only HEAD metadata. Free with pg_status_free even if HEAD is unknown. */
void pg_branch_fetch(PgStatus *branch);

#endif
