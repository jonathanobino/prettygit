#ifndef PRETTYGIT_DIFF_LAYOUT_H
#define PRETTYGIT_DIFF_LAYOUT_H

#include "diff_model.h"

/* Zero-initialize per hunk. Both sides advance together on context. */
typedef struct {
    size_t old_next;
    size_t new_next;
    size_t last;
} PgDiffLayout;

size_t pg_diff_layout_step(PgDiffLayout *layout, char kind);
size_t pg_diff_sbs_rows(const PgDiffPatch *patch, const PgDiffHunk *hunk);

#endif
