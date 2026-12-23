#define _POSIX_C_SOURCE 200809L

#include "config.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum ConfigSection {
    SEC_NONE = 0,
    SEC_GENERAL,
    SEC_LOG,
    SEC_DIFF,
    SEC_UNKNOWN
};

enum ConfigKey {
    KEY_NONE = 0,
    KEY_WATCH,
    KEY_GRAPH,
    KEY_GROUP_BY_DAY,
    KEY_HIGHLIGHT,
    KEY_UNTRACKED
};

void pg_config_init(PgConfig *config)
{
    if (!config) {
        return;
    }
    memset(config, 0, sizeof(*config));
    config->watch = 0;
    config->graph = 0;
    config->group_by_day = 1;
    config->highlight = 1;
    config->untracked = 1;
}

void pg_config_free(PgConfig *config)
{
    if (!config) {
        return;
    }
    free(config->warning);
    pg_config_init(config);
}

/* Append to the bounded warning buffer, joining messages with "; ". */
static void config_warn_append(PgConfig *config, const char *message)
{
    size_t old_len;
    size_t add_len = strlen(message);
    size_t sep;
    size_t avail;
    size_t append;
    size_t total;
    char *next;

    if (!config || add_len == 0) {
        return;
    }
    old_len = config->warning ? strlen(config->warning) : 0;
    if (old_len >= PG_CONFIG_WARNING_MAX - 1) {
        return;
    }
    avail = PG_CONFIG_WARNING_MAX - 1 - old_len;
    sep = old_len ? 2 : 0;
    if (avail <= sep) {
        return;
    }
    append = add_len;
    if (append > avail - sep) {
        append = avail - sep;
    }
    total = old_len + sep + append;
    next = realloc(config->warning, total + 1);
    if (!next) {
        return;
    }
    if (sep) {
        memcpy(next + old_len, "; ", sep);
    }
    memcpy(next + old_len + sep, message, append);
    next[total] = '\0';
    config->warning = next;
}

/* Replace control characters so file text cannot emit terminal escapes or
 * break the single-line in-app footer notice. */
static void sanitize_copy(const char *source, size_t length, char *out,
                          size_t capacity)
{
    size_t i;
    size_t j = 0;

    if (!out || capacity == 0) {
        return;
    }
    if (length > capacity - 1) {
        length = capacity - 1;
    }
    for (i = 0; i < length; i++) {
        unsigned char byte = (unsigned char)source[i];
        out[j++] = (byte < 0x20 || byte == 0x7f) ? '?' : (char)byte;
    }
    out[j] = '\0';
}

static void warn_line(PgConfig *config, int line_no, const char *format, ...)
{
    char detail[400];
    va_list args;
    int written;
    char message[512];

    va_start(args, format);
    written = vsnprintf(detail, sizeof(detail), format, args);
    va_end(args);
    if (written < 0) {
        return;
    }
    snprintf(message, sizeof(message), "config: line %d: %s", line_no,
             detail);
    config_warn_append(config, message);
}

static void trim_slice(const char **start, size_t *length)
{
    const char *s = *start;
    size_t n = *length;

    while (n > 0 && (*s == ' ' || *s == '\t')) {
        s++;
        n--;
    }
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t')) {
        n--;
    }
    *start = s;
    *length = n;
}

static int slice_eq(const char *start, size_t length, const char *literal)
{
    size_t literal_len = strlen(literal);
    return length == literal_len && memcmp(start, literal, length) == 0;
}

static enum ConfigSection section_from_slice(const char *start, size_t length)
{
    if (slice_eq(start, length, "general")) {
        return SEC_GENERAL;
    }
    if (slice_eq(start, length, "log")) {
        return SEC_LOG;
    }
    if (slice_eq(start, length, "diff")) {
        return SEC_DIFF;
    }
    return SEC_UNKNOWN;
}

static enum ConfigKey key_from_slice(const char *start, size_t length)
{
    if (slice_eq(start, length, "watch")) {
        return KEY_WATCH;
    }
    if (slice_eq(start, length, "graph")) {
        return KEY_GRAPH;
    }
    if (slice_eq(start, length, "group_by_day")) {
        return KEY_GROUP_BY_DAY;
    }
    if (slice_eq(start, length, "highlight")) {
        return KEY_HIGHLIGHT;
    }
    if (slice_eq(start, length, "untracked")) {
        return KEY_UNTRACKED;
    }
    return KEY_NONE;
}

static const char *section_name(enum ConfigSection section)
{
    switch (section) {
    case SEC_GENERAL:
        return "general";
    case SEC_LOG:
        return "log";
    case SEC_DIFF:
        return "diff";
    default:
        return "?";
    }
}

static int key_belongs_to_section(enum ConfigKey key,
                                  enum ConfigSection section)
{
    switch (key) {
    case KEY_WATCH:
        return section == SEC_GENERAL;
    case KEY_GRAPH:
    case KEY_GROUP_BY_DAY:
        return section == SEC_LOG;
    case KEY_HIGHLIGHT:
    case KEY_UNTRACKED:
        return section == SEC_DIFF;
    default:
        return 0;
    }
}

static const char *key_name(enum ConfigKey key)
{
    switch (key) {
    case KEY_WATCH:
        return "watch";
    case KEY_GRAPH:
        return "graph";
    case KEY_GROUP_BY_DAY:
        return "group_by_day";
    case KEY_HIGHLIGHT:
        return "highlight";
    case KEY_UNTRACKED:
        return "untracked";
    default:
        return "?";
    }
}

/* Strict lowercase true/false. */
static int parse_bool_slice(const char *start, size_t length, int *out)
{
    if (slice_eq(start, length, "true")) {
        *out = 1;
        return 1;
    }
    if (slice_eq(start, length, "false")) {
        *out = 0;
        return 1;
    }
    return 0;
}

static void apply_bool(PgConfig *config, enum ConfigKey key, int value)
{
    switch (key) {
    case KEY_WATCH:
        config->watch = value;
        config->watch_set = 1;
        break;
    case KEY_GRAPH:
        config->graph = value;
        config->graph_set = 1;
        break;
    case KEY_GROUP_BY_DAY:
        config->group_by_day = value;
        config->group_by_day_set = 1;
        break;
    case KEY_HIGHLIGHT:
        config->highlight = value;
        config->highlight_set = 1;
        break;
    case KEY_UNTRACKED:
        config->untracked = value;
        config->untracked_set = 1;
        break;
    default:
        break;
    }
}

static void process_line(PgConfig *config, const char *raw, size_t length,
                         int line_no, enum ConfigSection *section)
{
    const char *line = raw;
    size_t line_len = length;
    const char *eq;
    const char *key_start;
    size_t key_len;
    const char *value_start;
    size_t value_len;
    enum ConfigKey key;
    int value;
    char key_display[64];
    char value_display[64];

    trim_slice(&line, &line_len);
    if (line_len == 0) {
        return;
    }
    if (line[0] == '#' || line[0] == ';') {
        return;
    }
    if (line[0] == '[') {
        const char *close = memchr(line + 1, ']', line_len - 1);
        const char *name_start;
        size_t name_len;
        const char *tail;
        size_t tail_len;

        if (!close) {
            warn_line(config, line_no, "unterminated section header");
            return;
        }
        tail = close + 1;
        tail_len = (size_t)((line + line_len) - tail);
        trim_slice(&tail, &tail_len);
        if (tail_len > 0) {
            warn_line(config, line_no,
                      "unexpected text after section header");
            return;
        }
        name_start = line + 1;
        name_len = (size_t)(close - name_start);
        trim_slice(&name_start, &name_len);
        *section = section_from_slice(name_start, name_len);
        if (*section == SEC_UNKNOWN) {
            sanitize_copy(name_start, name_len, key_display,
                          sizeof(key_display));
            warn_line(config, line_no, "unknown section [%s]",
                      key_display);
        }
        return;
    }

    eq = memchr(line, '=', line_len);
    if (!eq) {
        warn_line(config, line_no, "expected key = value");
        return;
    }
    key_start = line;
    key_len = (size_t)(eq - line);
    trim_slice(&key_start, &key_len);
    if (key_len == 0) {
        warn_line(config, line_no, "missing key before '='");
        return;
    }
    value_start = eq + 1;
    value_len = (size_t)((line + line_len) - value_start);
    trim_slice(&value_start, &value_len);

    if (*section == SEC_UNKNOWN) {
        /* The section header already produced the warning. */
        return;
    }
    sanitize_copy(key_start, key_len, key_display, sizeof(key_display));
    if (*section == SEC_NONE) {
        warn_line(config, line_no, "key '%s' outside a section",
                  key_display);
        return;
    }
    key = key_from_slice(key_start, key_len);
    if (key == KEY_NONE ||
        !key_belongs_to_section(key, *section)) {
        warn_line(config, line_no, "unknown key '%s' in section [%s]",
                  key_display, section_name(*section));
        return;
    }
    if (value_len == 0) {
        warn_line(config, line_no, "empty value for [%s] %s",
                  section_name(*section), key_name(key));
        return;
    }
    if (!parse_bool_slice(value_start, value_len, &value)) {
        sanitize_copy(value_start, value_len, value_display,
                      sizeof(value_display));
        warn_line(config, line_no,
                  "invalid value for [%s] %s (expected true or false): '%s'",
                  section_name(*section), key_name(key), value_display);
        return;
    }
    apply_bool(config, key, value);
}

void pg_config_parse_text(PgConfig *config, const char *text, size_t length)
{
    const char *cursor;
    const char *end;
    int line_no = 0;
    enum ConfigSection section = SEC_NONE;

    if (!config || !text) {
        return;
    }
    cursor = text;
    end = text + length;
    if (length >= 3 && (unsigned char)cursor[0] == 0xef &&
        (unsigned char)cursor[1] == 0xbb &&
        (unsigned char)cursor[2] == 0xbf) {
        cursor += 3;
    }
    while (cursor < end) {
        const char *newline = memchr(cursor, '\n', (size_t)(end - cursor));
        const char *line_end = newline ? newline : end;
        size_t line_len = (size_t)(line_end - cursor);

        if (line_len > 0 && cursor[line_len - 1] == '\r') {
            line_len--;
        }
        line_no++;
        process_line(config, cursor, line_len, line_no, &section);
        cursor = newline ? newline + 1 : end;
    }
}

static void warn_path_error(PgConfig *config, const char *path,
                            const char *detail)
{
    char clean_path[256];
    char message[512];

    sanitize_copy(path ? path : "?", path ? strlen(path) : 1, clean_path,
                  sizeof(clean_path));
    snprintf(message, sizeof(message), "config: %s: %s", clean_path, detail);
    config_warn_append(config, message);
}

void pg_config_load_file(PgConfig *config, const char *path)
{
    int fd;
    struct stat info;
    char *buffer;
    size_t size = 0;

    if (!config || !path || path[0] == '\0') {
        return;
    }
    fd = open(path, O_RDONLY);
    if (fd < 0) {
        if (errno != ENOENT && errno != ENOTDIR) {
            warn_path_error(config, path, strerror(errno));
        }
        return;
    }
    if (fstat(fd, &info) != 0) {
        warn_path_error(config, path, strerror(errno));
        close(fd);
        return;
    }
    if (S_ISDIR(info.st_mode)) {
        warn_path_error(config, path, "is a directory");
        close(fd);
        return;
    }
    if (!S_ISREG(info.st_mode)) {
        warn_path_error(config, path, "not a regular file");
        close(fd);
        return;
    }
    buffer = malloc(PG_CONFIG_MAX_BYTES + 1);
    if (!buffer) {
        warn_path_error(config, path, "out of memory");
        close(fd);
        return;
    }
    for (;;) {
        ssize_t got;
        size_t room = (PG_CONFIG_MAX_BYTES + 1) - size;

        if (room == 0) {
            break;
        }
        got = read(fd, buffer + size, room);
        if (got < 0) {
            if (errno == EINTR) {
                continue;
            }
            warn_path_error(config, path, strerror(errno));
            free(buffer);
            close(fd);
            return;
        }
        if (got == 0) {
            break;
        }
        size += (size_t)got;
    }
    close(fd);
    if (size > PG_CONFIG_MAX_BYTES) {
        char limit[64];
        snprintf(limit, sizeof(limit), "exceeds %u byte limit",
                 PG_CONFIG_MAX_BYTES);
        warn_path_error(config, path, limit);
        free(buffer);
        return;
    }
    buffer[size] = '\0';
    pg_config_parse_text(config, buffer, size);
    free(buffer);
}

int pg_config_resolve_path(const char *xdg_config_home, const char *home,
                           char *buffer, size_t buffer_size)
{
    const char *base = NULL;
    const char *suffix;
    size_t base_len;
    int written;

    if (!buffer || buffer_size == 0) {
        return 0;
    }
    buffer[0] = '\0';
    if (xdg_config_home && xdg_config_home[0] == '/') {
        base = xdg_config_home;
        suffix = "/prettygit/config";
    } else if (home && home[0] == '/') {
        base = home;
        suffix = "/.config/prettygit/config";
    } else {
        return 0;
    }
    base_len = strlen(base);
    while (base_len > 1 && base[base_len - 1] == '/') {
        base_len--;
    }
    if (base_len == 1 && base[0] == '/') {
        written = snprintf(buffer, buffer_size, "%s", suffix);
    } else {
        written = snprintf(buffer, buffer_size, "%.*s%s", (int)base_len,
                           base, suffix);
    }
    if (written < 0 || (size_t)written >= buffer_size) {
        buffer[0] = '\0';
        return 0;
    }
    return 1;
}

void pg_config_load(PgConfig *config)
{
    char path[4096];

    if (!config) {
        return;
    }
    if (!pg_config_resolve_path(getenv("XDG_CONFIG_HOME"), getenv("HOME"),
                                path, sizeof(path))) {
        return;
    }
    pg_config_load_file(config, path);
}
