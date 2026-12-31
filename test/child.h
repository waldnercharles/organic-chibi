#ifndef CHIBI_CHILD_H
#define CHIBI_CHILD_H

#include <stddef.h>

typedef enum
{
    CHILD_PROGRAM,
    CHILD_DRIVER,
    CHILD_LAST_DRIVER,
} ChildKind;

int child_run(const char *dir, char **argv, ChildKind kind, char *out, size_t cap);

#endif
