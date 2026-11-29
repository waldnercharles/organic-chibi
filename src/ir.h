#ifndef CHIBI_IR_H
#define CHIBI_IR_H

#include "common.h"

#include <string.h>

// clang-format off
#define CHIBI_IR(X)                                                            \
    X(IR_LOAD, "load")                                                         \
    X(IR_LOAD_AT, "load-at")                                                   \
    X(IR_ADDR, "addr")                                                         \
    X(IR_DATA, "data")                                                         \
    X(IR_INDEX, "index")                                                       \
    X(IR_INDEX_LEN, "index-len")                                               \
    X(IR_FIELD, "field")                                                       \
    X(IR_SLICE, "slice")                                                       \
    X(IR_SLICE_FROM, "slice-from")                                             \
    X(IR_SECOND, "second")                                                     \
    X(IR_ADD, "add")                                                           \
    X(IR_SUB, "sub")                                                           \
    X(IR_MUL, "mul")                                                           \
    X(IR_DIV, "div")                                                           \
    X(IR_REM, "rem")                                                           \
    X(IR_ADD_WRAP, "add-wrap")                                                 \
    X(IR_SUB_WRAP, "sub-wrap")                                                 \
    X(IR_MUL_WRAP, "mul-wrap")                                                 \
    X(IR_SHL, "shl")                                                           \
    X(IR_SHR, "shr")                                                           \
    X(IR_AND, "and")                                                           \
    X(IR_OR, "or")                                                             \
    X(IR_XOR, "xor")                                                           \
    X(IR_NEG, "neg")                                                           \
    X(IR_NEG_WRAP, "neg-wrap")                                                 \
    X(IR_NOT, "not")                                                           \
    X(IR_BIT_NOT, "bit-not")                                                   \
    X(IR_TRAILING_ZEROS, "trailing-zeros")                                     \
    X(IR_LEADING_ZEROS, "leading-zeros")                                       \
    X(IR_COUNT_ONES, "count-ones")                                             \
    X(IR_EQ, "eq")                                                             \
    X(IR_NE, "ne")                                                             \
    X(IR_LT, "lt")                                                             \
    X(IR_LE, "le")                                                             \
    X(IR_GT, "gt")                                                             \
    X(IR_GE, "ge")                                                             \
    X(IR_ADD_OVERFLOWS, "add-overflows")                                       \
    X(IR_SUB_OVERFLOWS, "sub-overflows")                                       \
    X(IR_MUL_OVERFLOWS, "mul-overflows")                                       \
    X(IR_CONVERT, "convert")                                                   \
    X(IR_NARROW, "narrow")                                                     \
    X(IR_TRUNCATE, "truncate")                                                 \
    X(IR_BITCAST, "bitcast")                                                   \
    X(IR_CHECK_ALIGN, "check-align")                                           \
    X(IR_CHECK_NIL, "check-nil")                                               \
    X(IR_SPLAT, "splat")                                                       \
    X(IR_LOOKUP, "lookup")                                                     \
    X(IR_TOP_BITS, "top-bits")                                                 \
    X(IR_GLOBAL, "global")                                                     \
    X(IR_C_GLOBAL, "c-global")                                                 \
    X(IR_CALLBACK, "callback")                                                 \
    X(IR_CALL, "call")                                                         \
    X(IR_CALL_C, "call-c")                                                     \
    X(IR_STORE, "store")                                                       \
    X(IR_STORE_AT, "store-at")                                                 \
    X(IR_STORE_PAIR, "store-pair")                                             \
    X(IR_COPY, "copy")                                                         \
    X(IR_ZERO, "zero")                                                         \
    X(IR_PREFETCH, "prefetch")                                                 \
    X(IR_DROP, "drop")                                                         \
    X(IR_RET, "ret")                                                           \
    X(IR_BLOCK, "block")                                                       \
    X(IR_LOOP, "loop")                                                         \
    X(IR_IF, "if")                                                             \
    X(IR_ELSE, "else")                                                         \
    X(IR_END, "end")                                                           \
    X(IR_EXIT, "exit")                                                         \
    X(IR_REPEAT, "repeat")                                                     \
    X(IR_NOP, "nop")                                                           \
    X(IR_SWITCH, "switch")                                                     \
    X(IR_CASE, "case")                                                         \
    X(IR_ASSERT, "assert")                                                     \
    X(IR_ASSUME, "assume")
// clang-format on

#define CHIBI_IR_KIND(name, text) name,
typedef enum
{
    CHIBI_IR(CHIBI_IR_KIND) NIR_KINDS,
} IrKind;

enum
{
    IR_CONST = 1u << 31,
};

typedef enum
{
    TRAP_OVERFLOW = 1,
    TRAP_DIVIDE,
    TRAP_SHIFT,
    TRAP_RANGE,
    TRAP_UNREACHABLE,
    TRAP_BOUNDS,
    TRAP_ALIGN,
    TRAP_NIL,
    TRAP_ASSERT,
    NTRAPS,
} TrapKind;

enum
{
    WEIGHT_ADDRESSED = UINT32_MAX,
};

enum
{
    FIXED_DIVIDE = 1,
    FIXED_PRODUCT = 2,
    FIXED_SHIFT = 4,
};

enum
{
    NO_SLOT = UINT32_MAX,
    DATA_ROOT = UINT32_MAX - 1,
};

typedef struct
{
    u32 name;
    u32 type;
    u32 node;
    u32 weight;
} IrSlot;

typedef struct
{
    u64 bits;
    u32 type;
} IrConst;

typedef struct
{
    u32 end;
    u32 token;
} IrLine;

typedef struct
{
    u8 *kinds;
    u32 *types;
    u32 *as;
    u32 *bs;
    u32 count;
    u32 cap;
    u32 *extra;
    u32 nextra;
    u32 extra_cap;
    IrSlot *slots;
    u32 nslots;
    u32 slots_cap;
    IrConst *consts;
    u32 nconsts;
    u32 consts_cap;
    IrLine *lines;
    u32 nlines;
    u32 lines_cap;
} IrCode;

typedef struct
{
    u32 decl;
    u32 nparams;
    u32 first;
    u32 count;
    u32 first_extra;
    u32 nextra;
    u32 first_slot;
    u32 nslots;
    u32 first_const;
    u32 nconsts;
    u32 first_line;
    u32 nlines;
    u32 calls;
    u32 copies;
    u32 stack_args;
    u32 most_args;
    bool passes_aggregates;
    u32 fixed_ops;
} IrFunc;

typedef struct
{
    u32 *offsets;
    u32 count;
    u32 cap;
} IrRelocs;

typedef struct
{
    IrCode code;
    IrFunc *funcs;
    u32 nfuncs;
    u32 funcs_cap;
    u8 *data;
    u32 ndata;
    u32 data_cap;
    IrRelocs data_relocs;
    u8 *globals;
    u32 nglobals;
    u32 globals_cap;
    u32 globals_size;
    IrRelocs global_relocs;
    u32 *callbacks;
    u32 ncallbacks;
    u32 callbacks_cap;
    u32 nexports;
} Ir;

static inline void
ir_relocate(u8 *image, IrRelocs relocs, const u8 *data)
{
    for (u32 k = 0; k < relocs.count; k++) {
        u64 v;
        memcpy(&v, image + relocs.offsets[k], sizeof v);
        v += (u64)(uintptr_t)data;
        memcpy(image + relocs.offsets[k], &v, sizeof v);
    }
}

#endif
