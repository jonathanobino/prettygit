#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include "watch_internal.h"

#include <stdlib.h>
#include <string.h>

int pg_watch_backend_open(PgWatch *watch, char **error_out)
{
    (void)watch;
    if (error_out) {
        *error_out =
            strdup("filesystem notifications unavailable on this platform");
    }
    return -1;
}

void pg_watch_backend_destroy(PgWatch *watch)
{
    (void)watch;
}

unsigned pg_watch_backend_drain(PgWatch *watch)
{
    (void)watch;
    return PG_WATCH_NONE;
}
