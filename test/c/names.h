#ifndef CHIBI_NAMES_H
#define CHIBI_NAMES_H

#include "arena.h"
#include "common.h"

typedef struct
{
    u64 k0, k1;
    u64 hash;
    u32 len;
    u32 id;
} NameSlot;
static_assert(sizeof(NameSlot) == 32, "a slot must not straddle a cache line");

typedef struct
{
    const char *text;
    u32 len;
    u32 slot;
} Name;

typedef struct
{
    NameSlot *slots;
    u32 mask;
    Name *names;
    u32 count;
    u32 cap;
    Arena *arena;
    u32 first_scoped;
} Names;

void names_init(Names *t, Arena *arena, u32 expected);

Name names_get(const Names *t, u32 id);

u64 text_hash(const void *p, u64 n);

u64 names_hash(const char *s, u32 len, u64 k0, u64 k1);

u32 names_intern(Names *t, const char *s, u32 len);

#endif
