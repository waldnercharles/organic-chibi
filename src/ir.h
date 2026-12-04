#ifndef CHIBI_IR_H
#define CHIBI_IR_H

#include "../build/kinds.h"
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
    u32 most_words;
    bool passes_memory;
    bool failed;
    bool indirect;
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
    u32 *objects;
    u32 nobjects;
    u32 objects_cap;
} Ir;

void ir_relocate(u8 *image, IrRelocs relocs, const u8 *data);

#endif
