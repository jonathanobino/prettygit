#include "diff_layout.h"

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
