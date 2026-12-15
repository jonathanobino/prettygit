#ifndef PRETTYGIT_HIGHLIGHT_H
#define PRETTYGIT_HIGHLIGHT_H

#include <stddef.h>

/* Lightweight lexical highlighting for diff lines (SPEC section 7.1).
 * No full parsing: a bounded per-line scanner with a small multiline
 * state (block comments, Python triple strings, JS template literals,
 * HTML comments). Highlighting runs on demand for the active file only;
 * ggstate resets at hunk boundaries, so context omitted by a hunk can
 * degrade classification gracefully instead of failing. */

typedef enum {
    PG_TOK_PLAIN = 0,
    PG_TOK_KEYWORD,
    PG_TOK_STRING,
    PG_TOK_COMMENT,
    PG_TOK_NUMBER,
    PG_TOK_TYPE
} PgTokenKind;

typedef struct {
    size_t start; /* byte offsets into the line text */
    size_t end;
    PgTokenKind kind;
} PgToken;

typedef enum {
    PG_LANG_PLAIN = 0,
    PG_LANG_C,
    PG_LANG_JS,
    PG_LANG_CSS,
    PG_LANG_PYTHON,
    PG_LANG_SHELL,
    PG_LANG_JSON,
    PG_LANG_HTML,
    PG_LANG_YAML,
    PG_LANG_MARKDOWN
} PgLang;

typedef enum {
    PG_LEX_NONE = 0,
    PG_LEX_BLOCK_COMMENT,      /* C-style slash-star */
    PG_LEX_HTML_COMMENT,       /* <!-- --> */
    PG_LEX_TRIPLE_STRING,      /* Python ''' or ""\"""\" (quote in `quote`) */
    PG_LEX_TEMPLATE_STRING     /* JS backtick */
} PgLexStateKind;

typedef struct {
    PgLexStateKind state;
    char quote;
} PgLexState;

#define PG_HIGHLIGHT_MAX_TOKENS_PER_LINE 256

/* Detect from the file path extension, falling back to a bounded content
 * sample (shebang line) for extensionless files. */
PgLang pg_highlight_detect(const char *path, const char *sample_line);
const char *pg_highlight_language_name(PgLang lang);

void pg_highlight_init_state(PgLexState *state);

/* Tokenize one line, advancing *state for the next line. Stores at most
 * max_tokens tokens and returns how many were stored; scanning (and state
 * advancement) always covers the whole line. */
size_t pg_highlight_line(const char *text, PgLang lang, PgLexState *state,
                         PgToken *out, size_t max_tokens);

#endif
