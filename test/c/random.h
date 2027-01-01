#ifndef CHIBI_RANDOM_H
#define CHIBI_RANDOM_H

#include "common.h"

enum
{
    LONGEST_NAME = 20,
    NWORDS = 1026,
};

typedef struct
{
    u8 text[LONGEST_NAME];
    u8 len;
} Word;

typedef struct
{
    Word names[NWORDS];
    u32 weights[NWORDS];
    u32 pools[LONGEST_NAME + 2];
} Vocabulary;

int random_below(u64 *rng, int n);

Vocabulary *random_vocabulary(u64 *rng);
char *random_code(u64 *rng, Vocabulary *words, int64_t size);

#endif
