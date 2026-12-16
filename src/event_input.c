#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700

#include "event_input.h"

#include <stdlib.h>
#include <string.h>

static void queue_event(PgInputParser *parser, const PgInputEvent *event)
{
    size_t tail;

    if (parser->queue_count >= PG_INPUT_QUEUE_CAPACITY) {
        return; /* drop newest on overflow; the UI drains promptly */
    }
    tail = (parser->queue_head + parser->queue_count) %
           PG_INPUT_QUEUE_CAPACITY;
    parser->queue[tail] = *event;
    parser->queue_count++;
}

static void emit_char(PgInputParser *parser, uint32_t codepoint)
{
    PgInputEvent event;

    memset(&event, 0, sizeof(event));
    event.type = PG_INPUT_CHAR;
    event.codepoint = codepoint;
    queue_event(parser, &event);
}

static void emit_special(PgInputParser *parser, PgSpecialKey special)
{
    PgInputEvent event;

    memset(&event, 0, sizeof(event));
    event.type = PG_SPECIAL;
    event.special = special;
    queue_event(parser, &event);
}

static void emit_mouse(PgInputParser *parser, int x, int y, int button,
                       int wheel, int pressed)
{
    PgInputEvent event;

    memset(&event, 0, sizeof(event));
    event.type = PG_INPUT_MOUSE;
    event.mouse_x = x;
    event.mouse_y = y;
    event.mouse_button = button;
    event.mouse_wheel = wheel;
    event.mouse_pressed = pressed;
    queue_event(parser, &event);
}

void pg_input_parser_init(PgInputParser *parser)
{
    memset(parser, 0, sizeof(*parser));
    parser->state = PG_PARSE_GROUND;
}

int pg_input_next(PgInputParser *parser, PgInputEvent *event)
{
    if (parser->queue_count == 0) {
        return 0;
    }
    *event = parser->queue[parser->queue_head];
    parser->queue_head = (parser->queue_head + 1) % PG_INPUT_QUEUE_CAPACITY;
    parser->queue_count--;
    return 1;
}

int pg_input_has_pending(const PgInputParser *parser)
{
    return parser->state != PG_PARSE_GROUND;
}

void pg_input_flush_timeout(PgInputParser *parser)
{
    if (parser->state == PG_PARSE_ESC) {
        emit_char(parser, 27);
    }
    parser->state = PG_PARSE_GROUND;
    parser->csi_len = 0;
    parser->mouse_len = 0;
    parser->utf8_remaining = 0;
}

/* Parse up to three decimal fields from an SGR mouse parameter string
 * ("<button;x;y"). Returns the number of fields parsed. */
static int parse_sgr_mouse(const char *text, size_t length, long values[3])
{
    int field = 0;
    long current = 0;
    int any_digit = 0;
    size_t i;

    for (i = 0; i <= length; i++) {
        char c = (i < length) ? text[i] : ';';
        if (c == ';') {
            if (field >= 3 || !any_digit) {
                return field;
            }
            values[field++] = current;
            current = 0;
            any_digit = 0;
            if (i == length) {
                break;
            }
        } else if (c >= '0' && c <= '9') {
            any_digit = 1;
            if (current < 100000) {
                current = current * 10 + (c - '0');
            }
        } else {
            return -1;
        }
    }
    return field;
}

static void finish_csi(PgInputParser *parser, unsigned char final_byte)
{
    parser->csi[parser->csi_len] = '\0';

    /* SGR mouse report: ESC [< button ; x ; y (M|m) */
    if (parser->csi_len > 0 && parser->csi[0] == '<' &&
        (final_byte == 'M' || final_byte == 'm')) {
        long values[3];
        int fields = parse_sgr_mouse(parser->csi + 1, parser->csi_len - 1,
                                     values);
        if (fields == 3) {
            long button = values[0];
            int x = (int)values[1] - 1;
            int y = (int)values[2] - 1;
            if (x < 0) {
                x = 0;
            }
            if (y < 0) {
                y = 0;
            }
            if (button & 64) {
                /* wheel: bit 0 of the code picks the direction */
                if (button & 1) {
                    emit_mouse(parser, x, y, 5, 1, 1);
                } else {
                    emit_mouse(parser, x, y, 4, -1, 1);
                }
            } else {
                emit_mouse(parser, x, y, (int)(button & 3) + 1, 0,
                           final_byte == 'M');
            }
        }
        return;
    }

    switch (final_byte) {
    case 'A':
        emit_special(parser, PG_SPECIAL_UP);
        break;
    case 'B':
        emit_special(parser, PG_SPECIAL_DOWN);
        break;
    case 'C':
        emit_special(parser, PG_SPECIAL_RIGHT);
        break;
    case 'D':
        emit_special(parser, PG_SPECIAL_LEFT);
        break;
    case 'H':
        emit_special(parser, PG_SPECIAL_HOME);
        break;
    case 'F':
        emit_special(parser, PG_SPECIAL_END);
        break;
    case 'Z':
        emit_special(parser, PG_SPECIAL_BACKTAB);
        break;
    case '~': {
        long code = strtol(parser->csi, NULL, 10);
        /* A tilde sequence with a leading modifier but no leading number
         * (e.g. ESC[200~ paste markers) yields code 0 and is ignored. */
        switch (code) {
        case 1:
        case 7:
            emit_special(parser, PG_SPECIAL_HOME);
            break;
        case 4:
        case 8:
            emit_special(parser, PG_SPECIAL_END);
            break;
        case 3:
            emit_special(parser, PG_SPECIAL_DELETE);
            break;
        case 5:
            emit_special(parser, PG_SPECIAL_PAGE_UP);
            break;
        case 6:
            emit_special(parser, PG_SPECIAL_PAGE_DOWN);
            break;
        default:
            break;
        }
        break;
    }
    default:
        break; /* other CSI finals (insert/F-keys/etc.) are not used */
    }
}

static void finish_legacy_mouse(PgInputParser *parser)
{
    int button_byte = parser->mouse_bytes[0] - 32;
    int x = parser->mouse_bytes[1] - 32 - 1;
    int y = parser->mouse_bytes[2] - 32 - 1;

    if (x < 0) {
        x = 0;
    }
    if (y < 0) {
        y = 0;
    }
    if (button_byte & 64) {
        if (button_byte & 1) {
            emit_mouse(parser, x, y, 5, 1, 1);
        } else {
            emit_mouse(parser, x, y, 4, -1, 1);
        }
    } else if ((button_byte & 3) == 3) {
        emit_mouse(parser, x, y, 0, 0, 0); /* release of any button */
    } else {
        emit_mouse(parser, x, y, (button_byte & 3) + 1, 0, 1);
    }
}

/* OSC 11 replies use rgb:R/G/B with one to four hex digits per channel. */
static void finish_osc(PgInputParser *parser)
{
    PgInputEvent event = {.type = PG_INPUT_BACKGROUND};
    const char *text = parser->csi;
    size_t len = parser->csi_len;
    size_t pos = 7;
    double rgb[3];

    parser->state = PG_PARSE_GROUND;
    if (len < pos || memcmp(text, "11;rgb:", pos) != 0) {
        return;
    }
    for (int i = 0; i < 3; i++) {
        unsigned value = 0;
        size_t start = pos;

        while (pos < len && text[pos] != '/') {
            char c = text[pos++];
            if (pos - start > 4) {
                return;
            }
            if (c >= '0' && c <= '9') {
                value = value * 16 + (c - '0');
            } else if (c >= 'a' && c <= 'f') {
                value = value * 16 + (c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                value = value * 16 + (c - 'A' + 10);
            } else {
                return;
            }
        }
        if (pos == start || (i < 2 && pos == len)) {
            return;
        }
        rgb[i] = (double)value / ((1u << (4 * (pos - start))) - 1);
        if (i < 2) {
            pos++;
        }
    }
    if (pos == len) {
        event.light_background =
            0.2126 * rgb[0] + 0.7152 * rgb[1] + 0.0722 * rgb[2] > 0.5;
        queue_event(parser, &event);
    }
}

static void feed_byte(PgInputParser *parser, unsigned char byte);

/* Handle a byte in the ground state; may re-enter via feed_byte after a
 * resynchronization (implemented as a loop in pg_input_feed instead). */
static void feed_ground(PgInputParser *parser, unsigned char byte)
{
    if (byte == 0x1B) {
        parser->state = PG_PARSE_ESC;
        return;
    }
    if (byte < 0x80) {
        emit_char(parser, byte);
        return;
    }
    if ((byte & 0xE0) == 0xC0) {
        parser->utf8_cp = byte & 0x1F;
        parser->utf8_remaining = 1;
        parser->utf8_minimum = 0x80;
    } else if ((byte & 0xF0) == 0xE0) {
        parser->utf8_cp = byte & 0x0F;
        parser->utf8_remaining = 2;
        parser->utf8_minimum = 0x800;
    } else if ((byte & 0xF8) == 0xF0) {
        parser->utf8_cp = byte & 0x07;
        parser->utf8_remaining = 3;
        parser->utf8_minimum = 0x10000;
    } else {
        emit_char(parser, '?');
        return;
    }
    parser->state = PG_PARSE_UTF8;
}

/* Returns 1 when the byte must be reprocessed in the ground state. */
static int feed_byte_once(PgInputParser *parser, unsigned char byte)
{
    switch (parser->state) {
    case PG_PARSE_GROUND:
        feed_ground(parser, byte);
        return 0;
    case PG_PARSE_ESC:
        if (byte == '[') {
            parser->state = PG_PARSE_CSI;
            parser->csi_len = 0;
            return 0;
        }
        if (byte == ']') {
            parser->state = PG_PARSE_OSC;
            parser->csi_len = 0;
            return 0;
        }
        if (byte == 'O') {
            parser->state = PG_PARSE_SS3;
            return 0;
        }
        if (byte == 'M') {
            parser->state = PG_PARSE_LEGACY_MOUSE;
            parser->mouse_len = 0;
            return 0;
        }
        emit_char(parser, 27);
        parser->state = PG_PARSE_GROUND;
        return 1;
    case PG_PARSE_OSC:
        if (byte == 7) {
            finish_osc(parser);
        } else if (byte == 27) {
            parser->state = PG_PARSE_OSC_ESC;
        } else if (parser->csi_len < sizeof(parser->csi)) {
            parser->csi[parser->csi_len++] = (char)byte;
        }
        return 0;
    case PG_PARSE_OSC_ESC:
        if (byte == '\\') {
            finish_osc(parser);
            return 0;
        }
        parser->state = PG_PARSE_ESC;
        return 1;
    case PG_PARSE_SS3:
        parser->state = PG_PARSE_GROUND;
        switch (byte) {
        case 'A':
            emit_special(parser, PG_SPECIAL_UP);
            break;
        case 'B':
            emit_special(parser, PG_SPECIAL_DOWN);
            break;
        case 'C':
            emit_special(parser, PG_SPECIAL_RIGHT);
            break;
        case 'D':
            emit_special(parser, PG_SPECIAL_LEFT);
            break;
        case 'H':
            emit_special(parser, PG_SPECIAL_HOME);
            break;
        case 'F':
            emit_special(parser, PG_SPECIAL_END);
            break;
        default:
            break; /* F1-F4 and others unused */
        }
        return 0;
    case PG_PARSE_CSI:
        if (byte >= 0x40 && byte <= 0x7E) {
            parser->state = PG_PARSE_GROUND;
            if (byte == 'M' && parser->csi_len == 0) {
                /* ESC[M starts a legacy X10 mouse report: 3 raw bytes
                 * (button, x, y, each biased by 32) follow. */
                parser->state = PG_PARSE_LEGACY_MOUSE;
                parser->mouse_len = 0;
                return 0;
            }
            finish_csi(parser, byte);
            return 0;
        }
        if (byte < 0x20 || byte >= 0x7F) {
            parser->state = PG_PARSE_GROUND;
            return 1; /* control byte aborts the sequence */
        }
        if (parser->csi_len >= sizeof(parser->csi) - 1) {
            parser->state = PG_PARSE_DISCARD_CSI;
            return 0;
        }
        parser->csi[parser->csi_len++] = (char)byte;
        return 0;
    case PG_PARSE_DISCARD_CSI:
        if (byte >= 0x40 && byte <= 0x7E) {
            parser->state = PG_PARSE_GROUND;
        }
        return 0;
    case PG_PARSE_LEGACY_MOUSE:
        parser->mouse_bytes[parser->mouse_len++] = byte;
        if (parser->mouse_len == 3) {
            parser->state = PG_PARSE_GROUND;
            parser->mouse_len = 0;
            finish_legacy_mouse(parser);
        }
        return 0;
    case PG_PARSE_UTF8:
        if ((byte & 0xC0) != 0x80) {
            parser->state = PG_PARSE_GROUND;
            parser->utf8_remaining = 0;
            emit_char(parser, '?');
            return 1;
        }
        parser->utf8_cp = (parser->utf8_cp << 6) | (uint32_t)(byte & 0x3F);
        parser->utf8_remaining--;
        if (parser->utf8_remaining == 0) {
            uint32_t cp = parser->utf8_cp;
            parser->state = PG_PARSE_GROUND;
            if (cp < parser->utf8_minimum || cp > 0x10FFFF ||
                (cp >= 0xD800 && cp <= 0xDFFF)) {
                emit_char(parser, '?');
            } else {
                emit_char(parser, cp);
            }
        }
        return 0;
    }
    return 0;
}

static void feed_byte(PgInputParser *parser, unsigned char byte)
{
    while (feed_byte_once(parser, byte)) {
        /* reprocess in the new state (ground) */
    }
}

void pg_input_feed(PgInputParser *parser, const unsigned char *data,
                   size_t length)
{
    size_t i;

    for (i = 0; i < length; i++) {
        feed_byte(parser, data[i]);
    }
}
