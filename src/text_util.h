#ifndef PRETTYGIT_TEXT_UTIL_H
#define PRETTYGIT_TEXT_UTIL_H

#include <stddef.h>
#include <stdint.h>
#include <wchar.h>

/* Sanitize a UTF-8 string for display: control characters and invalid
 * UTF-8 sequences become '?', tabs become a single space.
 * Returns a newly allocated string ("" for NULL input), or NULL on OOM. */
char *pg_text_sanitize(const char *input);

int pg_text_is_wide_emoji(uint32_t cp);

/* Display width of a string under the same sanitization rules. */
size_t pg_text_width(const char *input);

/* Sanitized copy clipped to max_width cells, on code-point boundaries.
 * Appends an ellipsis when truncated. max_width == 0 yields "". */
char *pg_text_clip(const char *input, size_t max_width);

/* As pg_text_clip, but first skips offset_width display cells (for
 * horizontal scrolling). A wide character straddling the offset boundary
 * is replaced by a single space. */
char *pg_text_clip_offset(const char *input, size_t offset_width,
                          size_t max_width);

/* Half-open byte range. Clipping maps it into the sanitized output,
 * excluding any padding or ellipsis added by the viewport. */
typedef struct {
    size_t start, end;
} PgTextSpan;

char *pg_text_clip_span(const char *input, size_t offset_width,
                        size_t max_width, PgTextSpan *span);

/* Like pg_text_clip_span, also mapping matches to the displayed bytes.
 * Caller frees both the string and *mask (NULL when no match is visible). */
char *pg_text_clip_search(const char *input, size_t offset_width,
                          size_t max_width, PgTextSpan *span,
                          const char *query, char **mask);

/* Convert a (valid UTF-8) string to a wide string, locale independently.
 * Invalid bytes become L'?'. Returns newly allocated buffer or NULL. */
wchar_t *pg_text_to_wide(const char *input);

/* Format a timestamp as a local ISO date "YYYY-MM-DD" (day-group header).
 * Falls back to UTC, then to "Unknown date". */
void pg_format_local_date(long long timestamp, char *buf, size_t buf_size);

/* Format a timestamp as a local readable date and time, e.g.
 * "Nov 14, 2023 22:13". Falls back to UTC, then to "Unknown date". */
void pg_format_local_datetime(long long timestamp, char *buf, size_t buf_size);

/* Format a commit timestamp relative to now, e.g. "48 minutes ago". */
void pg_format_relative_time(long long timestamp, long long now,
                             char *buf, size_t buf_size);

/* ASCII case-insensitive substring test. Empty needle matches. */
int pg_ascii_case_insensitive_contains(const char *haystack,
                                       const char *needle);

#endif
