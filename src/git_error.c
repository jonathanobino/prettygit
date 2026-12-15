#define _POSIX_C_SOURCE 200809L

#include "git_error.h"

#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdio.h>

#include "text_util.h"

void pg_set_error(char **error_out, const char *format, ...)
{
    va_list args;
    va_list copy;
    int needed;
    char *buffer;

    if (!error_out) {
        return;
    }
    *error_out = NULL;
    va_start(args, format);
    va_copy(copy, args);
    needed = vsnprintf(NULL, 0, format, copy);
    va_end(copy);
    if (needed < 0) {
        va_end(args);
        return;
    }
    buffer = malloc((size_t)needed + 1);
    if (!buffer) {
        va_end(args);
        return;
    }
    vsnprintf(buffer, (size_t)needed + 1, format, args);
    va_end(args);
    *error_out = buffer;
}

char *pg_first_error_line(const char *error_output, size_t error_len)
{
    size_t length = 0;
    char *line;
    char *clean;

    while (length < error_len && error_output[length] != '\n') {
        length++;
    }
    line = malloc(length + 1);
    if (!line) {
        return NULL;
    }
    memcpy(line, error_output, length);
    line[length] = '\0';
    clean = pg_text_clip(line, 240);
    free(line);
    return clean;
}
