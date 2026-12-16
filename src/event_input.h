#ifndef PRETTYGIT_EVENT_INPUT_H
#define PRETTYGIT_EVENT_INPUT_H

#include <stddef.h>
#include <stdint.h>

/* Byte-stream input parser for terminal key and mouse sequences.
 *
 * macOS system ncurses (6.0, mouse version 1) silently drops wheel-down
 * mouse reports, so PrettyGit reads stdin itself and parses the standard
 * VT/xterm sequences that terminals (Ghostty, xterm, screen/tmux, Linux
 * console) actually send: CSI and SS3 cursor/function keys, SGR (1006)
 * and legacy X10 mouse reports. Rendering still uses ncurses wide APIs. */

typedef enum {
    PG_INPUT_NONE = 0,
    PG_INPUT_CHAR,    /* codepoint holds a Unicode code point */
    PG_SPECIAL,       /* special holds a PgSpecialKey */
    PG_INPUT_MOUSE,
    PG_INPUT_BACKGROUND
} PgInputType;

typedef enum {
    PG_SPECIAL_UP = 0,
    PG_SPECIAL_DOWN,
    PG_SPECIAL_LEFT,
    PG_SPECIAL_RIGHT,
    PG_SPECIAL_HOME,
    PG_SPECIAL_END,
    PG_SPECIAL_PAGE_UP,
    PG_SPECIAL_PAGE_DOWN,
    PG_SPECIAL_BACKTAB,
    PG_SPECIAL_DELETE
} PgSpecialKey;

typedef struct {
    PgInputType type;
    uint32_t codepoint; /* PG_INPUT_CHAR (27 is a bare Esc key) */
    PgSpecialKey special; /* PG_SPECIAL */
    int light_background; /* PG_INPUT_BACKGROUND */
    int mouse_x;          /* 0-based, PG_INPUT_MOUSE */
    int mouse_y;
    int mouse_button;     /* 1..3 click buttons, 4 wheel up, 5 wheel down */
    int mouse_wheel;      /* -1 up, +1 down, 0 not a wheel event */
    int mouse_pressed;    /* 1 press / wheel tick, 0 release */
} PgInputEvent;

#define PG_INPUT_QUEUE_CAPACITY 64

typedef enum {
    PG_PARSE_GROUND = 0,
    PG_PARSE_ESC,
    PG_PARSE_CSI,
    PG_PARSE_OSC,
    PG_PARSE_OSC_ESC,
    PG_PARSE_SS3,
    PG_PARSE_LEGACY_MOUSE,
    PG_PARSE_UTF8,
    PG_PARSE_DISCARD_CSI
} PgParseState;

typedef struct {
    PgParseState state;
    PgInputEvent queue[PG_INPUT_QUEUE_CAPACITY];
    size_t queue_head;
    size_t queue_count;
    /* CSI parameters or OSC payload for the sequence in flight. */
    char csi[40];
    size_t csi_len;
    /* Legacy mouse report payload bytes. */
    unsigned char mouse_bytes[3];
    size_t mouse_len;
    /* UTF-8 accumulation. */
    uint32_t utf8_cp;
    int utf8_remaining;
    uint32_t utf8_minimum;
} PgInputParser;

void pg_input_parser_init(PgInputParser *parser);

/* Feed raw stdin bytes; complete events are queued. */
void pg_input_feed(PgInputParser *parser, const unsigned char *data,
                   size_t length);

/* Pop the oldest queued event. Returns 1 when an event was available. */
int pg_input_next(PgInputParser *parser, PgInputEvent *event);

/* 1 when bytes of an unfinished sequence are buffered (a short poll
 * timeout should then call pg_input_flush_timeout). */
int pg_input_has_pending(const PgInputParser *parser);

/* Resolve a pending sequence after input went idle: a lone ESC becomes an
 * Esc key event; other partial sequences are discarded. */
void pg_input_flush_timeout(PgInputParser *parser);

#endif
