#ifndef CHIBI_JIT_H
#define CHIBI_JIT_H

#include "native.h"

#if !defined(CHIBI_JIT_X64) && !defined(CHIBI_JIT_ARM64) && defined(__x86_64__)
#define CHIBI_JIT_X64
#endif

typedef enum
{
    CONVENTION_AAPCS64,
    CONVENTION_APPLE,
#if defined(__APPLE__) && defined(__aarch64__)
    CONVENTION_HOST = CONVENTION_APPLE,
#else
    CONVENTION_HOST = CONVENTION_AAPCS64,
#endif
} Convention;

enum
{
    JIT_DEBUGGER = 1,
    JIT_PERF_MAP = 2,
    JIT_BASELINE = 4,
};

bool jit_compile(Native *n, const Checker *c, Convention convention, u32 flags);

#endif
