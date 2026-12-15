#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700

#include "status_model.h"

#include <stdlib.h>
#include <string.h>

#include "text_util.h"

void pg_status_init(PgStatus *status)
{
    memset(status, 0, sizeof(*status));
}

static void free_entry_fields(PgStatusEntry *entry)
{
    free(entry->path);
    free(entry->orig_path);
    memset(entry, 0, sizeof(*entry));
}

void pg_status_free(PgStatus *status)
{
    size_t i;

    if (!status) {
        return;
    }
    free(status->oid);
    free(status->head);
    free(status->upstream);
    for (i = 0; i < status->entry_count; i++) {
        free_entry_fields(&status->entries[i]);
    }
    free(status->entries);
    pg_status_init(status);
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

static int set_header_field(char **field, const char *start, size_t length)
{
    char *copy = dup_range(start, length);
    if (!copy) {
        return -2;
    }
    free(*field);
    *field = copy;
    return 0;
}

static int append_entry(PgStatus *status, PgStatusGroup group, char code,
                        char conflict_x, char conflict_y, char *path,
                        char *orig_path)
{
    PgStatusEntry *entry;

    if (status->entry_count >= PG_STATUS_MAX_ENTRIES) {
        free(path);
        free(orig_path);
        return -3;
    }
    if (status->entry_count == status->entry_cap) {
        size_t new_cap = status->entry_cap ? status->entry_cap * 2 : 32;
        PgStatusEntry *new_data =
            realloc(status->entries, new_cap * sizeof(PgStatusEntry));
        if (!new_data) {
            free(path);
            free(orig_path);
            return -2;
        }
        status->entries = new_data;
        status->entry_cap = new_cap;
    }
    entry = &status->entries[status->entry_count++];
    entry->group = group;
    entry->code = code;
    entry->conflict_x = conflict_x;
    entry->conflict_y = conflict_y;
    entry->path = path;
    entry->orig_path = orig_path;
    return 0;
}

static int is_conflict_xy(char x, char y)
{
    return x == 'U' || y == 'U' || (x == 'A' && y == 'A') ||
           (x == 'D' && y == 'D');
}

/* Skip one space-separated token (and its trailing separator). */
static int skip_token(const char *record, size_t len, size_t *pos)
{
    while (*pos < len && record[*pos] != ' ') {
        (*pos)++;
    }
    if (*pos >= len) {
        return -1;
    }
    (*pos)++; /* the single separator space */
    return 0;
}

/* Parse the XY token and advance to the path remainder.
 * fields_to_skip counts tokens between XY and the path. */
static int parse_xy_and_path(const char *record, size_t len,
                             int fields_to_skip, char *x_out, char *y_out,
                             size_t *path_offset)
{
    size_t pos = 1;
    size_t token_start;
    int i;

    if (len < 4 || record[1] != ' ') {
        return -1;
    }
    pos = 2;
    token_start = pos;
    while (pos < len && record[pos] != ' ') {
        pos++;
    }
    if (pos - token_start != 2 || pos >= len) {
        return -1;
    }
    *x_out = record[token_start];
    *y_out = record[token_start + 1];
    pos++; /* separator after XY */
    for (i = 0; i < fields_to_skip; i++) {
        if (skip_token(record, len, &pos) != 0) {
            return -1;
        }
    }
    if (pos >= len) {
        return -1;
    }
    *path_offset = pos;
    return 0;
}

static int parse_branch_ab(const char *start, size_t len, PgStatus *status)
{
    /* "+<ahead> -<behind>" */
    char buffer[64];
    char *end = NULL;
    long long ahead;
    long long behind;

    if (len == 0 || len >= sizeof(buffer)) {
        return -1;
    }
    memcpy(buffer, start, len);
    buffer[len] = '\0';
    if (buffer[0] != '+') {
        return -1;
    }
    ahead = strtoll(buffer + 1, &end, 10);
    if (!end || *end != ' ' || end[1] != '-') {
        return -1;
    }
    behind = strtoll(end + 2, &end, 10);
    if (!end || *end != '\0') {
        return -1;
    }
    status->ahead = ahead;
    status->behind = behind;
    status->has_ab = 1;
    return 0;
}

static int parse_header(const char *record, size_t len, PgStatus *status)
{
    static const char oid_prefix[] = "# branch.oid ";
    static const char head_prefix[] = "# branch.head ";
    static const char upstream_prefix[] = "# branch.upstream ";
    static const char ab_prefix[] = "# branch.ab ";

    if (len >= sizeof(oid_prefix) - 1 &&
        memcmp(record, oid_prefix, sizeof(oid_prefix) - 1) == 0) {
        const char *value = record + sizeof(oid_prefix) - 1;
        size_t value_len = len - (sizeof(oid_prefix) - 1);
        int rc = set_header_field(&status->oid, value, value_len);
        if (rc != 0) {
            return rc;
        }
        status->unborn = value_len == 9 && memcmp(value, "(initial)", 9) == 0;
        return 0;
    }
    if (len >= sizeof(head_prefix) - 1 &&
        memcmp(record, head_prefix, sizeof(head_prefix) - 1) == 0) {
        const char *value = record + sizeof(head_prefix) - 1;
        size_t value_len = len - (sizeof(head_prefix) - 1);
        int rc = set_header_field(&status->head, value, value_len);
        if (rc != 0) {
            return rc;
        }
        status->detached = value_len >= 9 &&
                           memcmp(value, "(detached", 9) == 0;
        return 0;
    }
    if (len >= sizeof(upstream_prefix) - 1 &&
        memcmp(record, upstream_prefix, sizeof(upstream_prefix) - 1) == 0) {
        int rc = set_header_field(&status->upstream,
                                  record + sizeof(upstream_prefix) - 1,
                                  len - (sizeof(upstream_prefix) - 1));
        if (rc != 0) {
            return rc;
        }
        status->has_upstream = 1;
        return 0;
    }
    if (len >= sizeof(ab_prefix) - 1 &&
        memcmp(record, ab_prefix, sizeof(ab_prefix) - 1) == 0) {
        return parse_branch_ab(record + sizeof(ab_prefix) - 1,
                               len - (sizeof(ab_prefix) - 1), status);
    }
    return 0; /* unknown headers are ignored for forward compatibility */
}

int pg_status_parse_output(const char *data, size_t len, PgStatus *status)
{
    size_t offset = 0;

    if (!data || !status) {
        return -1;
    }
    while (offset < len) {
        const char *record = data + offset;
        const char *terminator = memchr(record, '\0', len - offset);
        size_t record_len;
        char kind;

        if (!terminator) {
            return -1; /* unterminated final record */
        }
        record_len = (size_t)(terminator - record);
        offset += record_len + 1;
        if (record_len == 0) {
            return -1;
        }
        kind = record[0];

        if (kind == '#') {
            int rc = parse_header(record, record_len, status);
            if (rc != 0) {
                return rc;
            }
            continue;
        }
        if (kind == '!' || kind == '?') {
            char *path;
            if (record_len < 3 || record[1] != ' ') {
                return -1;
            }
            if (kind == '!') {
                continue; /* ignored files are excluded by design */
            }
            path = dup_range(record + 2, record_len - 2);
            if (!path) {
                return -2;
            }
            {
                int rc = append_entry(status, PG_STATUS_GROUP_UNTRACKED, '?',
                                      0, 0, path, NULL);
                if (rc != 0) {
                    return rc;
                }
            }
            continue;
        }
        if (kind == '1' || kind == '2' || kind == 'u') {
            char x = 0;
            char y = 0;
            size_t path_offset = 0;
            int fields_to_skip = kind == '1' ? 6 : kind == '2' ? 7 : 8;
            char *orig_path = NULL;
            const char *path_start;
            size_t path_len;
            int rc;

            if (parse_xy_and_path(record, record_len, fields_to_skip, &x, &y,
                                  &path_offset) != 0) {
                return -1;
            }
            path_start = record + path_offset;
            path_len = record_len - path_offset;

            if (kind == '2') {
                /* With -z the orig path is the following NUL field. */
                const char *orig = data + offset;
                const char *orig_end =
                    offset < len ? memchr(orig, '\0', len - offset) : NULL;
                if (!orig_end) {
                    return -1;
                }
                orig_path = dup_range(orig, (size_t)(orig_end - orig));
                if (!orig_path) {
                    return -2;
                }
                offset = (size_t)(orig_end - data) + 1;
            }

            if (kind == 'u' || is_conflict_xy(x, y)) {
                char *path = dup_range(path_start, path_len);
                if (!path) {
                    free(orig_path);
                    return -2;
                }
                rc = append_entry(status, PG_STATUS_GROUP_CONFLICTED, 'U', x,
                                  y, path, orig_path);
                if (rc != 0) {
                    return rc;
                }
                continue;
            }
            if (x != '.') {
                char *path = dup_range(path_start, path_len);
                char *orig_copy = NULL;
                if (!path) {
                    free(orig_path);
                    return -2;
                }
                if (orig_path) {
                    orig_copy = dup_range(orig_path, strlen(orig_path));
                    if (!orig_copy) {
                        free(path);
                        free(orig_path);
                        return -2;
                    }
                }
                rc = append_entry(status, PG_STATUS_GROUP_STAGED, x, 0, 0,
                                  path, orig_copy);
                if (rc != 0) {
                    free(orig_path);
                    return rc;
                }
            }
            if (y != '.') {
                char *path = dup_range(path_start, path_len);
                if (!path) {
                    free(orig_path);
                    return -2;
                }
                rc = append_entry(status, PG_STATUS_GROUP_UNSTAGED, y, 0, 0,
                                  path, NULL);
                if (rc != 0) {
                    free(orig_path);
                    return rc;
                }
            }
            if (x == '.' && y == '.') {
                free(orig_path);
                return -1;
            }
            free(orig_path);
            continue;
        }
        return -1; /* unknown record kind */
    }
    return 0;
}

int pg_status_entry_matches_query(const PgStatusEntry *entry,
                                  const char *query)
{
    if (!entry || !query || query[0] == '\0') {
        return 0;
    }
    return pg_ascii_case_insensitive_contains(entry->path, query) ||
           (entry->orig_path &&
            pg_ascii_case_insensitive_contains(entry->orig_path, query));
}
