#ifndef PRETTYGIT_DIFF_LAYOUT_H
#define PRETTYGIT_DIFF_LAYOUT_H

#include "diff_model.h"
#include "highlight.h"
#include "text_util.h"

/* Zero-initialize per hunk. Both sides advance together on context. */
typedef struct {
    size_t old_next;
    size_t new_next;
    size_t last;
} PgDiffLayout;

size_t pg_diff_layout_step(PgDiffLayout *layout, char kind);
size_t pg_diff_sbs_rows(const PgDiffPatch *patch, const PgDiffHunk *hunk);

/* Visible line only. An empty span keeps ordinary whole-line styling. */
PgTextSpan pg_diff_change_span(const PgDiffPatch *patch, const PgDiffHunk *hunk,
                               const PgDiffLine *line);

/* Width helpers shared by layout preparation and rendering. */
int pg_diff_number_width(long long value);
int pg_diff_gutter_width(int width);

/* Saved lexer/layout state before a patch line at a fixed interval inside a
 * hunk. Bounds: at most PG_DIFF_MAX_LEX_CHECKPOINTS entries (about 224 KiB
 * on a 64-bit build), with an interval of at least
 * PG_DIFF_MIN_LEX_CHECKPOINT_INTERVAL lines so each viewport rebuild is
 * bounded. */
#define PG_DIFF_MIN_LEX_CHECKPOINT_INTERVAL 32u
#define PG_DIFF_MAX_LEX_CHECKPOINTS 4096u
typedef struct PgDiffLexCheckpoint {
    size_t line_index; /* state BEFORE this patch line */
    PgDiffLayout layout;
    PgLexState unified_state;
    PgLexState old_state;
    PgLexState new_state;
} PgDiffLexCheckpoint;

/* Precompute gutter widths, per-hunk row offsets and counts, and bounded
 * lexer checkpoints for long hunks. Safe to call once after parsing/loading;
 * allocation failure falls back to scanning from the hunk start. */
void pg_diff_prepare_patch(PgDiffPatch *patch, PgLang lang);

/* Restore the unified lexer state before target_line inside
 * [first_line, first_line + line_count), using checkpoints when present. */
void pg_diff_unified_state_at(const PgDiffPatch *patch, size_t first_line,
                              size_t line_count, size_t target_line,
                              PgLang lang, PgLexState *state);

/* Restore side-by-side layout and per-side lexer state before target_line
 * inside hunk. */
void pg_diff_sbs_state_at(const PgDiffPatch *patch, const PgDiffHunk *hunk,
                          size_t target_line, PgLang lang,
                          PgDiffLayout *layout, PgLexState *old_state,
                          PgLexState *new_state);

/* Pick the first line safe to resume side-by-side rendering from for a
 * viewport whose first row inside the hunk is target_row, restoring state
 * before *line_index. */
void pg_diff_sbs_state_for_row(const PgDiffPatch *patch,
                               const PgDiffHunk *hunk, long long target_row,
                               size_t *line_index, PgDiffLayout *layout,
                               PgLexState *old_state, PgLexState *new_state);

#endif
