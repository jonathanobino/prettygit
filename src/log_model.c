#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700

#include "log_model.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "text_util.h"

#define PG_RS '\x1e'
#define PG_US '\x1f'

void pg_page_init(PgPage *page)
{
    memset(page, 0, sizeof(*page));
}

static void free_commit_fields(PgCommit *commit)
{
    free(commit->full_hash);
    free(commit->short_hash);
    free(commit->author);
    free(commit->decorations);
    free(commit->subject);
    free(commit->parents);
    memset(commit, 0, sizeof(*commit));
}

void pg_page_free(PgPage *page)
{
    size_t i;

    if (!page) {
        return;
    }
    for (i = 0; i < page->commit_count; i++) {
        free_commit_fields(&page->commits[i]);
    }
    free(page->commits);
    for (i = 0; i < page->row_count; i++) {
        free(page->rows[i].graph);
        free(page->rows[i].graph_lanes);
    }
    free(page->rows);
    pg_page_init(page);
}

static char *dup_range(const char *start, size_t length)
{
    char *copy = malloc(length + 1);
    if (!copy) {
        return NULL;
    }
    memcpy(copy, start, length);
    copy[length] = '\0';
    return copy;
}

/* Copy with trailing spaces/tabs removed, capped at cap bytes. */
static char *dup_graph_text(const char *start, size_t length)
{
    size_t capped = length < PG_LOG_MAX_GRAPH_PREFIX
                        ? length
                        : PG_LOG_MAX_GRAPH_PREFIX;
    while (capped > 0 && (start[capped - 1] == ' ' || start[capped - 1] == '\t')) {
        capped--;
    }
    return dup_range(start, capped);
}

static int append_commit(PgPage *page, PgCommit *commit)
{
    if (page->commit_count >= PG_LOG_MAX_COMMITS_PER_PAGE) {
        return -1;
    }
    if (page->commit_count == page->commit_cap) {
        size_t new_cap = page->commit_cap ? page->commit_cap * 2 : 16;
        PgCommit *new_data = realloc(page->commits, new_cap * sizeof(PgCommit));
        if (!new_data) {
            return -2;
        }
        page->commits = new_data;
        page->commit_cap = new_cap;
    }
    page->commits[page->commit_count] = *commit;
    page->commit_count++;
    memset(commit, 0, sizeof(*commit));
    return 0;
}

static int append_row(PgPage *page, int is_commit, size_t commit_index,
                      char *graph)
{
    if (page->row_count >= PG_LOG_MAX_ROWS_PER_PAGE) {
        free(graph);
        return -1;
    }
    if (page->row_count == page->row_cap) {
        size_t new_cap = page->row_cap ? page->row_cap * 2 : 32;
        PgLogRow *new_data = realloc(page->rows, new_cap * sizeof(PgLogRow));
        if (!new_data) {
            free(graph);
            return -2;
        }
        page->rows = new_data;
        page->row_cap = new_cap;
    }
    page->rows[page->row_count].is_commit = is_commit;
    page->rows[page->row_count].commit_index = commit_index;
    page->rows[page->row_count].graph = graph;
    page->rows[page->row_count].graph_lanes = NULL;
    page->row_count++;
    return 0;
}

/* Cache the local calendar date for day grouping; computed once per commit
 * so display-line accounting never repeats timezone conversions. */
static void cache_local_date(PgCommit *commit)
{
    time_t value = (time_t)commit->timestamp;
    struct tm broken;
    struct tm *result = localtime_r(&value, &broken);

    if (!result) {
        result = gmtime_r(&value, &broken);
    }
    if (result) {
        commit->date_year = broken.tm_year + 1900;
        commit->date_yday = broken.tm_yday;
        commit->date_valid = 1;
    }
}

static int parse_timestamp(const char *start, size_t length, long long *out)
{
    char buffer[32];
    char *end = NULL;
    long long value;

    if (length == 0 || length >= sizeof(buffer)) {
        return -1;
    }
    memcpy(buffer, start, length);
    buffer[length] = '\0';
    /* Strict: optional '-', then at least one digit, nothing else. */
    {
        size_t i = (buffer[0] == '-') ? 1 : 0;
        if (buffer[i] == '\0') {
            return -1;
        }
        for (; buffer[i] != '\0'; i++) {
            if (buffer[i] < '0' || buffer[i] > '9') {
                return -1;
            }
        }
    }
    errno = 0;
    value = strtoll(buffer, &end, 10);
    if (errno != 0 || !end || *end != '\0') {
        return -1;
    }
    *out = value;
    return 0;
}

/* Split fields[7] ranges from the text after the record separator.
 * Returns 0, -1 malformed, -2 OOM. On success fields are owned by commit
 * (timestamp already converted); caller frees via free_commit_fields. */
static int parse_commit_fields(const char *start, size_t length,
                               PgCommit *commit)
{
    const char *field_starts[7];
    size_t field_lengths[7];
    size_t field_count = 0;
    size_t segment_start = 0;
    size_t i;

    memset(commit, 0, sizeof(*commit));
    for (i = 0; i <= length; i++) {
        if (i == length || start[i] == PG_US) {
            if (field_count >= 7) {
                return -1;
            }
            field_starts[field_count] = start + segment_start;
            field_lengths[field_count] = i - segment_start;
            field_count++;
            segment_start = i + 1;
        }
    }
    if (field_count != 7) {
        return -1;
    }
    if (field_lengths[0] == 0 || field_lengths[1] == 0) {
        return -1;
    }
    if (parse_timestamp(field_starts[3], field_lengths[3],
                        &commit->timestamp) != 0) {
        return -1;
    }
    cache_local_date(commit);
    commit->full_hash = dup_range(field_starts[0], field_lengths[0]);
    commit->short_hash = dup_range(field_starts[1], field_lengths[1]);
    commit->author = dup_range(field_starts[2], field_lengths[2]);
    commit->decorations = dup_range(field_starts[4], field_lengths[4]);
    commit->subject = dup_range(field_starts[5], field_lengths[5]);
    commit->parents = dup_range(field_starts[6], field_lengths[6]);
    if (!commit->full_hash || !commit->short_hash || !commit->author ||
        !commit->decorations || !commit->subject || !commit->parents) {
        free_commit_fields(commit);
        return -2;
    }
    return 0;
}

int pg_log_parse_output(const char *data, size_t len, int graph_mode,
                        PgPage *page)
{
    size_t offset = 0;

    if (!data || !page) {
        return -1;
    }
    while (offset < len) {
        const char *line_start = data + offset;
        const char *newline = memchr(line_start, '\n', len - offset);
        size_t line_length = newline ? (size_t)(newline - line_start)
                                     : (len - offset);
        const char *separator;

        offset += line_length + (newline ? 1 : 0);
        if (line_length == 0) {
            if (graph_mode) {
                continue;
            }
            return -1;
        }
        separator = memchr(line_start, PG_RS, line_length);
        if (separator) {
            size_t prefix_length = (size_t)(separator - line_start);
            PgCommit commit;
            size_t commit_index;
            char *graph;
            int status;

            if (!graph_mode && prefix_length != 0) {
                return -1;
            }
            status = parse_commit_fields(separator + 1,
                                         line_length - prefix_length - 1,
                                         &commit);
            if (status != 0) {
                return status;
            }
            commit_index = page->commit_count;
            status = append_commit(page, &commit);
            if (status != 0) {
                free_commit_fields(&commit);
                return status;
            }
            graph = dup_graph_text(line_start, prefix_length);
            if (!graph) {
                return -2;
            }
            status = append_row(page, 1, commit_index, graph);
            if (status != 0) {
                return status;
            }
        } else {
            char *graph;
            size_t trimmed = line_length;

            if (!graph_mode) {
                return -1;
            }
            while (trimmed > 0 &&
                   (line_start[trimmed - 1] == ' ' ||
                    line_start[trimmed - 1] == '\t')) {
                trimmed--;
            }
            if (trimmed == 0) {
                continue;
            }
            graph = dup_graph_text(line_start, line_length);
            if (!graph) {
                return -2;
            }
            if (graph[0] == '\0') {
                free(graph);
                continue;
            }
            {
                int row_status = append_row(page, 0, 0, graph);
                if (row_status != 0) {
                    return row_status;
                }
            }
        }
    }
    return 0;
}

int pg_commit_matches_query(const PgCommit *commit, const char *query)
{
    if (!commit || !query || query[0] == '\0') {
        return 0;
    }
    return pg_ascii_case_insensitive_contains(commit->subject, query) ||
           pg_ascii_case_insensitive_contains(commit->author, query) ||
           pg_ascii_case_insensitive_contains(commit->full_hash, query) ||
           pg_ascii_case_insensitive_contains(commit->short_hash, query) ||
           pg_ascii_case_insensitive_contains(commit->decorations, query);
}
