#ifndef PRETTYGIT_LOG_GRAPH_H
#define PRETTYGIT_LOG_GRAPH_H

#include "log_model.h"

/* Hard cap on one translated row's cells: the parser's byte cap plus
 * the one-column reach of bends. Shared by the translator and the
 * renderer's run buffer. */
#define PG_GRAPH_ROW_CELLS (PG_LOG_MAX_GRAPH_PREFIX + 4)

/* Rounded Unicode decoration for `git log --graph` output.
 *
 * Git produces the graph as ASCII connector text; the translator
 * rewrites one freshly parsed page in place. A single sweep tracks the
 * logical lanes (including lanes Git relocates across columns), and
 * every glyph derives from a per-cell edge mask, so topology, commit
 * ordering, row counts and text alignment stay exactly Git's own.
 * Rows also get a per-glyph lane table (row->graph_lanes) used by
 * log_view.c to color runs: byte 0 is the base style, 1..6 are palette
 * slots (slot 0 is the muted primary lane) and 0x80 marks commit
 * dots. Terminals without a UTF-8 locale keep the ASCII text. */

/* Non-zero when the current locale can encode the graph glyphs. */
int pg_graph_unicode_supported(void);

/* Translate a freshly parsed graph-mode page when the locale allows
 * it. Best effort: rows with unknown glyphs or allocation failures
 * keep their ASCII text and NULL lane table. */
void pg_graph_decorate_page(PgPage *page);

/* Unconditional translation, for tests and callers that have already
 * checked the locale. */
void pg_graph_translate_page(PgPage *page);

/* Second-line graph prefix for a commit row: glyphs with a downward
 * edge (including the marker) become the lane's vertical, everything
 * else becomes a space. Newly allocated, or NULL on OOM. */
char *pg_graph_continuation(const char *graph);

#endif
