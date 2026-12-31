#ifndef PRETTYGIT_CONFIG_H
#define PRETTYGIT_CONFIG_H

#include <stddef.h>

#include "theme.h"

/* Bounded persistent configuration read once at startup. */
#define PG_CONFIG_MAX_BYTES (64u * 1024u)
#define PG_CONFIG_WARNING_MAX 1024u

typedef struct {
    int watch;
    int watch_set;
    int graph;
    int graph_set;
    int group_by_day;
    int group_by_day_set;
    int highlight;
    int highlight_set;
    int untracked;
    int untracked_set;
    PgThemeName theme;
    int theme_set;
    PgThemeName theme_light;
    int theme_light_set;
    PgThemeName theme_dark;
    int theme_dark_set;
    char *warning; /* owned; accumulated warnings or NULL */
} PgConfig;

void pg_config_init(PgConfig *config);
void pg_config_free(PgConfig *config);

/* Resolve the config path from XDG_CONFIG_HOME/HOME values. Returns 1 and
 * writes an absolute path to buffer when usable, 0 when no usable base
 * exists (silent defaults), or -1 when the path does not fit the buffer
 * (callers report a warning and keep defaults). */
int pg_config_resolve_path(const char *xdg_config_home, const char *home,
                           char *buffer, size_t buffer_size);

/* Parse INI text in memory. text need not be NUL-terminated. Appends
 * warnings to config->warning; never fails or resets existing values. */
void pg_config_parse_text(PgConfig *config, const char *text, size_t length);

/* Load one file. A missing file is silent; unreadable, directory or oversize
 * files add a warning and apply no values. */
void pg_config_load_file(PgConfig *config, const char *path);

/* Load an explicit --config FILE (no XDG/HOME fallback). Returns 0 on
 * success, including malformed or oversize content (warned in
 * config->warning with no values applied for oversize/invalid keys).
 * Returns -1 on I/O failure (missing, directory, unreadable) with a newly
 * allocated message in *error_out when non-NULL and no values applied. */
int pg_config_load_explicit(PgConfig *config, const char *path,
                            char **error_out);

/* Resolve the path from the environment and load it. */
void pg_config_load(PgConfig *config);

#endif
