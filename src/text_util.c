#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700

#include "text_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Decode one UTF-8 sequence. Returns bytes consumed (>=1) or -1 when the
 * sequence starting at s[0] is invalid (caller then consumes 1 byte). */
static int decode_utf8(const unsigned char *s, size_t remaining,
                       uint32_t *code_point)
{
    unsigned char lead;
    uint32_t cp;
    uint32_t minimum;
    int length;
    int i;

    if (remaining == 0) {
        return -1;
    }
    lead = s[0];
    if (lead < 0x80) {
        *code_point = lead;
        return 1;
    }
    if ((lead & 0xE0) == 0xC0) {
        length = 2;
        cp = lead & 0x1F;
        minimum = 0x80;
    } else if ((lead & 0xF0) == 0xE0) {
        length = 3;
        cp = lead & 0x0F;
        minimum = 0x800;
    } else if ((lead & 0xF8) == 0xF0) {
        length = 4;
        cp = lead & 0x07;
        minimum = 0x10000;
    } else {
        return -1;
    }
    if (remaining < (size_t)length) {
        return -1;
    }
    for (i = 1; i < length; i++) {
        if ((s[i] & 0xC0) != 0x80) {
            return -1;
        }
        cp = (cp << 6) | (uint32_t)(s[i] & 0x3F);
    }
    if (cp < minimum || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
        return -1;
    }
    *code_point = cp;
    return length;
}

/* Default emoji presentation in the BMP, including Git subject icons
 * such as U+2705 and U+2728. Text symbols like U+267B need VS16. */
int pg_text_is_wide_emoji(uint32_t cp)
{
    static const struct { uint32_t first, last; } ranges[] = {
        {0x231A, 0x231B}, {0x23E9, 0x23EC}, {0x23F0, 0x23F0},
        {0x23F3, 0x23F3}, {0x25FD, 0x25FE}, {0x2614, 0x2615},
        {0x2648, 0x2653}, {0x267F, 0x267F}, {0x2693, 0x2693},
        {0x26A1, 0x26A1}, {0x26AA, 0x26AB}, {0x26BD, 0x26BE},
        {0x26C4, 0x26C5}, {0x26CE, 0x26CE}, {0x26D4, 0x26D4},
        {0x26EA, 0x26EA}, {0x26F2, 0x26F3}, {0x26F5, 0x26F5},
        {0x26FA, 0x26FA}, {0x26FD, 0x26FD}, {0x2705, 0x2705},
        {0x270A, 0x270B}, {0x2728, 0x2728}, {0x274C, 0x274C},
        {0x274E, 0x274E}, {0x2753, 0x2755}, {0x2757, 0x2757},
        {0x2795, 0x2797}, {0x27B0, 0x27B0}, {0x27BF, 0x27BF},
        {0x2B1B, 0x2B1C}, {0x2B50, 0x2B50}, {0x2B55, 0x2B55},
    };
    size_t i;

    if (cp >= 0x1F000 && cp <= 0x1FAFF) {
        return 1;
    }
    if (cp < 0x231A || cp > 0x2B55) {
        return 0;
    }
    for (i = 0; i < sizeof(ranges) / sizeof(ranges[0]); i++) {
        if (cp <= ranges[i].last) {
            return cp >= ranges[i].first;
        }
    }
    return 0;
}

/* Approximate terminal cell width without depending on locale wcwidth()
 * (which reports -1 for many valid code points under the C locale). */
static int code_point_width(uint32_t cp)
{
    static const struct {
        uint32_t first;
        uint32_t last;
    } zero_width[] = {
        {0x0300, 0x036F}, {0x0483, 0x0489}, {0x0591, 0x05BD},
        {0x05BF, 0x05BF}, {0x05C1, 0x05C2}, {0x05C4, 0x05C7},
        {0x0610, 0x061A}, {0x064B, 0x065F}, {0x0670, 0x0670},
        {0x06D6, 0x06ED}, {0x0711, 0x0711}, {0x0730, 0x074A},
        {0x07A6, 0x07B0}, {0x0816, 0x082B}, {0x0859, 0x085B},
        {0x08E3, 0x0902}, {0x093A, 0x093C}, {0x0941, 0x0948},
        {0x094D, 0x094D}, {0x0951, 0x0957}, {0x0962, 0x0963},
        {0x1AB0, 0x1AFF}, {0x1DC0, 0x1DFF}, {0x200B, 0x200F},
        {0x202A, 0x202E}, {0x2060, 0x2064}, {0x20D0, 0x20FF},
        {0x3099, 0x309A}, {0xFE00, 0xFE0F}, {0xFE20, 0xFE2F},
        {0xFEFF, 0xFEFF},
    };
    static const struct {
        uint32_t first;
        uint32_t last;
    } wide[] = {
        {0x1100, 0x115F}, {0x2329, 0x232A}, {0x2E80, 0x303E},
        {0x3041, 0xA4CF}, {0xAC00, 0xD7A3}, {0xF900, 0xFAFF},
        {0xFE10, 0xFE19}, {0xFE30, 0xFE6F}, {0xFF00, 0xFF60},
        {0xFFE0, 0xFFE6}, {0x20000, 0x3FFFD},
    };
    size_t i;

    if (cp < 0x20 || (cp >= 0x7F && cp < 0xA0)) {
        return 1;
    }
    for (i = 0; i < sizeof(zero_width) / sizeof(zero_width[0]); i++) {
        if (cp >= zero_width[i].first && cp <= zero_width[i].last) {
            return 0;
        }
    }
    if (pg_text_is_wide_emoji(cp)) {
        return 2;
    }
    for (i = 0; i < sizeof(wide) / sizeof(wide[0]); i++) {
        if (cp >= wide[i].first && cp <= wide[i].last) {
            return 2;
        }
    }
    return 1;
}

/* Grapheme-cluster adjustments on top of per-code-point widths: ZWJ
 * sequences, skin-tone modifiers, regional-indicator flag pairs, the
 * VS16 emoji presentation widening, and keycap sequences each render
 * as a single glyph, so their extra code points must not add cells. */
typedef struct {
    int after_zwj;
    int ri_pending;
    int prev_width;
    uint32_t prev_cp;
} PgWidthState;

static int display_width_step(PgWidthState *state, uint32_t cp)
{
    int w;

    if (cp == 0x200D) {
        state->after_zwj = 1;
        state->ri_pending = 0;
        state->prev_cp = cp;
        state->prev_width = 0;
        return 0;
    }
    w = code_point_width(cp);
    if (state->after_zwj) {
        state->after_zwj = 0;
        state->ri_pending = 0;
        state->prev_cp = cp;
        state->prev_width = 0;
        return 0;
    }
    if (cp >= 0x1F3FB && cp <= 0x1F3FF) {
        state->prev_cp = cp;
        state->prev_width = 0;
        return 0;
    }
    if (cp >= 0x1F1E6 && cp <= 0x1F1FF) {
        if (state->ri_pending) {
            state->ri_pending = 0;
            state->prev_cp = cp;
            state->prev_width = 0;
            return 0;
        }
        state->ri_pending = 1;
        state->prev_cp = cp;
        state->prev_width = 2;
        return 2;
    }
    state->ri_pending = 0;
    if (cp == 0xFE0F) {
        int adj = state->prev_width == 1;

        state->prev_cp = cp;
        if (adj) {
            state->prev_width = 2;
        }
        return adj;
    }
    if (cp == 0x20E3) {
        int adj = state->prev_cp == '#' || state->prev_cp == '*' ||
                  (state->prev_cp >= '0' && state->prev_cp <= '9');

        state->prev_cp = cp;
        if (adj) {
            state->prev_width = 2;
        }
        return adj;
    }
    state->prev_cp = cp;
    state->prev_width = w;
    return w;
}

static int is_display_control(uint32_t cp)
{
    return (cp < 0x20 && cp != '\t') || (cp >= 0x7F && cp < 0xA0);
}

/* Append bytes to a growable buffer. Returns 0 or -1 on OOM. */
struct buffer {
    char *data;
    size_t len;
    size_t cap;
};

static int buffer_append(struct buffer *buf, const char *bytes, size_t count)
{
    if (buf->len + count + 1 > buf->cap) {
        size_t new_cap = buf->cap ? buf->cap : 32;
        char *new_data;
        while (new_cap < buf->len + count + 1) {
            if (new_cap > (size_t)-1 / 2) {
                return -1;
            }
            new_cap *= 2;
        }
        new_data = realloc(buf->data, new_cap);
        if (!new_data) {
            return -1;
        }
        buf->data = new_data;
        buf->cap = new_cap;
    }
    memcpy(buf->data + buf->len, bytes, count);
    buf->len += count;
    buf->data[buf->len] = '\0';
    return 0;
}

static int buffer_append_code_point(struct buffer *buf, const unsigned char *bytes,
                                    int length, uint32_t cp)
{
    static const char replacement[] = "?";
    static const char space[] = " ";

    if (cp == '\t') {
        return buffer_append(buf, space, 1);
    }
    if (is_display_control(cp)) {
        return buffer_append(buf, replacement, 1);
    }
    return buffer_append(buf, (const char *)bytes, (size_t)length);
}

char *pg_text_sanitize(const char *input)
{
    struct buffer buf;
    const unsigned char *s;
    size_t remaining;

    buf.data = NULL;
    buf.len = 0;
    buf.cap = 0;
    if (!input) {
        input = "";
    }
    s = (const unsigned char *)input;
    remaining = strlen(input);
    while (remaining > 0) {
        uint32_t cp = 0;
        int consumed = decode_utf8(s, remaining, &cp);
        if (consumed < 0) {
            if (buffer_append(&buf, "?", 1) != 0) {
                free(buf.data);
                return NULL;
            }
            s++;
            remaining--;
        } else {
            if (buffer_append_code_point(&buf, s, consumed, cp) != 0) {
                free(buf.data);
                return NULL;
            }
            s += consumed;
            remaining -= (size_t)consumed;
        }
    }
    if (!buf.data) {
        buf.data = malloc(1);
        if (!buf.data) {
            return NULL;
        }
        buf.data[0] = '\0';
    }
    return buf.data;
}

size_t pg_text_width(const char *input)
{
    const unsigned char *s;
    size_t remaining;
    size_t width = 0;

    if (!input) {
        return 0;
    }
    s = (const unsigned char *)input;
    remaining = strlen(input);
    {
        PgWidthState state = {0, 0, 0, 0};

        while (remaining > 0) {
            uint32_t cp = 0;
            int consumed = decode_utf8(s, remaining, &cp);
            if (consumed < 0) {
                width += 1;
                state.after_zwj = 0;
                state.ri_pending = 0;
                state.prev_cp = 0;
                state.prev_width = 1;
                s++;
                remaining--;
            } else {
                width += (size_t)display_width_step(&state, cp);
                s += consumed;
                remaining -= (size_t)consumed;
            }
        }
    }
    return width;
}

/* Display width of the still-unconsumed input starting at s. Used to tell
 * an exactly-fitting remainder from a genuine truncation near the budget. */
static size_t remaining_display_width(const unsigned char *s, size_t remaining)
{
    size_t width = 0;
    PgWidthState state = {0, 0, 0, 0};

    while (remaining > 0) {
        uint32_t cp = 0;
        int consumed = decode_utf8(s, remaining, &cp);
        if (consumed < 0) {
            width += 1;
            state.after_zwj = 0;
            state.ri_pending = 0;
            state.prev_cp = 0;
            state.prev_width = 1;
            s++;
            remaining--;
        } else {
            width += (size_t)display_width_step(&state, cp);
            s += consumed;
            remaining -= (size_t)consumed;
        }
    }
    return width;
}

static char ascii_lower(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return (char)(c - 'A' + 'a');
    }
    return c;
}

static int ascii_equal(const char *a, const char *b, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        if (ascii_lower(a[i]) != ascii_lower(b[i])) {
            return 0;
        }
    }
    return 1;
}

char *pg_text_clip_search(const char *input, size_t offset_width,
                          size_t max_width, PgTextSpan *span,
                          const char *query, char **mask)
{
    size_t query_len = query && mask ? strlen(query) : 0;
    size_t match_end = 0, mask_cap = 0;
    int first_visible = 1;
    PgTextSpan original = {0};
    size_t cluster_start = 0;
    static const char ellipsis[] = "\xE2\x80\xA6"; /* U+2026 */
    struct buffer buf;
    const unsigned char *s;
    size_t remaining;
    size_t width = 0;
    size_t skipped = 0;
    size_t budget;
    int truncated = 0;

    if (mask) {
        *mask = NULL;
    }
    if (span) {
        original = *span;
        *span = (PgTextSpan){0};
    }
    buf.data = NULL;
    buf.len = 0;
    buf.cap = 0;
    if (!input) {
        input = "";
    }
    if (max_width == 0) {
        char *empty = malloc(1);
        if (empty) {
            empty[0] = '\0';
        }
        return empty;
    }
    budget = max_width - 1; /* reserve one cell for the ellipsis */
    s = (const unsigned char *)input;
    remaining = strlen(input);
    const size_t input_len = remaining;
    {
        PgWidthState state = {0, 0, 0, 0};

        while (remaining > 0) {
            uint32_t cp = 0;
            int consumed = decode_utf8(s, remaining, &cp);
            size_t cp_width;
            if (consumed < 0) {
                cp_width = 1;
                state.after_zwj = 0;
                state.ri_pending = 0;
                state.prev_cp = 0;
                state.prev_width = 1;
            } else {
                cp_width = (size_t)display_width_step(&state, cp);
            }
        if (skipped < offset_width) {
            if (skipped + cp_width <= offset_width) {
                skipped += cp_width;
                if (consumed < 0) {
                    s++;
                    remaining--;
                } else {
                    s += consumed;
                    remaining -= (size_t)consumed;
                }
                continue;
            }
            /* Wide char straddling the offset boundary: one space. */
            if (width < budget) {
                if (buffer_append(&buf, " ", 1) != 0) {
                    goto oom;
                }
                width++;
            }
            skipped = offset_width;
            if (consumed < 0) {
                s++;
                remaining--;
            } else {
                s += consumed;
                remaining -= (size_t)consumed;
            }
            continue;
        }
        if (width + cp_width > budget && cp_width > 0) {
            if (budget < max_width &&
                width + remaining_display_width(s, remaining) <= max_width) {
                /* The remainder fits exactly: no ellipsis needed. */
                budget = max_width;
            } else {
                truncated = 1;
                break;
            }
        }
        size_t output_start = buf.len;
        size_t source_start = (size_t)(s - (const unsigned char *)input);
        if (consumed < 0) {
            if (buffer_append(&buf, "?", 1) != 0) {
                goto oom;
            }
            s++;
            remaining--;
        } else {
            if (buffer_append_code_point(&buf, s, consumed, cp) != 0) {
                goto oom;
            }
            s += consumed;
            remaining -= (size_t)consumed;
        }
        /* Keep combining marks and joined emoji with their base. */
        if (cp_width && cp != 0xFE0F && cp != 0x20E3) {
            cluster_start = output_start;
        }
        if (query_len) {
            /* Include matches crossing the left edge, without searching
             * the whole off-screen prefix. Never match synthetic padding. */
            size_t start = source_start;
            if (first_visible) {
                start = start >= query_len ? start - query_len + 1 : 0;
                first_visible = 0;
            }
            for (size_t i = start; i <= source_start && i + query_len <= input_len; i++) {
                if (ascii_equal(input + i, query, query_len)) {
                    match_end = i + query_len;
                }
            }
            if ((match_end > source_start || *mask) && mask_cap < buf.len + 3) {
                /* Leave room for an unmarked trailing ellipsis. */
                char *next = realloc(*mask, buf.cap + 3);
                if (!next) {
                    goto oom;
                }
                memset(next + mask_cap, 0, buf.cap + 3 - mask_cap);
                *mask = next;
                mask_cap = buf.cap + 3;
            }
            if (*mask && ((*mask)[cluster_start] || match_end > source_start)) {
                size_t from = (*mask)[cluster_start] ? output_start : cluster_start;
                memset(*mask + from, 1, buf.len - from);
            }
        }
        if (span) {
            if (source_start >= original.start && source_start < original.end) {
                if (!span->end) {
                    span->start = cluster_start;
                }
                span->end = buf.len;
            } else if (cluster_start < span->end) {
                span->end = buf.len;
            }
        }
        width += cp_width;
        /* A zero-width code point never truncates by itself, but anything
         * printable after the budget is spent does (handled above). */
        }
    }
    if (truncated && buffer_append(&buf, ellipsis, 3) != 0) {
        goto oom;
    }
    if (!buf.data) {
        buf.data = malloc(1);
        if (!buf.data) {
            return NULL;
        }
        buf.data[0] = '\0';
    }
    return buf.data;

oom:
    if (mask) {
        free(*mask);
        *mask = NULL;
    }
    free(buf.data);
    return NULL;
}

char *pg_text_clip_span(const char *input, size_t offset_width,
                        size_t max_width, PgTextSpan *span)
{
    return pg_text_clip_search(input, offset_width, max_width, span, NULL, NULL);
}

char *pg_text_clip(const char *input, size_t max_width)
{
    return pg_text_clip_span(input, 0, max_width, NULL);
}

char *pg_text_clip_offset(const char *input, size_t offset_width,
                          size_t max_width)
{
    return pg_text_clip_span(input, offset_width, max_width, NULL);
}

wchar_t *pg_text_to_wide(const char *input)
{
    struct plain_buffer {
        wchar_t *data;
        size_t len;
        size_t cap;
    } buf;
    const unsigned char *s;
    size_t remaining;

    buf.data = NULL;
    buf.len = 0;
    buf.cap = 0;
    if (!input) {
        input = "";
    }
    s = (const unsigned char *)input;
    remaining = strlen(input);
    while (remaining > 0) {
        uint32_t cp = 0;
        int consumed = decode_utf8(s, remaining, &cp);
        wchar_t wc;
        if (consumed < 0) {
            wc = L'?';
            s++;
            remaining--;
        } else {
            wc = (wchar_t)cp;
            s += consumed;
            remaining -= (size_t)consumed;
        }
        if (buf.len + 2 > buf.cap) {
            size_t new_cap = buf.cap ? buf.cap * 2 : 16;
            wchar_t *new_data = realloc(buf.data, new_cap * sizeof(wchar_t));
            if (!new_data) {
                free(buf.data);
                return NULL;
            }
            buf.data = new_data;
            buf.cap = new_cap;
        }
        buf.data[buf.len++] = wc;
    }
    if (!buf.data) {
        buf.data = malloc(sizeof(wchar_t));
        if (!buf.data) {
            return NULL;
        }
    }
    buf.data[buf.len] = L'\0';
    return buf.data;
}

/* Resolve a timestamp into local broken-down time; falls back to UTC.
 * Returns NULL when neither conversion succeeds. */
static struct tm *resolve_local_time(long long timestamp, struct tm *broken)
{
    time_t value = (time_t)timestamp;
    struct tm *result = localtime_r(&value, broken);

    if (!result) {
        result = gmtime_r(&value, broken);
    }
    return result;
}

/* Readable hardcoded English month names, independent of the locale. */
static const char *const month_names[] = {
    "Jan", "Feb", "Mar", "Apr", "May", "Jun",
    "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
};

void pg_format_local_date(long long timestamp, char *buf, size_t buf_size)
{
    struct tm broken;
    struct tm *result;

    if (!buf || buf_size == 0) {
        return;
    }
    result = resolve_local_time(timestamp, &broken);
    if (!result) {
        snprintf(buf, buf_size, "Unknown date");
        return;
    }
    /* Readable hardcoded English format (e.g. Dec 15, 2026). */
    snprintf(buf, buf_size, "%s %02d, %04d", month_names[broken.tm_mon],
             broken.tm_mday, broken.tm_year + 1900);
}

void pg_format_local_datetime(long long timestamp, char *buf, size_t buf_size)
{
    struct tm broken;
    struct tm *result;

    if (!buf || buf_size == 0) {
        return;
    }
    result = resolve_local_time(timestamp, &broken);
    if (!result) {
        snprintf(buf, buf_size, "Unknown date");
        return;
    }
    /* Readable hardcoded English format (e.g. Dec 15, 2026 14:32). */
    snprintf(buf, buf_size, "%s %02d, %04d %02d:%02d",
             month_names[broken.tm_mon], broken.tm_mday,
             broken.tm_year + 1900, broken.tm_hour, broken.tm_min);
}

static void format_span(long long value, const char *word, char *buf,
                        size_t buf_size)
{
    if (value == 1) {
        snprintf(buf, buf_size, "1 %s ago", word);
    } else {
        snprintf(buf, buf_size, "%lld %ss ago", value, word);
    }
}

void pg_format_relative_time(long long timestamp, long long now,
                             char *buf, size_t buf_size)
{
    long long diff;

    if (!buf || buf_size == 0) {
        return;
    }
    buf[0] = '\0';
    if (timestamp > now) {
        snprintf(buf, buf_size, "in the future");
        return;
    }
    diff = now - timestamp;
    if (diff < 60) {
        format_span(diff, "second", buf, buf_size);
    } else if (diff < 3600) {
        format_span(diff / 60, "minute", buf, buf_size);
    } else if (diff < 86400) {
        format_span(diff / 3600, "hour", buf, buf_size);
    } else if (diff < 7 * 86400LL) {
        format_span(diff / 86400, "day", buf, buf_size);
    } else if (diff < 30 * 86400LL) {
        format_span(diff / (7 * 86400LL), "week", buf, buf_size);
    } else if (diff < 365 * 86400LL) {
        format_span(diff / (30 * 86400LL), "month", buf, buf_size);
    } else {
        format_span(diff / (365 * 86400LL), "year", buf, buf_size);
    }
}

int pg_ascii_case_insensitive_contains(const char *haystack,
                                       const char *needle)
{
    size_t hay_len;
    size_t needle_len;
    size_t i;

    if (!haystack || !needle) {
        return 0;
    }
    hay_len = strlen(haystack);
    needle_len = strlen(needle);
    if (needle_len == 0) {
        return 1;
    }
    if (needle_len > hay_len) {
        return 0;
    }
    for (i = 0; i + needle_len <= hay_len; i++) {
        if (ascii_equal(haystack + i, needle, needle_len)) {
            return 1;
        }
    }
    return 0;
}
