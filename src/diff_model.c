#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700

#include "diff_model.h"

#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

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

/* Next NUL-delimited field. Returns 1 field, 0 end, -1 unterminated. */
static int next_field(const char *data, size_t len, size_t *offset,
                      const char **field, size_t *field_len)
{
    const char *end;

    if (*offset >= len) {
        return 0;
    }
    end = memchr(data + *offset, '\0', len - *offset);
    if (!end) {
        return -1;
    }
    *field = data + *offset;
    *field_len = (size_t)(end - *field);
    *offset = (size_t)(end - data) + 1;
    return 1;
}

static int range_equals(const char *start, size_t length, const char *text)
{
    return strlen(text) == length && memcmp(start, text, length) == 0;
}

/* ------------------------------------------------------------------ */
/* File metadata (name-status)                                         */
/* ------------------------------------------------------------------ */

void pg_diff_meta_init(PgDiffMeta *meta)
{
    memset(meta, 0, sizeof(*meta));
}

static void free_file_entry(PgDiffFileEntry *entry)
{
    free(entry->path);
    free(entry->orig_path);
    memset(entry, 0, sizeof(*entry));
}

void pg_diff_meta_free(PgDiffMeta *meta)
{
    size_t i;

    if (!meta) {
        return;
    }
    for (i = 0; i < meta->count; i++) {
        free_file_entry(&meta->files[i]);
    }
    free(meta->files);
    pg_diff_meta_init(meta);
}

#define PG_DIFF_MAX_FILES 250000

static int append_file(PgDiffMeta *meta, PgDiffFileEntry *entry)
{
    if (meta->count >= PG_DIFF_MAX_FILES) {
        free_file_entry(entry);
        return -3;
    }
    if (meta->count == meta->cap) {
        size_t new_cap = meta->cap ? meta->cap * 2 : 32;
        PgDiffFileEntry *new_data =
            realloc(meta->files, new_cap * sizeof(PgDiffFileEntry));
        if (!new_data) {
            free_file_entry(entry);
            return -2;
        }
        meta->files = new_data;
        meta->cap = new_cap;
    }
    meta->files[meta->count++] = *entry;
    memset(entry, 0, sizeof(*entry));
    return 0;
}

int pg_diff_parse_name_status(const char *data, size_t len, PgDiffMeta *meta)
{
    size_t offset = 0;

    if (!data || !meta) {
        return -1;
    }
    while (offset < len) {
        const char *status_field;
        const char *first_path;
        size_t status_len;
        size_t first_len;
        int rc = next_field(data, len, &offset, &status_field, &status_len);
        PgDiffFileEntry entry;
        char code;

        if (rc <= 0 || status_len == 0) {
            return -1;
        }
        code = status_field[0];
        if (code < 'A' || code > 'Z') {
            return -1;
        }
        memset(&entry, 0, sizeof(entry));
        entry.code = code;
        entry.adds = -1;
        entry.dels = -1;
        if (status_len > 1) {
            size_t i;
            long score = 0;
            for (i = 1; i < status_len; i++) {
                if (status_field[i] < '0' || status_field[i] > '9') {
                    free_file_entry(&entry);
                    return -1;
                }
                score = score * 10 + (status_field[i] - '0');
            }
            entry.score = (int)score;
        }
        rc = next_field(data, len, &offset, &first_path, &first_len);
        if (rc <= 0) {
            free_file_entry(&entry);
            return -1;
        }
        if (code == 'R' || code == 'C') {
            const char *second_path;
            size_t second_len;
            /* -z name-status order: <status> NUL <orig> NUL <dest> NUL */
            entry.orig_path = dup_range(first_path, first_len);
            rc = next_field(data, len, &offset, &second_path, &second_len);
            if (rc <= 0 || !entry.orig_path) {
                free_file_entry(&entry);
                return rc == 0 ? -1 : -2;
            }
            entry.path = dup_range(second_path, second_len);
        } else {
            entry.path = dup_range(first_path, first_len);
        }
        if (!entry.path || (code == 'R' || code == 'C' ? !entry.orig_path : 0)) {
            free_file_entry(&entry);
            return -2;
        }
        rc = append_file(meta, &entry);
        if (rc != 0) {
            return rc;
        }
    }
    return 0;
}

int pg_diff_parse_untracked_list(const char *data, size_t len,
                                 PgDiffMeta *meta)
{
    size_t offset = 0;

    if (!data || !meta) {
        return -1;
    }
    while (offset < len) {
        const char *field;
        size_t field_len;
        PgDiffFileEntry entry;
        int rc = next_field(data, len, &offset, &field, &field_len);

        if (rc <= 0 || field_len == 0) {
            return -1;
        }
        memset(&entry, 0, sizeof(entry));
        entry.code = '?';
        entry.adds = -1;
        entry.dels = -1;
        entry.path = dup_range(field, field_len);
        if (!entry.path) {
            return -2;
        }
        rc = append_file(meta, &entry);
        if (rc != 0) {
            return rc;
        }
    }
    return 0;
}

static int compare_file_entries(const void *a, const void *b)
{
    const PgDiffFileEntry *ea = a;
    const PgDiffFileEntry *eb = b;
    return strcmp(ea->path, eb->path);
}

void pg_diff_sort_meta(PgDiffMeta *meta)
{
    if (meta && meta->count > 1) {
        qsort(meta->files, meta->count, sizeof(PgDiffFileEntry),
              compare_file_entries);
    }
}

static PgDiffFileEntry *find_entry_from(PgDiffMeta *meta, size_t start,
                                        const char *dest, size_t dest_len,
                                        const char *orig, size_t orig_len,
                                        int has_orig)
{
    size_t pass;
    size_t i;

    /* Search from the cursor (both queries share git's output order),
     * then wrap around in case the orders ever differ. */
    for (pass = 0; pass < 2; pass++) {
        size_t begin = pass == 0 ? start : 0;
        size_t end = pass == 0 ? meta->count : start;
        for (i = begin; i < end; i++) {
            PgDiffFileEntry *entry = &meta->files[i];
            if (!range_equals(entry->path, strlen(entry->path), dest) ||
                strlen(entry->path) != dest_len) {
                continue;
            }
            if (has_orig) {
                if (!entry->orig_path ||
                    !range_equals(entry->orig_path,
                                  strlen(entry->orig_path), orig) ||
                    strlen(entry->orig_path) != orig_len) {
                    continue;
                }
            } else if (entry->orig_path) {
                continue;
            }
            return entry;
        }
    }
    return NULL;
}

void pg_diff_apply_numstat(PgDiffMeta *meta, const char *data, size_t len)
{
    size_t offset = 0;
    size_t cursor = 0;

    if (!meta || !data) {
        return;
    }
    while (offset < len) {
        const char *field;
        size_t field_len;
        const char *tab1;
        const char *tab2;
        const char *path_part;
        size_t path_part_len;
        int is_binary = 0;
        long long adds = -1;
        long long dels = -1;
        PgDiffFileEntry *entry = NULL;

        if (next_field(data, len, &offset, &field, &field_len) <= 0) {
            return;
        }
        tab1 = memchr(field, '\t', field_len);
        if (!tab1) {
            return;
        }
        tab2 = memchr(tab1 + 1, '\t', field_len - (size_t)(tab1 + 1 - field));
        if (!tab2) {
            return;
        }
        if (tab1 == field + 1 && field[0] == '-') {
            is_binary = 1;
        } else {
            char adds_buf[32];
            char dels_buf[32];
            size_t adds_len = (size_t)(tab1 - field);
            size_t dels_len = (size_t)(tab2 - (tab1 + 1));
            char *end = NULL;
            if (adds_len == 0 || adds_len >= sizeof(adds_buf) ||
                dels_len == 0 || dels_len >= sizeof(dels_buf)) {
                return;
            }
            memcpy(adds_buf, field, adds_len);
            adds_buf[adds_len] = '\0';
            memcpy(dels_buf, tab1 + 1, dels_len);
            dels_buf[dels_len] = '\0';
            adds = strtoll(adds_buf, &end, 10);
            if (!end || *end != '\0') {
                return;
            }
            dels = strtoll(dels_buf, &end, 10);
            if (!end || *end != '\0') {
                return;
            }
        }
        path_part = tab2 + 1;
        path_part_len = field_len - (size_t)(path_part - field);
        if (path_part_len == 0) {
            const char *orig;
            const char *dest;
            size_t orig_len;
            size_t dest_len;
            if (next_field(data, len, &offset, &orig, &orig_len) <= 0 ||
                next_field(data, len, &offset, &dest, &dest_len) <= 0) {
                return;
            }
            entry = find_entry_from(meta, cursor, dest, dest_len, orig,
                                    orig_len, 1);
        } else {
            entry = find_entry_from(meta, cursor, path_part, path_part_len,
                                    NULL, 0, 0);
        }
        if (entry) {
            entry->has_counts = 1;
            entry->binary_counts = is_binary;
            entry->adds = adds;
            entry->dels = dels;
            cursor = (size_t)(entry - meta->files) + 1;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Patch parsing                                                       */
/* ------------------------------------------------------------------ */

void pg_diff_patch_init(PgDiffPatch *patch)
{
    memset(patch, 0, sizeof(*patch));
}

void pg_diff_patch_free(PgDiffPatch *patch)
{
    size_t i;

    if (!patch) {
        return;
    }
    for (i = 0; i < patch->header_count; i++) {
        free(patch->header_lines[i]);
    }
    free(patch->header_lines);
    for (i = 0; i < patch->hunk_count; i++) {
        free(patch->hunks[i].header);
    }
    free(patch->hunks);
    for (i = 0; i < patch->line_count; i++) {
        free(patch->lines[i].text);
    }
    free(patch->lines);
    free(patch->lex_checkpoints);
    pg_diff_patch_init(patch);
}

/* Duplicate line text capped at PG_DIFF_MAX_LINE_STORAGE_BYTES on a UTF-8
 * boundary; flags truncation on the patch when clipped. */
static char *dup_line_text(PgDiffPatch *patch, const char *start, size_t len)
{
    if (len > PG_DIFF_MAX_LINE_STORAGE_BYTES) {
        len = PG_DIFF_MAX_LINE_STORAGE_BYTES;
        while (len > 0 &&
               ((unsigned char)start[len] & 0xC0) == 0x80) {
            len--;
        }
        patch->truncated_line = 1;
    }
    return dup_range(start, len);
}

static int append_header_line(PgDiffPatch *patch, const char *start,
                              size_t len)
{
    char *copy;

    if (patch->header_count >= PG_DIFF_MAX_HEADER_LINES) {
        return -3;
    }
    if (patch->header_count == patch->header_cap) {
        size_t new_cap = patch->header_cap ? patch->header_cap * 2 : 8;
        char **new_data =
            realloc(patch->header_lines, new_cap * sizeof(char *));
        if (!new_data) {
            return -2;
        }
        patch->header_lines = new_data;
        patch->header_cap = new_cap;
    }
    copy = dup_line_text(patch, start, len);
    if (!copy) {
        return -2;
    }
    patch->header_lines[patch->header_count++] = copy;
    return 0;
}

static int append_patch_line(PgDiffPatch *patch, PgDiffLine *line)
{
    if (patch->line_count >= PG_DIFF_MAX_LINES) {
        free(line->text);
        return -3;
    }
    if (patch->line_count == patch->line_cap) {
        size_t new_cap = patch->line_cap ? patch->line_cap * 2 : 128;
        PgDiffLine *new_data =
            realloc(patch->lines, new_cap * sizeof(PgDiffLine));
        if (!new_data) {
            free(line->text);
            return -2;
        }
        patch->lines = new_data;
        patch->line_cap = new_cap;
    }
    patch->lines[patch->line_count++] = *line;
    memset(line, 0, sizeof(*line));
    return 0;
}

/* Parse "@@ -old[,count] +new[,count] @@" with a small scanner. */
static int parse_hunk_header(const char *line, size_t len, PgDiffHunk *hunk)
{
    size_t pos = 3;
    int side;

    memset(hunk, 0, sizeof(*hunk));
    if (len < 4 || line[0] != '@' || line[1] != '@' || line[2] != ' ') {
        return -1;
    }
    for (side = 0; side < 2; side++) {
        long value = 0;
        long count = 1;
        int digits = 0;

        if (pos >= len || line[pos] != (side == 0 ? '-' : '+')) {
            return -1;
        }
        pos++;
        while (pos < len && line[pos] >= '0' && line[pos] <= '9') {
            value = value * 10 + (line[pos] - '0');
            pos++;
            digits++;
        }
        if (digits == 0) {
            return -1;
        }
        if (pos < len && line[pos] == ',') {
            int count_digits = 0;
            count = 0;
            pos++;
            while (pos < len && line[pos] >= '0' && line[pos] <= '9') {
                count = count * 10 + (line[pos] - '0');
                pos++;
                count_digits++;
            }
            if (count_digits == 0) {
                return -1;
            }
        }
        if (side == 0) {
            hunk->old_start = value;
            hunk->old_count = count;
        } else {
            hunk->new_start = value;
            hunk->new_count = count;
        }
        if (pos < len && line[pos] == ' ') {
            pos++;
        }
    }
    /* An optional " @@" and context may follow; the remainder is not
     * needed for layout (the full line is kept as the hunk header). */
    return 0;
}

int pg_diff_parse_patch(const char *data, size_t len, PgDiffPatch *patch)
{
    size_t offset = 0;
    long long cur_old = 0;
    long long cur_new = 0;
    long long active_hunk = -1;

    pg_diff_patch_init(patch);
    if (!data) {
        return -1;
    }
    while (offset < len) {
        const char *line = data + offset;
        const char *newline = memchr(line, '\n', len - offset);
        size_t line_len = newline ? (size_t)(newline - line) : (len - offset);
        size_t stored_len = line_len;
        int rc;

        offset += line_len + (newline ? 1 : 0);
        if (stored_len > 0 && line[stored_len - 1] == '\r') {
            stored_len--;
        }
        if (line_len == 0) {
            continue;
        }
        if (patch->unsupported_combined) {
            rc = append_header_line(patch, line, stored_len);
            if (rc != 0) {
                return rc;
            }
            continue;
        }
        if (line_len >= 3 && line[0] == '@' && line[1] == '@' && line[2] == '@') {
            patch->unsupported_combined = 1;
            rc = append_header_line(patch, line, stored_len);
            if (rc != 0) {
                return rc;
            }
            continue;
        }
        if (line_len >= 2 && line[0] == '@' && line[1] == '@') {
            PgDiffHunk hunk;
            if (active_hunk >= 0) {
                patch->hunks[active_hunk].line_count =
                    patch->line_count - patch->hunks[active_hunk].first_line;
            }
            rc = parse_hunk_header(line, line_len, &hunk);
            if (rc != 0) {
                return -1;
            }
            hunk.header = dup_line_text(patch, line, stored_len);
            if (!hunk.header) {
                return -2;
            }
            hunk.first_line = patch->line_count;
            if (patch->hunk_count == patch->hunk_cap) {
                size_t new_cap = patch->hunk_cap ? patch->hunk_cap * 2 : 8;
                PgDiffHunk *new_data =
                    realloc(patch->hunks, new_cap * sizeof(PgDiffHunk));
                if (!new_data) {
                    free(hunk.header);
                    return -2;
                }
                patch->hunks = new_data;
                patch->hunk_cap = new_cap;
            }
            patch->hunks[patch->hunk_count] = hunk;
            active_hunk = (long long)patch->hunk_count;
            patch->hunk_count++;
            cur_old = hunk.old_start;
            cur_new = hunk.new_start;
            continue;
        }
        if (active_hunk < 0) {
            if (line_len >= 7 && memcmp(line, "Binary ", 7) == 0) {
                patch->binary = 1;
            }
            rc = append_header_line(patch, line, stored_len);
            if (rc != 0) {
                return rc;
            }
            continue;
        }
        {
            PgDiffLine entry;
            char kind = line[0];

            memset(&entry, 0, sizeof(entry));
            if (kind == ' ' || kind == '+' || kind == '-' || kind == '\\') {
                entry.kind = kind;
            } else {
                return -1;
            }
            if (kind == ' ' || kind == '+') {
                entry.new_no = cur_new++;
            }
            if (kind == ' ' || kind == '-') {
                entry.old_no = cur_old++;
            }
            entry.text = dup_line_text(patch, line + 1, stored_len - 1);
            if (!entry.text) {
                return -2;
            }
            rc = append_patch_line(patch, &entry);
            if (rc != 0) {
                return rc;
            }
        }
    }
    if (active_hunk >= 0) {
        patch->hunks[active_hunk].line_count =
            patch->line_count - patch->hunks[active_hunk].first_line;
    }
    return 0;
}
