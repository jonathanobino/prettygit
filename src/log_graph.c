#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700

#include "log_graph.h"

#include <langinfo.h>
#include <stdlib.h>
#include <string.h>

/* Rounded Unicode graph layout computed from commit parents (%P). */

#define PG_GRAPH_LANES 6

/* Per-cell edge masks. A marker cell always renders as ●; edges only
 * decide the remaining glyphs. */
#define G_U 0x01
#define G_D 0x02
#define G_L 0x04
#define G_R 0x08
#define G_MARK 0x10

/* One lane per two display cells; 64 lanes bound the widest graph and
 * every row's cell count. */
#define PG_GRAPH_ROW_CELLS (PG_GRAPH_MAX_COLS * 2 + 2)

typedef struct {
    const char *hash; /* points into a commit's parents string */
    size_t hash_len;
    unsigned char lane; /* palette byte (slot + 1) */
    int fresh;          /* spawned by the commit just laid out */
    int dead;           /* consumed: bends out on the padding row */
} GraphColumn;

typedef struct {
    unsigned char mask[PG_GRAPH_ROW_CELLS];
    unsigned char lane[PG_GRAPH_ROW_CELLS]; /* palette byte, 0 = base */
    size_t width;                           /* rightmost cell + 1 */
} RowGrid;

typedef struct {
    size_t from; /* column index */
    size_t to;   /* column index */
    unsigned char lane;
    int to_fresh; /* the target column starts here (spawn) */
} GraphBend;

typedef struct {
    GraphColumn cols[PG_GRAPH_MAX_COLS];
    size_t count;
    unsigned char next_slot;
    GraphBend bends[PG_GRAPH_MAX_COLS];
    size_t bend_count;
    int ascii; /* non-UTF-8 locale: draw with plain characters */
} GraphState;

/* ------------------------------------------------------------------ */
/* Glyphs                                                             */

static const char *glyph_for(unsigned char mask)
{
    if (mask & G_MARK) {
        return "●";
    }
    switch (mask & (G_U | G_D | G_L | G_R)) {
    case G_U | G_D:
        return "│";
    case G_L | G_R:
        return "─";
    case G_U | G_L:
        return "╯";
    case G_U | G_R:
        return "╰";
    case G_D | G_L:
        return "╮";
    case G_D | G_R:
        return "╭";
    case G_U | G_D | G_R:
        return "├";
    case G_U | G_D | G_L:
        return "┤";
    case G_D | G_L | G_R:
        return "┬";
    case G_U | G_L | G_R:
        return "┴";
    case G_U | G_D | G_L | G_R:
        return "┼";
    case G_U:
    case G_D:
        return "│";
    case G_L:
    case G_R:
        return "─";
    default:
        return NULL; /* empty cell */
    }
}

/* ASCII fallback for terminals without a UTF-8 locale: the same
 * topology, drawn with the plain characters Git's own graph uses. */
static const char *ascii_glyph_for(unsigned char mask)
{
    if (mask & G_MARK) {
        return "*";
    }
    switch (mask & (G_U | G_D | G_L | G_R)) {
    case G_L | G_R:
        return "-";
    case G_U | G_L:
    case G_U | G_R:
    case G_D | G_L:
    case G_D | G_R:
    case G_U | G_L | G_R:
    case G_D | G_L | G_R:
        return "/";
    default:
        return "|"; /* verticals, junctions, crossings */
    }
}

/* ------------------------------------------------------------------ */
/* Row grid                                                           */

static void grid_add_edge(RowGrid *gr, size_t col, unsigned char mask,
                          unsigned char lane)
{
    if (col >= PG_GRAPH_ROW_CELLS) {
        return;
    }
    if (col + 1 > gr->width) {
        gr->width = col + 1;
    }
    gr->mask[col] |= mask;
    if (!gr->lane[col]) {
        gr->lane[col] = lane;
    }
}

static void grid_reset(RowGrid *gr)
{
    memset(gr->mask, 0, sizeof(gr->mask));
    memset(gr->lane, 0, sizeof(gr->lane));
    gr->width = 0;
}

/* A padding row that only continues the lanes straight down carries no
 * information: the commit's second line already draws those verticals.
 * Skipping it packs the commits two rows apiece, like the no-graph
 * view. Rows with any bend, spawn or merge-in are kept. */
static int grid_is_pure_vertical(const RowGrid *gr)
{
    size_t c;

    for (c = 0; c < gr->width; c++) {
        if (gr->mask[c] & ~(G_U | G_D)) {
            return 0;
        }
    }
    return 1;
}

/* Extend the row to cover the column's cell and set its edges. */
static void grid_add_column(RowGrid *gr, size_t col, unsigned char mask,
                            unsigned char lane)
{
    size_t width = (col + 1) * 2;
    size_t c;

    if (width > PG_GRAPH_ROW_CELLS) {
        width = PG_GRAPH_ROW_CELLS;
    }
    for (c = gr->width; c < width; c++) {
        gr->mask[c] = 0;
        gr->lane[c] = 0;
    }
    gr->width = width;
    grid_add_edge(gr, col * 2, mask, lane);
}

static char *grid_emit(const RowGrid *gr, const GraphState *g,
                       unsigned char **lanes_out, size_t *lanes_len_out)
{
    size_t last = 0;
    int any = 0;
    size_t c;
    char *text;
    unsigned char *lanes;
    size_t text_len = 0;

    for (c = 0; c < gr->width; c++) {
        if (gr->mask[c]) {
            last = c;
            any = 1;
        }
    }
    if (!any) {
        *lanes_out = NULL;
        *lanes_len_out = 0;
        text = malloc(1);
        if (text) {
            text[0] = '\0';
        }
        return text;
    }
    text = malloc((last + 1) * 3 + 1);
    lanes = malloc(last + 1);
    if (!text || !lanes) {
        free(text);
        free(lanes);
        return NULL;
    }
    for (c = 0; c <= last; c++) {
        const char *glyph = g->ascii ? ascii_glyph_for(gr->mask[c])
                                     : glyph_for(gr->mask[c]);
        if (glyph) {
            size_t n = strlen(glyph);
            memcpy(text + text_len, glyph, n);
            text_len += n;
            lanes[c] = gr->lane[c] | (gr->mask[c] & G_MARK ? 0x80 : 0);
        } else {
            text[text_len++] = ' ';
            lanes[c] = 0;
        }
    }
    text[text_len] = '\0';
    *lanes_out = lanes;
    *lanes_len_out = last + 1;
    return text;
}

/* ------------------------------------------------------------------ */
/* Columns                                                            */

static unsigned char new_lane(GraphState *g)
{
    unsigned char lane = (unsigned char)(g->next_slot % PG_GRAPH_LANES + 1);

    g->next_slot++;
    return lane;
}

static int column_matches(const GraphColumn *col, const char *hash,
                          size_t len)
{
    return col->hash_len == len && len > 0 &&
           memcmp(col->hash, hash, len) == 0;
}

static int add_column(GraphState *g, const char *hash, size_t len)
{
    GraphColumn *col;

    if (g->count >= PG_GRAPH_MAX_COLS) {
        return -1;
    }
    col = &g->cols[g->count++];
    col->hash = hash;
    col->hash_len = len;
    col->lane = new_lane(g);
    col->fresh = 1;
    col->dead = 0;
    return (int)(g->count - 1);
}

static void drop_dead(GraphState *g)
{
    size_t i, keep = 0;

    for (i = 0; i < g->count; i++) {
        if (!g->cols[i].dead) {
            g->cols[keep++] = g->cols[i];
        }
    }
    g->count = keep;
}

/* ------------------------------------------------------------------ */
/* Parents iteration                                                  */

typedef struct {
    const char *hash;
    size_t len;
} ParentToken;

static const char *parents_next(const char *p, ParentToken *tok)
{
    while (*p == ' ') {
        p++;
    }
    if (!*p) {
        return NULL;
    }
    tok->hash = p;
    tok->len = 0;
    while (p[tok->len] && p[tok->len] != ' ') {
        tok->len++;
    }
    return p + tok->len;
}

/* ------------------------------------------------------------------ */
/* Layout                                                             */

static void draw_edge(RowGrid *pad, size_t from, size_t to,
                      unsigned char lane, int to_fresh)
{
    size_t lo = from < to ? from : to;
    size_t hi = from < to ? to : from;
    size_t c;

    grid_add_edge(pad, from * 2, to > from ? G_R : G_L, lane);
    for (c = lo * 2 + 1; c < hi * 2; c++) {
        grid_add_edge(pad, c, G_L | G_R, lane);
    }
    grid_add_edge(pad, to * 2,
                  to_fresh ? (G_D | (to > from ? G_L : G_R))
                           : (to > from ? G_L : G_R),
                  lane);
}

static void append_row(PgLogRow *rows, size_t *row_count, size_t row_cap,
                       int is_commit, size_t commit_index, char *text,
                       unsigned char *lanes)
{
    if (*row_count >= row_cap) {
        free(text);
        free(lanes);
        return;
    }
    rows[*row_count].is_commit = is_commit;
    rows[*row_count].commit_index = commit_index;
    rows[*row_count].graph = text;
    rows[*row_count].graph_lanes = lanes;
    (*row_count)++;
}

void pg_graph_layout_page(PgPage *page, int first_parent_only)
{
    GraphState state;
    GraphState *g = &state;
    RowGrid commit_grid;
    RowGrid pad_grid;
    PgLogRow *rows;
    size_t row_cap;
    size_t row_count = 0;
    size_t ci;
    int oom = 0;

    if (!page || page->commit_count == 0) {
        return;
    }
    memset(g, 0, sizeof(*g));
    g->ascii = !pg_graph_unicode_supported();
    memset(&commit_grid, 0, sizeof(commit_grid));
    memset(&pad_grid, 0, sizeof(pad_grid));

    row_cap = page->commit_count * 2 + 1;
    rows = calloc(row_cap, sizeof(*rows));
    if (!rows) {
        return;
    }

    for (ci = 0; ci < page->commit_count && !oom; ci++) {
        const PgCommit *c = &page->commits[ci];
        size_t hash_len = strlen(c->full_hash);
        const char *p;
        ParentToken tok;
        int have_first = 0;
        size_t display = (size_t)-1;
        size_t mi;
        size_t dead[PG_GRAPH_MAX_COLS];
        size_t dead_count = 0;
        char *text;
        unsigned char *lanes;
        size_t lanes_len;

        /* Columns awaiting this commit: the leftmost becomes the
         * display column, the rest merge into it. */
        for (mi = 0; mi < g->count; mi++) {
            if (column_matches(&g->cols[mi], c->full_hash, hash_len)) {
                if (display == (size_t)-1) {
                    display = mi;
                } else if (dead_count < PG_GRAPH_MAX_COLS) {
                    dead[dead_count++] = mi;
                    g->cols[mi].dead = 1;
                }
            }
        }
        if (display == (size_t)-1) {
            /* Page start or a lane-budget overflow: the commit renders
             * without graph text rather than disappearing. */
            display = add_column(g, c->full_hash, hash_len);
            if (display == (size_t)-1) {
                append_row(rows, &row_count, row_cap, 1, ci, NULL, NULL);
                continue;
            }
        }

        /* First parent inherits the display column; a root ends it. */
        p = parents_next(c->parents, &tok);
        if (p) {
            have_first = 1;
            g->cols[display].hash = tok.hash;
            g->cols[display].hash_len = tok.len;
            g->cols[display].fresh = 0;
            p = parents_next(p, &tok);
        } else {
            g->cols[display].dead = 1;
        }

        /* Commit row: the marker on its column, verticals elsewhere. */
        grid_reset(&commit_grid);
        for (mi = 0; mi < g->count; mi++) {
            unsigned char mask = G_U | G_D;
            if (mi == display) {
                mask = have_first ? (G_MARK | G_D) : G_MARK;
            } else if (g->cols[mi].dead) {
                mask = G_U; /* the lane ends at this commit */
            }
            grid_add_column(&commit_grid, mi, mask, g->cols[mi].lane);
        }
        text = grid_emit(&commit_grid, g, &lanes, &lanes_len);
        if (!text) {
            oom = 1;
            break;
        }
        append_row(rows, &row_count, row_cap, 1, ci, text, lanes);

        /* Additional parents spawn or reattach on the padding row. */
        grid_reset(&pad_grid);
        if (have_first && !first_parent_only) {
            while (p) {
                size_t target = (size_t)-1;
                size_t bi;

                for (bi = 0; bi < g->count; bi++) {
                    if (bi != display &&
                        column_matches(&g->cols[bi], tok.hash, tok.len)) {
                        target = bi;
                        break;
                    }
                }
                if (target == (size_t)-1) {
                    if (add_column(g, tok.hash, tok.len) < 0) {
                        break; /* lane budget exhausted */
                    }
                    target = g->count - 1;
                }
                if (g->bend_count < PG_GRAPH_MAX_COLS) {
                    g->bends[g->bend_count].from = display;
                    g->bends[g->bend_count].to = target;
                    g->bends[g->bend_count].lane = g->cols[target].lane;
                    g->bends[g->bend_count].to_fresh =
                        g->cols[target].fresh;
                    g->bend_count++;
                }
                p = parents_next(p, &tok);
            }
        }

        /* Padding row: surviving columns, merge-in bends for the dead
         * ones, then the spawn/reattach bends. */
        if (g->count > 0) {
            size_t dis = display * 2;

            for (mi = 0; mi < g->count; mi++) {
                GraphColumn *col = &g->cols[mi];
                if (col->dead || (col->fresh && mi != display)) {
                    continue; /* merge-in/spawn bends draw these cells */
                }
                grid_add_column(&pad_grid, mi, G_U | G_D, col->lane);
            }
            for (mi = 0; mi < dead_count; mi++) {
                size_t pos = dead[mi] * 2;
                size_t lo = dis < pos ? dis : pos;
                size_t hi = dis < pos ? pos : dis;
                size_t c2;

                grid_add_edge(&pad_grid, pos, G_U | G_L, g->cols[dead[mi]].lane);
                for (c2 = lo + 1; c2 < hi; c2++) {
                    grid_add_edge(&pad_grid, c2, G_L | G_R,
                                  g->cols[dead[mi]].lane);
                }
                grid_add_edge(&pad_grid, dis, G_R, g->cols[dead[mi]].lane);
            }
            for (mi = 0; mi < g->bend_count; mi++) {
                draw_edge(&pad_grid, g->bends[mi].from, g->bends[mi].to,
                          g->bends[mi].lane, g->bends[mi].to_fresh);
            }
            text = grid_emit(&pad_grid, g, &lanes, &lanes_len);
            if (!text) {
                oom = 1;
                break;
            }
            if (text[0] != '\0' && !grid_is_pure_vertical(&pad_grid)) {
                append_row(rows, &row_count, row_cap, 0, 0, text, lanes);
            } else {
                free(text);
                free(lanes);
            }
        }

        /* The dead columns leave; the survivors compact left. */
        drop_dead(g);
        g->bend_count = 0;
        /* The spawn bends owned this commit's padding row; from the
         * next row on the spawned lanes render as ordinary verticals. */
        for (mi = 0; mi < g->count; mi++) {
            g->cols[mi].fresh = 0;
        }
    }

    if (!oom) {
        /* Swap the laid-out rows in; the parsed rows carried no graph
         * text of their own. */
        for (ci = 0; ci < page->row_count; ci++) {
            free(page->rows[ci].graph);
            free(page->rows[ci].graph_lanes);
        }
        free(page->rows);
        page->rows = rows;
        page->row_cap = row_cap;
        page->row_count = row_count;
        return;
    }
    for (ci = 0; ci < row_count; ci++) {
        free(rows[ci].graph);
        free(rows[ci].graph_lanes);
    }
    free(rows);
}

int pg_graph_unicode_supported(void)
{
    static int cached = -1;

    if (cached < 0) {
        const char *codeset = nl_langinfo(CODESET);
        cached = codeset && strcmp(codeset, "UTF-8") == 0;
    }
    return cached;
}

void pg_graph_decorate_page(PgPage *page, int first_parent_only)
{
    /* Non-UTF-8 locales draw the same layout with plain characters. */
    pg_graph_layout_page(page, first_parent_only);
}

/* One three-byte box glyph from the layout's own alphabet. */
static int seq_eq(const char *s, const char *glyph)
{
    return (unsigned char)s[0] >= 0x80 && memcmp(s, glyph, 3) == 0;
}

char *pg_graph_continuation(const char *graph)
{
    size_t len;
    char *copy;
    size_t i = 0;
    size_t o = 0;

    if (!graph) {
        graph = "";
    }
    len = strlen(graph);
    copy = malloc(len + 1); /* output never exceeds the input length */
    if (!copy) {
        return NULL;
    }
    while (i < len) {
        if ((unsigned char)graph[i] < 0x80) {
            /* ASCII rows keep the historical mapping. */
            char ch = graph[i];
            copy[o++] = (ch == '*' || ch == '|') ? '|' : ' ';
            i++;
            continue;
        }
        if (i + 2 >= len) {
            copy[o++] = graph[i]; /* malformed tail: pass through */
            i++;
            continue;
        }
        if (seq_eq(graph + i, "●") || seq_eq(graph + i, "│") ||
            seq_eq(graph + i, "├") || seq_eq(graph + i, "┤") ||
            seq_eq(graph + i, "┼") || seq_eq(graph + i, "┬") ||
            seq_eq(graph + i, "╮") || seq_eq(graph + i, "╭")) {
            memcpy(copy + o, "│", 3); /* downward edge: keep vertical */
            o += 3;
        } else if (seq_eq(graph + i, "─") || seq_eq(graph + i, "┴") ||
                   seq_eq(graph + i, "╰") || seq_eq(graph + i, "╯")) {
            copy[o++] = ' '; /* transient glyph */
        } else {
            memcpy(copy + o, graph + i, 3); /* unknown: pass through */
            o += 3;
        }
        i += 3;
    }
    copy[o] = '\0';
    return copy;
}
