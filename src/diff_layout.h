#ifndef PRETTYGIT_DIFF_LAYOUT_H
#define PRETTYGIT_DIFF_LAYOUT_H

#include "diff_model.h"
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

#endif
