#ifndef PRETTYGIT_LOG_MODEL_H
#define PRETTYGIT_LOG_MODEL_H

#include <stddef.h>

/* One commit. All strings are owned by the containing PgPage. The full hash
 * is retained verbatim (SHA-1, SHA-256 or any future ID length). */
typedef struct {
    char *full_hash;
    char *short_hash;
    char *author;
    long long timestamp; /* committer timestamp (%ct) */
    char *decorations;   /* raw %D text, may be "" */
    char *subject;
    char *parents;       /* space-separated parent hashes (%P), may be "" */
    /* Local calendar date of timestamp, cached at parse time for optional
     * day grouping (date_valid == 0 when no local date could be formed). */
    int date_year;
    int date_yday;
    int date_valid;
} PgCommit;

/* A display row: either a commit (2 display lines) or a graph-only
 * connector line emitted by `git log --graph` between commits. */
typedef struct {
    int is_commit;
    size_t commit_index; /* valid when is_commit */
    char *graph;        /* graph prefix / connector text, right-trimmed */
    /* One byte per glyph of graph, set by log_graph.c on translated
     * pages: 0 = base style, 1..6 = palette slot, 0x80 = commit dot.
     * NULL keeps the whole prefix in the base graph style. */
    unsigned char *graph_lanes;
} PgLogRow;

/* A bounded page of history rows. has_more is set by the query layer. */
typedef struct {
    PgCommit *commits;
    size_t commit_count;
    size_t commit_cap;
    PgLogRow *rows;
    size_t row_count;
    size_t row_cap;
    int has_more;
} PgPage;

/* Hard bounds on one parsed page (git is asked for at most 500 commits;
 * graph connector rows are capped so adversarial output stays bounded). */
#define PG_LOG_MAX_COMMITS_PER_PAGE 5000
#define PG_LOG_MAX_ROWS_PER_PAGE 16384
#define PG_LOG_MAX_GRAPH_PREFIX 512

void pg_page_init(PgPage *page);
void pg_page_free(PgPage *page);

/* Parse git log output in the framed format produced by log_query.c:
 * records separated by '\n', a commit record starts (after an optional
 * graph prefix) with \x1e and carries 6 fields separated by \x1f:
 * full hash, short hash, author, timestamp, decorations, subject.
 * Lines without \x1e are graph connector rows (graph mode only).
 * Returns 0 on success, -1 on malformed output, -2 on OOM.
 * On failure the page may hold partial data; caller must pg_page_free it. */
int pg_log_parse_output(const char *data, size_t len, int graph_mode,
                        PgPage *page);

/* Loaded-metadata search: subject, author, full/short hash, decorations. */
int pg_commit_matches_query(const PgCommit *commit, const char *query);

#endif
