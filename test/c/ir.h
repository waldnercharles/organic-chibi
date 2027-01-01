#ifndef CHIBI_IR_H
#define CHIBI_IR_H

#include "../../build/kinds.h"
#include "common.h"

#include <string.h>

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
    TRAP_ALLOCATOR,
    TRAP_MEMORY,
    TRAP_MARK,
    TRAP_UNSET,
    TRAP_TYPE,
    TRAP_FIELDS,
    TRAP_ELEM,
    TRAP_SIZE,
    TRAP_POINTER,
    TRAP_FIELD,
    TRAP_ITEM,
    TRAP_COUNT,
    TRAP_NUMBER,
    TRAP_SET_NUMBER,
    TRAP_ORDER,
    TRAP_END,
    TRAP_NEGATIVE_END,
    TRAP_LENGTHS,
    TRAP_EMPTY,
    TRAP_ROOM,
    TRAP_NEGATIVE,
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
    PART_NODE = 1u << 31,
};

enum
{
    NO_SLOT = UINT32_MAX,
    DATA_ROOT = UINT32_MAX - 1,
    CONTEXT_ROOT = UINT32_MAX - 2,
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
    u8 kind;
    u32 type;
    u32 a;
    u32 b;
} IrOp;

typedef struct
{
    struct
    {
        u8 *kind;
        u32 *type;
        u32 *a;
        u32 *b;
        int64_t len;
        int64_t cap;
        void *allocator;
    } ops;
    GROWABLE(u32) extra;
    GROWABLE(IrSlot) slots;
    GROWABLE(IrConst) consts;
    GROWABLE(IrLine) lines;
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
    u32 most_words;
    bool passes_memory;
    bool failed;
    bool indirect;
    u8 writes;
    u32 fixed_ops;
    u32 tails;
} IrFunc;

typedef struct
{
    IrCode code;
    GROWABLE(IrFunc) funcs;
    GROWABLE(u8) data;
    GROWABLE(u32) data_relocs;
    GROWABLE(u8) globals;
    u32 globals_size;
    GROWABLE(u32) global_relocs;
    GROWABLE(u32) callbacks;
    GROWABLE(u32) objects;
} Ir;

void ir_relocate(u8 *image, const u32 *relocs, u32 count, const u8 *data, const u8 *globals);

#endif
