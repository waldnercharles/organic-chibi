#include "ir_reference.h"

#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum
{
    NONE = 0xFFFFFFFFu,
    STEP_LIMIT = 50000000,
    TRAP_HANG = 99,
};

static const u64 SLOT_FN = 0x7F4E000000000000;
static const u64 FUNCTION = 0x00007F4E00000000;

typedef struct
{
    bool fl;
    bool sign;
    u32 bits;
} Ty;

typedef struct IrTypeFacts
{
    Ty number;
    bool vector;
    bool int128;
    bool flagged;
    bool pair;
} TypeFacts;

typedef struct IrValues
{
    struct IrValues *next;
    u64 *vals;
    u64 *highs;
    u64 (*rest)[6];
    u64 *args;
    u64 (*wide_args)[2];
} Values;

static Ty
ty(const Checker *c, u32 type)
{
    u8 kind = c->types.kind[type];
    if (kind == TYPE_ENUM || kind == TYPE_PACKED) {
        return ty(c, (u32)c->types.arg1[type]);
    }
    if (check_is_flag_optional(c, type)) {
        return ty(c, c->types.arg0[type]);
    }
    if (kind == TYPE_ERROR_UNION) {
        return ty(c, check_error_union_first(c, type));
    }
    if (kind == TYPE_BOOL) {
        return (Ty){ false, false, 8 };
    }
    if (kind == TYPE_POINTER || kind == TYPE_MANY || kind == TYPE_SLICE || kind == TYPE_OPTIONAL ||
        kind == TYPE_FN) {
        return (Ty){ false, false, 64 };
    }
    return (Ty){ kind == TYPE_FLOAT,
                 kind == TYPE_INT && c->types.arg1[type],
                 c->types.arg0[type] };
}

static u32
bytes_of(Ty t)
{
    u32 n = (t.bits + 7) / 8;
    return n <= 1 ? 1 : n <= 2 ? 2 : n <= 4 ? 4 : n <= 8 ? 8 : 16;
}

static u64
canon(u64 v, Ty t)
{
    if (t.fl || t.bits == 64) {
        return v;
    }
    u64 mask = (1ull << t.bits) - 1;
    v &= mask;
    if (t.sign && (v >> (t.bits - 1)) & 1) {
        v |= ~mask;
    }
    return v;
}

static __int128
wide(u64 v, Ty t)
{
    return t.sign ? (__int128)(int64_t)v : (__int128)v;
}

static bool
fits(__int128 v, Ty t)
{
    if (t.sign) {
        __int128 hi = ((__int128)1 << (t.bits - 1)) - 1;
        return v >= -hi - 1 && v <= hi;
    }
    return v >= 0 && v <= (((__int128)1 << t.bits) - 1);
}

static unsigned __int128
extend(u64 v, Ty t)
{
    return t.sign ? (unsigned __int128)(__int128)(int64_t)v : (unsigned __int128)v;
}

static bool
fits_128(unsigned __int128 v, bool from_sign, Ty t)
{
    if (from_sign && (__int128)v < 0) {
        return t.sign && (t.bits == 128 || (__int128)v >= -((__int128)1 << (t.bits - 1)));
    }
    unsigned __int128 max = t.bits == 128 ? ~(unsigned __int128)0 >> t.sign
                                          : ((unsigned __int128)1 << (t.bits - t.sign)) - 1;
    return v <= max;
}

static bool
signed_mul_overflows_128(unsigned __int128 x, unsigned __int128 y)
{
    unsigned __int128 p00 = (unsigned __int128)(u64)x * (u64)y;
    unsigned __int128 p01 = (unsigned __int128)(u64)x * (u64)(y >> 64);
    unsigned __int128 p10 = (unsigned __int128)(u64)(x >> 64) * (u64)y;
    unsigned __int128 p11 = (unsigned __int128)(u64)(x >> 64) * (u64)(y >> 64);
    unsigned __int128 mid = (p00 >> 64) + (u64)p01 + (u64)p10;
    unsigned __int128 high = p11 + (p01 >> 64) + (p10 >> 64) + (mid >> 64);
    high -= (__int128)x < 0 ? y : 0;
    high -= (__int128)y < 0 ? x : 0;

    unsigned __int128 low = mid << 64 | (u64)p00;
    return high != ((__int128)low < 0 ? ~(unsigned __int128)0 : 0);
}

static bool
overflows_128(u8 op, unsigned __int128 p, unsigned __int128 q, bool sign, unsigned __int128 *r)
{
    if (sign && op == IR_MUL) {
        *r = p * q;
        return signed_mul_overflows_128(p, q);
    }
    if (sign) {
        __int128 s = 0;
        bool over = op == IR_ADD ? __builtin_add_overflow((__int128)p, (__int128)q, &s)
                                 : __builtin_sub_overflow((__int128)p, (__int128)q, &s);
        *r = (unsigned __int128)s;
        return over;
    }
    return op == IR_ADD   ? __builtin_add_overflow(p, q, r)
         : op == IR_SUB   ? __builtin_sub_overflow(p, q, r)
                          : __builtin_mul_overflow(p, q, r);
}

static bool
compare_128(u8 kind, unsigned __int128 p, unsigned __int128 q, bool sign)
{
    if (sign) {
        p ^= (unsigned __int128)1 << 127;
        q ^= (unsigned __int128)1 << 127;
    }
    switch (kind) {
        case IR_EQ: return p == q;
        case IR_NE: return p != q;
        case IR_LT: return p < q;
        case IR_LE: return p <= q;
        case IR_GT: return p > q;
        default: return p >= q;
    }
}

static double
as_double(u64 v, Ty t)
{
    if (t.bits == 32) {
        float f;
        u32 b = (u32)v;
        memcpy(&f, &b, sizeof f);
        return f;
    }
    double d;
    memcpy(&d, &v, sizeof d);
    return d;
}

static u64
from_double(double d, Ty t)
{
    if (t.bits == 32) {
        float f = (float)d;
        u32 b;
        memcpy(&b, &f, sizeof b);
        return b;
    }
    u64 b;
    memcpy(&b, &d, sizeof b);
    return b;
}

static u64
float_op(u8 kind, u64 a, u64 b, Ty t)
{
    if (t.bits == 32) {
        float x = (float)as_double(a, t), y = (float)as_double(b, t), r = 0;
        switch (kind) {
            case IR_ADD: r = x + y; break;
            case IR_SUB: r = x - y; break;
            case IR_MUL: r = x * y; break;
            case IR_DIV: r = x / y; break;
            default: assert(false && "not a float operation");
        }
        return from_double(r, t);
    }
    double x = as_double(a, t), y = as_double(b, t), r = 0;
    switch (kind) {
        case IR_ADD: r = x + y; break;
        case IR_SUB: r = x - y; break;
        case IR_MUL: r = x * y; break;
        case IR_DIV: r = x / y; break;
        default: assert(false && "not a float operation");
    }
    return from_double(r, t);
}

static bool
compare(u8 kind, u64 a, u64 b, Ty t)
{
    if (t.fl) {
        double x = as_double(a, t), y = as_double(b, t);
        switch (kind) {
            case IR_EQ: return x == y;
            case IR_NE: return x != y;
            case IR_LT: return x < y;
            case IR_LE: return x <= y;
            case IR_GT: return x > y;
            default: return x >= y;
        }
    }
    __int128 x = wide(a, t), y = wide(b, t);
    switch (kind) {
        case IR_EQ: return x == y;
        case IR_NE: return x != y;
        case IR_LT: return x < y;
        case IR_LE: return x <= y;
        case IR_GT: return x > y;
        default: return x >= y;
    }
}

static u64
least(u8 kind, u64 a, u64 b, Ty t)
{
    return (kind == IR_MIN ? compare(IR_LT, b, a, t) : compare(IR_LT, a, b, t)) ? b : a;
}

static u64
rounded(u8 kind, u64 a, Ty t)
{
    double x = as_double(a, t);
    switch (kind) {
        case IR_ABS: return a & (t.bits == 32 ? 0x7FFFFFFFull : ~0ull >> 1);
        case IR_SQRT: return from_double(sqrt(x), t);
        case IR_FLOOR: return from_double(floor(x), t);
        case IR_CEIL: return from_double(ceil(x), t);
        case IR_TRUNC: return from_double(trunc(x), t);
        default: return from_double(rint(x), t);
    }
}

static u64
c_math(Name name, u64 a, u64 b, Ty t)
{
    double x = as_double(a, t);
    double y = as_double(b, t);
    char text[8] = { 0 };
    u32 before = sizeof "C's " - 1;
    u32 len = name.len - before - 2;
    assert(len < sizeof text && memcmp(name.text, "C's ", before) == 0);
    memcpy(text, name.text + before, len);

#define C_MATH(NAME, NARROW, WIDE)                           \
    if (strcmp(text, NAME) == 0) {                           \
        return from_double(t.bits == 32 ? NARROW : WIDE, t); \
    }
    C_MATH("pow", powf((float)x, (float)y), pow(x, y))
    C_MATH("exp", expf((float)x), exp(x))
    C_MATH("exp2_", exp2f((float)x), exp2(x))
    C_MATH("log", logf((float)x), log(x))
    C_MATH("log2_", log2f((float)x), log2(x))
    C_MATH("sin", sinf((float)x), sin(x))
    C_MATH("cos", cosf((float)x), cos(x))
    C_MATH("tan", tanf((float)x), tan(x))
    C_MATH("asin", asinf((float)x), asin(x))
    C_MATH("acos", acosf((float)x), acos(x))
    C_MATH("atan", atanf((float)x), atan(x))
    C_MATH("atan2_", atan2f((float)x, (float)y), atan2(x, y))
#undef C_MATH
    assert(false && "unknown C function");
    return 0;
}

static bool
within(u64 x, const u32 *range, Ty t)
{
    u64 lo = range[0] | (u64)range[1] << 32;
    u64 hi = range[2] | (u64)range[3] << 32;
    return wide(x, t) >= wide(lo, t) && wide(x, t) <= wide(hi, t);
}

static bool
is_member(const u32 *runs, Ty t, u64 x)
{
    for (u32 k = 0; k < runs[0]; k += 4) {
        if (within(x, runs + 1 + k, t)) {
            return true;
        }
    }
    return false;
}

static bool
is_vector(const Checker *c, u32 type)
{
    return c->types.kind[type] == TYPE_VECTOR;
}

static bool
is_aggregate(const Checker *c, u32 type)
{
    return c->types.kind[type] == TYPE_STRUCT || c->types.kind[type] == TYPE_ARRAY;
}

static bool
is_pair(const Checker *c, u32 type)
{
    return c->types.kind[type] == TYPE_SLICE || check_is_flag_optional(c, type) ||
           check_is_error_pair(c, type);
}

static u64
replicate(u64 v, u32 bits)
{
    if (bits == 64) {
        return v;
    }
    u64 r = 0;
    for (u32 s = 0; s < 64; s += bits) {
        r |= (v & ((1ull << bits) - 1)) << s;
    }
    return r;
}

static u64
get_lane(const u64 *w, u32 k, Ty t)
{
    u32 bit = k * t.bits;
    return canon(w[bit / 64] >> (bit % 64), t);
}

static void
put_lane(u64 *w, u32 k, u32 bits, u64 v)
{
    u32 bit = k * bits;
    u64 mask = bits == 64 ? ~0ull : ((1ull << bits) - 1) << (bit % 64);
    w[bit / 64] = (w[bit / 64] & ~mask) | ((v << (bit % 64)) & mask);
}

static u64
float_lane(u8 kind, u64 a, u64 b, Ty t)
{
    switch (kind) {
        case IR_ADD:
        case IR_SUB:
        case IR_MUL:
        case IR_DIV: return float_op(kind, a, b, t);
        case IR_MIN:
        case IR_MAX: return least(kind, a, b, t);
        case IR_AND: return a & b;
        case IR_OR: return a | b;
        case IR_XOR: return a ^ b;
        case IR_NEG: return a ^ 1ull << (t.bits - 1);
        case IR_EQ:
        case IR_NE:
        case IR_LT:
        case IR_LE:
        case IR_GT:
        case IR_GE: return compare(kind, a, b, t) ? ~0ull : 0;
        default: return rounded(kind, a, t);
    }
}

static int
lanewise(const Checker *c, u8 kind, u32 type, const u64 *x, const u64 *y, u64 shift, u64 *r)
{
    Ty t = ty(c, c->types.arg0[type]);
    if ((kind == IR_SHL || kind == IR_SHR) && shift >= t.bits) {
        return TRAP_SHIFT;
    }
    for (u32 k = 0; k < c->types.arg1[type]; k++) {
        u64 a = get_lane(x, k, t);
        u64 b = get_lane(y, k, t);
        if (t.fl) {
            put_lane(r, k, t.bits, float_lane(kind, a, b, t));
            continue;
        }

        u64 v = 0;
        switch (kind) {
            case IR_ADD_WRAP: v = a + b; break;
            case IR_SUB_WRAP: v = a - b; break;
            case IR_MUL_WRAP: v = a * b; break;
            case IR_AND: v = a & b; break;
            case IR_OR: v = a | b; break;
            case IR_XOR: v = a ^ b; break;
            case IR_SHL: v = a << shift; break;
            case IR_SHR: v = t.sign ? (u64)((int64_t)a >> shift) : a >> shift; break;
            case IR_NEG_WRAP: v = 0 - a; break;
            case IR_BIT_NOT: v = ~a; break;
            case IR_EQ:
            case IR_NE:
            case IR_LT:
            case IR_LE:
            case IR_GT:
            case IR_GE: v = compare(kind, a, b, t) ? ~0ull : 0; break;
            default: assert(false && "not a lane-wise operation");
        }
        put_lane(r, k, t.bits, v);
    }
    return 0;
}

static u32
value_type(const Checker *c, u32 g)
{
    u8 kind = c->ir.code.ops.kind[g];
    u32 type = c->ir.code.ops.type[g];
    if (kind == IR_TOP_BITS) {
        return check_top_bits_type(c, type);
    }
    return kind >= IR_EQ && kind <= IR_MUL_OVERFLOWS ? TYPE_ID_BOOL : type;
}

static u64
slot_bytes(const Checker *c, u32 type)
{
    u8 kind = c->types.kind[type];
    bool wide = kind == TYPE_ARRAY || kind == TYPE_STRUCT || kind == TYPE_VECTOR || check_is_int128(type);
    return wide ? check_type_size(c, type) : 8;
}

static u64
stride(const Checker *c, u32 g)
{
    u32 type = c->ir.code.ops.type[g];
    switch (c->ir.code.ops.kind[g]) {
        case IR_INDEX:
        case IR_INDEX_LEN:
        case IR_SLICE:
        case IR_SLICE_FROM: return check_type_size(c, c->types.arg0[type]);
        case IR_FIELD: return check_field_offset(c, c->ir.code.ops.b[g]);
        default: return 0;
    }
}

static void
place_image(IrReference *r, u8 *image, const u32 *relocs, u32 count)
{
    ir_relocate(image, relocs, count, r->data, r->globals);
    for (u32 k = 0; k < count; k++) {
        u64 word;
        memcpy(&word, image + relocs[k], sizeof word);
        if (word >> 48 == SLOT_FN >> 48) {
            word = FUNCTION | (u32)word;
            memcpy(image + relocs[k], &word, sizeof word);
        }
    }
}

void
ir_reference_init(IrReference *r, const Checker *c)
{
    const Ir *ir = &c->ir;
    *r = (IrReference){ .c = c };
    r->types = malloc(c->types.len * sizeof *r->types);
    for (u32 type = 0; type < c->types.len; type++) {
        r->types[type] = (TypeFacts){
            .number = ty(c, type),
            .vector = is_vector(c, type),
            .int128 = check_is_int128(type),
            .flagged = check_is_flag_optional(c, type),
            .pair = is_pair(c, type),
        };
    }

    r->spare = calloc(ir->funcs.len + 1, sizeof *r->spare);
    r->most_args = calloc(ir->funcs.len + 1, sizeof *r->most_args);
    r->has_vectors = calloc(ir->funcs.len + 1, sizeof *r->has_vectors);
    r->strides = malloc((ir->code.ops.len + 1) * sizeof *r->strides);
    r->ends = malloc((ir->code.ops.len + 1) * sizeof *r->ends);
    r->elses = malloc((ir->code.ops.len + 1) * sizeof *r->elses);
    r->opens = malloc((ir->code.ops.len + 1) * sizeof *r->opens);
    r->contexts = malloc((ir->code.ops.len + 1) * sizeof *r->contexts);
    u32 *stack = malloc((ir->code.ops.len + 1) * sizeof *stack);
    u32 *last = malloc((ir->code.ops.len + 1) * sizeof *last);
    for (u32 f = 0; f < ir->funcs.len; f++) {
        const IrFunc *fn = &ir->funcs.ptr[f];
        u32 depth = 0;
        u32 context = 0;
        for (u32 g = fn->first; g < fn->first + fn->count; g++) {
            r->ends[g] = NONE;
            r->elses[g] = NONE;
            r->strides[g] = stride(c, g);
            u8 kind = ir->code.ops.kind[g];
            r->has_vectors[f] |= is_vector(c, ir->code.ops.type[g]);
            if (kind == IR_CALL || kind == IR_CALL_VALUE) {
                u32 nargs = ir->code.extra.ptr[fn->first_extra + ir->code.ops.b[g]];
                r->most_args[f] = nargs > r->most_args[f] ? nargs : r->most_args[f];
            }
            context = kind == IR_SET_CONTEXT ? ir->code.ops.a[g] : context;
            r->contexts[g] = context;
            if (kind == IR_BLOCK || kind == IR_LOOP || kind == IR_IF ||
                kind == IR_SWITCH) {
                last[depth] = g;
                stack[depth++] = g;
            } else if (kind == IR_ELSE || kind == IR_CASE) {
                r->elses[last[depth - 1]] = g;
                last[depth - 1] = g;
            } else if (kind == IR_END) {
                u32 open = stack[--depth];
                r->ends[open] = g;
                r->opens[g] = open;
                for (u32 m = r->elses[open]; m != NONE; m = r->elses[m]) {
                    r->ends[m] = g;
                }
            }
        }
        assert(depth == 0);
    }
    free(stack);
    free(last);

    r->offsets = malloc((ir->code.slots.len + 1) * sizeof *r->offsets);
    r->frames = malloc((ir->funcs.len + 1) * sizeof *r->frames);
    for (u32 f = 0; f < ir->funcs.len; f++) {
        const IrFunc *fn = &ir->funcs.ptr[f];
        u64 size = 0;
        for (u32 s = 0; s < fn->nslots; s++) {
            u32 type = ir->code.slots.ptr[fn->first_slot + s].type;
            u64 bytes = slot_bytes(c, type);
            assert(bytes < (1u << 24) && size < (1u << 24));
            r->offsets[fn->first_slot + s] = (u32)size;
            size += (bytes + 7) & ~(u64)7;
        }
        r->frames[f] = (u32)size;
    }

    r->data = malloc(ir->data.len + 1);
    r->globals = calloc(ir->globals_size + 1, 1);
    if (ir->data.len) {
        memcpy(r->data, ir->data.ptr, ir->data.len);
        place_image(r, r->data, ir->data_relocs.ptr, (u32)ir->data_relocs.len);
    }
    if (ir->globals.len) {
        memcpy(r->globals, ir->globals.ptr, ir->globals.len);
        place_image(r, r->globals, ir->global_relocs.ptr, (u32)ir->global_relocs.len);
    }
}

void
ir_reference_free(IrReference *r)
{
    for (u32 f = 0; f < r->c->ir.funcs.len; f++) {
        while (r->spare[f]) {
            Values *v = r->spare[f];
            r->spare[f] = v->next;
            free(v->vals);
            free(v->highs);
            free(v->rest);
            free(v->args);
            free(v->wide_args);
            free(v);
        }
    }
    free(r->types);
    free(r->spare);
    free(r->most_args);
    free(r->has_vectors);
    free(r->strides);
    free(r->ends);
    free(r->elses);
    free(r->opens);
    free(r->contexts);
    free(r->offsets);
    free(r->frames);
    free(r->data);
    free(r->globals);
}

static Values *
take_values(IrReference *r, u32 f)
{
    u32 count = r->c->ir.funcs.ptr[f].count + 1;
    Values *v = r->spare[f];
    if (v) {
        r->spare[f] = v->next;
    } else {
        v = malloc(sizeof *v);
        v->vals = malloc(count * sizeof *v->vals);
        v->highs = malloc(count * sizeof *v->highs);
        v->rest = r->has_vectors[f] ? malloc(count * sizeof *v->rest) : NULL;
        v->args = malloc((r->most_args[f] + 1) * sizeof *v->args);
        v->wide_args = malloc((r->most_args[f] + 1) * sizeof *v->wide_args);
    }

    memset(v->vals, 0, count * sizeof *v->vals);
    memset(v->highs, 0, count * sizeof *v->highs);
    if (v->rest) {
        memset(v->rest, 0, count * sizeof *v->rest);
    }
    return v;
}

static u64
read_number(const u8 *p, u32 bytes)
{
    u64 v = 0;
    switch (bytes) {
        case 1: memcpy(&v, p, 1); break;
        case 2: memcpy(&v, p, 2); break;
        case 4: memcpy(&v, p, 4); break;
        default: memcpy(&v, p, 8);
    }
    return v;
}

static void
write_number(u8 *p, u64 v, u32 bytes)
{
    switch (bytes) {
        case 1: memcpy(p, &v, 1); break;
        case 2: memcpy(p, &v, 2); break;
        case 4: memcpy(p, &v, 4); break;
        default: memcpy(p, &v, 8);
    }
}

static int
run(IrReference *r, u32 f, const u8 *context, const u64 *args, u64 *result)
{
    const Checker *c = r->c;
    const IrCode *ir = &c->ir.code;
    const IrFunc *fn = &c->ir.funcs.ptr[f];
    const TypeFacts *types = r->types;
    const u8 *kinds = ir->ops.kind + fn->first;
    const u32 *op_types = ir->ops.type + fn->first;
    const u32 *as = ir->ops.a + fn->first;
    const u32 *bs = ir->ops.b + fn->first;
    const IrConst *consts = ir->consts.ptr + fn->first_const;
    Values *values = take_values(r, f);
    u64 *vals = values->vals;
    u64 *highs = values->highs;
    u64(*rest)[6] = values->rest;
    u8 *frame = calloc(r->frames[f] + 8, 1);
    const u32 *offsets = r->offsets + fn->first_slot;
    for (u32 p = 0; p < fn->nparams; p++) {
        u32 type = ir->slots.ptr[fn->first_slot + p].type;
        if (is_aggregate(c, type) || check_is_int128(type)) {
            memcpy(frame + offsets[p], (const void *)(uintptr_t)args[p], check_type_size(c, type));
        } else {
            memcpy(frame + offsets[p], &args[p], sizeof *args);
        }
    }

#define OPERAND(x)                                                             \
    (((x) & IR_CONST) ? consts[(x) & ~IR_CONST].bits : vals[(x)])
#define OPERAND_TYPE(x)                                                        \
    (((x) & IR_CONST) ? consts[(x) & ~IR_CONST].type : value_type(c, fn->first + (x)))
#define WIDE(x, w)                                                             \
    do {                                                                       \
        if ((x) & IR_CONST) {                                                  \
            const IrConst *k_ = &ir->consts.ptr[fn->first_const + ((x) & ~IR_CONST)]; \
            if (types[k_->type].int128) {                                      \
                (w)[0] = k_[0].bits;                                           \
                (w)[1] = k_[1].bits;                                           \
            } else {                                                           \
                u32 bits_ = ty(c, c->types.arg0[k_->type]).bits;               \
                (w)[0] = (w)[1] = replicate(k_->bits, bits_);                  \
            }                                                                  \
        } else {                                                               \
            (w)[0] = vals[(x)];                                                \
            (w)[1] = highs[(x)];                                               \
        }                                                                      \
    } while (0)
#define LANES(x, w)                                                            \
    do {                                                                       \
        if ((x) & IR_CONST) {                                                  \
            const IrConst *k_ = &ir->consts.ptr[fn->first_const + ((x) & ~IR_CONST)]; \
            u32 bits_ = ty(c, c->types.arg0[k_->type]).bits;                   \
            for (u32 j_ = 0; j_ < 8; j_++) {                                   \
                (w)[j_] = replicate(k_->bits, bits_);                          \
            }                                                                  \
        } else {                                                               \
            (w)[0] = vals[(x)];                                                \
            (w)[1] = highs[(x)];                                               \
            memcpy((w) + 2, rest[(x)], sizeof rest[(x)]);                      \
        }                                                                      \
    } while (0)
#define PART(x, w)                                                             \
    do {                                                                       \
        if (is_vector(c, OPERAND_TYPE(x))) {                                   \
            LANES(x, w);                                                       \
        } else {                                                               \
            (w)[0] = OPERAND(x);                                               \
        }                                                                      \
    } while (0)
#define SET_LANES(i, w)                                                        \
    do {                                                                       \
        vals[(i)] = (w)[0];                                                    \
        highs[(i)] = (w)[1];                                                   \
        memcpy(rest[(i)], (w) + 2, sizeof rest[(i)]);                          \
    } while (0)
#define HIGH(x)                                                                \
    (((x) & IR_CONST) ? ir->consts.ptr[fn->first_const + ((x) & ~IR_CONST) + 1].bits \
                      : highs[(x)])
#define WIDE128(x) ((unsigned __int128)HIGH(x) << 64 | OPERAND(x))

    int trap = TRAP_UNREACHABLE;
    u64 second = 0;
    for (u32 i = 0; i < fn->count;) {
        if (++r->steps > STEP_LIMIT) {
            trap = TRAP_HANG;
            break;
        }
        u32 g = fn->first + i;
        u8 kind = kinds[i];
        u32 type = op_types[i];
        u32 a = as[i];
        u32 b = bs[i];
        Ty t = types[type].number;
        u64 x = 0, y = 0;
        if (types[type].vector) {
            u64 w[8] = { 0 }, z[8] = { 0 }, out[8] = { 0 };
            u64 size = check_type_size(c, type);
            int fail = 0;
            switch (kind) {
                case IR_LOAD: memcpy(out, frame + offsets[a], size); break;
                case IR_STORE:
                    LANES(b, w);
                    memcpy(frame + offsets[a], w, size);
                    break;
                case IR_LOAD_AT: memcpy(out, (const void *)(uintptr_t)OPERAND(a), size); break;
                case IR_SPLAT:
                    for (u32 j = 0; j < 8; j++) {
                        out[j] = replicate(OPERAND(a), ty(c, c->types.arg0[type]).bits);
                    }
                    break;
                case IR_SHL:
                case IR_SHR: {
                    LANES(a, w);
                    u64 n = check_is_int128(OPERAND_TYPE(b)) && HIGH(b) != 0 ? ~0ull : OPERAND(b);
                    fail = lanewise(c, kind, type, w, w, n, out);
                    break;
                }
                case IR_PACK: {
                    u64 first = check_type_size(c, OPERAND_TYPE(a));
                    PART(a, w);
                    PART(b, z);
                    memcpy(out, w, first);
                    memcpy((u8 *)out + first, z, size - first);
                    break;
                }
                case IR_SHUFFLE: {
                    LANES(a, w);
                    Ty lane = ty(c, c->types.arg0[type]);
                    for (u32 k = 0; k < c->types.arg1[type]; k++) {
                        put_lane(out, k, lane.bits, get_lane(w, b >> 2 * k & 3, lane));
                    }
                    break;
                }
                case IR_NEG_WRAP:
                case IR_BIT_NOT:
                case IR_NEG:
                case IR_ABS:
                case IR_SQRT:
                case IR_FLOOR:
                case IR_CEIL:
                case IR_TRUNC:
                case IR_ROUND:
                    LANES(a, w);
                    fail = lanewise(c, kind, type, w, w, 0, out);
                    break;
                case IR_IF:
                    if (!OPERAND(a)) {
                        u32 to = r->elses[g] != NONE ? r->elses[g] : r->ends[g];
                        i = to - fn->first + 1;
                        continue;
                    }
                    break;
                case IR_ELSE:
                    LANES(a, w);
                    SET_LANES(r->ends[g] - fn->first, w);
                    i = r->ends[g] - fn->first + 1;
                    continue;
                case IR_END: LANES(a, out); break;
                case IR_EXIT:
                    LANES(b, w);
                    SET_LANES(r->ends[fn->first + a] - fn->first, w);
                    i = r->ends[fn->first + a] - fn->first + 1;
                    continue;
                case IR_ADD:
                case IR_SUB:
                case IR_MUL:
                case IR_DIV:
                case IR_MIN:
                case IR_MAX:
                case IR_ADD_WRAP:
                case IR_SUB_WRAP:
                case IR_MUL_WRAP:
                case IR_AND:
                case IR_OR:
                case IR_XOR:
                case IR_EQ:
                case IR_NE:
                case IR_LT:
                case IR_LE:
                case IR_GT:
                case IR_GE:
                    LANES(a, w);
                    LANES(b, z);
                    fail = lanewise(c, kind, type, w, z, 0, out);
                    break;
                case IR_LOOKUP: {
                    LANES(a, w);
                    LANES(b, z);
                    Ty byte = ty(c, TYPE_ID_U8);
                    for (u32 k = 0; k < c->types.arg1[type]; k++) {
                        u64 index = get_lane(z, k, byte);
                        put_lane(out, k, 8, index < 16 ? get_lane(w, (u32)index, byte) : 0);
                    }
                    break;
                }
                case IR_STORE_AT:
                    LANES(b, w);
                    memcpy((void *)(uintptr_t)OPERAND(a), w, size);
                    break;
                case IR_BITCAST:
                    if (check_is_int128(OPERAND_TYPE(a))) {
                        WIDE(a, out);
                    } else {
                        LANES(a, out);
                    }
                    break;
                case IR_TOP_BITS: {
                    LANES(a, w);
                    u32 bits = ty(c, c->types.arg0[type]).bits;
                    for (u32 k = 0; k < c->types.arg1[type]; k++) {
                        u32 top = k * bits + bits - 1;
                        out[0] |= (w[top / 64] >> (top % 64) & 1) << k;
                    }
                    out[1] = 0;
                    break;
                }
                default: assert(false && "unknown vector instruction");
            }
            if (fail) {
                trap = fail;
                break;
            }
            SET_LANES(i, out);
            i++;
            continue;
        }
        if (types[type].int128 && kind != IR_CALL && kind != IR_CALL_VALUE && kind < IR_BLOCK) {
            unsigned __int128 out = 0, p = 0, q = 0;
            if (kind >= IR_ADD && kind <= IR_MUL_OVERFLOWS) {
                p = WIDE128(a);
                if ((kind < IR_NEG || kind > IR_ROUND) && kind != IR_SHL && kind != IR_SHR) {
                    q = WIDE128(b);
                }
            }
            int fail = 0;
            switch (kind) {
                case IR_LOAD: memcpy(&out, frame + offsets[a], sizeof out); break;
                case IR_STORE: {
                    unsigned __int128 w = WIDE128(b);
                    memcpy(frame + offsets[a], &w, sizeof w);
                    break;
                }
                case IR_LOAD_AT: memcpy(&out, (const void *)(uintptr_t)OPERAND(a), sizeof out); break;
                case IR_STORE_AT: {
                    unsigned __int128 w = WIDE128(b);
                    memcpy((void *)(uintptr_t)OPERAND(a), &w, sizeof w);
                    break;
                }
                case IR_ADD:
                case IR_SUB:
                case IR_MUL:
                    if (overflows_128(kind, p, q, t.sign, &out)) {
                        fail = TRAP_OVERFLOW;
                    }
                    break;
                case IR_ADD_WRAP: out = p + q; break;
                case IR_SUB_WRAP: out = p - q; break;
                case IR_MUL_WRAP: out = p * q; break;
                case IR_DIV:
                case IR_REM:
                    if (q == 0) {
                        fail = TRAP_DIVIDE;
                    } else if (!t.sign) {
                        out = kind == IR_DIV ? p / q : p % q;
                    } else if ((__int128)q == -1) {
                        if (kind == IR_DIV && p == (unsigned __int128)1 << 127) {
                            fail = TRAP_OVERFLOW;
                        }
                        out = kind == IR_DIV ? 0 - p : 0;
                    } else {
                        __int128 w = kind == IR_DIV ? (__int128)p / (__int128)q : (__int128)p % (__int128)q;
                        out = (unsigned __int128)w;
                    }
                    break;
                case IR_SHL:
                case IR_SHR: {
                    Ty count = types[OPERAND_TYPE(b)].number;
                    unsigned __int128 n = count.bits > 64 ? WIDE128(b) : (unsigned __int128)OPERAND(b);
                    if (n >= 128) {
                        fail = TRAP_SHIFT;
                        break;
                    }
                    out = kind == IR_SHL ? p << n
                        : t.sign         ? (unsigned __int128)((__int128)p >> n)
                                         : p >> n;
                    break;
                }
                case IR_AND: out = p & q; break;
                case IR_OR: out = p | q; break;
                case IR_XOR: out = p ^ q; break;
                case IR_NEG:
                    if (t.sign ? p == (unsigned __int128)1 << 127 : p != 0) {
                        fail = TRAP_OVERFLOW;
                    }
                    out = 0 - p;
                    break;
                case IR_NEG_WRAP: out = 0 - p; break;
                case IR_BIT_NOT: out = ~p; break;
                case IR_EQ:
                case IR_NE:
                case IR_LT:
                case IR_LE:
                case IR_GT:
                case IR_GE: out = compare_128(kind, p, q, t.sign); break;
                case IR_ADD_OVERFLOWS:
                case IR_SUB_OVERFLOWS:
                case IR_MUL_OVERFLOWS: {
                    unsigned __int128 r = 0;
                    out = overflows_128((u8)(IR_ADD + kind - IR_ADD_OVERFLOWS), p, q, t.sign, &r);
                    break;
                }
                case IR_CONVERT:
                case IR_NARROW:
                case IR_TRUNCATE: {
                    Ty from = types[OPERAND_TYPE(a)].number;
                    if (from.fl) {
                        double d = trunc(as_double(OPERAND(a), from));
                        double lo = t.sign ? -ldexp(1, 127) : 0;
                        double hi = ldexp(1, t.sign ? 127 : 128);
                        if (!(d >= lo && d < hi)) {
                            fail = TRAP_RANGE;
                        } else {
                            out = t.sign ? (unsigned __int128)(__int128)d : (unsigned __int128)d;
                        }
                        break;
                    }
                    out = from.bits > 64 ? WIDE128(a) : extend(OPERAND(a), from);
                    if (kind == IR_NARROW && !fits_128(out, from.sign, t)) {
                        fail = c->types.kind[type] == TYPE_ENUM ? TRAP_RANGE : (int)b;
                    }
                    break;
                }
                case IR_BITCAST: {
                    u64 w[2];
                    WIDE(a, w);
                    out = (unsigned __int128)w[1] << 64 | w[0];
                    break;
                }
                case IR_RET:
                    result[0] = OPERAND(a);
                    result[1] = HIGH(a);
                    trap = 0;
                    goto done;
                default: assert(false && "unknown 128-bit instruction");
            }
            if (fail) {
                trap = fail;
                break;
            }
            vals[i] = (u64)out;
            highs[i] = (u64)(out >> 64);
            i++;
            continue;
        }
        if (kind >= IR_ADD && kind <= IR_MUL_OVERFLOWS) {
            x = OPERAND(a);
            if (kind < IR_NEG || kind > IR_ROUND) {
                y = OPERAND(b);
            }
        }
        int fail = 0;
        u64 v = 0;
        switch (kind) {
            case IR_LOAD: {
                u64 raw;
                memcpy(&raw, frame + offsets[a], sizeof raw);
                v = canon(raw, t);
                break;
            }
            case IR_STORE: {
                u64 raw = OPERAND(b);
                memcpy(frame + offsets[a], &raw, sizeof raw);
                break;
            }
            case IR_LOAD_LANE:
                v = canon(read_number(frame + offsets[a >> 2] + (a & 3) * bytes_of(t), bytes_of(t)), t);
                break;
            case IR_STORE_LANE:
                write_number(frame + offsets[a >> 2] + (a & 3) * bytes_of(t), OPERAND(b), bytes_of(t));
                break;
            case IR_SET_PAIR: {
                const u32 *x = ir->extra.ptr + fn->first_extra + b;
                u64 words[2] = { OPERAND(x[0]), OPERAND(x[1]) };
                memcpy(frame + offsets[a], &words[0], sizeof *words);
                memcpy(frame + offsets[a + 1], &words[1], sizeof *words);
                break;
            }
            case IR_MOVE: {
                const u32 *x = ir->extra.ptr + fn->first_extra + b;
                for (u32 k = 0; k < x[0]; k++) {
                    u32 held = ir->slots.ptr[fn->first_slot + x[1 + 2 * k]].type;
                    memcpy(frame + offsets[x[1 + 2 * k]], frame + offsets[x[2 + 2 * k]], slot_bytes(c, held));
                }
                break;
            }
            case IR_HOME:
            case IR_TAKE:
            case IR_PUT: {
                const u32 *x = ir->extra.ptr + fn->first_extra + b;
                bool zeros = kind == IR_TAKE && a == IR_CONST;
                bool unset = kind == IR_TAKE && a == (IR_CONST | 1);
                u8 *p = kind == IR_HOME ? frame + offsets[a] : zeros || unset ? NULL : (u8 *)(uintptr_t)OPERAND(a);
                for (u32 k = 0; k < x[0]; k++) {
                    u32 held = ir->slots.ptr[fn->first_slot + x[1 + 2 * k]].type;
                    u64 size = check_type_size(c, held) / (types[held].pair ? 2 : 1);
                    u8 *part = frame + offsets[x[1 + 2 * k]];
                    if (zeros || unset) {
                        memset(part, unset ? 0x7E : 0, size);
                    } else if (kind == IR_TAKE) {
                        memcpy(part, p + x[2 + 2 * k], size);
                    } else {
                        memcpy(p + x[2 + 2 * k], part, size);
                    }
                }
                v = (u64)(uintptr_t)p;
                break;
            }
            case IR_ADDR: v = (u64)(uintptr_t)(frame + offsets[a]); break;
            case IR_DATA: v = (u64)(uintptr_t)(r->data + a); break;
            case IR_CONTEXT: v = (u64)(uintptr_t)context; break;
            case IR_RESULT: v = result[1]; break;
            case IR_GLOBAL: v = (u64)(uintptr_t)(r->globals + a); break;
            case IR_INDEX: {
                u32 base = OPERAND_TYPE(a);
                __int128 k = wide(OPERAND(b), types[OPERAND_TYPE(b)].number);
                bool checked = !(b & IR_CONST) && c->types.kind[base] == TYPE_POINTER;
                if (checked &&
                    (k < 0 || k >= (__int128)c->types.arg1[c->types.arg0[base]])) {
                    fail = TRAP_BOUNDS;
                    break;
                }
                v = OPERAND(a) + (u64)k * r->strides[g];
                break;
            }
            case IR_INDEX_LEN: {
                const u32 *x = ir->extra.ptr + fn->first_extra + b;
                __int128 n = (int64_t)OPERAND(x[0]);
                __int128 k = wide(OPERAND(x[1]), types[OPERAND_TYPE(x[1])].number);
                if (k < 0 || k >= n) {
                    fail = TRAP_BOUNDS;
                    break;
                }
                v = OPERAND(a) + (u64)k * r->strides[g];
                break;
            }
            case IR_SLICE:
            case IR_SLICE_FROM: {
                const u32 *x = ir->extra.ptr + fn->first_extra + b;
                __int128 n = (int64_t)OPERAND(x[0]);
                __int128 lo = wide(OPERAND(x[1]), types[OPERAND_TYPE(x[1])].number);
                __int128 hi = kind == IR_SLICE
                                ? wide(OPERAND(x[2]), types[OPERAND_TYPE(x[2])].number)
                                : n;
                if (lo < 0 || lo > hi || hi > n) {
                    bool ends = hi >= 0 && hi <= n;
                    int past = n == INT64_MAX ? TRAP_NEGATIVE_END : TRAP_END;
                    fail = kind == IR_SLICE_FROM ? TRAP_BOUNDS : ends ? TRAP_ORDER : past;
                    break;
                }
                v = OPERAND(a) + (u64)lo * r->strides[g];
                second = (u64)(hi - lo);
                break;
            }
            case IR_FIELD: v = OPERAND(a) + r->strides[g]; break;
            case IR_SECOND: v = second; break;
            case IR_COPY:
                memmove(
                    (void *)(uintptr_t)OPERAND(a),
                    (const void *)(uintptr_t)OPERAND(b),
                    check_type_size(c, type)
                );
                break;
            case IR_UNSET:
            case IR_ZERO:
                memset((void *)(uintptr_t)OPERAND(a), kind == IR_UNSET ? 0x7E : 0, check_type_size(c, type));
                break;
            case IR_LOAD_AT: {
                if (is_aggregate(c, type)) {
                    v = OPERAND(a);
                    break;
                }
                const u8 *p = (const u8 *)(uintptr_t)OPERAND(a);
                v = canon(read_number(p, bytes_of(t)), t);
                if (c->types.kind[type] == TYPE_SLICE) {
                    memcpy(&second, p + 8, sizeof second);
                } else if (types[type].flagged) {
                    second = p[bytes_of(t)];
                }
                break;
            }
            case IR_STORE_AT:
                write_number((u8 *)(uintptr_t)OPERAND(a), OPERAND(b), bytes_of(t));
                break;
            case IR_STORE_PAIR: {
                const u32 *x = ir->extra.ptr + fn->first_extra + b;
                u64 words[2] = { OPERAND(x[0]), OPERAND(x[1]) };
                u8 *p = (u8 *)(uintptr_t)OPERAND(a);
                if (types[type].flagged) {
                    memcpy(p, words, bytes_of(t));
                    p[bytes_of(t)] = (u8)words[1];
                    break;
                }
                memcpy(p, words, sizeof words);
                break;
            }
            case IR_ADD:
            case IR_SUB:
            case IR_MUL: {
                if (t.fl) {
                    v = float_op(kind, x, y, t);
                    break;
                }
                __int128 w = 0;
                if (kind == IR_MUL && !t.sign) {
                    unsigned __int128 p = (unsigned __int128)x * y;
                    if (p >> t.bits) {
                        fail = TRAP_OVERFLOW;
                    }
                    v = (u64)p;
                    break;
                }
                if (kind == IR_MUL) {
                    int64_t p;
                    bool over = __builtin_mul_overflow((int64_t)x, (int64_t)y, &p);
                    w = over ? (__int128)1 << 64 : (__int128)p;
                } else {
                    w = kind == IR_ADD ? wide(x, t) + wide(y, t)
                                       : wide(x, t) - wide(y, t);
                }
                if (!fits(w, t)) {
                    fail = TRAP_OVERFLOW;
                }
                v = (u64)w;
                break;
            }
            case IR_SUM: {
                u64 w[8] = { 0 };
                LANES(a, w);
                v = get_lane(w, 0, t);
                for (u32 k = 1; k < b; k++) {
                    v = float_op(IR_ADD, v, get_lane(w, k, t), t);
                }
                break;
            }
            case IR_ADD_WRAP: v = canon(x + y, t); break;
            case IR_SUB_WRAP: v = canon(x - y, t); break;
            case IR_MUL_WRAP: v = canon(x * y, t); break;
            case IR_DIV:
            case IR_REM: {
                if (t.fl) {
                    v = float_op(kind, x, y, t);
                    break;
                }
                if (y == 0) {
                    fail = TRAP_DIVIDE;
                    break;
                }
                __int128 p = wide(x, t), q = wide(y, t);
                __int128 w = kind == IR_DIV ? p / q : p % q;
                if (!fits(w, t)) {
                    fail = TRAP_OVERFLOW;
                }
                v = canon((u64)w, t);
                break;
            }
            case IR_SHL:
            case IR_SHR:
                if (y >= t.bits || (types[OPERAND_TYPE(b)].int128 && HIGH(b) != 0)) {
                    fail = TRAP_SHIFT;
                    break;
                }
                v = kind == IR_SHL ? canon(x << y, t)
                  : t.sign         ? (u64)((int64_t)x >> y)
                                   : x >> y;
                break;
            case IR_AND: v = x & y; break;
            case IR_OR: v = x | y; break;
            case IR_XOR: v = canon(x ^ y, t); break;
            case IR_MIN:
            case IR_MAX: v = least(kind, x, y, t); break;
            case IR_NEG:
                if (t.fl) {
                    v = x ^ (t.bits == 32 ? 0x80000000ull : 0x8000000000000000ull);
                } else if (!fits(-wide(x, t), t)) {
                    fail = TRAP_OVERFLOW;
                } else {
                    v = canon(0 - x, t);
                }
                break;
            case IR_NEG_WRAP: v = canon(0 - x, t); break;
            case IR_NOT: v = !x; break;
            case IR_BIT_NOT: v = canon(~x, t); break;
            case IR_ABS:
            case IR_SQRT:
            case IR_FLOOR:
            case IR_CEIL:
            case IR_TRUNC:
            case IR_ROUND: v = rounded(kind, x, t); break;
            case IR_TRAILING_ZEROS:
            case IR_LEADING_ZEROS:
            case IR_COUNT_ONES: {
                u32 bits = types[OPERAND_TYPE(a)].number.bits;
                if (bits > 64) {
                    u64 h = HIGH(a);
                    v = kind == IR_COUNT_ONES     ? (u64)(__builtin_popcountll(x) + __builtin_popcountll(h))
                      : (x | h) == 0              ? 128
                      : kind == IR_TRAILING_ZEROS ? (x ? (u64)__builtin_ctzll(x) : 64 + (u64)__builtin_ctzll(h))
                      : h                         ? (u64)__builtin_clzll(h)
                                                  : 64 + (u64)__builtin_clzll(x);
                    break;
                }
                u64 s = x & ~0ull >> (64 - bits);
                v = kind == IR_COUNT_ONES     ? (u64)__builtin_popcountll(s)
                  : s == 0                    ? bits
                  : kind == IR_TRAILING_ZEROS ? (u64)__builtin_ctzll(s)
                                              : (u64)__builtin_clzll(s) - (64 - bits);
                break;
            }
            case IR_EQ:
            case IR_NE:
            case IR_LT:
            case IR_LE:
            case IR_GT:
            case IR_GE: v = compare(kind, x, y, t); break;
            case IR_ADD_OVERFLOWS:
            case IR_SUB_OVERFLOWS:
            case IR_MUL_OVERFLOWS: {
                __int128 p = wide(x, t), q = wide(y, t);
                unsigned __int128 exact =
                    kind == IR_ADD_OVERFLOWS   ? (unsigned __int128)(p + q)
                    : kind == IR_SUB_OVERFLOWS ? (unsigned __int128)(p - q)
                                               : (unsigned __int128)p * (unsigned __int128)q;
                u64 r = canon(kind == IR_ADD_OVERFLOWS   ? x + y
                              : kind == IR_SUB_OVERFLOWS ? x - y
                                                         : x * y,
                              t);
                v = exact != (unsigned __int128)wide(r, t);
                break;
            }
            case IR_CONVERT:
            case IR_NARROW:
            case IR_TRUNCATE: {
                u64 s = OPERAND(a);
                Ty from = types[OPERAND_TYPE(a)].number;
                if (from.bits > 64) {
                    unsigned __int128 w = WIDE128(a);
                    if (kind == IR_TRUNCATE) {
                        v = canon((u64)w, t);
                    } else if (t.fl) {
                        double d = from.sign ? (double)(__int128)w : (double)w;
                        if (t.bits == 32) {
                            float f = from.sign ? (float)(__int128)w : (float)w;
                            d = f;
                        }
                        v = from_double(d, t);
                    } else if (
                        !fits_128(w, from.sign, t) ||
                        (kind == IR_NARROW && c->types.kind[type] == TYPE_ENUM &&
                         !is_member(ir->extra.ptr + fn->first_extra + b, t, canon((u64)w, t)))
                    ) {
                        assert(kind == IR_NARROW);
                        fail = c->types.kind[type] == TYPE_ENUM ? TRAP_RANGE : (int)b;
                    } else {
                        v = canon((u64)w, t);
                    }
                    break;
                }
                if (kind == IR_TRUNCATE) {
                    v = canon(s, t);
                } else if (from.fl && t.fl) {
                    v = from_double(as_double(s, from), t);
                } else if (t.fl) {
                    double d = from.sign ? (double)(int64_t)s : (double)s;
                    if (t.bits == 32) {
                        float f = from.sign ? (float)(int64_t)s : (float)s;
                        d = f;
                    }
                    v = from_double(d, t);
                } else if (from.fl) {
                    double d = trunc(as_double(s, from));
                    double lo = t.sign ? -ldexp(1, (int)t.bits - 1) : 0;
                    double hi = ldexp(1, (int)(t.sign ? t.bits - 1 : t.bits));
                    if (!(d >= lo && d < hi)) {
                        fail = TRAP_RANGE;
                    } else {
                        v = canon(t.sign ? (u64)(int64_t)d : (u64)d, t);
                    }
                } else if (
                    !fits(wide(s, from), t) ||
                    (kind == IR_NARROW && c->types.kind[type] == TYPE_ENUM &&
                     !is_member(ir->extra.ptr + fn->first_extra + b, t, canon(s, t)))
                ) {
                    assert(kind == IR_NARROW);
                    fail = c->types.kind[type] == TYPE_ENUM ? TRAP_RANGE : (int)b;
                } else {
                    v = canon(s, t);
                }
                break;
            }
            case IR_BITCAST: {
                u64 s = OPERAND(a);
                v = canon(t.bits == 64 ? s : s & ((1ull << t.bits) - 1), t);
                break;
            }
            case IR_CHECK_ALIGN:
                v = OPERAND(a);
                if (v & (b - 1)) {
                    fail = TRAP_ALIGN;
                }
                break;
            case IR_CHECK_NIL:
                v = OPERAND(a);
                if (v == 0) {
                    fail = (int)b;
                }
                break;
            case IR_ASSERT:
            case IR_ASSUME:
                if (OPERAND(a) == 0) {
                    fail = (int)b;
                }
                break;
            case IR_FUNCTION: v = FUNCTION | b; break;
            case IR_CALL_VALUE:
            case IR_CALL: {
                u32 decl = kind == IR_CALL ? a : (u32)OPERAND(a);
                const u32 *list = ir->extra.ptr + fn->first_extra + b;
                const IrFunc *callee = &c->ir.funcs.ptr[c->decls.func[decl] - 1];
                for (u32 k = 0; k < list[0]; k++) {
                    u32 param = ir->slots.ptr[callee->first_slot + k].type;
                    if (types[param].int128) {
                        WIDE(list[1 + k], values->wide_args[k]);
                        values->args[k] = (u64)(uintptr_t)values->wide_args[k];
                    } else {
                        values->args[k] = OPERAND(list[1 + k]);
                    }
                }
                u64 out[2] = { 0, 0 };
                bool record = is_aggregate(c, type);
                u64 *to = record ? (u64 *)(frame + offsets[list[list[0] + 1]]) : out;
                if (check_fails_apart(c, type)) {
                    out[1] = (u64)(uintptr_t)(frame + offsets[list[list[0] + 1]]);
                }
                const u8 *given = r->contexts[g] ? frame + offsets[r->contexts[g] - 1] : context;
                fail = run(r, c->decls.func[decl] - 1, given, values->args, to);
                v = out[0];
                second = out[1];
                highs[i] = out[1];
                break;
            }
            case IR_CALL_C: {
                const u32 *list = ir->extra.ptr + fn->first_extra + b;
                Name name = names_get(c->names, c->decls.name[a]);
                if (t.fl) {
                    v = c_math(name, OPERAND(list[1]), list[0] > 1 ? OPERAND(list[2]) : 0, t);
                    break;
                }
                if (name.len == 14 && memcmp(name.text, "failure.c_self", 14) == 0) {
                    v = 1;
                    break;
                }

                void *p = (void *)(uintptr_t)OPERAND(list[1]);
                if (name.len == 19 && memcmp(name.text, "Allocator.c_realloc", 19) == 0) {
                    v = (u64)(uintptr_t)realloc(p, (size_t)OPERAND(list[2]));
                } else if (name.len == 11 && memcmp(name.text, "sort.malloc", 11) == 0) {
                    v = (u64)(uintptr_t)malloc((size_t)OPERAND(list[1]));
                } else if ((name.len == 16 && memcmp(name.text, "Allocator.c_free", 16) == 0) ||
                           (name.len == 9 && memcmp(name.text, "sort.free", 9) == 0)) {
                    free(p);
                    v = 0;
                } else if ((name.len == 14 && memcmp(name.text, "[..].c_memmove", 14) == 0) ||
                           (name.len == 14 && memcmp(name.text, "Arena.c_memcpy", 14) == 0)) {
                    const void *from = (const void *)(uintptr_t)OPERAND(list[2]);
                    size_t bytes = (size_t)OPERAND(list[3]);
                    v = (u64)(uintptr_t)(bytes ? memmove(p, from, bytes) : p);
                } else if (name.len == 13 && memcmp(name.text, "[..].c_memcmp", 13) == 0) {
                    const void *other = (const void *)(uintptr_t)OPERAND(list[2]);
                    size_t bytes = (size_t)OPERAND(list[3]);
                    v = (u64)(bytes ? memcmp(p, other, bytes) : 0);
                } else if ((name.len == 14 && memcmp(name.text, "Arena.c_memset", 14) == 0) ||
                           (name.len == 18 && memcmp(name.text, "Allocator.c_memset", 18) == 0)) {
                    v = (u64)(uintptr_t)memset(p, (int)OPERAND(list[2]), (size_t)OPERAND(list[3]));
                } else {
                    assert(false && "unknown C function");
                }
                break;
            }
            case IR_DROP:
            case IR_PREFETCH: break;
            case IR_RET:
                if (is_aggregate(c, type)) {
                    memcpy(result, (const void *)(uintptr_t)OPERAND(a), check_type_size(c, type));
                    trap = 0;
                    goto done;
                }
                if (b && check_fails_apart(c, type)) {
                    u32 value = c->types.arg0[type];
                    u64 words[2] = { OPERAND(a), OPERAND(b) };
                    if (types[value].int128) {
                        WIDE(a, words);
                    }
                    u32 n = types[value].flagged ? bytes_of(ty(c, value)) : 8;
                    memcpy((void *)(uintptr_t)result[1], words, n);
                    memcpy((void *)(uintptr_t)(result[1] + n), words + 1, types[value].flagged ? 1 : 8);
                    result[0] = 0;
                    trap = 0;
                    goto done;
                }
                result[0] = type == TYPE_ID_VOID ? 0 : OPERAND(a);
                result[1] = types[type].pair ? OPERAND(b) : 0;
                trap = 0;
                goto done;
            case IR_BLOCK:
            case IR_LOOP: break;
            case IR_IF:
                if (!OPERAND(a)) {
                    u32 to = r->elses[g] != NONE ? r->elses[g] : r->ends[g];
                    i = to - fn->first + 1;
                    continue;
                }
                break;
            case IR_ELSE:
                if (type != TYPE_ID_NONE) {
                    vals[r->ends[g] - fn->first] = OPERAND(a);
                    highs[r->ends[g] - fn->first] = types[type].int128 ? HIGH(a) : 0;
                    if (types[type].pair) {
                        second = OPERAND(b);
                    }
                }
                i = r->ends[g] - fn->first + 1;
                continue;
            case IR_END:
                assert(type == TYPE_ID_NONE || ir->ops.kind[r->opens[g]] == IR_IF);
                if (type != TYPE_ID_NONE) {
                    v = OPERAND(a);
                    highs[i] = types[type].int128 ? HIGH(a) : 0;
                    if (types[type].pair) {
                        second = OPERAND(b);
                    }
                }
                break;
            case IR_EXIT:
                if (type != TYPE_ID_NONE && types[type].pair) {
                    const u32 *x = ir->extra.ptr + fn->first_extra + b;
                    vals[r->ends[fn->first + a] - fn->first] = OPERAND(x[0]);
                    second = OPERAND(x[1]);
                } else if (type != TYPE_ID_NONE) {
                    vals[r->ends[fn->first + a] - fn->first] = OPERAND(b);
                    highs[r->ends[fn->first + a] - fn->first] = types[type].int128 ? HIGH(b) : 0;
                }
                i = r->ends[fn->first + a] - fn->first + 1;
                continue;
            case IR_REPEAT: i = a + 1; continue;
            case IR_NOP:
            case IR_TAIL:
            case IR_SET_CONTEXT: break;
            case IR_SWITCH: {
                const u32 *x = ir->extra.ptr + fn->first_extra + b;
                u64 s = OPERAND(a);
                u32 arm = x[1];
                for (u32 k = 0; k < x[0]; k++) {
                    if (within(s, x + 2 + 5 * k, t)) {
                        arm = x[2 + 5 * k + 4];
                        break;
                    }
                }
                if (arm == NONE) {
                    fail = TRAP_UNREACHABLE;
                    break;
                }
                u32 m = g;
                for (u32 k = 0; k < arm; k++) {
                    m = r->elses[m];
                }
                i = m - fn->first + 1;
                continue;
            }
            case IR_CASE: i = r->ends[g] - fn->first + 1; continue;
            default: assert(false && "unknown IR instruction");
        }
        if (fail) {
            trap = fail;
            break;
        }
        vals[i] = v;
        i++;
    }

done:
    values->next = r->spare[f];
    r->spare[f] = values;
    free(frame);
    return trap;
#undef OPERAND
#undef OPERAND_TYPE
#undef WIDE
#undef LANES
#undef SET_LANES
#undef HIGH
#undef WIDE128
}

int
ir_reference_run(IrReference *r, u32 decl, const u64 *args, u64 *result)
{
    const Checker *c = r->c;
    assert(!is_aggregate(c, c->types.arg1[c->decls.type[decl]]));
    r->steps = 0;
    u64 out[2] = { 0, 0 };
    const u8 *context = c->context ? r->data + c->decls.value[c->context + 1] : NULL;
    int trap = run(r, c->decls.func[decl] - 1, context, args, out);
    *result = out[0];
    return trap;
}
