#define _POSIX_C_SOURCE 200809L

#include "git_argv.h"

#include <stdlib.h>
#include <string.h>

int pg_revision_is_valid(const char *revision)
{
    const unsigned char *p;

    if (!revision || revision[0] == '\0' || revision[0] == '-') {
        return 0;
    }
    for (p = (const unsigned char *)revision; *p; p++) {
        if (*p <= 0x20 || *p == 0x7F) {
            return 0;
        }
    }
    return 1;
}

int pg_builder_push_owned(struct argv_builder *builder, char *string)
{
    if (!string) {
        return -1;
    }
    if (builder->count + 1 >= builder->cap) {
        size_t new_cap = builder->cap ? builder->cap * 2 : 16;
        char **new_items = realloc(builder->items, new_cap * sizeof(char *));
        if (!new_items) {
            free(string);
            return -1;
        }
        builder->items = new_items;
        builder->cap = new_cap;
    }
    builder->items[builder->count++] = string;
    return 0;
}

int pg_builder_push(struct argv_builder *builder, const char *string)
{
    return pg_builder_push_owned(builder, strdup(string));
}

void pg_builder_free_all(struct argv_builder *builder)
{
    pg_free_argv(builder->items, builder->count);
    builder->items = NULL;
    builder->count = 0;
    builder->cap = 0;
}

char **pg_builder_finish(struct argv_builder *builder, size_t *argc_out)
{
    char **items = builder->items;

    /* Each push reserves a slot for the terminator. */
    if (!items) {
        return NULL;
    }
    items[builder->count] = NULL;
    *argc_out = builder->count;
    *builder = (struct argv_builder){0};
    return items;
}

void pg_free_argv(char **argv, size_t argc)
{
    if (argv) {
        for (size_t i = 0; i < argc; i++) {
            free(argv[i]);
        }
        free(argv);
    }
}
