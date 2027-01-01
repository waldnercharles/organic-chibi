#ifndef CHIBI_ARENA_H
#define CHIBI_ARENA_H

#include "common.h"

// PERF: The field order matters here. If `top` sat next to `end`, clang loads both
// with one 16-byte load, which waits for the pending store to `top` (twice as slow on my M4).
typedef struct
{
    void *run;
    void *from;
    u64 top;
    void *block;
    u64 end;
    void *spare;
} Arena;

typedef struct
{
    u64 top;
} ArenaMark;

void arena_init(Arena *a);

RETURNS_NONNULL void *arena_alloc(Arena *a, size_t n);

ArenaMark arena_mark(Arena *a);

void arena_restore(Arena *a, ArenaMark m);

void arena_reset(Arena *a);

void arena_free(Arena *a);

#endif
