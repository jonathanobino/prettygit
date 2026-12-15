#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700

#include "highlight.h"

#include <string.h>

static int is_ident_start(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' ||
           c == '$' || c >= 0x80;
}

static int is_ident_char(unsigned char c)
{
    return is_ident_start(c) || (c >= '0' && c <= '9');
}

static int is_digit(unsigned char c)
{
    return c >= '0' && c <= '9';
}

static int is_space(unsigned char c)
{
    return c == ' ' || c == '\t';
}

static void emit(PgToken *out, size_t max_tokens, size_t *count, size_t start,
                 size_t end, PgTokenKind kind)
{
    if (end <= start || kind == PG_TOK_PLAIN) {
        return;
    }
    if (*count < max_tokens) {
        out[*count].start = start;
        out[*count].end = end;
        out[*count].kind = kind;
        (*count)++;
    }
}

static int word_in_list(const char *word, size_t len,
                        const char *const *words, size_t word_count)
{
    size_t i;

    for (i = 0; i < word_count; i++) {
        if (strlen(words[i]) == len && memcmp(word, words[i], len) == 0) {
            return 1;
        }
    }
    return 0;
}

#define WORD_LIST(name, ...)                                                   \
    static const char *const name[] = {__VA_ARGS__};                           \
    static const size_t name##_count = sizeof(name) / sizeof(name[0])

WORD_LIST(C_KEYWORDS, "auto", "break", "case", "const", "continue",
          "default", "do", "double", "else", "enum", "extern", "float",
          "for", "goto", "if", "inline", "int", "long", "register",
          "restrict", "return", "short", "signed", "sizeof", "static",
          "struct", "switch", "typedef", "union", "unsigned", "void",
          "volatile", "while", "char", "_Bool", "_Atomic", "_Generic",
          "bool", "true", "false", "NULL", "nullptr");
WORD_LIST(JS_KEYWORDS, "const", "let", "var", "function", "return", "if",
          "else", "for", "while", "do", "switch", "case", "break",
          "continue", "new", "delete", "typeof", "instanceof", "in", "of",
          "class", "extends", "super", "this", "import", "export", "from",
          "default", "async", "await", "yield", "try", "catch", "finally",
          "throw", "static", "get", "set", "null", "undefined", "true",
          "false", "NaN", "Infinity", "void", "enum", "implements",
          "interface", "package", "private", "protected", "public",
          "abstract", "readonly", "declare", "namespace", "type", "keyof",
          "infer", "is", "as", "string", "number", "boolean", "any",
          "unknown", "never", "object", "symbol", "bigint");
WORD_LIST(PY_KEYWORDS, "False", "None", "True", "and", "as", "assert",
          "async", "await", "break", "class", "continue", "def", "del",
          "elif", "else", "except", "finally", "for", "from", "global",
          "if", "import", "in", "is", "lambda", "nonlocal", "not", "or",
          "pass", "raise", "return", "try", "while", "with", "yield");
WORD_LIST(SH_KEYWORDS, "if", "then", "else", "elif", "fi", "for", "while",
          "until", "do", "done", "case", "esac", "function", "select",
          "in", "time", "coproc", "return", "exit", "export", "local",
          "readonly", "declare", "typeset", "set", "unset", "shift",
          "break", "continue", "source", "eval", "exec", "alias",
          "unalias", "echo", "printf", "test", "true", "false");
WORD_LIST(YAML_WORDS, "true", "false", "null", "yes", "no", "on", "off",
          "~", "True", "False", "Null", "TRUE", "FALSE", "NULL", "Yes",
          "No", "On", "Off", "YES", "NO", "ON", "OFF");

static size_t skip_spaces(const char *text, size_t len, size_t pos)
{
    while (pos < len && is_space((unsigned char)text[pos])) {
        pos++;
    }
    return pos;
}

/* Scan a number starting at pos (digit, or '.' followed by digit).
 * Returns the end offset. */
static size_t scan_number(const char *text, size_t len, size_t pos)
{
    if (text[pos] == '0' && pos + 1 < len &&
        (text[pos + 1] == 'x' || text[pos + 1] == 'X' ||
         text[pos + 1] == 'b' || text[pos + 1] == 'B' ||
         text[pos + 1] == 'o' || text[pos + 1] == 'O')) {
        pos += 2;
        while (pos < len &&
               (is_digit((unsigned char)text[pos]) ||
                (text[pos] >= 'a' && text[pos] <= 'f') ||
                (text[pos] >= 'A' && text[pos] <= 'F') || text[pos] == '_')) {
            pos++;
        }
        return pos;
    }
    while (pos < len &&
           (is_digit((unsigned char)text[pos]) || text[pos] == '_')) {
        pos++;
    }
    if (pos < len && text[pos] == '.') {
        pos++;
        while (pos < len &&
               (is_digit((unsigned char)text[pos]) || text[pos] == '_')) {
            pos++;
        }
    }
    if (pos < len && (text[pos] == 'e' || text[pos] == 'E')) {
        size_t save = pos;
        pos++;
        if (pos < len && (text[pos] == '+' || text[pos] == '-')) {
            pos++;
        }
        if (pos < len && is_digit((unsigned char)text[pos])) {
            while (pos < len && is_digit((unsigned char)text[pos])) {
                pos++;
            }
        } else {
            pos = save;
        }
    }
    while (pos < len &&
           ((text[pos] >= 'a' && text[pos] <= 'z') ||
            (text[pos] >= 'A' && text[pos] <= 'Z'))) {
        pos++; /* suffixes: ul, f, px, rem, ... */
    }
    return pos;
}

/* Scan a quoted string starting at the quote char. If the string does not
 * terminate on this line, returns len and (for backtick/multiline-capable
 * quotes) the caller may set state. stop_at_newline_text is just len. */
static size_t scan_quoted(const char *text, size_t len, size_t pos,
                          char quote, int allow_escape, int *terminated)
{
    pos++; /* opening quote */
    while (pos < len) {
        char c = text[pos];
        if (allow_escape && c == '\\' && pos + 1 < len) {
            pos += 2;
            continue;
        }
        if (c == quote) {
            *terminated = 1;
            return pos + 1;
        }
        pos++;
    }
    *terminated = 0;
    return len;
}

static int find_substring(const char *text, size_t len, size_t from,
                          const char *needle, size_t *at)
{
    size_t needle_len = strlen(needle);
    size_t i;

    if (needle_len == 0 || len < needle_len) {
        return 0;
    }
    for (i = from; i + needle_len <= len; i++) {
        if (memcmp(text + i, needle, needle_len) == 0) {
            *at = i;
            return 1;
        }
    }
    return 0;
}

static int find_triple(const char *text, size_t len, size_t from, char quote,
                       size_t *at)
{
    size_t i;

    for (i = from; i + 2 < len; i++) {
        if (text[i] == quote && text[i + 1] == quote && text[i + 2] == quote) {
            *at = i;
            return 1;
        }
    }
    if (i + 2 == len && len >= 3) {
        /* loop condition above already covers i+2 < len; exact end: */
    }
    return 0;
}

void pg_highlight_init_state(PgLexState *state)
{
    state->state = PG_LEX_NONE;
    state->quote = '\0';
}

PgLang pg_highlight_detect(const char *path, const char *sample_line)
{
    static const struct {
        const char *ext;
        PgLang lang;
    } by_ext[] = {
        {".ts", PG_LANG_JS},   {".tsx", PG_LANG_JS}, {".js", PG_LANG_JS},
        {".jsx", PG_LANG_JS},  {".mjs", PG_LANG_JS}, {".cjs", PG_LANG_JS},
        {".mts", PG_LANG_JS},  {".cts", PG_LANG_JS}, {".json", PG_LANG_JSON},
        {".html", PG_LANG_HTML}, {".htm", PG_LANG_HTML},
        {".css", PG_LANG_CSS}, {".scss", PG_LANG_CSS},
        {".sass", PG_LANG_CSS}, {".c", PG_LANG_C},   {".h", PG_LANG_C},
        {".cpp", PG_LANG_C},   {".cc", PG_LANG_C},   {".cxx", PG_LANG_C},
        {".c++", PG_LANG_C},   {".hpp", PG_LANG_C},  {".hh", PG_LANG_C},
        {".hxx", PG_LANG_C},   {".java", PG_LANG_C}, {".go", PG_LANG_C},
        {".py", PG_LANG_PYTHON}, {".pyw", PG_LANG_PYTHON},
        {".pyi", PG_LANG_PYTHON}, {".sh", PG_LANG_SHELL},
        {".bash", PG_LANG_SHELL}, {".zsh", PG_LANG_SHELL},
        {".ksh", PG_LANG_SHELL}, {".yaml", PG_LANG_YAML},
        {".yml", PG_LANG_YAML}, {".md", PG_LANG_MARKDOWN},
        {".markdown", PG_LANG_MARKDOWN},
    };
    size_t i;

    if (path) {
        const char *slash = strrchr(path, '/');
        const char *dot = strrchr(path, '.');
        if (dot && (!slash || dot > slash)) {
            char ext[16];
            size_t ext_len = strlen(dot);
            size_t j;
            if (ext_len < sizeof(ext)) {
                for (j = 0; j < ext_len; j++) {
                    char c = dot[j];
                    if (c >= 'A' && c <= 'Z') {
                        c = (char)(c - 'A' + 'a');
                    }
                    ext[j] = c;
                }
                ext[ext_len] = '\0';
                for (i = 0; i < sizeof(by_ext) / sizeof(by_ext[0]); i++) {
                    if (strcmp(ext, by_ext[i].ext) == 0) {
                        return by_ext[i].lang;
                    }
                }
            }
        }
    }
    if (sample_line && sample_line[0] == '#' && sample_line[1] == '!') {
        if (strstr(sample_line, "python") != NULL) {
            return PG_LANG_PYTHON;
        }
        if (strstr(sample_line, "node") != NULL) {
            return PG_LANG_JS;
        }
        if (strstr(sample_line, "sh") != NULL ||
            strstr(sample_line, "bash") != NULL ||
            strstr(sample_line, "zsh") != NULL) {
            return PG_LANG_SHELL;
        }
    }
    return PG_LANG_PLAIN;
}

const char *pg_highlight_language_name(PgLang lang)
{
    switch (lang) {
    case PG_LANG_C:
        return "C/C++";
    case PG_LANG_JS:
        return "TypeScript/JavaScript";
    case PG_LANG_CSS:
        return "CSS/SCSS";
    case PG_LANG_PYTHON:
        return "Python";
    case PG_LANG_SHELL:
        return "Shell";
    case PG_LANG_JSON:
        return "JSON";
    case PG_LANG_HTML:
        return "HTML";
    case PG_LANG_YAML:
        return "YAML";
    case PG_LANG_MARKDOWN:
        return "Markdown";
    default:
        return "Plain text";
    }
}

/* Continue a multiline token from the start of the line. Returns the
 * offset where scanning should resume (line length when still inside). */
static size_t continue_multiline(const char *text, size_t len,
                                 PgLexState *state, PgToken *out,
                                 size_t max_tokens, size_t *count)
{
    size_t at = 0;

    switch (state->state) {
    case PG_LEX_BLOCK_COMMENT:
        if (find_substring(text, len, 0, "*/", &at)) {
            emit(out, max_tokens, count, 0, at + 2, PG_TOK_COMMENT);
            state->state = PG_LEX_NONE;
            return at + 2;
        }
        emit(out, max_tokens, count, 0, len, PG_TOK_COMMENT);
        return len;
    case PG_LEX_HTML_COMMENT:
        if (find_substring(text, len, 0, "-->", &at)) {
            emit(out, max_tokens, count, 0, at + 3, PG_TOK_COMMENT);
            state->state = PG_LEX_NONE;
            return at + 3;
        }
        emit(out, max_tokens, count, 0, len, PG_TOK_COMMENT);
        return len;
    case PG_LEX_TRIPLE_STRING:
        if (find_triple(text, len, 0, state->quote, &at)) {
            emit(out, max_tokens, count, 0, at + 3, PG_TOK_STRING);
            state->state = PG_LEX_NONE;
            return at + 3;
        }
        emit(out, max_tokens, count, 0, len, PG_TOK_STRING);
        return len;
    case PG_LEX_TEMPLATE_STRING: {
        size_t pos = 0;
        while (pos < len) {
            if (text[pos] == '\\' && pos + 1 < len) {
                pos += 2;
                continue;
            }
            if (text[pos] == '`') {
                emit(out, max_tokens, count, 0, pos + 1, PG_TOK_STRING);
                state->state = PG_LEX_NONE;
                return pos + 1;
            }
            pos++;
        }
        emit(out, max_tokens, count, 0, len, PG_TOK_STRING);
        return len;
    }
    default:
        return 0;
    }
}

static size_t highlight_c_like(const char *text, size_t len, PgLang lang,
                               PgLexState *state, PgToken *out,
                               size_t max_tokens, size_t *count, size_t pos)
{
    /* C preprocessor line: whole line is one macro token. */
    if (lang == PG_LANG_C) {
        size_t first = skip_spaces(text, len, 0);
        if (first < len && text[first] == '#') {
            emit(out, max_tokens, count, first, len, PG_TOK_TYPE);
            return len;
        }
    }
    while (pos < len) {
        unsigned char c = (unsigned char)text[pos];

        if (is_space(c)) {
            pos++;
            continue;
        }
        /* Comments. */
        if (c == '/' && pos + 1 < len && text[pos + 1] == '*') {
            size_t at = 0;
            if (find_substring(text, len, pos + 2, "*/", &at)) {
                emit(out, max_tokens, count, pos, at + 2, PG_TOK_COMMENT);
                pos = at + 2;
            } else {
                emit(out, max_tokens, count, pos, len, PG_TOK_COMMENT);
                state->state = PG_LEX_BLOCK_COMMENT;
                return len;
            }
            continue;
        }
        if (c == '/' && pos + 1 < len && text[pos + 1] == '/' &&
            lang != PG_LANG_CSS) {
            emit(out, max_tokens, count, pos, len, PG_TOK_COMMENT);
            return len;
        }
        if (lang == PG_LANG_CSS && c == '/' && pos + 1 < len &&
            text[pos + 1] == '/') {
            /* SCSS-style line comment (also harmless for plain CSS urls
             * inside strings, which are consumed as strings first). */
            emit(out, max_tokens, count, pos, len, PG_TOK_COMMENT);
            return len;
        }
        /* Strings. */
        if (c == '"' || c == '\'') {
            int terminated = 0;
            size_t end = scan_quoted(text, len, pos, (char)c, 1, &terminated);
            emit(out, max_tokens, count, pos, end, PG_TOK_STRING);
            pos = end;
            continue;
        }
        if (c == '`' && lang == PG_LANG_JS) {
            size_t p = pos + 1;
            int terminated = 0;
            while (p < len) {
                if (text[p] == '\\' && p + 1 < len) {
                    p += 2;
                    continue;
                }
                if (text[p] == '`') {
                    terminated = 1;
                    p++;
                    break;
                }
                p++;
            }
            emit(out, max_tokens, count, pos, p, PG_TOK_STRING);
            if (!terminated) {
                state->state = PG_LEX_TEMPLATE_STRING;
                return len;
            }
            pos = p;
            continue;
        }
        /* Numbers (and CSS hex colors). */
        if (is_digit(c) ||
            (c == '.' && pos + 1 < len && is_digit((unsigned char)text[pos + 1]))) {
            size_t end = scan_number(text, len, pos);
            emit(out, max_tokens, count, pos, end, PG_TOK_NUMBER);
            pos = end;
            continue;
        }
        if (lang == PG_LANG_CSS && c == '#') {
            size_t end = pos + 1;
            while (end < len &&
                   (is_digit((unsigned char)text[end]) ||
                    (text[end] >= 'a' && text[end] <= 'f') ||
                    (text[end] >= 'A' && text[end] <= 'F'))) {
                end++;
            }
            if (end > pos + 1) {
                emit(out, max_tokens, count, pos, end, PG_TOK_NUMBER);
                pos = end;
                continue;
            }
            pos++;
            continue;
        }
        if (lang == PG_LANG_CSS && c == '@') {
            size_t end = pos + 1;
            while (end < len && is_ident_char((unsigned char)text[end])) {
                end++;
            }
            if (end > pos + 1) {
                emit(out, max_tokens, count, pos, end, PG_TOK_KEYWORD);
                pos = end;
                continue;
            }
            pos++;
            continue;
        }
        /* Identifiers. */
        if (is_ident_start(c)) {
            size_t start = pos;
            size_t end;
            PgTokenKind kind = PG_TOK_PLAIN;
            size_t after;

            while (pos < len && is_ident_char((unsigned char)text[pos])) {
                pos++;
            }
            end = pos;
            if (lang == PG_LANG_C &&
                word_in_list(text + start, end - start, C_KEYWORDS,
                             C_KEYWORDS_count)) {
                kind = PG_TOK_KEYWORD;
            } else if (lang == PG_LANG_JS &&
                       word_in_list(text + start, end - start, JS_KEYWORDS,
                                    JS_KEYWORDS_count)) {
                kind = PG_TOK_KEYWORD;
            } else if (lang == PG_LANG_CSS) {
                after = skip_spaces(text, len, end);
                if (after < len && text[after] == ':') {
                    kind = PG_TOK_TYPE; /* property name */
                }
            } else {
                after = skip_spaces(text, len, end);
                if (after < len && text[after] == '(') {
                    kind = PG_TOK_TYPE; /* callable */
                } else if (after < len && text[after] == ':' &&
                           lang == PG_LANG_JS) {
                    kind = PG_TOK_TYPE; /* object key / label */
                }
            }
            emit(out, max_tokens, count, start, end, kind);
            continue;
        }
        pos++;
    }
    return pos;
}

static size_t highlight_python(const char *text, size_t len,
                               PgLexState *state, PgToken *out,
                               size_t max_tokens, size_t *count, size_t pos)
{
    while (pos < len) {
        unsigned char c = (unsigned char)text[pos];

        if (is_space(c)) {
            pos++;
            continue;
        }
        if (c == '#') {
            emit(out, max_tokens, count, pos, len, PG_TOK_COMMENT);
            return len;
        }
        if (c == '@') {
            size_t start = pos;
            pos++;
            while (pos < len && is_ident_char((unsigned char)text[pos])) {
                pos++;
            }
            if (pos > start + 1) {
                emit(out, max_tokens, count, start, pos, PG_TOK_TYPE);
                continue;
            }
            continue;
        }
        if (c == '"' || c == '\'') {
            char quote = (char)c;
            if (pos + 2 < len && text[pos + 1] == quote &&
                text[pos + 2] == quote) {
                size_t at = 0;
                if (find_triple(text, len, pos + 3, quote, &at)) {
                    emit(out, max_tokens, count, pos, at + 3, PG_TOK_STRING);
                    pos = at + 3;
                } else {
                    emit(out, max_tokens, count, pos, len, PG_TOK_STRING);
                    state->state = PG_LEX_TRIPLE_STRING;
                    state->quote = quote;
                    return len;
                }
                continue;
            }
            {
                int terminated = 0;
                size_t end = scan_quoted(text, len, pos, quote, 1, &terminated);
                emit(out, max_tokens, count, pos, end, PG_TOK_STRING);
                pos = end;
                continue;
            }
        }
        if (is_digit(c) ||
            (c == '.' && pos + 1 < len && is_digit((unsigned char)text[pos + 1]))) {
            size_t end = scan_number(text, len, pos);
            emit(out, max_tokens, count, pos, end, PG_TOK_NUMBER);
            pos = end;
            continue;
        }
        if (is_ident_start(c)) {
            size_t start = pos;
            size_t end;
            size_t after;
            PgTokenKind kind = PG_TOK_PLAIN;

            while (pos < len && is_ident_char((unsigned char)text[pos])) {
                pos++;
            }
            end = pos;
            if (word_in_list(text + start, end - start, PY_KEYWORDS,
                             PY_KEYWORDS_count)) {
                kind = PG_TOK_KEYWORD;
            } else {
                after = skip_spaces(text, len, end);
                if (after < len && text[after] == '(') {
                    kind = PG_TOK_TYPE;
                }
            }
            emit(out, max_tokens, count, start, end, kind);
            continue;
        }
        pos++;
    }
    return pos;
}

static size_t highlight_shell(const char *text, size_t len, PgLexState *state,
                              PgToken *out, size_t max_tokens,
                              size_t *count, size_t pos)
{
    (void)state;
    while (pos < len) {
        unsigned char c = (unsigned char)text[pos];

        if (c == '#' &&
            (pos == 0 || is_space((unsigned char)text[pos - 1]) ||
             text[pos - 1] == ';' || text[pos - 1] == '|' ||
             text[pos - 1] == '&' || text[pos - 1] == '(')) {
            emit(out, max_tokens, count, pos, len, PG_TOK_COMMENT);
            return len;
        }
        if (c == '\'') {
            int terminated = 0;
            size_t end = scan_quoted(text, len, pos, '\'', 0, &terminated);
            emit(out, max_tokens, count, pos, end, PG_TOK_STRING);
            pos = end;
            continue;
        }
        if (c == '"') {
            /* Double-quoted shell string, with $variables highlighted
             * inside it as their own tokens. */
            size_t segment_start = pos;
            pos++;
            while (pos < len) {
                if (text[pos] == '\\' && pos + 1 < len) {
                    pos += 2;
                    continue;
                }
                if (text[pos] == '"') {
                    pos++;
                    break;
                }
                if (text[pos] == '$' && pos + 1 < len &&
                    (is_ident_start((unsigned char)text[pos + 1]) ||
                     text[pos + 1] == '{')) {
                    size_t var_start = pos;
                    emit(out, max_tokens, count, segment_start, pos,
                         PG_TOK_STRING);
                    pos++;
                    if (text[pos] == '{') {
                        while (pos < len && text[pos] != '}') {
                            pos++;
                        }
                        if (pos < len) {
                            pos++;
                        }
                    } else {
                        while (pos < len &&
                               is_ident_char((unsigned char)text[pos])) {
                            pos++;
                        }
                    }
                    emit(out, max_tokens, count, var_start, pos,
                         PG_TOK_TYPE);
                    segment_start = pos;
                    continue;
                }
                pos++;
            }
            emit(out, max_tokens, count, segment_start, pos, PG_TOK_STRING);
            continue;
        }
        if (c == '$') {
            size_t start = pos;
            pos++;
            if (pos < len && text[pos] == '{') {
                while (pos < len && text[pos] != '}') {
                    pos++;
                }
                if (pos < len) {
                    pos++;
                }
            } else {
                while (pos < len && is_ident_char((unsigned char)text[pos])) {
                    pos++;
                }
            }
            emit(out, max_tokens, count, start, pos, PG_TOK_TYPE);
            continue;
        }
        if (is_ident_start(c)) {
            size_t start = pos;
            while (pos < len && is_ident_char((unsigned char)text[pos])) {
                pos++;
            }
            if (word_in_list(text + start, pos - start, SH_KEYWORDS,
                             SH_KEYWORDS_count)) {
                emit(out, max_tokens, count, start, pos, PG_TOK_KEYWORD);
            }
            continue;
        }
        pos++;
    }
    return pos;
}

static size_t highlight_json(const char *text, size_t len, PgLexState *state,
                             PgToken *out, size_t max_tokens, size_t *count,
                             size_t pos)
{
    (void)state;
    while (pos < len) {
        unsigned char c = (unsigned char)text[pos];

        if (c == '"') {
            int terminated = 0;
            size_t end = scan_quoted(text, len, pos, '"', 1, &terminated);
            size_t after = skip_spaces(text, len, end);
            PgTokenKind kind = after < len && text[after] == ':'
                                   ? PG_TOK_KEYWORD
                                   : PG_TOK_STRING;
            emit(out, max_tokens, count, pos, end, kind);
            pos = end;
            continue;
        }
        if (is_digit(c) || c == '-') {
            size_t start = pos;
            size_t end;
            if (c == '-') {
                pos++;
            }
            if (pos < len && is_digit((unsigned char)text[pos])) {
                end = scan_number(text, len, pos);
                emit(out, max_tokens, count, start, end, PG_TOK_NUMBER);
                pos = end;
                continue;
            }
            pos = start + 1;
            continue;
        }
        if (is_ident_start(c)) {
            size_t start = pos;
            while (pos < len && is_ident_char((unsigned char)text[pos])) {
                pos++;
            }
            if (word_in_list(text + start, pos - start, JS_KEYWORDS,
                             JS_KEYWORDS_count)) {
                /* only literals are keywords in JSON */
                if ((pos - start == 4 && memcmp(text + start, "true", 4) == 0) ||
                    (pos - start == 5 && memcmp(text + start, "false", 5) == 0) ||
                    (pos - start == 4 && memcmp(text + start, "null", 4) == 0)) {
                    emit(out, max_tokens, count, start, pos, PG_TOK_KEYWORD);
                }
            }
            continue;
        }
        pos++;
    }
    return pos;
}

static size_t highlight_html(const char *text, size_t len, PgLexState *state,
                             PgToken *out, size_t max_tokens, size_t *count,
                             size_t pos)
{
    while (pos < len) {
        if (text[pos] != '<') {
            pos++;
            continue;
        }
        if (pos + 3 < len && memcmp(text + pos, "<!--", 4) == 0) {
            size_t at = 0;
            if (find_substring(text, len, pos + 4, "-->", &at)) {
                emit(out, max_tokens, count, pos, at + 3, PG_TOK_COMMENT);
                pos = at + 3;
            } else {
                emit(out, max_tokens, count, pos, len, PG_TOK_COMMENT);
                state->state = PG_LEX_HTML_COMMENT;
                return len;
            }
            continue;
        }
        {
            size_t tag_start = pos;
            size_t p = pos + 1;
            size_t name_end;
            if (p < len && text[p] == '/') {
                p++;
            }
            name_end = p;
            while (name_end < len &&
                   is_ident_char((unsigned char)text[name_end])) {
                name_end++;
            }
            if (name_end > p) {
                emit(out, max_tokens, count, tag_start, name_end,
                     PG_TOK_KEYWORD);
                p = name_end;
            }
            while (p < len && text[p] != '>') {
                unsigned char c = (unsigned char)text[p];
                if (c == '"' || c == '\'') {
                    int terminated = 0;
                    size_t end = scan_quoted(text, len, p, (char)c, 1,
                                             &terminated);
                    emit(out, max_tokens, count, p, end, PG_TOK_STRING);
                    p = end;
                    continue;
                }
                if (is_ident_start(c)) {
                    size_t start = p;
                    while (p < len &&
                           (is_ident_char((unsigned char)text[p]) ||
                            text[p] == '-')) {
                        p++;
                    }
                    emit(out, max_tokens, count, start, p, PG_TOK_TYPE);
                    continue;
                }
                p++;
            }
            if (p < len && text[p] == '>') {
                emit(out, max_tokens, count, p, p + 1, PG_TOK_KEYWORD);
                p++;
            }
            pos = p;
        }
    }
    return pos;
}

static size_t highlight_yaml(const char *text, size_t len, PgLexState *state,
                             PgToken *out, size_t max_tokens, size_t *count,
                             size_t pos)
{
    size_t line_start = skip_spaces(text, len, 0);

    (void)state;
    if (line_start < len && text[line_start] == '-' &&
            (line_start + 1 >= len || is_space((unsigned char)text[line_start + 1]))) {
        pos = line_start + 1;
    }
    while (pos < len) {
        unsigned char c = (unsigned char)text[pos];

        if (c == '#' && (pos == 0 || is_space((unsigned char)text[pos - 1]))) {
            emit(out, max_tokens, count, pos, len, PG_TOK_COMMENT);
            return len;
        }
        if (c == '"' || c == '\'') {
            int terminated = 0;
            size_t end = scan_quoted(text, len, pos, (char)c,
                                     c == '"', &terminated);
            emit(out, max_tokens, count, pos, end, PG_TOK_STRING);
            pos = end;
            continue;
        }
        if (is_digit(c) ||
            (c == '-' && pos + 1 < len && is_digit((unsigned char)text[pos + 1]))) {
            size_t start = pos;
            size_t end;
            if (c == '-') {
                pos++;
            }
            end = scan_number(text, len, pos);
            emit(out, max_tokens, count, start, end, PG_TOK_NUMBER);
            pos = end;
            continue;
        }
        if (is_ident_start(c) || c == '*') {
            size_t start = pos;
            size_t end;
            size_t after;
            while (pos < len &&
                   (is_ident_char((unsigned char)text[pos]) ||
                    text[pos] == '-' || text[pos] == '.')) {
                pos++;
            }
            end = pos;
            after = pos;
            if (after < len && text[after] == ':' &&
                (after + 1 >= len || is_space((unsigned char)text[after + 1]))) {
                emit(out, max_tokens, count, start, end, PG_TOK_TYPE);
            } else if (word_in_list(text + start, end - start, YAML_WORDS,
                                    YAML_WORDS_count)) {
                emit(out, max_tokens, count, start, end, PG_TOK_KEYWORD);
            }
            continue;
        }
        pos++;
    }
    return pos;
}

static size_t highlight_markdown(const char *text, size_t len,
                                 PgLexState *state, PgToken *out,
                                 size_t max_tokens, size_t *count, size_t pos)
{
    size_t first = skip_spaces(text, len, 0);
    size_t hashes = 0;

    (void)state;
    if (first < len && text[first] == '#') {
        while (first + hashes < len && text[first + hashes] == '#') {
            hashes++;
        }
        if (hashes >= 1 && hashes <= 6) {
            emit(out, max_tokens, count, first, len, PG_TOK_KEYWORD);
            return len;
        }
    }
    if (first < len && text[first] == '>') {
        emit(out, max_tokens, count, first, first + 1, PG_TOK_KEYWORD);
    }
    while (pos < len) {
        if (text[pos] == '`') {
            size_t start = pos;
            int terminated = 0;
            size_t end = scan_quoted(text, len, pos, '`', 0, &terminated);
            emit(out, max_tokens, count, start, end, PG_TOK_STRING);
            pos = end;
            continue;
        }
        pos++;
    }
    return pos;
}

size_t pg_highlight_line(const char *text, PgLang lang, PgLexState *state,
                         PgToken *out, size_t max_tokens)
{
    size_t count = 0;
    size_t len;
    size_t pos = 0;

    if (!text || !state || lang == PG_LANG_PLAIN) {
        return 0;
    }
    len = strlen(text);
    if (state->state != PG_LEX_NONE) {
        if (lang == PG_LANG_C || lang == PG_LANG_JS || lang == PG_LANG_CSS ||
            lang == PG_LANG_PYTHON || lang == PG_LANG_HTML) {
            pos = continue_multiline(text, len, state, out, max_tokens,
                                     &count);
            if (pos >= len) {
                return count;
            }
        } else {
            state->state = PG_LEX_NONE;
        }
    }
    switch (lang) {
    case PG_LANG_C:
    case PG_LANG_JS:
    case PG_LANG_CSS:
        highlight_c_like(text, len, lang, state, out, max_tokens, &count, pos);
        break;
    case PG_LANG_PYTHON:
        highlight_python(text, len, state, out, max_tokens, &count, pos);
        break;
    case PG_LANG_SHELL:
        highlight_shell(text, len, state, out, max_tokens, &count, pos);
        break;
    case PG_LANG_JSON:
        highlight_json(text, len, state, out, max_tokens, &count, pos);
        break;
    case PG_LANG_HTML:
        highlight_html(text, len, state, out, max_tokens, &count, pos);
        break;
    case PG_LANG_YAML:
        highlight_yaml(text, len, state, out, max_tokens, &count, pos);
        break;
    case PG_LANG_MARKDOWN:
        highlight_markdown(text, len, state, out, max_tokens, &count, pos);
        break;
    default:
        break;
    }
    return count;
}
