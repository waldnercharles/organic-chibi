#ifndef CHIBI_RANDOM_H
#define CHIBI_RANDOM_H

#include "common.h"

enum
{
    LONGEST_NAME = 20,
    NWORDS = 1026,
    PROGRAM_ENTRIES = 4,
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

char *random_typed_program(u64 *rng);
int64_t random_argument(u64 *rng);
double random_float_argument(u64 *rng);

#endif
