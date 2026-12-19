#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700

#include "log_graph.h"

#include <langinfo.h>
#include <stdlib.h>
#include <string.h>

/* Palette size: slot 0 is the muted primary lane, the rest are hues
 * (see theme.c). Slots wrap after six lanes. */
#define PG_GRAPH_LANES 6

/* Per-cell edge masks. A marker cell always renders as ●; edges only
 * decide the remaining glyphs. */
#define G_U 0x01
#define G_D 0x02
#define G_L 0x04
#define G_R 0x08
#define G_MARK 0x10

/* Grid columns: the parser caps prefixes at PG_LOG_MAX_GRAPH_PREFIX;
 * bends reach at most one column past the last diagonal. */
#define PG_GRAPH_COLS PG_GRAPH_ROW_CELLS

/* A chain (a run of diagonals moving one lane across columns) applies
 * its geometry when it closes, touching every row it spans. The span
 * cap bounds that reach so the row window stays addressable; longer
 * runs are force-closed, which degrades only absurdly wide graphs. */
#define PG_GRAPH_MAX_SPAN 58
#define PG_GRAPH_WINDOW 64
#define PG_GRAPH_MAX_CHAINS 4096
/* Rows this far behind the sweep can no longer be touched by pending
 * or future chains (span cap plus anchor slack). */
#define PG_GRAPH_EMIT_DELAY (PG_GRAPH_MAX_SPAN + 2)

enum {
    G_ANCHOR_EMPTY = 0, /* page start or unexpected anchor: new lane  */
    G_ANCHOR_LANE,      /* '|' above: the lane moves (merge/relocate)  */
    G_ANCHOR_COMMIT,    /* '*' above: spawn ('\') or lane bend ('/')  */
    G_ANCHOR_DOT        /* '.' above: Git pre-drew the horizontal     */
};

typedef struct {
    unsigned char mask[PG_GRAPH_COLS];
    unsigned char lane[PG_GRAPH_COLS]; /* palette byte, 0 = unclaimed */
    const char *src;                   /* ASCII text, owned by the row */
    size_t src_len;
    int keep_ascii; /* unknown glyph: leave the row's text untouched */
    int used;
} GraphCells;

typedef struct {
    int dir;     /* +1: '\' moves right, -1: '/' moves left */
    int lane;    /* palette byte of the moving lane */
    int src_col; /* column of the upper anchor */
    int first_row;
    int last_row; /* most recent diagonal row */
    int last_col;
    int anchor;  /* upper-anchor class of the first diagonal */
    int dot_row; /* anchor cell for G_ANCHOR_DOT */
    int dot_col;
    int closed;
} GraphChain;

typedef struct {
    GraphCells cells[PG_GRAPH_WINDOW];
    GraphChain chains[PG_GRAPH_MAX_CHAINS];
    size_t chain_count;
    unsigned char above[PG_GRAPH_COLS]; /* lanes entering the row   */
    unsigned char below[PG_GRAPH_COLS]; /* lanes leaving the row     */
    int next_slot;
    int aborted; /* chain table full: keep remaining rows as ASCII */
    size_t emitted;
} GraphState;

static int classify(char ch)
{
    switch (ch) {
    case ' ': case '\t':
        return ' ';
    case '|': case '*': case '/': case '\\':
        return ch;
    case '-': case '_':
        return '-';
    case '.':
        return '.';
    default:
        return '?';
    }
}

static char cell_at(const GraphState *g, int row, int col)
{
    const GraphCells *gr;

    if (row < 0 || col < 0 || col >= PG_GRAPH_COLS) {
        return ' ';
    }
    gr = &g->cells[row % PG_GRAPH_WINDOW];
    if (!gr->used || (size_t)col >= gr->src_len) {
        return ' ';
    }
    return gr->src[col];
}

static unsigned char new_lane(GraphState *g)
{
    unsigned char lane = (unsigned char)(g->next_slot % PG_GRAPH_LANES + 1);

    g->next_slot++;
    return lane;
}

/* Compose one edge into a cell. Masks merge; the first lane to claim a
 * cell keeps its color, so through-lanes dominate shared junctions. */
static void add_edge(GraphCells *gr, int col, unsigned char mask,
                     unsigned char lane)
{
    if (col < 0 || col >= PG_GRAPH_COLS) {
        return;
    }
    gr->mask[col] |= mask;
    if (!gr->lane[col]) {
        gr->lane[col] = lane;
    }
}

static void add_vertical(GraphCells *gr, int col, unsigned char lane)
{
    add_edge(gr, col, G_U | G_D, lane);
}

static GraphChain *chain_new(GraphState *g, int dir, int row, int col,
                             int anchor, int anchor_col, unsigned char lane)
{
    GraphChain *ch;

    if (g->chain_count >= PG_GRAPH_MAX_CHAINS) {
        g->aborted = 1;
        return NULL;
    }
    ch = &g->chains[g->chain_count++];
    memset(ch, 0, sizeof(*ch));
    ch->dir = dir;
    ch->lane = lane;
    ch->src_col = anchor_col;
    ch->first_row = row;
    ch->last_row = row;
    ch->last_col = col;
    ch->anchor = anchor;
    return ch;
}

/* The diagonal at (row, col) continues a chain that stepped through
 * (row-1, col±1); Git skips over a column when another lane occupies
 * the intermediate one, so col±2 is accepted as well. */
static GraphChain *chain_continuation(GraphState *g, int row, int col,
                                      int dir)
{
    size_t i;

    for (i = 0; i < g->chain_count; i++) {
        GraphChain *ch = &g->chains[i];
        if (ch->closed || ch->dir != dir || ch->last_row != row - 1) {
            continue;
        }
        if (ch->last_col == col - dir || ch->last_col == col - 2 * dir) {
            return ch;
        }
    }
    return NULL;
}

/* A chain whose last diagonal sits in row-1 arrives at its target
 * column in this row. */
static GraphChain *chain_arriving(GraphState *g, int row, int col)
{
    size_t i;

    for (i = 0; i < g->chain_count; i++) {
        GraphChain *ch = &g->chains[i];
        if (ch->closed || ch->last_row != row - 1) {
            continue;
        }
        if (ch->last_col + ch->dir == col) {
            return ch;
        }
    }
    return NULL;
}

/* The lane merges and ends: corner at its source column on the last
 * diagonal row, a horizontal, and a junction where it meets the
 * target lane or commit one row below. */
static void chain_close_merge(GraphState *g, GraphChain *ch)
{
    GraphCells *bend;
    int tgt = ch->last_col + ch->dir;
    int lo = tgt < ch->src_col ? tgt : ch->src_col;
    int hi = tgt < ch->src_col ? ch->src_col : tgt;
    int row, col;

    ch->closed = 1;
    for (row = ch->first_row; row < ch->last_row; row++) {
        add_vertical(&g->cells[row % PG_GRAPH_WINDOW], ch->src_col, ch->lane);
    }
    bend = &g->cells[ch->last_row % PG_GRAPH_WINDOW];
    if ((bend->mask[ch->src_col] & G_D) &&
        bend->lane[ch->src_col] == ch->lane) {
        /* The run transits into the bend row through its own lane's
         * vertical: the corner is the lane leaving sideways, so the
         * downward edge is its departure, not a through-lane. */
        bend->mask[ch->src_col] &= (unsigned char)~G_D;
    }
    add_edge(bend, ch->src_col, G_U | (ch->dir < 0 ? G_L : G_R), ch->lane);
    for (col = lo + 1; col < hi; col++) {
        add_edge(bend, col, G_L | G_R, ch->lane);
    }
    add_edge(bend, tgt, (ch->dir < 0 ? G_R : G_L) | G_D, ch->lane);
}

/* The lane survives the move: bend on its first diagonal row, then
 * descend at the target column until the arrival row (exclusive; the
 * arriving cell itself is the adopter). */
static void chain_close_move(GraphState *g, GraphChain *ch, int arrive_row)
{
    GraphCells *bend = &g->cells[ch->first_row % PG_GRAPH_WINDOW];
    int tgt = ch->last_col + ch->dir;
    int lo = tgt < ch->src_col ? tgt : ch->src_col;
    int hi = tgt < ch->src_col ? ch->src_col : tgt;
    int row, col;

    ch->closed = 1;
    if ((bend->mask[ch->src_col] & G_D) &&
        bend->lane[ch->src_col] == ch->lane) {
        /* Same as in chain_close_merge: the run transits into its bend
         * row through its own vertical and leaves sideways. */
        bend->mask[ch->src_col] &= (unsigned char)~G_D;
    }
    add_edge(bend, ch->src_col, G_U | (ch->dir < 0 ? G_L : G_R), ch->lane);
    for (col = lo + 1; col < hi; col++) {
        add_edge(bend, col, G_L | G_R, ch->lane);
    }
    add_edge(bend, tgt, (ch->dir < 0 ? G_R : G_L) | G_D, ch->lane);
    for (row = ch->first_row + 1; row < arrive_row; row++) {
        add_vertical(&g->cells[row % PG_GRAPH_WINDOW], tgt, ch->lane);
    }
}

/* Git pre-drew the horizontal on the anchor row ('-.'), so the whole
 * run collapses onto it: horizontal from the commit marker to the
 * final target column, corner there, then verticals. */
static void chain_close_dot(GraphState *g, GraphChain *ch)
{
    GraphCells *gr = &g->cells[ch->dot_row % PG_GRAPH_WINDOW];
    int tgt = ch->last_col + ch->dir;
    int s = ch->dot_col;
    int col, row;

    ch->closed = 1;
    while (s > 0) {
        char stub = cell_at(g, ch->dot_row, s - 1);
        if (stub != '-' && stub != '_') {
            break;
        }
        s--;
    }
    for (col = s; col < tgt; col++) {
        add_edge(gr, col, G_L | G_R, ch->lane);
    }
    add_edge(gr, tgt, (ch->dir < 0 ? G_R : G_L) | G_D, ch->lane);
    for (row = ch->dot_row + 1; row <= ch->last_row; row++) {
        add_vertical(&g->cells[row % PG_GRAPH_WINDOW], tgt, ch->lane);
    }
}

static void chain_close_arrival(GraphState *g, GraphChain *ch, int row)
{
    if (ch->anchor == G_ANCHOR_DOT) {
        chain_close_dot(g, ch);
    } else {
        chain_close_move(g, ch, row);
    }
}

static void sweep_row(GraphState *g, size_t r)
{
    GraphCells *gr = &g->cells[r % PG_GRAPH_WINDOW];
    const char *src = gr->src;
    size_t len = gr->src_len;
    size_t c;
    size_t i;

    memset(g->below, 0, sizeof(g->below));

    /* Diagonals first: extend or start lane moves. */
    for (c = 0; c < len; c++) {
        char cls = classify(src[c]);
        int dir;
        GraphChain *ch;

        if (cls != '/' && cls != '\\') {
            continue;
        }
        dir = cls == '\\' ? 1 : -1;
        ch = chain_continuation(g, (int)r, (int)c, dir);
        if (ch) {
            if ((int)r - ch->first_row >= PG_GRAPH_MAX_SPAN) {
                /* Bound the span: close here, continue as a new run. */
                chain_close_merge(g, ch);
                ch = NULL;
            } else {
                ch->last_row = (int)r;
                ch->last_col = (int)c;
                continue;
            }
        }
        {
            int anchor_col = (int)c - dir;
            char anchor = classify(cell_at(g, (int)r - 1, anchor_col));
            int anchor_kind;
            unsigned char lane;

            if (anchor == '*') {
                anchor_kind = G_ANCHOR_COMMIT;
                if (dir < 0) {
                    /* The commit's own lane bends toward its parent. */
                    GraphCells *prev = &g->cells[((int)r - 1) %
                                                 PG_GRAPH_WINDOW];
                    lane = prev->lane[anchor_col];
                    if (!lane) {
                        lane = new_lane(g);
                    }
                } else {
                    /* A new parent lane spawns below the commit. */
                    lane = new_lane(g);
                }
            } else if (anchor == '|') {
                anchor_kind = G_ANCHOR_LANE;
                lane = g->above[anchor_col >= 0 ? anchor_col : 0];
                if (!lane) {
                    lane = new_lane(g);
                }
            } else {
                anchor_kind = anchor == '.' ? G_ANCHOR_DOT : G_ANCHOR_EMPTY;
                /* Git draws a run's turn-back (| |_|/) as an opposite
                 * diagonal leaving the empty cell where that run just
                 * arrived: adopt its lane instead of starting a new
                 * one, and close it without a transit vertical (the
                 * turn-back's corner takes that cell). */
                GraphChain *turn = chain_arriving(g, (int)r, anchor_col);
                if (anchor_kind == G_ANCHOR_EMPTY && turn && turn->dir != dir) {
                    lane = turn->lane;
                    chain_close_move(g, turn, (int)r);
                    g->below[anchor_col] = lane;
                } else {
                    lane = new_lane(g);
                }
            }
            ch = chain_new(g, dir, (int)r, (int)c, anchor_kind, anchor_col,
                           lane);
            if (!ch) {
                return; /* aborted: remaining rows keep ASCII */
            }
            if (anchor_kind == G_ANCHOR_DOT) {
                ch->dot_row = (int)r - 1;
                ch->dot_col = anchor_col;
            }
        }
    }

    /* Verticals, commits and stubs. */
    for (c = 0; c < len; c++) {
        char cls = classify(src[c]);
        unsigned char lane;

        if (cls != '|' && cls != '*') {
            if (cls == '-') {
                gr->mask[c] |= G_L | G_R;
            }
            continue;
        }
        lane = g->above[c];
        if (!lane) {
            GraphChain *arr = chain_arriving(g, (int)r, (int)c);
            if (arr) {
                /* A lane moved into this column and lives on here. */
                lane = arr->lane;
                chain_close_arrival(g, arr, (int)r);
            } else {
                lane = new_lane(g);
            }
        }
        gr->mask[c] |= G_U | G_D | (cls == '*' ? G_MARK : 0);
        gr->lane[c] = lane;
        g->below[c] = lane;
    }

    /* Arriving chains nobody adopted: they merge into a lane that
     * keeps its own identity, or continue in a free column. */
    for (i = 0; i < g->chain_count; i++) {
        GraphChain *ch = &g->chains[i];
        int tgt;

        if (ch->closed || ch->last_row != (int)r - 1) {
            continue;
        }
        tgt = ch->last_col + ch->dir;
        if (tgt < 0 || tgt >= PG_GRAPH_COLS) {
            chain_close_merge(g, ch);
            continue;
        }
        if ((gr->mask[tgt] & G_U) && (gr->mask[tgt] & G_D)) {
            chain_close_merge(g, ch);
        } else {
            chain_close_arrival(g, ch, (int)r + 1);
            add_vertical(gr, tgt, ch->lane);
            g->below[tgt] = ch->lane;
        }
    }

    /* Lanes leaving this row become the lanes entering the next one. */
    memcpy(g->above, g->below, sizeof(g->above));
}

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

static void emit_row(PgPage *page, size_t index, GraphCells *gr)
{
    PgLogRow *row = &page->rows[index];
    char text[PG_GRAPH_COLS * 3 + 1];
    unsigned char lanes[PG_GRAPH_COLS];
    size_t text_len = 0;
    int last = -1;
    int c;
    char *copy;
    unsigned char *lane_copy;

    if (!gr->used || gr->keep_ascii) {
        return;
    }
    for (c = 0; c < PG_GRAPH_COLS; c++) {
        if (gr->mask[c]) {
            last = c;
        }
    }
    if (last < 0) {
        return; /* translated away: keep the original text */
    }
    for (c = 0; c <= last; c++) {
        const char *glyph = glyph_for(gr->mask[c]);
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
    copy = malloc(text_len + 1);
    lane_copy = malloc((size_t)last + 1);
    if (!copy || !lane_copy) {
        free(copy);
        free(lane_copy);
        return; /* keep the ASCII text on allocation failure */
    }
    memcpy(copy, text, text_len + 1);
    memcpy(lane_copy, lanes, (size_t)last + 1);
    free(row->graph);
    row->graph = copy;
    free(row->graph_lanes);
    row->graph_lanes = lane_copy;
}

void pg_graph_translate_page(PgPage *page)
{
    GraphState *g;
    size_t r;

    if (!page || page->row_count == 0) {
        return;
    }
    g = calloc(1, sizeof(*g));
    if (!g) {
        return;
    }
    for (r = 0; r < page->row_count && !g->aborted; r++) {
        GraphCells *gr = &g->cells[r % PG_GRAPH_WINDOW];
        const char *src = page->rows[r].graph;
        size_t len = src ? strlen(src) : 0;
        size_t i;
        int keep = 0;

        if (len >= PG_GRAPH_COLS) {
            len = PG_GRAPH_COLS - 1; /* defensive clamp */
            keep = 1;
        }
        for (i = 0; i < len; i++) {
            if (classify(src[i]) == '?') {
                keep = 1; /* untrusted text: keep the row's ASCII */
                break;
            }
        }
        memset(gr, 0, sizeof(*gr));
        gr->src = src;
        gr->src_len = len;
        gr->keep_ascii = keep;
        gr->used = 1;
        sweep_row(g, r);
        /* Rows far enough behind can no longer be touched by pending
         * or future chains; rewrite them now. */
        while (g->emitted + PG_GRAPH_EMIT_DELAY <= r) {
            emit_row(page, g->emitted,
                     &g->cells[g->emitted % PG_GRAPH_WINDOW]);
            g->emitted++;
        }
    }
    if (!g->aborted) {
        size_t i;

        /* Close runs still open at the page boundary. */
        for (i = 0; i < g->chain_count; i++) {
            GraphChain *ch = &g->chains[i];
            if (!ch->closed && ch->last_row == (int)page->row_count - 1) {
                chain_close_merge(g, ch);
            }
        }
        while (g->emitted < page->row_count) {
            emit_row(page, g->emitted,
                     &g->cells[g->emitted % PG_GRAPH_WINDOW]);
            g->emitted++;
        }
    }
    free(g);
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

void pg_graph_decorate_page(PgPage *page)
{
    if (!pg_graph_unicode_supported()) {
        return;
    }
    pg_graph_translate_page(page);
}

/* One three-byte box glyph from the translator's own alphabet. */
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
            /* ASCII rows keep the historical mapping: markers become
             * verticals, transient edges become spaces, anything else
             * (e.g. Git's '.') passes through unchanged. */
            char ch = graph[i];

            if (ch == '*' || ch == '|') {
                copy[o++] = '|';
            } else if (ch == '\\' || ch == '/' || ch == '_' ||
                       ch == '-') {
                copy[o++] = ' ';
            } else {
                copy[o++] = ch;
            }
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
