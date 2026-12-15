#ifndef PRETTYGIT_GIT_ARGV_H
#define PRETTYGIT_GIT_ARGV_H

#include <stddef.h>

struct argv_builder {
    char **items;
    size_t count;
    size_t cap;
};

int pg_revision_is_valid(const char *revision);

/* Takes ownership even on allocation failure. */
int pg_builder_push_owned(struct argv_builder *builder, char *string);

int pg_builder_push(struct argv_builder *builder, const char *string);

void pg_builder_free_all(struct argv_builder *builder);

/* Transfer a nonempty argument vector to the caller. */
char **pg_builder_finish(struct argv_builder *builder, size_t *argc_out);

void pg_free_argv(char **argv, size_t argc);

#endif
