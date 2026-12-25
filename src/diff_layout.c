#define _POSIX_C_SOURCE 200809L
#include "diff_layout.h"

#include <stdlib.h>
#include <string.h>

static size_t height(const PgDiffLayout *layout)
{
    return layout->old_next > layout->new_next ? layout->old_next
                                                : layout->new_next;
}

int pg_diff_number_width(long long value)
{
    long long v = value;
    int width = 1;

    if (v < 0) {
        v = -v;
        width++;
    }
    while (v >= 10) {
        v /= 10;
        width++;
    }
    return width;
}

int pg_diff_gutter_width(int width)
{
    return width > 20 ? 20 : width;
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

/* ------------------------------------------------------------------ */
/* Precomputed per-patch layout and bounded lexer checkpoints          */
/* ------------------------------------------------------------------ */

static void advance_lex(const PgDiffPatch *patch, size_t line_index,
                        PgLang lang, PgLexState *state)
{
    PgToken discard[32];

    if (lang == PG_LANG_PLAIN || line_index >= patch->line_count) {
        return;
    }
    (void)pg_highlight_line(patch->lines[line_index].text, lang, state,
                            discard, sizeof(discard) / sizeof(discard[0]));
}

static size_t range_checkpoint_count(size_t line_count, size_t interval)
{
    if (line_count == 0 || interval == 0) {
        return 0;
    }
    return (line_count - 1) / interval;
}

static const PgDiffLexCheckpoint *checkpoint_before(
    const PgDiffPatch *patch, size_t first_line, size_t end_line,
    size_t target_line)
{
    size_t low = 0;
    size_t high;

    if (!patch->lex_checkpoints || patch->lex_checkpoint_count == 0 ||
        end_line <= first_line) {
        return NULL;
    }
    if (target_line < first_line) {
        target_line = first_line;
    }
    high = patch->lex_checkpoint_count;
    while (low < high) {
        size_t middle = low + (high - low) / 2;

        if (patch->lex_checkpoints[middle].line_index <= target_line) {
            low = middle + 1;
        } else {
            high = middle;
        }
    }
    if (low == 0) {
        return NULL;
    }
    {
        const PgDiffLexCheckpoint *checkpoint =
            &patch->lex_checkpoints[low - 1];

        if (checkpoint->line_index < first_line ||
            checkpoint->line_index >= end_line) {
            return NULL;
        }
        return checkpoint;
    }
}

void pg_diff_prepare_patch(PgDiffPatch *patch, PgLang lang)
{
    size_t i;
    size_t interval = 0;
    size_t total_checkpoints = 0;
    size_t filled = 0;
    long long unified_offset = 0;
    long long sbs_offset = 0;
    int build_checkpoints = 0;

    if (!patch) {
        return;
    }
    free(patch->lex_checkpoints);
    patch->lex_checkpoints = NULL;
    patch->lex_checkpoint_count = 0;
    patch->lex_checkpoint_interval = 0;
    patch->layout_ready = 1;
    patch->unified_old_width = 1;
    patch->unified_new_width = 1;
    patch->sbs_num_width = 1;
    patch->unified_rows = 0;
    patch->sbs_rows = 0;

    for (i = 0; i < patch->hunk_count; i++) {
        const PgDiffHunk *hunk = &patch->hunks[i];
        long long old_end = hunk->old_start + hunk->old_count;
        long long new_end = hunk->new_start + hunk->new_count;
        int ow = pg_diff_gutter_width(
            pg_diff_number_width(old_end > 0 ? old_end : 1));
        int nw = pg_diff_gutter_width(
            pg_diff_number_width(new_end > 0 ? new_end : 1));

        if (ow > patch->unified_old_width) {
            patch->unified_old_width = ow;
        }
        if (nw > patch->unified_new_width) {
            patch->unified_new_width = nw;
        }
        if (ow > patch->sbs_num_width) {
            patch->sbs_num_width = ow;
        }
        if (nw > patch->sbs_num_width) {
            patch->sbs_num_width = nw;
        }
    }

    if (lang != PG_LANG_PLAIN && patch->line_count > 0) {
        interval =
            (patch->line_count + PG_DIFF_MAX_LEX_CHECKPOINTS - 1) /
            PG_DIFF_MAX_LEX_CHECKPOINTS;
        if (interval < PG_DIFF_MIN_LEX_CHECKPOINT_INTERVAL) {
            interval = PG_DIFF_MIN_LEX_CHECKPOINT_INTERVAL;
        }
        if (patch->hunk_count > 0) {
            for (i = 0; i < patch->hunk_count; i++) {
                total_checkpoints +=
                    range_checkpoint_count(patch->hunks[i].line_count,
                                           interval);
            }
        } else {
            total_checkpoints =
                range_checkpoint_count(patch->line_count, interval);
        }
        if (total_checkpoints > 0 &&
            total_checkpoints <= PG_DIFF_MAX_LEX_CHECKPOINTS) {
            patch->lex_checkpoints =
                calloc(total_checkpoints, sizeof(*patch->lex_checkpoints));
            if (patch->lex_checkpoints) {
                patch->lex_checkpoint_count = total_checkpoints;
                patch->lex_checkpoint_interval = interval;
                build_checkpoints = 1;
            }
        }
    }

    if (patch->hunk_count > 0) {
        for (i = 0; i < patch->hunk_count; i++) {
            PgDiffHunk *hunk = &patch->hunks[i];
            PgDiffLayout layout = {0};
            PgLexState unified_state;
            PgLexState old_state;
            PgLexState new_state;
            size_t j;

            pg_highlight_init_state(&unified_state);
            pg_highlight_init_state(&old_state);
            pg_highlight_init_state(&new_state);
            hunk->unified_offset = unified_offset;
            hunk->sbs_offset = sbs_offset;
            for (j = 0; j < hunk->line_count; j++) {
                size_t line_index = hunk->first_line + j;
                char kind = patch->lines[line_index].kind;

                if (build_checkpoints && j > 0 && j % interval == 0 &&
                    filled < patch->lex_checkpoint_count) {
                    PgDiffLexCheckpoint *checkpoint =
                        &patch->lex_checkpoints[filled++];

                    checkpoint->line_index = line_index;
                    checkpoint->layout = layout;
                    checkpoint->unified_state = unified_state;
                    checkpoint->old_state = old_state;
                    checkpoint->new_state = new_state;
                }
                if (lang != PG_LANG_PLAIN) {
                    advance_lex(patch, line_index, lang, &unified_state);
                    if (kind != PG_DIFF_LINE_ADD) {
                        advance_lex(patch, line_index, lang, &old_state);
                    }
                    if (kind != PG_DIFF_LINE_DELETE) {
                        advance_lex(patch, line_index, lang, &new_state);
                    }
                }
                pg_diff_layout_step(&layout, kind);
            }
            hunk->sbs_rows = height(&layout);
            unified_offset += 1 + (long long)hunk->line_count;
            sbs_offset += 1 + (long long)hunk->sbs_rows;
        }
        patch->unified_rows = unified_offset;
        patch->sbs_rows = sbs_offset;
    } else if (build_checkpoints) {
        PgDiffLayout layout = {0};
        PgLexState unified_state;
        PgLexState old_state;
        PgLexState new_state;
        size_t j;

        pg_highlight_init_state(&unified_state);
        pg_highlight_init_state(&old_state);
        pg_highlight_init_state(&new_state);
        for (j = 0; j < patch->line_count; j++) {
            char kind = patch->lines[j].kind;

            if (j > 0 && j % interval == 0 &&
                filled < patch->lex_checkpoint_count) {
                PgDiffLexCheckpoint *checkpoint =
                    &patch->lex_checkpoints[filled++];

                checkpoint->line_index = j;
                checkpoint->layout = layout;
                checkpoint->unified_state = unified_state;
                checkpoint->old_state = old_state;
                checkpoint->new_state = new_state;
            }
            advance_lex(patch, j, lang, &unified_state);
            if (kind != PG_DIFF_LINE_ADD) {
                advance_lex(patch, j, lang, &old_state);
            }
            if (kind != PG_DIFF_LINE_DELETE) {
                advance_lex(patch, j, lang, &new_state);
            }
            pg_diff_layout_step(&layout, kind);
        }
    }
    if (patch->lex_checkpoints) {
        patch->lex_checkpoint_count = filled;
        if (filled == 0) {
            free(patch->lex_checkpoints);
            patch->lex_checkpoints = NULL;
            patch->lex_checkpoint_interval = 0;
        }
    }
}

void pg_diff_unified_state_at(const PgDiffPatch *patch, size_t first_line,
                              size_t line_count, size_t target_line,
                              PgLang lang, PgLexState *state)
{
    const PgDiffLexCheckpoint *checkpoint;
    size_t end_line = first_line + line_count;
    size_t start;

    pg_highlight_init_state(state);
    if (!patch || line_count == 0) {
        return;
    }
    if (target_line > end_line) {
        target_line = end_line;
    }
    checkpoint = checkpoint_before(patch, first_line, end_line, target_line);
    if (checkpoint) {
        *state = checkpoint->unified_state;
        start = checkpoint->line_index;
    } else {
        start = first_line;
    }
    if (start < first_line) {
        start = first_line;
    }
    if (lang != PG_LANG_PLAIN) {
        for (; start < target_line; start++) {
            advance_lex(patch, start, lang, state);
        }
    }
}

void pg_diff_sbs_state_at(const PgDiffPatch *patch, const PgDiffHunk *hunk,
                          size_t target_line, PgLang lang,
                          PgDiffLayout *layout, PgLexState *old_state,
                          PgLexState *new_state)
{
    const PgDiffLexCheckpoint *checkpoint;
    size_t end_line = hunk->first_line + hunk->line_count;
    size_t start;
    size_t i;

    memset(layout, 0, sizeof(*layout));
    pg_highlight_init_state(old_state);
    pg_highlight_init_state(new_state);
    if (target_line < hunk->first_line) {
        target_line = hunk->first_line;
    }
    if (target_line > end_line) {
        target_line = end_line;
    }
    checkpoint =
        checkpoint_before(patch, hunk->first_line, end_line, target_line);
    if (checkpoint) {
        *layout = checkpoint->layout;
        *old_state = checkpoint->old_state;
        *new_state = checkpoint->new_state;
        start = checkpoint->line_index;
    } else {
        start = hunk->first_line;
    }
    for (i = start; i < target_line; i++) {
        char kind = patch->lines[i].kind;

        if (lang != PG_LANG_PLAIN) {
            if (kind != PG_DIFF_LINE_ADD) {
                advance_lex(patch, i, lang, old_state);
            }
            if (kind != PG_DIFF_LINE_DELETE) {
                advance_lex(patch, i, lang, new_state);
            }
        }
        pg_diff_layout_step(layout, kind);
    }
}

void pg_diff_sbs_state_for_row(const PgDiffPatch *patch,
                               const PgDiffHunk *hunk, long long target_row,
                               size_t *line_index, PgDiffLayout *layout,
                               PgLexState *old_state, PgLexState *new_state)
{
    size_t end_line = hunk->first_line + hunk->line_count;
    size_t low = 0;
    size_t high = patch->lex_checkpoint_count;
    size_t first_cp;
    size_t end_cp;
    size_t start;

    memset(layout, 0, sizeof(*layout));
    pg_highlight_init_state(old_state);
    pg_highlight_init_state(new_state);
    *line_index = hunk->first_line;
    if (!patch->lex_checkpoints || patch->lex_checkpoint_count == 0 ||
        hunk->line_count == 0 || target_row <= 0) {
        return;
    }
    while (low < high) {
        size_t middle = low + (high - low) / 2;

        if (patch->lex_checkpoints[middle].line_index < hunk->first_line) {
            low = middle + 1;
        } else {
            high = middle;
        }
    }
    first_cp = low;
    high = patch->lex_checkpoint_count;
    while (low < high) {
        size_t middle = low + (high - low) / 2;

        if (patch->lex_checkpoints[middle].line_index < end_line) {
            low = middle + 1;
        } else {
            high = middle;
        }
    }
    end_cp = low;
    if (first_cp >= end_cp) {
        return;
    }
    /* Layout row counters never decrease, so the safe prefix is monotonic.
     * Requiring max counters <= target_row (with target_row > 0) ensures
     * every skipped line has a row strictly above the viewport, including
     * no-newline markers that reuse the previous row. */
    low = first_cp;
    high = end_cp;
    while (low < high) {
        size_t middle = low + (high - low) / 2;
        const PgDiffLexCheckpoint *checkpoint =
            &patch->lex_checkpoints[middle];

        if ((long long)height(&checkpoint->layout) <= target_row) {
            low = middle + 1;
        } else {
            high = middle;
        }
    }
    if (low == first_cp) {
        return;
    }
    start = low - 1;
    {
        const PgDiffLexCheckpoint *checkpoint =
            &patch->lex_checkpoints[start];

        *line_index = checkpoint->line_index;
        *layout = checkpoint->layout;
        *old_state = checkpoint->old_state;
        *new_state = checkpoint->new_state;
    }
}
