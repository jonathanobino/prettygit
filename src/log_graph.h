#ifndef PRETTYGIT_LOG_GRAPH_H
#define PRETTYGIT_LOG_GRAPH_H

#include "log_model.h"

/* Rounded Unicode graph layout computed from commit parents (%P).
 *
 * The engine keeps one column per pending parent hash; each commit is
 * placed at the leftmost column awaiting it (a fresh column when the
 * page starts mid-history), consumes the extra matching columns (they
 * bend into it), inherits the column for its first parent and spawns
 * columns for the remaining parents. Rows are emitted as edge masks
 * per cell, so topology is exact by construction and colors follow
 * the logical lane (palette slot of the column) rather than screen
 * columns. A small sliding set of slots wraps after six lanes.
 *
 * Rows also carry a per-glyph lane table (row->graph_lanes) used by
 * log_view.c to color runs: byte 0 is the base style, 1..6 are palette
 * slots (slot 0 is the muted primary lane) and 0x80 marks commit
 * dots. Terminals without a UTF-8 locale skip the layout entirely. */

/* Lane budget and the resulting bound on one row's cells; shared with
 * the renderer's run buffer. */
#define PG_GRAPH_MAX_COLS 64
#define PG_GRAPH_ROW_CELLS (PG_GRAPH_MAX_COLS * 2 + 2)

/* Non-zero when the current locale can encode the graph glyphs. */
int pg_graph_unicode_supported(void);

/* Lay out a freshly parsed graph-mode page. Best effort: on OOM the
 * rows keep empty graph text and render as a plain commit list.
 * first_parent_only draws the first-parent chain only (matching
 * --first-parent traversal). */
void pg_graph_decorate_page(PgPage *page, int first_parent_only);

/* Unconditional layout, for tests and callers that have already
 * checked the locale. */
void pg_graph_layout_page(PgPage *page, int first_parent_only);

/* Second-line graph prefix for a commit row: glyphs with a downward
 * edge (including the marker) become the lane's vertical, everything
 * else becomes a space. Newly allocated, or NULL on OOM. */
char *pg_graph_continuation(const char *graph);

#endif
