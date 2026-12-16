#define _POSIX_C_SOURCE 200809L
#include "diff_layout.h"

#include <string.h>

static size_t height(const PgDiffLayout *layout)
{
    return layout->old_next > layout->new_next ? layout->old_next
                                                : layout->new_next;
}

size_t pg_diff_layout_step(PgDiffLayout *layout, char kind)
{
    switch (kind) {
    case PG_DIFF_LINE_CONTEXT:
        layout->last = height(layout);
        layout->old_next = layout->new_next = layout->last + 1;
        break;
    case PG_DIFF_LINE_DELETE:
        layout->last = layout->old_next++;
        break;
    case PG_DIFF_LINE_ADD:
        layout->last = layout->new_next++;
        break;
    case PG_DIFF_LINE_MARKER:
        /* No-newline annotations stay on the preceding cell. */
        break;
    }
    return layout->last;
}

size_t pg_diff_sbs_rows(const PgDiffPatch *patch, const PgDiffHunk *hunk)
{
    PgDiffLayout layout = {0};

    for (size_t i = 0; i < hunk->line_count; i++) {
        pg_diff_layout_step(&layout, patch->lines[hunk->first_line + i].kind);
    }
    return height(&layout);
}

#define MAX_CHANGE_ROWS 128
#define MAX_CHANGE_BYTES 4096

/* Match the same ordinal on the opposite side, ignoring no-newline
 * annotations. Cap both directions even when starting deep in a hunk. */
static const char *paired_text(const PgDiffPatch *patch, const PgDiffHunk *hunk,
                               const PgDiffLine *line)
{
    const PgDiffLine *first = patch->lines + hunk->first_line;
    const PgDiffLine *end = first + hunk->line_count;
    const PgDiffLine *start = line;
    const char *match = NULL;
    size_t ordinal = 0, opposite = 0;

    while (start > first && start[-1].kind != PG_DIFF_LINE_CONTEXT) {
        if (line - start >= MAX_CHANGE_ROWS - 1) {
            return NULL;
        }
        start--;
        if (start->kind == line->kind) {
            ordinal++;
        }
    }
    for (const PgDiffLine *p = start; p < end && p->kind != PG_DIFF_LINE_CONTEXT; p++) {
        if (p - start >= MAX_CHANGE_ROWS) {
            return NULL;
        }
        if (p->kind != line->kind && p->kind != PG_DIFF_LINE_MARKER &&
            opposite++ == ordinal) {
            match = p->text;
        }
    }
    return match;
}

static int continuation(char c)
{
    return ((unsigned char)c & 0xC0) == 0x80;
}

PgTextSpan pg_diff_change_span(const PgDiffPatch *patch, const PgDiffHunk *hunk,
                               const PgDiffLine *line)
{
    PgTextSpan span = {0};
    const char *other;
    size_t end;

    if (line->kind != PG_DIFF_LINE_DELETE && line->kind != PG_DIFF_LINE_ADD) {
        return span;
    }
    other = paired_text(patch, hunk, line);
    if (!other) {
        return span;
    }
    span.end = strnlen(line->text, MAX_CHANGE_BYTES + 1);
    end = strnlen(other, MAX_CHANGE_BYTES + 1);
    if (span.end > MAX_CHANGE_BYTES || end > MAX_CHANGE_BYTES) {
        return (PgTextSpan){0};
    }
    while (span.start < span.end && span.start < end &&
           line->text[span.start] == other[span.start]) {
        span.start++;
    }
    /* Common bytes may end or begin in the middle of a UTF-8 character. */
    while (span.start && continuation(line->text[span.start])) {
        span.start--;
    }
    while (span.end > span.start && end > span.start &&
           line->text[span.end - 1] == other[end - 1]) {
        span.end--;
        end--;
    }
    while (continuation(line->text[span.end])) {
        span.end++;
    }
    return span;
}
