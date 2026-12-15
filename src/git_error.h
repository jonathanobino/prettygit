#ifndef PRETTYGIT_GIT_ERROR_H
#define PRETTYGIT_GIT_ERROR_H

#include <stddef.h>

void pg_set_error(char **error_out, const char *format, ...);

char *pg_first_error_line(const char *error_output, size_t error_len);

#endif
