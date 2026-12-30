#ifndef CHIBI_IR_REFERENCE_H
#define CHIBI_IR_REFERENCE_H

#include "../src/jit.h"

typedef struct
{
    const Checker *c;
    struct IrTypeFacts *types;
    struct IrValues **spare;
    u64 *strides;
    u32 *most_args;
    bool *has_vectors;
    u32 *ends;
    u32 *elses;
    u32 *opens;
    u32 *contexts;
    u32 *offsets;
    u32 *frames;
    u8 *data;
    u8 *globals;
    u64 steps;
} IrReference;

void ir_reference_init(IrReference *r, const Checker *c);
int ir_reference_run(IrReference *r, u32 decl, const u64 *args, u64 *result);
void ir_reference_free(IrReference *r);

#endif
