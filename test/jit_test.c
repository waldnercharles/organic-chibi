#define _GNU_SOURCE

#include "c/jit.h"
#include "c/random.h"
#include "../vendor/pico_unit/pico_unit.h"
#include "backend_programs.h"
#include "ir_reference.h"
#include "vectors.h"

#include <assert.h>
#include <math.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__x86_64__)
#include <cpuid.h>
#endif

#if defined(__aarch64__) || (defined(__x86_64__) && defined(CHIBI_JIT_X64))

#if defined(__aarch64__)
#define REQUIRE_ARM64_CODE(cond) REQUIRE(cond)
#else
#define REQUIRE_ARM64_CODE(cond) ((void)0)
#endif

typedef struct
{
    Arena arena;
    Lexer lx;
    ParsedFile file;
    Checker c;
    Native n;
    const char *text;
} Program;

typedef enum
{
    AS_WRITTEN,
    IMPROVED,
    SPLIT_ALL,
} Passes;

static bool
check_text_for(Program *p, Passes passes, const char *text, bool release_fast, bool entry)
{
    *p = (Program){ .text = text };
    size_t len = strlen(text);
    arena_init(&p->arena);
    lexer_init(&p->lx, &p->arena, len);
    char *src = arena_alloc(&p->arena, len + LEXER_SOURCE_PADDING);
    memset(src, 0, len + LEXER_SOURCE_PADDING);
    memcpy(src, text, len);

    Tokens tokens = lexer_alloc_tokens(&p->arena, len);
    int ntokens = lexer_tokenize(&p->lx, src, tokens);
    Nodes nodes = parser_alloc_nodes(&p->arena, ntokens);
    Parser parser;
    int count = parser_parse(&parser, tokens, ntokens, nodes);
    if (count < 0) {
        fprintf(stderr, "jit test: the program does not parse\n%s", text);
        return false;
    }

    p->file = (ParsedFile){ "a",   src,        tokens,
                            nodes, (u32)count, (u32)parser.top_count,
                            entry, !parser.dollar_params, parser.growable, parser.names, false, false, parser.imports, 0, 0, 0, NULL, 0, 0 };
    check_init(&p->c, &p->lx.names, &p->file, 1);
    p->c.release_fast = release_fast;
    p->c.splits_all = passes == SPLIT_ALL;
    if (passes == AS_WRITTEN) {
        check_as_written(&p->c);
    } else {
        check_package(&p->c);
    }
    if (p->c.diags.len) {
        check_print_diagnostics(stderr, &p->c);
        return false;
    }
    return true;
}

static bool
check_text(Program *p, const char *text, bool release_fast, bool entry)
{
    return check_text_for(p, IMPROVED, text, release_fast, entry);
}

static _Alignas(16) uint8_t CONTEXT[1024];

static void *
start_context(const Program *p)
{
    return p->n.data + p->c.decls.value[p->c.context + 1];
}

static void
fill_context(const Program *p)
{
    const Checker *c = &p->c;
    if (c->context) {
        size_t size = check_type_size(c, c->decls.type[c->context + 1]);
        assert(size <= sizeof CONTEXT);
        memcpy(CONTEXT, start_context(p), size);
    }
}

static bool
compile_program(Program *p)
{
    if (!jit_compile(&p->n, &p->c, CONVENTION_HOST, 0)) {
        fprintf(stderr, "jit test: %s\n", p->n.error);
        return false;
    }
    fill_context(p);
    return true;
}

static bool
build(Program *p, const char *text)
{
    return check_text(p, text, false, false) && compile_program(p);
}

static bool
build_passing(Program *p, const char *text)
{
    bool ok = check_text(p, text, false, false);
    p->c.changes_context = true;
    return ok && compile_program(p);
}

static u32
decl_named(Program *p, const char *name)
{
    u32 before = p->lx.names.count;
    u32 id = names_intern(&p->lx.names, name, (u32)strlen(name));
    u32 decl = id <= before ? p->c.named.decl[id] : 0;
    if (!decl) {
        fprintf(stderr, "jit test: no function `%s`\n", name);
        abort();
    }
    return decl;
}

static void *
fn(Program *p, const char *name)
{
    return native_entry(&p->n, decl_named(p, name));
}

static u32 lost_contexts;

static void
see_context(const void *context)
{
    lost_contexts += context != CONTEXT;
}

static void
release_text(Program *p)
{
    check_free(&p->c);
    arena_free(&p->arena);
}

static void
release_program(Program *p)
{
    native_free(&p->n);
    release_text(p);
}

static sigjmp_buf trap_jump;
static volatile sig_atomic_t trap_kind;

static void
on_trap(int sig, siginfo_t *info, void *context)
{
    (void)sig;
    (void)info;
    ucontext_t *uc = context;
#if defined(__x86_64__)
#if defined(__APPLE__)
    const u8 *at = (const u8 *)(uintptr_t)uc->uc_mcontext->__ss.__rip;
#else
    const u8 *at = (const u8 *)(uintptr_t)uc->uc_mcontext.gregs[REG_RIP];
#endif
    bool ud1 = sig == SIGILL && at[0] == 0x0F && at[1] == 0xB9 && at[2] == 0x40;
    trap_kind = ud1 ? at[3] : 100 + sig;
#elif defined(__APPLE__)
    u64 pc = uc->uc_mcontext->__ss.__pc;
    trap_kind = (sig_atomic_t)((*(const u32 *)(uintptr_t)pc >> 5) & 0xFFFF);
#else
    u64 pc = uc->uc_mcontext.pc;
    trap_kind = (sig_atomic_t)((*(const u32 *)(uintptr_t)pc >> 5) & 0xFFFF);
#endif
    siglongjmp(trap_jump, 1);
}

static void
catch_traps(void)
{
    struct sigaction sa = { 0 };
    sa.sa_sigaction = on_trap;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTRAP, &sa, NULL);
#if defined(__x86_64__)
    sigaction(SIGILL, &sa, NULL);
#endif
}

typedef int64_t I2(void *, int64_t, int64_t);

static int
call_i2(I2 *f, int64_t a, int64_t b, int64_t *result)
{
    trap_kind = 0;
    if (sigsetjmp(trap_jump, 1) == 0) {
        *result = f(CONTEXT, a, b);
        return 0;
    }
    return trap_kind;
}

typedef enum
{
    OP_ADD,
    OP_SUB,
    OP_MUL,
    OP_WRAP_MUL_ADD,
    OP_DIV,
    OP_REM,
    OP_SHL,
    OP_SHR,
    OP_NEG,
} Op;

static int
reference(Op op, int bits, bool is_signed, int64_t a, int64_t b, int64_t *out)
{
    int64_t lo = INT64_MIN, hi = INT64_MAX;
    if (bits < 64) {
        lo = is_signed ? -(int64_t)(1ull << (bits - 1)) : 0;
        hi = is_signed ? (int64_t)((1ull << (bits - 1)) - 1)
                       : (int64_t)((1ull << bits) - 1);
    }
    __int128 r = 0;
    switch (op) {
        case OP_ADD: r = (__int128)a + b; break;
        case OP_SUB: r = (__int128)a - b; break;
        case OP_MUL: r = (__int128)a * b; break;
        case OP_WRAP_MUL_ADD: {
            uint64_t mask = bits == 64 ? ~0ull : (1ull << bits) - 1;
            uint64_t v = (((uint64_t)a * (uint64_t)b) + (uint64_t)a) & mask;
            if (is_signed && bits < 64 && (v >> (bits - 1)) & 1) {
                v |= ~mask;
            }
            *out = (int64_t)v;
            return 0;
        }
        case OP_DIV:
        case OP_REM:
            if (b == 0) {
                return TRAP_DIVIDE;
            }
            if (is_signed && a == lo && b == -1) {
                if (op == OP_DIV) {
                    return TRAP_OVERFLOW;
                }
                *out = 0;
                return 0;
            }
            r = op == OP_DIV ? (__int128)a / b : (__int128)a % b;
            break;
        case OP_SHL:
        case OP_SHR: {
            if ((uint64_t)b >= (uint64_t)bits) {
                return TRAP_SHIFT;
            }
            uint64_t mask = bits == 64 ? ~0ull : (1ull << bits) - 1;
            uint64_t v = (uint64_t)a & mask;
            if (op == OP_SHL) {
                v = (v << b) & mask;
                if (is_signed && bits < 64 && (v >> (bits - 1)) & 1) {
                    v |= ~mask;
                }
                *out = (int64_t)v;
            } else {
                *out = is_signed ? a >> b : (int64_t)(v >> b);
            }
            return 0;
        }
        case OP_NEG: r = -(__int128)a; break;
    }
    if (r < lo || r > hi) {
        return TRAP_OVERFLOW;
    }
    *out = (int64_t)r;
    return 0;
}

static bool
agrees(Program *p, const char *name, Op op, int bits, bool is_signed, int64_t a, int64_t b)
{
    int64_t want = 0, got = 0;
    int want_trap = reference(op, bits, is_signed, a, b, &want);
    int got_trap = call_i2((I2 *)fn(p, name), a, b, &got);
    if (want_trap != got_trap || (!want_trap && want != got)) {
        fprintf(
            stderr,
            "%s(%lld, %lld): want %lld (trap %d), got %lld (trap %d)\n",
            name,
            (long long)a,
            (long long)b,
            (long long)want,
            want_trap,
            (long long)got,
            got_trap
        );
        return false;
    }
    return true;
}

static const int64_t EDGES_64[] = { 0,
                                    1,
                                    -1,
                                    2,
                                    -2,
                                    3,
                                    63,
                                    64,
                                    100,
                                    -100,
                                    INT32_MAX,
                                    INT32_MIN,
                                    (int64_t)INT32_MAX + 1,
                                    (int64_t)INT32_MIN - 1,
                                    UINT32_MAX,
                                    INT64_MAX,
                                    INT64_MIN,
                                    INT64_MAX - 1,
                                    INT64_MIN + 1,
                                    0x123456789ABCDEFll,
                                    -0x123456789ABCDEFll,
                                    3037000499ll,
                                    3037000500ll,
                                    -3037000500ll };

TEST_CASE(small_integers)
{
    Program p;
    REQUIRE(build(&p, ARITHMETIC));
    catch_traps();
    static const struct
    {
        const char *name;
        Op op;
        int bits;
        bool is_signed;
    } ops[] = {
        { "add_i8", OP_ADD, 8, true },
        { "sub_u8", OP_SUB, 8, false },
        { "mul_i8", OP_MUL, 8, true },
        { "wrap_u8", OP_WRAP_MUL_ADD, 8, false },
        { "div_i8", OP_DIV, 8, true },
        { "rem_i8", OP_REM, 8, true },
        { "shl_u8", OP_SHL, 8, false },
        { "shr_i8", OP_SHR, 8, true },
        { "neg_i8", OP_NEG, 8, true },
    };
    bool ok = true;
    for (size_t k = 0; k < sizeof ops / sizeof ops[0] && ok; k++) {
        int64_t lo = ops[k].is_signed ? -128 : 0;
        for (int64_t a = lo; a < lo + 256 && ok; a++) {
            for (int64_t b = lo; b < lo + 256 && ok; b += (a & 7) == 0 ? 1 : 37) {
                int64_t bb = ops[k].op == OP_NEG ? 0 : b;
                ok = agrees(&p, ops[k].name, ops[k].op, ops[k].bits, ops[k].is_signed, a, bb);
            }
        }
    }
    release_program(&p);
    REQUIRE(ok);
    return true;
}

TEST_CASE(wide_integers)
{
    Program p;
    REQUIRE(build(&p, ARITHMETIC));
    catch_traps();
    static const struct
    {
        const char *name;
        Op op;
        int bits;
        bool is_signed;
    } ops[] = {
        { "add_i32", OP_ADD, 32, true }, { "sub_u32", OP_SUB, 32, false },
        { "mul_i32", OP_MUL, 32, true }, { "mul_u32", OP_MUL, 32, false },
        { "div_i32", OP_DIV, 32, true }, { "add_i64", OP_ADD, 64, true },
        { "sub_i64", OP_SUB, 64, true }, { "mul_i64", OP_MUL, 64, true },
        { "div_i64", OP_DIV, 64, true }, { "rem_i64", OP_REM, 64, true },
        { "shl_i64", OP_SHL, 64, true }, { "shr_i64", OP_SHR, 64, true },
        { "neg_i64", OP_NEG, 64, true },
    };
    size_t n = sizeof EDGES_64 / sizeof EDGES_64[0];
    bool ok = true;
    for (size_t k = 0; k < sizeof ops / sizeof ops[0] && ok; k++) {
        int bits = ops[k].bits;
        bool s = ops[k].is_signed;
        int64_t lo = s ? (bits == 64 ? INT64_MIN : -(int64_t)(1ull << (bits - 1))) : 0;
        int64_t hi = bits == 64 ? INT64_MAX
                   : s          ? (int64_t)((1ull << (bits - 1)) - 1)
                                : (int64_t)((1ull << bits) - 1);
        for (size_t i = 0; i < n && ok; i++) {
            for (size_t j = 0; j < n && ok; j++) {
                int64_t a = EDGES_64[i], b = ops[k].op == OP_NEG ? 0 : EDGES_64[j];
                if (a < lo || a > hi || b < lo || b > hi) {
                    continue;
                }
                ok = agrees(&p, ops[k].name, ops[k].op, bits, s, a, b);
            }
        }
    }

    int64_t got = 0;
    ok = ok && call_i2((I2 *)fn(&p, "wrap_i64"), INT64_MAX, 3, &got) == 0 &&
         got == (int64_t)((uint64_t)INT64_MAX * 3 - (uint64_t)INT64_MAX);
    ok = ok && call_i2((I2 *)fn(&p, "to_u8"), 255, 0, &got) == 0 && got == 255;
    ok = ok && call_i2((I2 *)fn(&p, "to_u8"), 256, 0, &got) == TRAP_RANGE;
    ok = ok && call_i2((I2 *)fn(&p, "to_u8"), -1, 0, &got) == TRAP_RANGE;
    ok = ok && call_i2((I2 *)fn(&p, "mask_u8"), 0x1FF, 0, &got) == 0 && got == 255;
    ok = ok && call_i2((I2 *)fn(&p, "mul_u64"), 3, 5, &got) == 0 && got == 15;
    release_program(&p);
    REQUIRE(ok);
    return true;
}

typedef int64_t I1(void *, int64_t);
typedef int64_t I0(void *);
typedef bool B1(void *, int64_t);
typedef bool B3(void *, bool, bool, bool);
typedef int64_t I4(void *, int64_t, int64_t, int64_t, int64_t);
typedef double D4(void *, int64_t, double, int32_t, float);
typedef double D0(void *);
typedef double DFD(void *, float, double);
typedef int64_t ID(void *, double);
typedef int64_t IF(void *, float);

static int64_t
deep_reference(int64_t a, int64_t b, int64_t c, int64_t d)
{
    return a * b +
           (c * d +
            (a * c + (b * d + (a * d + (b * c + (a * a + (b * b + (c * c + d * d))))))));
}

static int
call_id(ID *f, double x, int64_t *result)
{
    trap_kind = 0;
    if (sigsetjmp(trap_jump, 1) == 0) {
        *result = f(CONTEXT, x);
        return 0;
    }
    return trap_kind;
}

static int
call_if(IF *f, float x, int64_t *result)
{
    trap_kind = 0;
    if (sigsetjmp(trap_jump, 1) == 0) {
        *result = f(CONTEXT, x);
        return 0;
    }
    return trap_kind;
}

TEST_CASE(control_flow)
{
    Program p;
    REQUIRE(build(&p, CONTROL));
    catch_traps();
    REQUIRE(((I1 *)fn(&p, "sum"))(CONTEXT, 100) == 4950);
    REQUIRE(((I1 *)fn(&p, "sum"))(CONTEXT, 0) == 0);
    REQUIRE(((I1 *)fn(&p, "collatz"))(CONTEXT, 27) == 111);
    REQUIRE(((I1 *)fn(&p, "fib"))(CONTEXT, 20) == 6765);
    REQUIRE(((B1 *)fn(&p, "is_even"))(CONTEXT, 10));
    REQUIRE(!((B1 *)fn(&p, "is_even"))(CONTEXT, 7));
    REQUIRE(((I0 *)fn(&p, "bytes"))(CONTEXT) == 256);
    REQUIRE(((I1 *)fn(&p, "skips"))(CONTEXT, 10) == 1 + 2 + 4 + 5 + 7 + 8 + 10);

    I2 *logic = (I2 *)fn(&p, "logic");
    I2 *count_flags = (I2 *)fn(&p, "count_flags");
    for (int64_t a = -2; a <= 2; a++) {
        for (int64_t b = -2; b <= 2; b++) {
            REQUIRE(logic(CONTEXT, a, b) == ((a > 0 && b > 0) || a == b));
            bool pp = a > b, q = a < b || a == 0;
            REQUIRE(count_flags(CONTEXT, a, b) == (pp || (q && !pp)) + 10 * a);
        }
    }
    B3 *flags = (B3 *)fn(&p, "flags");
    for (int m = 0; m < 8; m++) {
        bool a = m & 1, b = m & 2, c = m & 4;
        REQUIRE(flags(CONTEXT, a, b, c) == (a && (b || c)));
    }

    I4 *deep = (I4 *)fn(&p, "deep");
    REQUIRE(deep(CONTEXT, 3, -5, 7, 11) == deep_reference(3, -5, 7, 11));
    REQUIRE(deep(CONTEXT, -1, 2, -3, 4) == deep_reference(-1, 2, -3, 4));
    REQUIRE(((I1 *)fn(&p, "live"))(CONTEXT, 4) == 4 + 55 * (4 + 5));

    REQUIRE(((D4 *)fn(&p, "mix"))(CONTEXT, 1, 2.5, 3, 4.5f) == 11.0);
    REQUIRE(((D0 *)fn(&p, "use_mix"))(CONTEXT) == 22.0);
    REQUIRE(((I1 *)fn(&p, "use_scale"))(CONTEXT, 3) == 36);
    REQUIRE(((I0 *)fn(&p, "use_many"))(CONTEXT) == 1 + 4 + 9 + 16 + 25 + 36 + 49);

    DFD *floats = (DFD *)fn(&p, "floats");
    REQUIRE(floats(CONTEXT, 5.0f, 4.0) == 2.5 * 4.0 - 0.25);
    REQUIRE(floats(CONTEXT, 2.0f, 4.0) == -4.0);
    REQUIRE(floats(CONTEXT, 5.0f, NAN) == -NAN || isnan(floats(CONTEXT, 5.0f, NAN)));

    int64_t got = 0;
    REQUIRE(call_id((ID *)fn(&p, "to_int"), -2.75, &got) == 0 && got == -2);
    REQUIRE(call_id((ID *)fn(&p, "to_int"), 9.2e18, &got) == 0 && got == 9200000000000000000ll);
    REQUIRE(call_id((ID *)fn(&p, "to_int"), 9.3e18, &got) == TRAP_RANGE);
    REQUIRE(call_id((ID *)fn(&p, "to_int"), -0x1p63, &got) == 0 && got == INT64_MIN);
    REQUIRE(call_id((ID *)fn(&p, "to_int"), NAN, &got) == TRAP_RANGE);
    REQUIRE(call_id((ID *)fn(&p, "to_int"), INFINITY, &got) == TRAP_RANGE);
    REQUIRE(call_if((IF *)fn(&p, "to_u8f"), 255.9f, &got) == 0 && got == 255);
    REQUIRE(call_if((IF *)fn(&p, "to_u8f"), -0.9f, &got) == 0 && got == 0);
    REQUIRE(call_if((IF *)fn(&p, "to_u8f"), 256.0f, &got) == TRAP_RANGE);
    REQUIRE(call_if((IF *)fn(&p, "to_u8f"), -1.0f, &got) == TRAP_RANGE);
    REQUIRE(call_id((ID *)fn(&p, "to_i32f"), -2147483648.9, &got) == 0 && got == INT32_MIN);
    REQUIRE(call_id((ID *)fn(&p, "to_i32f"), -2147483649.0, &got) == TRAP_RANGE);
    REQUIRE(call_id((ID *)fn(&p, "to_i32f"), 2147483647.9, &got) == 0 && got == INT32_MAX);

    I0 *call_one = (I0 *)fn(&p, "call_one");
    REQUIRE(call_one(CONTEXT) == 11);
    native_replace(&p.n, decl_named(&p, "one"), fn(&p, "two"));
    REQUIRE(call_one(CONTEXT) == 12);

    release_program(&p);
    return true;
}

static const char *
large_frame(char *text, size_t cap)
{
    size_t len = (size_t)snprintf(text, cap, "fn big(a: int, b: int) -> int {\n    total := b\n");
    for (u32 k = 0; k < 600; k++) {
        len += (size_t)snprintf(text + len, cap - len, "    v%u := a + %u\n    total +%%= v%u\n", k, k, k);
    }
    snprintf(text + len, cap - len, "    p := &v599\n    p.* += 1\n    return v599 + total\n}\n");
    return text;
}

TEST_CASE(pointers)
{
    Program p;
    REQUIRE(build(&p, POINTERS));
    int64_t r = 0;
    REQUIRE(((I2 *)fn(&p, "run"))(CONTEXT, 1, 1) == 14);
    REQUIRE(((I2 *)fn(&p, "run"))(CONTEXT, 7, -3) == 18);
    REQUIRE(call_i2((I2 *)fn(&p, "over"), 5, 6, &r) == 0 && r == 11);
    REQUIRE(call_i2((I2 *)fn(&p, "over"), INT64_MAX, 1, &r) == TRAP_OVERFLOW);
    REQUIRE(call_i2((I2 *)fn(&p, "warm"), 5, 6, &r) == 0 && r == 11);
    REQUIRE(((I2 *)fn(&p, "reload"))(CONTEXT, 4, 1) == 20);
    REQUIRE(((I2 *)fn(&p, "reload"))(CONTEXT, -2, 0) == -8);
    REQUIRE(((I2 *)fn(&p, "alias"))(CONTEXT, 3, 1) == 24);
    REQUIRE(((I2 *)fn(&p, "alias"))(CONTEXT, -5, 2) == -18);
    REQUIRE(((I2 *)fn(&p, "narrow"))(CONTEXT, 1, 2) == 2001015);
    REQUIRE(((I2 *)fn(&p, "narrow"))(CONTEXT, 300, 70000) == 4464001744);
    REQUIRE(((I2 *)fn(&p, "narrow"))(CONTEXT, 200, 0) == 637);
    REQUIRE(((I2 *)fn(&p, "choose"))(CONTEXT, 1, 2) == 101002);
    REQUIRE(((I2 *)fn(&p, "choose"))(CONTEXT, 5, 3) == 5103);
    REQUIRE(((I2 *)fn(&p, "same"))(CONTEXT, 1, 2) == 11);
    REQUIRE(((I2 *)fn(&p, "same"))(CONTEXT, 4, 4) == 11);
    REQUIRE(((I2 *)fn(&p, "accumulate"))(CONTEXT, 10, 0) == 45);
    REQUIRE(((I2 *)fn(&p, "accumulate"))(CONTEXT, 0, 7) == 7);
    REQUIRE(((I2 *)fn(&p, "erase"))(CONTEXT, 3, 4) == 171);
    REQUIRE(((I2 *)fn(&p, "erase"))(CONTEXT, -2, 1) == 91);
    release_program(&p);

    char *text = malloc(64 * 1024);
    REQUIRE(build(&p, large_frame(text, 64 * 1024)));
    free(text);
    REQUIRE(((I2 *)fn(&p, "big"))(CONTEXT, 1, 0) == 180901);
    REQUIRE(((I2 *)fn(&p, "big"))(CONTEXT, -7, 3) == 176096);
    release_program(&p);
    return true;
}

TEST_CASE(arrays)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, ARRAYS));
    int64_t r = 0;
    REQUIRE(((I2 *)fn(&p, "sum"))(CONTEXT, 1, 2) == 110);
    REQUIRE(((I2 *)fn(&p, "sum"))(CONTEXT, -5, 7) == 109);
    REQUIRE(call_i2((I2 *)fn(&p, "lit"), 0, 0, &r) == 0 && r == 13);
    REQUIRE(call_i2((I2 *)fn(&p, "lit"), 2, 1, &r) == 0 && r == 37);
    REQUIRE(call_i2((I2 *)fn(&p, "lit"), 3, 0, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "lit"), -1, 0, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "lit"), 0, 2, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "lit_enums"), 0, 0, &r) == 0 && r == 3300);
    REQUIRE(call_i2((I2 *)fn(&p, "lit_enums"), 3, 1, &r) == 0 && r == -300);
    REQUIRE(call_i2((I2 *)fn(&p, "lit_enums"), 1, 2, &r) == 0 && r == 1000);
    REQUIRE(call_i2((I2 *)fn(&p, "lit_enums"), 4, 0, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "lit_enums"), 0, 3, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "via"), 5, 0, &r) == 0 && r == 10007);
    REQUIRE(call_i2((I2 *)fn(&p, "via"), 5, 1, &r) == 0 && r == 15005);
    REQUIRE(call_i2((I2 *)fn(&p, "via"), 5, 2, &r) == 0 && r == 18005);
    REQUIRE(call_i2((I2 *)fn(&p, "via"), 5, 3, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "via"), 1, 255, &r) == TRAP_BOUNDS);
    REQUIRE(((I2 *)fn(&p, "tails"))(CONTEXT, 1, 2) == 100006498);
    REQUIRE(((I2 *)fn(&p, "tails"))(CONTEXT, 200, -1) == 42997040);
    REQUIRE(((I2 *)fn(&p, "rezero"))(CONTEXT, 7, 3) == 0);
    REQUIRE(((I2 *)fn(&p, "rezero"))(CONTEXT, -1, 255) == 0);
    REQUIRE(((I2 *)fn(&p, "big"))(CONTEXT, 1, 2) == 5003);
    REQUIRE(((I2 *)fn(&p, "big"))(CONTEXT, -3, 9) == 5006);
    REQUIRE(call_i2((I2 *)fn(&p, "odd"), 4, 1, &r) == 0 && r == 103);
    REQUIRE(call_i2((I2 *)fn(&p, "odd"), 0, 0, &r) == 0 && r == 62);
    REQUIRE(call_i2((I2 *)fn(&p, "odd"), 7, 0, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "odd"), 2, 3, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "rows"), 0, 0, &r) == 0 && r == 807);
    REQUIRE(call_i2((I2 *)fn(&p, "rows"), 1, 1, &r) == 0 && r == 2607);
    REQUIRE(call_i2((I2 *)fn(&p, "rows"), 2, 0, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "kinds"), 1, 2, &r) == 0 && r == 112);
    REQUIRE(call_i2((I2 *)fn(&p, "kinds"), 2, 0, &r) == 0 && r == 208);
    REQUIRE(call_i2((I2 *)fn(&p, "kinds"), 0, -1, &r) == TRAP_BOUNDS);
    REQUIRE(((I2 *)fn(&p, "swap_rows"))(CONTEXT, 1, 2) == 21);
    REQUIRE(((I2 *)fn(&p, "swap_rows"))(CONTEXT, 5, -3) == -25);
    release_program(&p);
    return true;
}

typedef struct
{
    uint8_t a;
    int64_t b;
    uint16_t c;
    float d;
    bool e;
    int16_t f[3];
    uint8_t g;
} Mixed;

typedef int64_t MI(void *, Mixed *, int64_t);
typedef int64_t M3(void *, Mixed *);

TEST_CASE(structs)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, STRUCTS));
    int64_t r = 0;

    Mixed ms[3];
    memset(ms, 0xAB, sizeof ms);
    REQUIRE(((MI *)fn(&p, "fill"))(CONTEXT, &ms[0], 5) == 8);
    REQUIRE(ms[0].a == 5 && ms[0].b == 5000 && ms[0].c == 6 && ms[0].d == 2.5f);
    REQUIRE(ms[0].e && ms[0].f[0] == 5 && ms[0].f[2] == 4 && ms[0].g == 3);
    REQUIRE(((MI *)fn(&p, "fill"))(CONTEXT, &ms[2], -3) == 256);
    REQUIRE(ms[2].a == 253 && ms[2].b == -3000 && ms[2].c == 32766 && ms[2].d == -1.5f);
    REQUIRE(!ms[2].e && ms[2].f[0] == -3 && ms[2].f[2] == -4 && ms[2].g == 3);
    memset(&ms[1], 0, sizeof ms[1]);
    ms[0].f[1] = 0;
    ms[2].f[1] = 0;
    ms[1].d = 2.5f;
    ms[1].f[1] = 9;
    ms[1].e = true;
    ms[1].g = 1;
    REQUIRE(((M3 *)fn(&p, "read"))(CONTEXT, ms) == 1035049);

    REQUIRE(((I2 *)fn(&p, "lines"))(CONTEXT, 3, 4) == 50804154);
    REQUIRE(((I2 *)fn(&p, "lines"))(CONTEXT, -2, 9) == 50809204);
    REQUIRE(((I2 *)fn(&p, "defaults"))(CONTEXT, 11, 200) == 36);
    REQUIRE(((I2 *)fn(&p, "via"))(CONTEXT, 1, 2) == 8008);
    REQUIRE(((I2 *)fn(&p, "via"))(CONTEXT, -50, 6) == -35035);
    REQUIRE(((I2 *)fn(&p, "many"))(CONTEXT, 7, -3) == 99977);
    REQUIRE(((I2 *)fn(&p, "many"))(CONTEXT, 64, 1000) == 110064);
    REQUIRE(call_i2((I2 *)fn(&p, "poke"), 2, -7, &r) == 0 && r == -7);
    REQUIRE(call_i2((I2 *)fn(&p, "poke"), 1, 5, &r) == 0 && r == 0);
    REQUIRE(call_i2((I2 *)fn(&p, "poke"), 3, 5, &r) == TRAP_BOUNDS);
    REQUIRE(((I2 *)fn(&p, "unions"))(CONTEXT, 256, 5) == 260037);
    REQUIRE(((I2 *)fn(&p, "unions"))(CONTEXT, -2, 3) == -253963);
    release_program(&p);
    return true;
}

typedef struct
{
    const void *ptr;
    int64_t len;
} Slice;

typedef int64_t SI(void *, Slice);
typedef int64_t SU8(void *, Slice, uint8_t);
typedef Slice SS(void *, Slice);
typedef float SF(void *, Slice);
typedef int64_t ISIS(void *, int64_t, Slice, int64_t, Slice);
typedef Slice IIS(void *, int64_t, int64_t, Slice);

static bool
agrees_on_grid(Program *p, IrReference *ref, u32 decl, int stride)
{
    I2 *native = (I2 *)native_entry(&p->n, decl);
    for (int64_t a = -3; a <= 14; a += stride) {
        for (int64_t b = -3; b <= 12; b += stride) {
            int64_t x = a < 14 ? a : INT64_MIN;
            u64 slots[2] = { (u64)x, (u64)b };
            u64 want = 0;
            int64_t got = 0;
            int want_trap = ir_reference_run(ref, decl, slots, &want);
            int got_trap = call_i2(native, x, b, &got);
            if (want_trap != got_trap || (!want_trap && (int64_t)want != got)) {
                Name name = names_get(&p->lx.names, p->c.decls.name[decl]);
                fprintf(
                    stderr,
                    "jit test: %.*s(%lld, %lld): reference %lld (trap %d), "
                    "native %lld (trap %d)\n",
                    (int)name.len,
                    name.text,
                    (long long)x,
                    (long long)b,
                    (long long)want,
                    want_trap,
                    (long long)got,
                    got_trap
                );
                return false;
            }
        }
    }
    return true;
}

static bool
agree_on_grid(Program *p, const char *const *names, size_t count)
{
    Program written;
    bool ok = check_text_for(&written, AS_WRITTEN, p->text, p->c.release_fast, false);
    IrReference ref;
    ir_reference_init(&ref, &written.c);
    for (size_t f = 0; f < count && ok; f++) {
        ok = agrees_on_grid(p, &ref, decl_named(p, names[f]), 1);
    }
    ir_reference_free(&ref);
    release_text(&written);
    return ok;
}

static bool
takes_two_ints(const Checker *c, const IrFunc *fn)
{
    const IrSlot *slots = c->ir.code.slots.ptr + fn->first_slot;
    u32 ret = (u32)c->types.arg1[c->decls.type[fn->decl]];
    return fn->nparams == 2 && slots[0].type == TYPE_ID_I64 && slots[1].type == TYPE_ID_I64 && ret == TYPE_ID_I64;
}

TEST_CASE(splits_every_local)
{
    catch_traps();
    for (u32 k = 0; k < NBACKEND_PROGRAMS; k++) {
        Program p, written;
        REQUIRE(check_text_for(&p, SPLIT_ALL, BACKEND_PROGRAMS[k], false, false));
        p.c.changes_context = true;
        REQUIRE(compile_program(&p));
        REQUIRE(check_text_for(&written, AS_WRITTEN, BACKEND_PROGRAMS[k], false, false));

        IrReference ref;
        ir_reference_init(&ref, &written.c);
        for (u32 f = 0; f < p.c.ir.funcs.len; f++) {
            if (takes_two_ints(&p.c, &p.c.ir.funcs.ptr[f])) {
                REQUIRE(agrees_on_grid(&p, &ref, p.c.ir.funcs.ptr[f].decl, 3));
            }
        }
        ir_reference_free(&ref);
        release_text(&written);
        release_program(&p);
    }
    return true;
}

static u32
slots_used(const Checker *c, const IrFunc *fn, u32 i, u32 used[static 64])
{
    const IrCode *code = &c->ir.code;
    u32 a = code->ops.a[fn->first + i];
    u32 type = code->ops.type[fn->first + i];
    const u32 *words = code->extra.ptr + fn->first_extra + code->ops.b[fn->first + i];
    u32 step = 0;
    u32 n = 0;
    switch (code->ops.kind[fn->first + i]) {
    case IR_LOAD:
    case IR_ADDR:
    case IR_STORE:
        used[n++] = a;
        return n;
    case IR_LOAD_LANE:
    case IR_STORE_LANE:
        used[n++] = a >> 2;
        return n;
    case IR_SET_PAIR:
        used[n++] = a;
        used[n++] = a + 1;
        return n;
    case IR_CALL:
    case IR_CALL_C:
    case IR_CALL_VALUE:
        if (c->types.kind[type] == TYPE_STRUCT || c->types.kind[type] == TYPE_ARRAY || check_fails_apart(c, type)) {
            used[n++] = words[words[0] + 1];
        }
        return n;
    case IR_HOME:
        used[n++] = a;
        step = 2;
        break;
    case IR_TAKE:
    case IR_PUT:
        step = 2;
        break;
    case IR_MOVE:
        step = 1;
        break;
    default:
        return n;
    }
    for (u32 k = 0; k < words[0] * 2; k += step) {
        used[n++] = words[1 + k];
    }
    return n;
}

static bool
weights_are_exact(const Checker *c, const IrFunc *fn)
{
    const u8 *kinds = c->ir.code.ops.kind + fn->first;
    u64 *sums = calloc(fn->nslots + 1, sizeof *sums);
    u64 loops = 0;
    bool quotes = false;
    for (u32 i = 0; i < fn->count; i++) {
        u8 kind = kinds[i];
        quotes = quotes || kind == IR_QUOTE || kind == IR_META;
        if (kind == IR_BLOCK || kind == IR_LOOP || kind == IR_IF || kind == IR_SWITCH) {
            assert(loops >> 63 == 0);
            loops = loops << 1 | (kind == IR_LOOP);
        } else if (kind == IR_END) {
            loops >>= 1;
        }

        u32 depth = (u32)__builtin_popcountll(loops);
        u32 used[64];
        u32 n = slots_used(c, fn, i, used);
        for (u32 k = 0; k < n; k++) {
            sums[used[k]] += 1u << 3 * (depth < 6 ? depth : 6);
        }
    }

    bool ok = true;
    for (u32 s = 0; s < fn->nslots && ok; s++) {
        u32 weight = c->ir.code.slots.ptr[fn->first_slot + s].weight;
        ok = weight >= WEIGHT_ADDRESSED - 1 || weight == sums[s] || (quotes && weight > sums[s]);
        if (!ok) {
            Name name = names_get(c->names, c->decls.name[fn->decl]);
            fprintf(stderr, "jit test: slot %u of %.*s weighs %u, its uses %llu\n", s, (int)name.len, name.text, weight, (unsigned long long)sums[s]);
        }
    }
    free(sums);
    return ok;
}

TEST_CASE(slot_weights)
{
    for (u32 k = 0; k < NBACKEND_PROGRAMS; k++) {
        for (Passes passes = AS_WRITTEN; passes <= SPLIT_ALL; passes++) {
            Program p;
            REQUIRE(check_text_for(&p, passes, BACKEND_PROGRAMS[k], false, false));
            for (u32 f = 0; f < p.c.ir.funcs.len; f++) {
                REQUIRE(weights_are_exact(&p.c, &p.c.ir.funcs.ptr[f]));
            }
            release_text(&p);
        }
    }
    return true;
}

TEST_CASE(notes_taken_functions)
{
    for (u32 k = 0; k < NBACKEND_PROGRAMS; k++) {
        Program p;
        REQUIRE(check_text_for(&p, AS_WRITTEN, BACKEND_PROGRAMS[k], false, false));
        const Checker *c = &p.c;
        bool *taken = calloc(c->decls.len, sizeof *taken);
        for (int64_t i = 0; i < c->taken.len; i++) {
            taken[c->taken.ptr[i]] = true;
        }

        bool ok = true;
        for (int64_t i = 0; i < c->ir.code.ops.len; i++) {
            ok &= c->ir.code.ops.kind[i] != IR_FUNCTION || taken[c->ir.code.ops.b[i]];
        }
        free(taken);
        release_text(&p);
        REQUIRE(ok);
    }
    return true;
}

static const char *const SLICE_FUNCTIONS[] = {
    "kernels", "window", "ends",   "nested", "known", "sizes",  "rows",
    "pointed", "empty",  "swap",   "picks",  "mixer", "scan",   "literal",
    "narrow",  "tails",  "floats", "many",   "chain", "rebase",
};

TEST_CASE(slices)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, SLICES));
    int64_t r = 0;
    REQUIRE(call_i2((I2 *)fn(&p, "kernels"), 32, 1, &r) == 0 && r == 1079);
    REQUIRE(call_i2((I2 *)fn(&p, "kernels"), 7, 0, &r) == 0 && r == 75);
    REQUIRE(call_i2((I2 *)fn(&p, "window"), 2, 5, &r) == 0 && r == 2903);
    REQUIRE(call_i2((I2 *)fn(&p, "window"), 0, 10, &r) == 0 && r == 28510);
    REQUIRE(call_i2((I2 *)fn(&p, "window"), 10, 10, &r) == 0 && r == 0);
    REQUIRE(call_i2((I2 *)fn(&p, "window"), 4, 3, &r) == TRAP_ORDER);
    REQUIRE(call_i2((I2 *)fn(&p, "window"), 0, 11, &r) == TRAP_END);
    REQUIRE(call_i2((I2 *)fn(&p, "window"), -1, 2, &r) == TRAP_ORDER);
    REQUIRE(call_i2((I2 *)fn(&p, "ends"), 2, 5, &r) == 0 && r == 4080524);
    REQUIRE(call_i2((I2 *)fn(&p, "ends"), 0, 9, &r) == 0 && r == 10100965);
    REQUIRE(call_i2((I2 *)fn(&p, "ends"), 3, 2, &r) == 0 && r == 70203);
    REQUIRE(call_i2((I2 *)fn(&p, "ends"), 0, 10, &r) == TRAP_END);
    REQUIRE(call_i2((I2 *)fn(&p, "ends"), 1, INT64_MAX, &r) == TRAP_OVERFLOW);
    REQUIRE(call_i2((I2 *)fn(&p, "nested"), 2, 3, &r) == 0 && r == 3036);
    REQUIRE(call_i2((I2 *)fn(&p, "nested"), 0, 8, &r) == 0 && r == 8108);
    REQUIRE(call_i2((I2 *)fn(&p, "nested"), 8, 0, &r) == 0 && r == 0);
    REQUIRE(call_i2((I2 *)fn(&p, "nested"), 9, 0, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "nested"), 2, 7, &r) == TRAP_END);
    REQUIRE(call_i2((I2 *)fn(&p, "known"), 0, 1, &r) == 0 && r == 4100);
    REQUIRE(call_i2((I2 *)fn(&p, "known"), 1, 2, &r) == 0 && r == 4150);
    REQUIRE(call_i2((I2 *)fn(&p, "known"), 2, 1, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "known"), -1, 1, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "sizes"), 0, 0, &r) == 0 && r == 2042);
    REQUIRE(call_i2((I2 *)fn(&p, "sizes"), 2, 1, &r) == 0 && r == 923);
    REQUIRE(call_i2((I2 *)fn(&p, "sizes"), 1, 3, &r) == 0 && r == 3436);
    REQUIRE(call_i2((I2 *)fn(&p, "sizes"), 4, 0, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "rows"), 1, 2, &r) == 0 && r == 32111);
    REQUIRE(call_i2((I2 *)fn(&p, "rows"), 0, 0, &r) == 0 && r == 2401);
    REQUIRE(call_i2((I2 *)fn(&p, "rows"), 2, 2, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "pointed"), 1, 0, &r) == 0 && r == 3107);
    REQUIRE(call_i2((I2 *)fn(&p, "pointed"), 0, 5, &r) == 0 && r == 4113);
    REQUIRE(call_i2((I2 *)fn(&p, "pointed"), 4, 0, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "empty"), 0, 7, &r) == 0 && r == 7);
    REQUIRE(call_i2((I2 *)fn(&p, "empty"), 1, 0, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "swap"), 2, 0, &r) == 0 && r == 304);
    REQUIRE(call_i2((I2 *)fn(&p, "swap"), 2, 3, &r) == 0 && r == 1802);
    REQUIRE(call_i2((I2 *)fn(&p, "picks"), 2, 1, &r) == 0 && r == 31);
    REQUIRE(call_i2((I2 *)fn(&p, "picks"), 1, 2, &r) == 0 && r == 903);
    REQUIRE(call_i2((I2 *)fn(&p, "picks"), 5, 2, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "mixer"), 2, 3, &r) == 0 && r == 30239);
    REQUIRE(call_i2((I2 *)fn(&p, "mixer"), 1, 0, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "scan"), 0, 9, &r) == 0 && r == 34);
    REQUIRE(call_i2((I2 *)fn(&p, "scan"), 2, 100, &r) == 0 && r == 53);
    REQUIRE(call_i2((I2 *)fn(&p, "literal"), 1, 7, &r) == 0 && r == 13);
    REQUIRE(call_i2((I2 *)fn(&p, "narrow"), 1, 2, &r) == 0 && r == 4070);
    REQUIRE(call_i2((I2 *)fn(&p, "narrow"), -1, 0, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "tails"), 4, 0, &r) == 0 && r == 93);
    REQUIRE(call_i2((I2 *)fn(&p, "tails"), 0, 0, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "floats"), 0, 4, &r) == 0 && r == 15);
    REQUIRE(call_i2((I2 *)fn(&p, "floats"), 2, 1, &r) == TRAP_ORDER);
    REQUIRE(call_i2((I2 *)fn(&p, "many"), 0, 1, &r) == 0 && r == 409348);
    REQUIRE(call_i2((I2 *)fn(&p, "many"), 5, 1, &r) == 0 && r == 404708);
    REQUIRE(call_i2((I2 *)fn(&p, "many"), 6, 1, &r) == TRAP_END);
    REQUIRE(call_i2((I2 *)fn(&p, "chain"), 1, 2, &r) == 0 && r == 355);
    REQUIRE(call_i2((I2 *)fn(&p, "chain"), 5, -1, &r) == 0 && r == 452);
    REQUIRE(call_i2((I2 *)fn(&p, "rebase"), 2, 0, &r) == 0 && r == 304);
    REQUIRE(call_i2((I2 *)fn(&p, "rebase"), 3, 1, &r) == 0 && r == 502);
    REQUIRE(call_i2((I2 *)fn(&p, "rebase"), 0, 0, &r) == 0 && r == 106);

    int64_t xs[3] = { 4, 5, 6 };
    float fs[3] = { 1.5f, 2.0f, 4.0f };
    REQUIRE(((SI *)fn(&p, "sum"))(CONTEXT, (Slice){ xs, 3 }) == 15);
    REQUIRE(((SU8 *)fn(&p, "count"))(CONTEXT, (Slice){ "a,b,,c", 6 }, ',') == 3);
    Slice t = ((SS *)fn(&p, "tail"))(CONTEXT, (Slice){ xs, 3 });
    REQUIRE(t.ptr == xs + 1 && t.len == 2);
    REQUIRE(((SF *)fn(&p, "fsum"))(CONTEXT, (Slice){ fs, 3 }) == 7.5f);
    REQUIRE(
        ((ISIS *)fn(&p, "mix"))(CONTEXT, 2, (Slice){ xs, 3 }, 3, (Slice){ "xyz", 2 }) == 20671
    );
    t = ((SS *)fn(&p, "skip2"))(CONTEXT, (Slice){ xs, 3 });
    REQUIRE(t.ptr == xs + 2 && t.len == 1);

    int64_t ws[8] = { 0, 10, 20, 30, 40, 50, 60, 70 };
    int64_t vs[8] = { 0, 10, 12, 14, 16, 16, 0, 0 };
    int64_t us[8] = { 0, 40, 0, 0, 0, 0, 0, 0 };
    IIS *swapped = (IIS *)fn(&p, "swapped");
    IIS *lone = (IIS *)fn(&p, "lone");
    t = swapped(CONTEXT, 0, 0, (Slice){ ws, 8 });
    REQUIRE(t.ptr == ws + 1 && t.len == 7);
    t = swapped(CONTEXT, 0, 0, (Slice){ vs, 8 });
    REQUIRE(t.ptr == vs + 2 && t.len == 6);
    t = lone(CONTEXT, 0, 0, (Slice){ ws, 8 });
    REQUIRE(t.ptr == ws + 1 && t.len == 7);
    t = lone(CONTEXT, 0, 0, (Slice){ us, 8 });
    REQUIRE(t.ptr == us + 2 && t.len == 6);

    REQUIRE(agree_on_grid(&p, SLICE_FUNCTIONS, sizeof SLICE_FUNCTIONS / sizeof SLICE_FUNCTIONS[0])
    );
    release_program(&p);
    return true;
}

typedef struct
{
    Slice data;
    int64_t n;
    uint8_t tag;
} Text;

typedef struct
{
    Slice rows;
    int64_t w;
} Grid;

typedef int64_t TI(void *, Text *);
typedef int64_t GI(void *, Grid *);
typedef Slice GS(void *, Grid *, int64_t);
typedef void GP(void *, Grid *, int64_t, Slice);

static const char *const STORED_SLICE_FUNCTIONS[] = {
    "spans", "table", "deep", "walk", "order", "chain",
};

TEST_CASE(stored_slices)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, STORED_SLICES));
    int64_t r = 0;
    REQUIRE(call_i2((I2 *)fn(&p, "spans"), 1, 2, &r) == 0 && r == 522207);
    REQUIRE(call_i2((I2 *)fn(&p, "spans"), 6, 0, &r) == 0 && r == 7);
    REQUIRE(call_i2((I2 *)fn(&p, "spans"), 7, 0, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "spans"), 1, 6, &r) == TRAP_END);
    REQUIRE(call_i2((I2 *)fn(&p, "table"), 1, 2, &r) == 0 && r == 10402);
    REQUIRE(call_i2((I2 *)fn(&p, "table"), 4, 3, &r) == 0 && r == 10310);
    REQUIRE(call_i2((I2 *)fn(&p, "table"), 1, 4, &r) == TRAP_END);
    REQUIRE(call_i2((I2 *)fn(&p, "table"), 0, -1, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "deep"), 1, 2, &r) == 0 && r == 314);
    REQUIRE(call_i2((I2 *)fn(&p, "deep"), 0, 0, &r) == 0 && r == 401);
    REQUIRE(call_i2((I2 *)fn(&p, "deep"), 4, 0, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "deep"), 5, 0, &r) == TRAP_END);
    REQUIRE(call_i2((I2 *)fn(&p, "walk"), 2, 7, &r) == 0 && r == 430);
    REQUIRE(call_i2((I2 *)fn(&p, "walk"), 0, 0, &r) == 0 && r == 505);
    REQUIRE(call_i2((I2 *)fn(&p, "walk"), 5, 1, &r) == 0 && r == 123451);
    REQUIRE(call_i2((I2 *)fn(&p, "walk"), -2, 0, &r) == 0 && r == 505);
    REQUIRE(call_i2((I2 *)fn(&p, "walk"), 6, 0, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "order"), 2, 1, &r) == 0 && r == 5234);
    REQUIRE(call_i2((I2 *)fn(&p, "order"), 0, 4, &r) == 0 && r == 5055);
    REQUIRE(call_i2((I2 *)fn(&p, "order"), 5, 0, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "order"), 6, 0, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "chain"), 3, 4, &r) == 0 && r == 11034);
    REQUIRE(call_i2((I2 *)fn(&p, "chain"), -5, 0, &r) == 0 && r == 10950);

    char text[] = "x,y,,z";
    Text t = { { text, 6 }, -1, 0 };
    REQUIRE(((TI *)fn(&p, "measure"))(CONTEXT, &t) == 305);
    REQUIRE(t.n == 3 && t.tag == 'x' && t.data.ptr == text + 1 && t.data.len == 5);

    int64_t r0[2] = { 1, 2 };
    int64_t r1[3] = { 3, 4, 5 };
    Slice rows[2] = { { r0, 2 }, { r1, 3 } };
    Grid g = { { rows, 2 }, 0 };
    REQUIRE(((GI *)fn(&p, "total"))(CONTEXT, &g) == 27 && g.w == 2);
    Slice row = ((GS *)fn(&p, "get"))(CONTEXT, &g, 1);
    REQUIRE(row.ptr == r1 && row.len == 3);
    ((GP *)fn(&p, "put"))(CONTEXT, &g, 0, (Slice){ r1 + 1, 2 });
    REQUIRE(rows[0].ptr == r1 + 1 && rows[0].len == 2);
    REQUIRE(((GI *)fn(&p, "total"))(CONTEXT, &g) == 33 && g.w == 2);

    REQUIRE(agree_on_grid(
        &p,
        STORED_SLICE_FUNCTIONS,
        sizeof STORED_SLICE_FUNCTIONS / sizeof STORED_SLICE_FUNCTIONS[0]
    ));
    release_program(&p);
    return true;
}

typedef struct
{
    uint8_t a;
} CB1;

typedef struct
{
    uint8_t a, b, c;
} CB3;

typedef struct
{
    uint16_t a, b, c;
} CH3;

typedef struct
{
    uint8_t a[7];
} CB7;

typedef struct
{
    int32_t x, y;
} CP;

typedef struct
{
    uint8_t a[11];
} CB11;

typedef struct
{
    int32_t a, b, c;
} CI3;

typedef struct
{
    uint16_t a[7];
} CH7;

typedef struct
{
    uint8_t a[15];
} CB15;

typedef struct
{
    int64_t a;
    double b;
} CLD;

typedef struct
{
    float a;
    int32_t b;
} CFI;

typedef struct
{
    float a;
    double b;
} CFD;

typedef struct
{
    Slice s;
} CS;

typedef struct
{
    float x, y, z;
} CV3;

typedef struct
{
    float v[4];
} CV4;

typedef struct
{
    double x, y, z, w;
} CD4;

typedef struct
{
    float x, y;
} CV2;

typedef struct
{
    CV2 a;
    float z;
} CN3;

typedef struct
{
    double x;
} CD1;

typedef struct
{
    double x, y;
} CD2;

typedef union
{
    float f;
    int32_t i;
} CUFI;

typedef union
{
    float a;
    float b[3];
} CUFF;

typedef union
{
    float v[3];
    uint32_t u;
} CUMX;

typedef union
{
    double d;
    float f[2];
} CUDD;

typedef struct
{
    uint8_t a[3];
} CA3;

typedef struct
{
    int64_t a[5];
} CI5;

typedef struct
{
    CP a[2];
} CP2;

typedef struct
{
    uint8_t a[2][3];
} CR23;

#if defined(__aarch64__)
typedef CD4 PassedD4;
#define PASS_D4(d) (d)
#define D4_OF(a) (a)
#else
typedef const CD4 *PassedD4;
#define PASS_D4(d) (&(d))
#define D4_OF(a) (*(a))
#endif

typedef double AMIX(void *, int64_t, CA3, float, CD2, const CI5 *, CV4, uint8_t);
typedef int64_t ASPILL(void *, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, CA3, CD2, const CI5 *, CB11);
typedef int64_t AEDGE(void *, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, CB11, int64_t);
typedef double AFEDGE(void *, double, double, double, double, double, double, double, CD2, double);

typedef double MIX(void *, int64_t, CB3, float, CV3, CP, double, CD2, uint8_t);

static CB3
c_eB3(void *context, CB3 s, uint8_t k)
{
    see_context(context);
    return (CB3){ (uint8_t)(s.a + k), (uint8_t)(s.b + k), (uint8_t)(s.c + k) };
}

static CV3
c_eV3(void *context, float k, CV3 s)
{
    see_context(context);
    return (CV3){ s.x + k, s.y + k, s.z + k };
}

static CUMX
c_eUMX(void *context, CUMX s, float k)
{
    see_context(context);
    return (CUMX){ .v = { s.v[0] + k, s.v[1] + k, s.v[2] + k } };
}

static CB15
c_eB15(void *context, CB15 s, CB7 t)
{
    see_context(context);
    for (int i = 0; i < 15; i++) {
        s.a[i] = (uint8_t)(s.a[i] + t.a[i % 7]);
    }
    return s;
}

static CD4
c_eD4(void *context, PassedD4 a, CP b, double c)
{
    see_context(context);
    return (CD4){ D4_OF(a).w + c, D4_OF(a).z + b.x, D4_OF(a).y + b.y, D4_OF(a).x };
}

static CS
c_eS(void *context, CS s, int64_t n)
{
    see_context(context);
    return (CS){ { (const uint8_t *)s.s.ptr + n, s.s.len - n } };
}

static const char *const PASSED_STRUCT_FUNCTIONS[] = { "late", "chain", "rows", "tails" };

static bool
passes_to_c(Program *p)
{
    native_replace(&p->n, decl_named(p, "eB3"), (void *)c_eB3);
    native_replace(&p->n, decl_named(p, "eV3"), (void *)c_eV3);
    native_replace(&p->n, decl_named(p, "eB15"), (void *)c_eB15);
    native_replace(&p->n, decl_named(p, "eD4"), (void *)c_eD4);
    native_replace(&p->n, decl_named(p, "eS"), (void *)c_eS);
    native_replace(&p->n, decl_named(p, "eUMX"), (void *)c_eUMX);
    for (int64_t a = 0; a < 40; a += 7) {
        for (int64_t b = 0; b < 40; b += 5) {
            int64_t t = ((a + 3) & 0xFF) + ((b + 3) & 0xFF) * 256 + 10 * 65536;
            int64_t vx = (int64_t)(((a & 15) + 0.5) * 2);
            int64_t vy = (int64_t)(((b & 15) + 0.5) * 2);
            uint8_t t7[7] = { 1, 2, 3, 4, 5, 6, (uint8_t)(b & 0xFF) };
            int64_t sum = 0;
            for (int i = 0; i < 15; i++) {
                sum = sum * 3 + (uint8_t)(((a + i * 3) & 0xFF) + t7[i % 7]);
            }
            int64_t dw = (int64_t)(((b & 15) + 0.25) * 4);
            int64_t d = dw * 1000000 + (3 + (a & 0xFF)) * 40000 + 3200 + 4;
            int64_t off = (a & 1) + (b & 3);
            if (((I2 *)fn(p, "callB3"))(CONTEXT, a, b) != t ||
                ((I2 *)fn(p, "callV3"))(CONTEXT, a, b) != vx * 10000 + vy * 100 + 7 ||
                ((I2 *)fn(p, "callB15"))(CONTEXT, a, b) != sum ||
                ((I2 *)fn(p, "callD4"))(CONTEXT, a, b) != d ||
                ((I2 *)fn(p, "callS"))(CONTEXT, a, b) != (6 - off) * 100 + 1 + off ||
                ((I2 *)fn(p, "callUMX"))(CONTEXT, a, b) != ((a & 15) + 1) * 10000 + ((b & 15) + 1) * 100 + 3) {
                fprintf(
                    stderr,
                    "jit test: a call to C with structs at (%lld, %lld)\n",
                    (long long)a,
                    (long long)b
                );
                return false;
            }
        }
    }
    return true;
}

TEST_CASE(passed_structs)
{
    Program p;
    REQUIRE(build_passing(&p, PASSED_STRUCTS));

    REQUIRE(((CB1(*)(void *, CB1))fn(&p, "tB1"))(CONTEXT, (CB1){ 0xFF }).a == 0);
    CB3 b3 = ((CB3(*)(void *, CB3))fn(&p, "tB3"))(CONTEXT, (CB3){ 10, 20, 254 });
    REQUIRE(b3.a == 11 && b3.b == 22 && b3.c == 1);
    CH3 h3 = ((CH3(*)(void *, CH3))fn(&p, "tH3"))(CONTEXT, (CH3){ 1000, 0xFFFF, 7 });
    REQUIRE(h3.a == 1001 && h3.b == 1 && h3.c == 10);
    CB7 in7 = { { 1, 2, 3, 4, 5, 6, 0xFF } };
    CB7 b7 = ((CB7(*)(void *, CB7))fn(&p, "tB7"))(CONTEXT, in7);
    for (int i = 0; i < 7; i++) {
        REQUIRE(b7.a[i] == (uint8_t)((i < 6 ? i + 1 : 0xFF) + i + 1));
    }
    CP pi = ((CP(*)(void *, CP))fn(&p, "tP"))(CONTEXT, (CP){ -5, 7 });
    REQUIRE(pi.x == 7 && pi.y == -5);
    CB11 b11;
    for (int i = 0; i < 11; i++) {
        b11.a[i] = (uint8_t)(0xA0 + i);
    }
    b11 = ((CB11(*)(void *, CB11))fn(&p, "tB11"))(CONTEXT, b11);
    for (int i = 0; i < 11; i++) {
        REQUIRE(b11.a[i] == (uint8_t)(0xA0 + 2 * i + 1));
    }
    CI3 i3 = ((CI3(*)(void *, CI3))fn(&p, "tI3"))(CONTEXT, (CI3){ 1, -2, 3 });
    REQUIRE(i3.a == 3 && i3.b == 1 && i3.c == -2);
    CH7 h7;
    for (int i = 0; i < 7; i++) {
        h7.a[i] = (uint16_t)(0xF000 + i * 0x111);
    }
    h7 = ((CH7(*)(void *, CH7))fn(&p, "tH7"))(CONTEXT, h7);
    for (int i = 0; i < 7; i++) {
        REQUIRE(h7.a[i] == (uint16_t)(0xF000 + i * 0x111 + i + 1));
    }
    CB15 b15;
    for (int i = 0; i < 15; i++) {
        b15.a[i] = (uint8_t)(0x30 + 7 * i);
    }
    b15 = ((CB15(*)(void *, CB15))fn(&p, "tB15"))(CONTEXT, b15);
    for (int i = 0; i < 15; i++) {
        REQUIRE(b15.a[i] == (uint8_t)(0x30 + 8 * i + 1));
    }
    CLD ld = ((CLD(*)(void *, CLD))fn(&p, "tLD"))(CONTEXT, (CLD){ -9, 1.25 });
    REQUIRE(ld.a == -8 && ld.b == 2.5);
    CFI fi = ((CFI(*)(void *, CFI))fn(&p, "tFI"))(CONTEXT, (CFI){ 2.0f, 40 });
    REQUIRE(fi.a == 2.5f && fi.b == 39);
    CFD fd = ((CFD(*)(void *, CFD))fn(&p, "tFD"))(CONTEXT, (CFD){ 1.5f, -1.0 });
    REQUIRE(fd.a == 3.0f && fd.b == -0.75);
    static const uint8_t text[] = "hello";
    CS s = ((CS(*)(void *, CS))fn(&p, "tS"))(CONTEXT, (CS){ { text, 5 } });
    REQUIRE(s.s.ptr == text + 1 && s.s.len == 4);
    CV3 v3 = ((CV3(*)(void *, CV3))fn(&p, "tV3"))(CONTEXT, (CV3){ 1, 2, 3 });
    REQUIRE(v3.x == 3 && v3.y == 1 && v3.z == 2);
    CV4 v4 = ((CV4(*)(void *, CV4))fn(&p, "tV4"))(CONTEXT, (CV4){ { 1, 2, 3, 4 } });
    REQUIRE(v4.v[0] == 2 && v4.v[1] == 2 && v4.v[2] == 3 && v4.v[3] == 3);
    CD4 in4 = { 1, 2, 3, 4 };
    CD4 d4 = ((CD4(*)(void *, PassedD4))fn(&p, "tD4"))(CONTEXT, PASS_D4(in4));
    REQUIRE(d4.x == 4 && d4.y == 3 && d4.z == 2 && d4.w == 1);
    CN3 n3 = ((CN3(*)(void *, CN3))fn(&p, "tN3"))(CONTEXT, (CN3){ { 1, 2 }, 3 });
    REQUIRE(n3.a.x == 3 && n3.a.y == 1 && n3.z == 2);
    REQUIRE(((CD1(*)(void *, CD1))fn(&p, "tD1"))(CONTEXT, (CD1){ 2.5 }).x == -2.5);
    REQUIRE(((CUFI(*)(void *, CUFI))fn(&p, "tUFI"))(CONTEXT, (CUFI){ .i = 41 }).i == 42);
    CUFF uff = ((CUFF(*)(void *, CUFF))fn(&p, "tUFF"))(CONTEXT, (CUFF){ .b = { 1, 2, 3 } });
    REQUIRE(uff.b[0] == 3 && uff.b[1] == 2 && uff.b[2] == 2);
    CUMX one = { .v = { 1.5f } };
    CUMX umx = ((CUMX(*)(void *, CUMX))fn(&p, "tUMX"))(CONTEXT, (CUMX){ .v = { 1.5f, 2.5f, 4 } });
    REQUIRE(umx.u == one.u + 1 && umx.v[1] == 2.5f && umx.v[2] == 8);
    REQUIRE(((CUDD(*)(void *, CUDD))fn(&p, "tUDD"))(CONTEXT, (CUDD){ .d = 1.25 }).d == 1.75);
    double m = ((MIX *)fn(&p, "mix"))(
        CONTEXT,
        1,
        (CB3){ 2, 3, 4 },
        5,
        (CV3){ 6, 7, 8 },
        (CP){ 9, 10 },
        11,
        (CD2){ 12, 13 },
        14
    );
    REQUIRE(m == 955);
    REQUIRE(((I2 *)fn(&p, "late"))(CONTEXT, 5, 6) == 5);

    REQUIRE(agree_on_grid(
        &p,
        PASSED_STRUCT_FUNCTIONS,
        sizeof PASSED_STRUCT_FUNCTIONS / sizeof PASSED_STRUCT_FUNCTIONS[0]
    ));
    lost_contexts = 0;
    REQUIRE(passes_to_c(&p));
    REQUIRE(lost_contexts == 0);
    release_program(&p);
    return true;
}

static const char *const ARRAY_ARG_FUNCTIONS[] = {
    "ar_small", "ar_large", "ar_copy",  "ar_alias",   "ar_nested",
    "ar_peer",  "ar_deep",  "ar_stack", "ar_floats",  "ar_structs",
    "ar_field", "ar_grid",  "ar_infer", "ar_through", "ar_global",
};

TEST_CASE(passed_arrays)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, ARRAY_ARGS));

    CA3 a3 = ((CA3(*)(void *, CA3))fn(&p, "ar_rot"))(CONTEXT, (CA3){ { 1, 2, 3 } });
    REQUIRE(a3.a[0] == 2 && a3.a[1] == 3 && a3.a[2] == 1);
    CV4 h = ((CV4(*)(void *, CV4))fn(&p, "ar_halves"))(CONTEXT, (CV4){ { 2, 4, 6, 8 } });
    REQUIRE(h.v[0] == 1 && h.v[1] == 2 && h.v[2] == 3 && h.v[3] == 4);
    CD2 d = ((CD2(*)(void *, CD2))fn(&p, "ar_flip"))(CONTEXT, (CD2){ 1.5, -2 });
    REQUIRE(d.x == -2 && d.y == -1.5);
    CI5 ones = { { 1, 2, 3, 4, 5 } };
    CI5 tens = { { 10, 20, 30, 40, 50 } };
    CI5 sum = ((CI5(*)(void *, const CI5 *, const CI5 *))fn(&p, "ar_add"))(CONTEXT, &ones, &tens);
    for (int i = 0; i < 5; i++) {
        REQUIRE(sum.a[i] == 11 * (i + 1));
    }
    CB11 b11;
    for (int i = 0; i < 11; i++) {
        b11.a[i] = (uint8_t)(0xF0 + i);
    }
    CB11 w = ((CB11(*)(void *, CB11, uint8_t))fn(&p, "ar_wide"))(CONTEXT, b11, 3);
    for (int i = 0; i < 11; i++) {
        REQUIRE(w.a[i] == (uint8_t)(0xF3 + i));
    }
    CP2 pairs = { { { 1, 2 }, { 3, 4 } } };
    CP2 swapped = ((CP2(*)(void *, CP2))fn(&p, "ar_swap"))(CONTEXT, pairs);
    REQUIRE(swapped.a[0].x == 3 && swapped.a[0].y == 4);
    REQUIRE(swapped.a[1].x == 1 && swapped.a[1].y == 2);
    CR23 grid = { { { 1, 2, 3 }, { 4, 5, 6 } } };
    CR23 rows = ((CR23(*)(void *, CR23))fn(&p, "ar_rows"))(CONTEXT, grid);
    REQUIRE(rows.a[0][0] == 4 && rows.a[0][2] == 6);
    REQUIRE(rows.a[1][0] == 1 && rows.a[1][2] == 3);
    CI5 made = ((CI5(*)(void *))fn(&p, "ar_made"))(CONTEXT);
    REQUIRE(made.a[0] == 1 && made.a[4] == 5);
    double m = ((AMIX *)fn(&p, "ar_mixed"))(
        CONTEXT,
        1,
        (CA3){ { 0, 0, 2 } },
        0.5f,
        (CD2){ 0, 4 },
        &(CI5){ { 0, 0, 0, 0, 8 } },
        (CV4){ { 0, 0, 0, 16 } },
        32
    );
    REQUIRE(m == 63.5);
    int64_t spilled = ((ASPILL *)fn(&p, "ar_spill"))(
        CONTEXT,
        1,
        2,
        3,
        4,
        5,
        6,
        7,
        8,
        (CA3){ { 0, 0, 9 } },
        (CD2){ 0, 10 },
        &(CI5){ { 0, 0, 0, 0, 11 } },
        b11
    );
    REQUIRE(spilled == 36 + 9 + 10 + 11 + 0xFA);
    int64_t edge = ((AEDGE *)fn(&p, "ar_edge"))(CONTEXT, 1, 2, 3, 4, 5, 6, b11, 7);
    REQUIRE(edge == 21 + 0xFA * 1000 + 700000);
    double fedge = ((AFEDGE *)fn(&p, "ar_fedge"))(CONTEXT, 1, 2, 3, 4, 5, 6, 7, (CD2){ 0, 8 }, 9);
    REQUIRE(fedge == 28 + 800 + 9000);

    REQUIRE(agree_on_grid(
        &p,
        ARRAY_ARG_FUNCTIONS,
        sizeof ARRAY_ARG_FUNCTIONS / sizeof ARRAY_ARG_FUNCTIONS[0]
    ));
    release_program(&p);
    return true;
}

static const char *const LEFT_TO_RIGHT_FUNCTIONS[] = {
    "arrays", "structs", "fields", "named",  "zeroed", "branch", "either",  "block",  "chosen",
    "pass",   "base",    "rows",   "slices", "elems",  "inner",  "loops",   "params", "under",
    "method", "nested",  "second", "large",  "whole",  "spans",  "shorter", "packs",  "generic",
    "wraps",  "holds",   "items",  "extras", "known",  "returned", "split",
};

static int64_t
left_to_right_want(const char *name, int64_t a, int64_t b)
{
    int64_t x = a & 0xFF;
    int64_t y = b & 0xFF;
    if (strcmp(name, "arrays") == 0) {
        return x * 1000000 + 3 * 100000 + (x + 1000) * 10 + 2;
    }
    if (strcmp(name, "structs") == 0) {
        return x * 10000 + (x + 100) * 10 + 1;
    }
    if (strcmp(name, "fields") == 0) {
        return x * 10000 + (x + 100) * 10 + 1;
    }
    if (strcmp(name, "named") == 0) {
        return x * 1000 + 100 + (x + 100) * 100000;
    }
    if (strcmp(name, "zeroed") == 0) {
        return x * 100000 + (x + 1000) * 10 + 2;
    }
    if (strcmp(name, "branch") == 0) {
        return x * 1000 + (x + (b > 3 ? 100 : 0)) * 10 + (b > 3);
    }
    if (strcmp(name, "either") == 0) {
        int64_t px = x + (b > 5 ? 0 : 100);
        return x * 1000000 + px * 1000 + px * 2 + !(b > 2 && a > 1);
    }
    if (strcmp(name, "block") == 0) {
        return x * 100000 + 9 * 1000 + y;
    }
    if (strcmp(name, "chosen") == 0) {
        int64_t k = b & 3;
        return x * 100000 + (x + (k == 0 ? 100 : 0)) * 100 + (k == 0 ? 1 : k == 1 ? 5 : 6);
    }
    if (strcmp(name, "pass") == 0) {
        return x * 1000000 + (x + 1) * 1000 + x + 100;
    }
    if (strcmp(name, "base") == 0) {
        return 2000 * 100000 + x + 1000;
    }
    if (strcmp(name, "rows") == 0) {
        return 50 * 100000 + x;
    }
    if (strcmp(name, "slices") == 0) {
        return x + 1002;
    }
    if (strcmp(name, "elems") == 0 || strcmp(name, "inner") == 0) {
        return x * 10000 + x + 100;
    }
    if (strcmp(name, "loops") == 0) {
        return x * 1000 + 1 + (x + 200) * 1000000;
    }
    if (strcmp(name, "under") == 0) {
        return x * 10000 + (x + 100) * 10 + 2;
    }
    if (strcmp(name, "method") == 0) {
        return (x + 1) * 1000 + x + 100;
    }
    if (strcmp(name, "nested") == 0) {
        return (x * 2 + 1) * 1000 + x + 100;
    }
    if (strcmp(name, "second") == 0) {
        return (y * 3 + x + 1) * 1000 + x + 100;
    }
    if (strcmp(name, "large") == 0) {
        return (x * 2 + y + 1) * 1000 + y + 100;
    }
    if (strcmp(name, "whole") == 0) {
        return (x + 6) * 10000 + x + 1000;
    }
    if (strcmp(name, "spans") == 0) {
        return x + 1002;
    }
    if (strcmp(name, "shorter") == 0) {
        int64_t len = 4 - (b & 1);
        return (len * 10 + 1) * 100 + len - 1;
    }
    if (strcmp(name, "packs") == 0) {
        return (x * 10 + y + 1) * 10 + 5;
    }
    if (strcmp(name, "generic") == 0 || strcmp(name, "wraps") == 0 || strcmp(name, "holds") == 0) {
        return (x + 1) * 1000 + x + 101;
    }
    if (strcmp(name, "items") == 0) {
        return x * 1000 + x + 100;
    }
    if (strcmp(name, "extras") == 0) {
        return (x + 3) * 1000 + x + 103;
    }
    if (strcmp(name, "known") == 0) {
        return ((x + 1) * 1000 + y + 1) * 10 - 1;
    }
    if (strcmp(name, "returned") == 0) {
        return (x + 1) * 1000 + x + 100;
    }
    if (strcmp(name, "split") == 0) {
        return x + y * 1000 + 1;
    }
    return x * 1000 + y;
}

TEST_CASE(left_to_right)
{
    Program p;
    REQUIRE(build(&p, LEFT_TO_RIGHT));
    size_t count = sizeof LEFT_TO_RIGHT_FUNCTIONS / sizeof LEFT_TO_RIGHT_FUNCTIONS[0];
    for (size_t f = 0; f < count; f++) {
        for (int64_t a = -3; a < 300; a += 37) {
            for (int64_t b = -3; b < 9; b++) {
                const char *name = LEFT_TO_RIGHT_FUNCTIONS[f];
                int64_t got = ((I2 *)fn(&p, name))(CONTEXT, a, b);
                int64_t want = left_to_right_want(name, a, b);
                if (got != want) {
                    fprintf(
                        stderr,
                        "jit test: %s(%lld, %lld) = %lld, want %lld\n",
                        name,
                        (long long)a,
                        (long long)b,
                        (long long)got,
                        (long long)want
                    );
                    return false;
                }
            }
        }
    }
    REQUIRE(agree_on_grid(&p, LEFT_TO_RIGHT_FUNCTIONS, count));
    release_program(&p);
    return true;
}

typedef struct
{
    int64_t a, b, c;
} CW;

typedef struct
{
    int64_t a[3];
    int64_t n;
} CWA;

typedef struct
{
    uint8_t a[17];
} CB17;

typedef struct
{
    float a[5];
} CF5;

typedef struct
{
    double a[5];
} CD5;

typedef struct
{
    int32_t n;
    CD2 d;
    Slice s;
} CM;

typedef struct
{
    int64_t a[9];
} CBig;

typedef struct
{
    int64_t a[40];
} CHuge;

typedef double MIXL(void *, int64_t, const CW *, float, const CF5 *, const CBig *, double, CD2, uint8_t);

static CW
c_eW(void *context, const CW *s, int64_t k)
{
    see_context(context);
    return (CW){ s->a + k, s->b * 2, s->c - k };
}

static CBig
c_eBig(void *context, const CBig *s)
{
    see_context(context);
    CBig r;
    for (int i = 0; i < 9; i++) {
        r.a[i] = s->a[i] * 2;
    }
    return r;
}

static int64_t
c_see(void *context, CW *s)
{
    see_context(context);
    s->a = 999;
    return 0;
}

static int64_t
c_seeWA(void *context, CWA *s)
{
    see_context(context);
    s->a[0] = 999;
    return 0;
}

static const char *const LARGE_STRUCT_FUNCTIONS[] = {
    "alias",      "fieldAlias", "sliceAlias", "convertAlias", "derefAlias", "passAlias",
    "results",    "selfAssign", "ptrAssign",  "loopPass",     "bigChain",   "retTwice",
    "hugeLoop",   "hugeAlias",  "bigAlias",   "b17Alias",     "lateL",      "callMix",
    "copyReturn", "copyThree",  "callSpill",
};

static const char *const SEE_FUNCTIONS[] = {
    "seeLocal", "seeAddressed", "seeLater", "seeField", "seeElement",
    "seeLoop",  "seeSliced",    "callEW",   "callEBig",
};

static int64_t
large_want(const char *name, int64_t a, int64_t b)
{
    int64_t x = a & 0xFF;
    int64_t y = b & 0xFF;
    if (strcmp(name, "alias") == 0 || strcmp(name, "derefAlias") == 0 ||
        strcmp(name, "sliceAlias") == 0 || strcmp(name, "convertAlias") == 0) {
        return x * 1000 + 100;
    }
    if (strcmp(name, "fieldAlias") == 0) {
        return x * 1000 + 100 + y * 1000000;
    }
    if (strcmp(name, "passAlias") == 0) {
        return 2 * x * 1000 + 100;
    }
    if (strcmp(name, "results") == 0) {
        return (111 * x + 210) * 100000 + 111 * y + 210 + ((a & 7) + 2) * 1000000000;
    }
    if (strcmp(name, "selfAssign") == 0) {
        return 100 * x + 70 + y;
    }
    if (strcmp(name, "ptrAssign") == 0) {
        return 7 + 10 * x + 100 * y;
    }
    if (strcmp(name, "loopPass") == 0) {
        return 6 * (x + 10 * y) + 8;
    }
    if (strcmp(name, "bigChain") == 0) {
        int64_t total = 0;
        for (int64_t i = 0; i < 9; i++) {
            total = total * 3 + ((a + i) & 0xFF) + 2;
        }
        return total + x * 1000000000;
    }
    if (strcmp(name, "retTwice") == 0) {
        return (a & 0xFFFF) + 10 * (b & 0xFFFF) + 100;
    }
    if (strcmp(name, "hugeLoop") == 0) {
        int64_t total = 0;
        for (int64_t i = 0; i < 40; i++) {
            total = (total * 31 + ((a + (39 - i) * b) & 0xFFF) * 3) & 0xFFFFFFF;
        }
        return total;
    }
    if (strcmp(name, "hugeAlias") == 0) {
        return (x + y) * 1000 + 5;
    }
    if (strcmp(name, "bigAlias") == 0) {
        return (10 * y + x) * 1000 + 7;
    }
    if (strcmp(name, "b17Alias") == 0) {
        return (y * 1000 + x) * 10 + 9;
    }
    if (strcmp(name, "lateL") == 0) {
        return (10 * x + 1) * 1000 + x + 100;
    }
    if (strcmp(name, "callMix") == 0) {
        int64_t n = x + 2 + 6 + 12 + y * 5 + 3 * 6 + (b & 0x7F) * 7;
        return (int64_t)((double)n + 4 + (double)(a & 7) * 9 + 20 + 2.75 + 12 + 26);
    }
    if (strcmp(name, "copyReturn") == 0) {
        return x + 10 * y + 700;
    }
    if (strcmp(name, "copyThree") == 0) {
        return (a & 7) + (b & 7) * 110 + (a & 7) * 1000 + ((a + b) & 7) * 10000 + 900000;
    }
    if (strcmp(name, "callSpill") == 0) {
        int64_t k = a & 7;
        int64_t v[12];
        for (int64_t i = 0; i < 12; i++) {
            v[i] = k + 1 + i;
        }
        int64_t total = k + 210;
        for (int64_t r = 0; r < 3; r++) {
            for (int i = 0; i < 12; i += 2) {
                total += v[i] * v[i + 1];
            }
            total += r;
            for (int i = 0; i < 12; i += 2) {
                v[i] += 1;
            }
        }
        return total + x + 10 * y;
    }
    if (strcmp(name, "seeLocal") == 0 || strcmp(name, "seeField") == 0 ||
        strcmp(name, "seeElement") == 0) {
        return 999;
    }
    if (strcmp(name, "seeLoop") == 0) {
        return 19980 + a;
    }
    if (strcmp(name, "callEW") == 0) {
        return (x + 3 + 20 * y + 200) * 1000 + x + 10 * y + 500;
    }
    if (strcmp(name, "callEBig") == 0) {
        return 200 * x + 2 * (x + 8) + (x + 8) * 1000000;
    }
    return a;
}

typedef int64_t Want(const char *, int64_t, int64_t);

static bool
matches_by_hand(Program *p, const char *const *names, size_t count, Want *rule)
{
    for (size_t f = 0; f < count; f++) {
        for (int64_t a = -3; a < 300; a += 37) {
            for (int64_t b = -3; b < 9; b++) {
                int64_t got = ((I2 *)fn(p, names[f]))(CONTEXT, a, b);
                int64_t want = rule(names[f], a, b);
                if (got != want) {
                    fprintf(
                        stderr,
                        "jit test: %s(%lld, %lld) = %lld, want %lld\n",
                        names[f],
                        (long long)a,
                        (long long)b,
                        (long long)got,
                        (long long)want
                    );
                    return false;
                }
            }
        }
    }
    return true;
}

TEST_CASE(large_structs)
{
    Program p;
    REQUIRE(build_passing(&p, LARGE_STRUCTS));

    CW w = ((CW(*)(void *, const CW *))fn(&p, "tW"))(CONTEXT, &(CW){ 1, -2, 3 });
    REQUIRE(w.a == 3 && w.b == 1 && w.c == -2);
    CB17 in17;
    for (int i = 0; i < 17; i++) {
        in17.a[i] = (uint8_t)(0xF0 + i);
    }
    CB17 b17 = ((CB17(*)(void *, const CB17 *))fn(&p, "tB17"))(CONTEXT, &in17);
    for (int i = 0; i < 17; i++) {
        REQUIRE(b17.a[i] == (uint8_t)(0xF0 + 2 * i + 1));
    }
    CF5 f5 = ((CF5(*)(void *, const CF5 *))fn(&p, "tF5"))(CONTEXT, &(CF5){ { 1, 2, 3, 4, 5 } });
    for (int i = 0; i < 5; i++) {
        REQUIRE(f5.a[i] == (float)(2 * (5 - i)));
    }
    CD5 in5 = { { 1.5, -2, 3, 0.25, 8 } };
    CD5 d5 = ((CD5(*)(void *, const CD5 *))fn(&p, "tD5"))(CONTEXT, &in5);
    REQUIRE(d5.a[0] == -1.5 && d5.a[1] == 3 && d5.a[2] == -1 && d5.a[3] == 2.75 &&
            d5.a[4] == -4);
    static const uint8_t text[] = "hello";
    CM in = { 7, { 1.5, -2.5 }, { text, 5 } };
    CM m = ((CM(*)(void *, const CM *))fn(&p, "tM"))(CONTEXT, &in);
    REQUIRE(m.n == 8 && m.d.x == -2.5 && m.d.y == 1.5 && m.s.ptr == text + 1 &&
            m.s.len == 4);
    CBig in_big;
    for (int i = 0; i < 9; i++) {
        in_big.a[i] = i * 11 - 3;
    }
    CBig big = ((CBig(*)(void *, const CBig *))fn(&p, "tBig"))(CONTEXT, &in_big);
    for (int i = 0; i < 9; i++) {
        REQUIRE(big.a[i] == (8 - i) * 11 - 2);
    }
    CHuge in_huge;
    for (int i = 0; i < 40; i++) {
        in_huge.a[i] = i * i - 7;
    }
    CHuge huge = ((CHuge(*)(void *, const CHuge *))fn(&p, "tHuge"))(CONTEXT, &in_huge);
    for (int i = 0; i < 40; i++) {
        REQUIRE(huge.a[i] == ((39 - i) * (39 - i) - 7) * 3);
    }
    CBig mb = { { 8, 0, 0, 0, 0, 0, 0, 0, 9 } };
    double mix = ((MIXL *)fn(&p, "mixL"))(
        CONTEXT,
        1,
        &(CW){ 2, 3, 4 },
        5,
        &(CF5){ { 6, 0, 0, 0, 7 } },
        &mb,
        10,
        (CD2){ 11, 12 },
        13
    );
    REQUIRE(mix == 777);

    size_t count = sizeof LARGE_STRUCT_FUNCTIONS / sizeof LARGE_STRUCT_FUNCTIONS[0];
    REQUIRE(matches_by_hand(&p, LARGE_STRUCT_FUNCTIONS, count, large_want));
    REQUIRE(agree_on_grid(&p, LARGE_STRUCT_FUNCTIONS, count));

    native_replace(&p.n, decl_named(&p, "eW"), (void *)c_eW);
    native_replace(&p.n, decl_named(&p, "eBig"), (void *)c_eBig);
    native_replace(&p.n, decl_named(&p, "see"), (void *)c_see);
    native_replace(&p.n, decl_named(&p, "look"), (void *)c_see);
    native_replace(&p.n, decl_named(&p, "seeWA"), (void *)c_seeWA);
    size_t sees = sizeof SEE_FUNCTIONS / sizeof SEE_FUNCTIONS[0];
    lost_contexts = 0;
    REQUIRE(matches_by_hand(&p, SEE_FUNCTIONS, sees, large_want));
    REQUIRE(lost_contexts == 0);
    CW cw = { 5, 6, 7 };
    REQUIRE(((int64_t(*)(void *, CW *))fn(&p, "seeDeref"))(CONTEXT, &cw) == 5 && cw.a == 5);
    REQUIRE(((int64_t(*)(void *, CW *))fn(&p, "lookDeref"))(CONTEXT, &cw) == 999 && cw.a == 999);
    cw.a = 5;
    REQUIRE(((int64_t(*)(void *, CW *))fn(&p, "seeParam"))(CONTEXT, &cw) == 999 && cw.a == 999);
    release_program(&p);
    return true;
}

static const char *const BY_ADDRESS_FUNCTIONS[] = {
    "by_local", "by_through", "by_global", "by_handed",
    "by_order", "by_self", "by_places", "by_items",
    "by_stack", "by_deep", "by_choice",
};

TEST_CASE(structs_by_address)
{
    Program p;
    REQUIRE(build(&p, BY_ADDRESS));
    REQUIRE(agree_on_grid(&p, BY_ADDRESS_FUNCTIONS, sizeof BY_ADDRESS_FUNCTIONS / sizeof BY_ADDRESS_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

TEST_CASE(constant_conditions)
{
    Program p;
    REQUIRE(build(&p, CONSTANT_CONDITIONS));
    REQUIRE(((I1 *)fn(&p, "t"))(CONTEXT, 5) == 5);
    REQUIRE(((I1 *)fn(&p, "u"))(CONTEXT, 7) == 1007);
    REQUIRE(((I1 *)fn(&p, "v"))(CONTEXT, 4) == 8);
    REQUIRE(((I1 *)fn(&p, "w"))(CONTEXT, 4) == 5);
    release_program(&p);
    return true;
}

static const char *const CONSTANT_TABLE_FUNCTIONS[] = {
    "square",  "byteAt",     "oddAt",     "signedAt", "halfAt",
    "wordAt",  "floatAt",    "singleAt",  "flagAt",   "colorAt",
    "gridAt",  "rowSum",     "allSum",    "pointAt",  "originAt",
    "boxArea", "deepAt",     "passPoint", "passWide", "retPoint",
    "retWide", "copyChange", "arrayCopy", "hugeAt",   "passHuge",
    "farAt",   "scaledAt",   "annotated", "nestedAt", "lengths",
    "emptyAt", "loopTables",
};

static const char *const ALIGNED_CONSTANTS[] = {
    "halves", "words", "floats", "singles", "grid",   "origin",
    "deep",   "huge",  "far",    "after",   "scaled", "nested",
};

static const char *const CONSTANT_TABLE_TRAPS[] = { "trapIndex", "trapRow" };

static int64_t
table_want(const char *name, int64_t a, int64_t b)
{
    static const int64_t bytes[] = { 1, 200, 255, 0, 17, 128, 64, 3 };
    static const int64_t signed_bytes[] = { -128, -1, 0, 1, 127, -50, 50, 7 };
    static const int64_t halves[] = { -30000, -2, 2, 30000 };
    static const int64_t words[] = { 4000000000, 1, 2, 3 };
    static const int64_t floats_by_4[] = { 2, -5, 12, 400 };
    static const int64_t singles_by_4[] = { 6, -10, 1, 32 };
    static const int64_t colors[] = { 100, 200, 300, 200 };
    static const int64_t corner_x[] = { 0, 10, 10, 3 };
    static const int64_t corner_y[] = { 0, 0, 10, -4 };
    static const int64_t deep_a[] = { -1, 2, -3 };
    static const int64_t scaled[] = { 3, 9, -3 };
    static const int64_t after[] = { -7, 70 };

    int64_t i = a & 7;
    int64_t r = a & 3;
    int64_t c = (b & 3) % 3;
    if (strcmp(name, "square") == 0) {
        return i * i + b;
    }
    if (strcmp(name, "byteAt") == 0) {
        return bytes[i] * 10 + b;
    }
    if (strcmp(name, "oddAt") == 0) {
        return 5 + r % 3 + b;
    }
    if (strcmp(name, "signedAt") == 0) {
        return signed_bytes[i] * 10 + b;
    }
    if (strcmp(name, "halfAt") == 0) {
        return halves[r] + b;
    }
    if (strcmp(name, "wordAt") == 0) {
        return words[r] + b;
    }
    if (strcmp(name, "floatAt") == 0) {
        return floats_by_4[r] + b;
    }
    if (strcmp(name, "singleAt") == 0) {
        return singles_by_4[r] + b;
    }
    if (strcmp(name, "flagAt") == 0) {
        return r == 0 || r == 3 ? 1000 + b : b;
    }
    if (strcmp(name, "colorAt") == 0) {
        return colors[r] + b;
    }
    if (strcmp(name, "gridAt") == 0) {
        return (3 * r + c + 1) * 100 + 3 * ((a + 1) & 3) + c + 1;
    }
    if (strcmp(name, "rowSum") == 0) {
        return (9 * r + 6) * 10 + b;
    }
    if (strcmp(name, "allSum") == 0) {
        return 240 + a + b;
    }
    if (strcmp(name, "pointAt") == 0) {
        return corner_x[r] * 100 + corner_y[r] + b;
    }
    if (strcmp(name, "originAt") == 0) {
        return 2996 + a + b;
    }
    if (strcmp(name, "boxArea") == 0) {
        return 1102 + a * b;
    }
    if (strcmp(name, "deepAt") == 0) {
        return 9400 + deep_a[r % 3] * 10 + b;
    }
    if (strcmp(name, "passPoint") == 0) {
        return corner_x[r] + corner_y[r] * b;
    }
    if (strcmp(name, "passWide") == 0) {
        return 123 + a + b;
    }
    if (strcmp(name, "retPoint") == 0) {
        return corner_x[r] * 7 + corner_y[r] + b;
    }
    if (strcmp(name, "retWide") == 0) {
        return 321 + a + b;
    }
    if (strcmp(name, "copyChange") == 0) {
        return a * 100 + b - 4 + 30000 - 4000000;
    }
    if (strcmp(name, "arrayCopy") == 0) {
        return b * 1000 + i * i;
    }
    if (strcmp(name, "hugeAt") == 0) {
        return 95 + after[a & 1] + b;
    }
    if (strcmp(name, "passHuge") == 0) {
        return 5 + 9 * a + b;
    }
    if (strcmp(name, "farAt") == 0) {
        return 77000 + after[a & 1] + b;
    }
    if (strcmp(name, "scaledAt") == 0) {
        return scaled[r % 3] * 10 + b;
    }
    if (strcmp(name, "annotated") == 0) {
        return (7 + r % 3) * 100 + 65 + b;
    }
    if (strcmp(name, "nestedAt") == 0) {
        int64_t x = 1 + 4 * (a & 1) + 2 * (b & 1);
        return 11 * x + 1;
    }
    if (strcmp(name, "lengths") == 0) {
        return 843 + b;
    }
    if (strcmp(name, "emptyAt") == 0) {
        return a - b;
    }
    if (strcmp(name, "loopTables") == 0) {
        int64_t total = 6 * b;
        for (int64_t k = 0; k < 8; k++) {
            total += k * k * bytes[(k + a) & 7];
        }
        return total;
    }
    return a;
}

TEST_CASE(constant_tables)
{
    Program p;
    REQUIRE(build(&p, CONSTANT_TABLES));

    for (size_t k = 0; k < sizeof ALIGNED_CONSTANTS / sizeof ALIGNED_CONSTANTS[0]; k++) {
        u32 decl = decl_named(&p, ALIGNED_CONSTANTS[k]);
        REQUIRE(p.c.decls.value[decl] % check_type_align(&p.c, p.c.decls.type[decl]) == 0);
    }

    size_t count = sizeof CONSTANT_TABLE_FUNCTIONS /
                   sizeof CONSTANT_TABLE_FUNCTIONS[0];
    REQUIRE(matches_by_hand(&p, CONSTANT_TABLE_FUNCTIONS, count, table_want));
    REQUIRE(agree_on_grid(&p, CONSTANT_TABLE_FUNCTIONS, count));
    REQUIRE(agree_on_grid(&p, CONSTANT_TABLE_TRAPS, 2));

    CW w = ((CW(*)(void *))fn(&p, "wideOf"))(CONTEXT);
    REQUIRE(w.a == 1 && w.b == 2 && w.c == 3);

    int64_t r = 0;
    REQUIRE(call_i2((I2 *)fn(&p, "trapIndex"), 7, 1, &r) == 0 && r == 50);
    REQUIRE(call_i2((I2 *)fn(&p, "trapIndex"), 8, 0, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "trapIndex"), -1, 0, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "trapRow"), 3, 2, &r) == 0 && r == 12);
    REQUIRE(call_i2((I2 *)fn(&p, "trapRow"), 4, 0, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "trapRow"), 0, 3, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "trapRow"), -1, 0, &r) == TRAP_BOUNDS);
    release_program(&p);
    return true;
}

typedef bool B7(void *, bool, bool, bool, bool, bool, bool, bool);

TEST_CASE(deep_logic)
{
    Program p;
    REQUIRE(build(
        &p,
        "fn deep(a: bool, b: bool, c: bool, d: bool, e: bool, f: bool, g: "
        "bool) -> bool {\n"
        "    return a and (b or (c and (d or (e and (f or g)))))\n"
        "}\n"
    ));
    B7 *deep = (B7 *)fn(&p, "deep");
    for (int m = 0; m < 128; m++) {
        bool v[7];
        for (int k = 0; k < 7; k++) {
            v[k] = (m >> k) & 1;
        }
        bool want = v[0] && (v[1] || (v[2] && (v[3] || (v[4] && (v[5] || v[6])))));
        REQUIRE(deep(CONTEXT, v[0], v[1], v[2], v[3], v[4], v[5], v[6]) == want);
    }
    release_program(&p);
    return true;
}

typedef int64_t E4(void *, int64_t, int64_t, int64_t, double);

static int
call_e4(E4 *f, const int64_t *args, double d, int64_t *result)
{
    trap_kind = 0;
    if (sigsetjmp(trap_jump, 1) == 0) {
        *result = f(CONTEXT, args[0], args[1], args[2], d);
        return 0;
    }
    return trap_kind;
}

TEST_CASE(differential)
{
    const char *env = getenv("CHIBI_DIFFERENTIAL");
    const char *seed_text = getenv("CHIBI_DIFFERENTIAL_SEED");
    int programs = env ? atoi(env) : 150;
    catch_traps();
    u64 rng = seed_text ? strtoull(seed_text, NULL, 10) : 0x5EED;
    for (int k = 0; k < programs; k++) {
        u64 seed = rng;
        char *text = random_typed_program(&rng);
        Program p;
        if (!build(&p, text)) {
            fprintf(stderr, "differential: seed %llu\n%s", (unsigned long long)seed, text);
            REQUIRE(false);
        }

        Native described;
        REQUIRE(jit_compile(&described, &p.c, CONVENTION_HOST, JIT_DEBUGGER));
        Program written;
        REQUIRE(check_text_for(&written, AS_WRITTEN, text, false, false));
        IrReference ref;
        ir_reference_init(&ref, &written.c);
        for (u32 e = 0; e < 2 * PROGRAM_ENTRIES; e++) {
            char name[8];
            snprintf(name, sizeof name, "e%u", e % PROGRAM_ENTRIES);
            u32 decl = decl_named(&p, name);
            E4 *f = (E4 *)native_entry(e < PROGRAM_ENTRIES ? &p.n : &described, decl);
            for (int run = 0; run < 6; run++) {
                int64_t args[3] = { random_argument(&rng),
                                    random_argument(&rng),
                                    random_argument(&rng) };
                double d = random_float_argument(&rng);
                u64 slots[4] = { (u64)args[0], (u64)args[1], (u64)args[2], 0 };
                memcpy(&slots[3], &d, sizeof d);
                u64 want = 0;
                int64_t got = 0;
                int want_trap = ir_reference_run(&ref, decl, slots, &want);
                int got_trap = call_e4(f, args, d, &got);
                if (want_trap != got_trap || (!want_trap && (int64_t)want != got)) {
                    fprintf(
                        stderr,
                        "differential: seed %llu, %s%s(%lld, %lld, %lld, %g): "
                        "reference %lld "
                        "(trap %d), native %lld (trap %d)\n%s",
                        (unsigned long long)seed,
                        name,
                        e < PROGRAM_ENTRIES ? "" : " with debug info",
                        (long long)args[0],
                        (long long)args[1],
                        (long long)args[2],
                        d,
                        (long long)want,
                        want_trap,
                        (long long)got,
                        got_trap,
                        text
                    );
                    ir_reference_free(&ref);
                    native_free(&described);
                    release_program(&p);
                    free(text);
                    REQUIRE(false);
                }
            }
        }
        ir_reference_free(&ref);
        release_text(&written);
        native_free(&described);
        release_program(&p);
        free(text);
    }
    return true;
}

static const int64_t SWITCH_EDGES[] = { INT64_MIN, INT64_MIN + 1, -1000,
                                        -129,      -128,          -7,
                                        1000,      4999,          5000,
                                        70000,     1ll << 40,     INT64_MAX };

TEST_CASE(switches)
{
    Program p;
    REQUIRE(build(&p, SWITCHES));
    catch_traps();
    int64_t got = 0;
    REQUIRE(call_i2((I2 *)fn(&p, "s0"), 2, 0, &got) == 0 && got == 20);
    REQUIRE(call_i2((I2 *)fn(&p, "s1"), 3, 0, &got) == 0 && got == -2);
    REQUIRE(call_i2((I2 *)fn(&p, "s1"), 6, 21, &got) == 0 && got == 42);
    REQUIRE(call_i2((I2 *)fn(&p, "s4"), 2, 9, &got) == 0 && got == 9);
    REQUIRE(call_i2((I2 *)fn(&p, "s5"), 200, 0, &got) == 0 && got == 200);
    REQUIRE(call_i2((I2 *)fn(&p, "s5"), 2, 0, &got) == TRAP_RANGE);
    REQUIRE(call_i2((I2 *)fn(&p, "s6"), 0, 1, &got) == 0 && got == 1);
    REQUIRE(call_i2((I2 *)fn(&p, "s7"), 1, 0, &got) == 0 && got == 3);

    IrReference ref;
    ir_reference_init(&ref, &p.c);
    static const int64_t bs[] = { -1, 0, 5 };
    for (int f = 0; f <= 12; f++) {
        char name[8];
        snprintf(name, sizeof name, "s%d", f);
        u32 decl = decl_named(&p, name);
        I2 *native = (I2 *)native_entry(&p.n, decl);
        for (int k = -300;
             k < 300 + (int)(sizeof SWITCH_EDGES / sizeof SWITCH_EDGES[0]);
             k++) {
            int64_t a = k < 300 ? k : SWITCH_EDGES[k - 300];
            for (int j = 0; j < 3; j++) {
                u64 slots[2] = { (u64)a, (u64)bs[j] };
                u64 want = 0;
                int want_trap = ir_reference_run(&ref, decl, slots, &want);
                int got_trap = call_i2(native, a, bs[j], &got);
                if (want_trap != got_trap || (!want_trap && (int64_t)want != got)) {
                    fprintf(
                        stderr,
                        "switches: %s(%lld, %lld): reference %lld (trap %d), "
                        "native %lld (trap %d)\n",
                        name,
                        (long long)a,
                        (long long)bs[j],
                        (long long)want,
                        want_trap,
                        (long long)got,
                        got_trap
                    );
                    REQUIRE(false);
                }
            }
        }
    }
    ir_reference_free(&ref);
    release_program(&p);
    return true;
}

TEST_CASE(enum_tables)
{
    Program p;
    REQUIRE(build(&p, ENUM_TABLES));
    catch_traps();
    int64_t got = 0;
    REQUIRE(call_i2((I2 *)fn(&p, "e0"), 2, 1, &got) == 0 && got == 30);
    REQUIRE(call_i2((I2 *)fn(&p, "e0"), 4, 1, &got) == TRAP_RANGE);
    REQUIRE(call_i2((I2 *)fn(&p, "e1"), 2, 1, &got) == 0 && got == 1869);
    REQUIRE(call_i2((I2 *)fn(&p, "e2"), 9, 1, &got) == 0 && got == 10);
    REQUIRE(call_i2((I2 *)fn(&p, "e2"), 70000, 0, &got) == TRAP_RANGE);
    REQUIRE(call_i2((I2 *)fn(&p, "e3"), 300, 0, &got) == TRAP_RANGE);
    REQUIRE(call_i2((I2 *)fn(&p, "e4"), 2, 1, &got) == 0 && got == 1110);
    REQUIRE(call_i2((I2 *)fn(&p, "e5"), 0, 0, &got) == 0 && got == 1);
    REQUIRE(call_i2((I2 *)fn(&p, "e5"), 1, 0, &got) == 0 && got == 3);

    IrReference ref;
    ir_reference_init(&ref, &p.c);
    static const int64_t bs[] = { -1, 0, 5 };
    for (int f = 0; f <= 5; f++) {
        char name[8];
        snprintf(name, sizeof name, "e%d", f);
        u32 decl = decl_named(&p, name);
        I2 *native = (I2 *)native_entry(&p.n, decl);
        for (int k = -300; k < 300 + (int)(sizeof SWITCH_EDGES / sizeof SWITCH_EDGES[0]); k++) {
            int64_t a = k < 300 ? k : SWITCH_EDGES[k - 300];
            for (int j = 0; j < 3; j++) {
                u64 slots[2] = { (u64)a, (u64)bs[j] };
                u64 want = 0;
                int want_trap = ir_reference_run(&ref, decl, slots, &want);
                int got_trap = call_i2(native, a, bs[j], &got);
                if (want_trap != got_trap || (!want_trap && (int64_t)want != got)) {
                    fprintf(stderr, "enum_tables: %s(%lld, %lld): reference %lld (trap %d), native %lld (trap %d)\n", name, (long long)a, (long long)bs[j], (long long)want, want_trap, (long long)got, got_trap);
                    REQUIRE(false);
                }
            }
        }
    }
    ir_reference_free(&ref);
    release_program(&p);
    return true;
}

TEST_CASE(extreme_constants)
{
    Program p;
    REQUIRE(build(&p, EXTREMES));
    catch_traps();
    int64_t got = 0;
    REQUIRE(call_i2((I2 *)fn(&p, "x0"), 1, 2, &got) == 0 && got == 3515);
    REQUIRE(call_i2((I2 *)fn(&p, "x1"), 0, 0, &got) == 0 && got == INT64_MAX);
    REQUIRE(call_i2((I2 *)fn(&p, "x2"), -1, 5, &got) == 0 && got == 5);
    REQUIRE(call_i2((I2 *)fn(&p, "x2"), 1, 5, &got) == 0 && got == 4);
    REQUIRE(call_i2((I2 *)fn(&p, "x2"), 2, 5, &got) == TRAP_RANGE);
    REQUIRE(call_i2((I2 *)fn(&p, "x3"), INT64_MAX, 5, &got) == 0 && got == 5);
    REQUIRE(call_i2((I2 *)fn(&p, "x3"), INT64_MIN, 5, &got) == 0 && got == 4);
    REQUIRE(call_i2((I2 *)fn(&p, "x3"), 0, 5, &got) == TRAP_RANGE);
    REQUIRE(call_i2((I2 *)fn(&p, "x4"), 7, 9, &got) == 0 && got == 10);
    REQUIRE(call_i2((I2 *)fn(&p, "x5"), INT64_MIN, 9, &got) == 0 && got == 1);
    REQUIRE(call_i2((I2 *)fn(&p, "x5"), INT64_MAX, 9, &got) == 0 && got == 2);
    REQUIRE(call_i2((I2 *)fn(&p, "x5"), -1, 9, &got) == 0 && got == 3);
    REQUIRE(call_i2((I2 *)fn(&p, "x5"), 0, 9, &got) == 0 && got == 9);
    REQUIRE(call_i2((I2 *)fn(&p, "x6"), 0, 0, &got) == 0 && got == 0x4800000000000000);

    IrReference ref;
    ir_reference_init(&ref, &p.c);
    static const int64_t bs[] = { -1, 0, 5 };
    for (int f = 0; f <= 6; f++) {
        char name[8];
        snprintf(name, sizeof name, "x%d", f);
        u32 decl = decl_named(&p, name);
        I2 *native = (I2 *)native_entry(&p.n, decl);
        for (size_t k = 0; k < sizeof EDGES_64 / sizeof EDGES_64[0]; k++) {
            for (int j = 0; j < 3; j++) {
                u64 slots[2] = { (u64)EDGES_64[k], (u64)bs[j] };
                u64 want = 0;
                int want_trap = ir_reference_run(&ref, decl, slots, &want);
                int got_trap = call_i2(native, EDGES_64[k], bs[j], &got);
                if (want_trap != got_trap || (!want_trap && (int64_t)want != got)) {
                    fprintf(stderr, "extreme_constants: %s(%lld, %lld): reference %lld (trap %d), native %lld (trap %d)\n", name, (long long)EDGES_64[k], (long long)bs[j], (long long)want, want_trap, (long long)got, got_trap);
                    REQUIRE(false);
                }
            }
        }
    }
    ir_reference_free(&ref);
    release_program(&p);
    return true;
}

TEST_CASE(pointer_differences)
{
    Program p;
    REQUIRE(build(&p, POINTER_DIFFERENCES));
    catch_traps();
    int64_t got = 0;
    REQUIRE(call_i2((I2 *)fn(&p, "d0"), 2, 0, &got) == 0 && got == 515);
    REQUIRE(call_i2((I2 *)fn(&p, "d1"), 1, 0, &got) == 0 && got == 3962);
    REQUIRE(call_i2((I2 *)fn(&p, "d2"), 0, 0, &got) == 0 && got == 91);
    REQUIRE(call_i2((I2 *)fn(&p, "d2"), 1, 0, &got) == 0 && got == 69);
    REQUIRE(call_i2((I2 *)fn(&p, "d3"), 1, 0, &got) == 0 && got == -6);
    REQUIRE(call_i2((I2 *)fn(&p, "d4"), 2, 0, &got) == 0 && got == 9);

    IrReference ref;
    ir_reference_init(&ref, &p.c);
    static const int64_t bs[] = { -1, 0, 5 };
    for (int f = 0; f <= 4; f++) {
        char name[8];
        snprintf(name, sizeof name, "d%d", f);
        u32 decl = decl_named(&p, name);
        I2 *native = (I2 *)native_entry(&p.n, decl);
        for (size_t k = 0; k < sizeof EDGES_64 / sizeof EDGES_64[0]; k++) {
            for (int j = 0; j < 3; j++) {
                u64 slots[2] = { (u64)EDGES_64[k], (u64)bs[j] };
                u64 want = 0;
                int want_trap = ir_reference_run(&ref, decl, slots, &want);
                int got_trap = call_i2(native, EDGES_64[k], bs[j], &got);
                if (want_trap != got_trap || (!want_trap && (int64_t)want != got)) {
                    fprintf(stderr, "pointer_differences: %s(%lld, %lld): reference %lld (trap %d), native %lld (trap %d)\n", name, (long long)EDGES_64[k], (long long)bs[j], (long long)want, want_trap, (long long)got, got_trap);
                    REQUIRE(false);
                }
            }
        }
    }
    ir_reference_free(&ref);
    release_program(&p);
    return true;
}

TEST_CASE(bool_numbers)
{
    Program p;
    REQUIRE(build(&p, BOOL_NUMBERS));
    catch_traps();
    int64_t got = 0;
    REQUIRE(call_i2((I2 *)fn(&p, "n0"), 2, 5, &got) == 0 && got == 106);
    REQUIRE(call_i2((I2 *)fn(&p, "n0"), 5, 5, &got) == 0 && got == 107);
    REQUIRE(call_i2((I2 *)fn(&p, "n1"), -3, 4, &got) == 0 && got == 31);
    REQUIRE(call_i2((I2 *)fn(&p, "n1"), 2, -1, &got) == 0 && got == 9);
    REQUIRE(call_i2((I2 *)fn(&p, "n2"), -1, -1, &got) == 0 && got == 300);
    REQUIRE(call_i2((I2 *)fn(&p, "n2"), 3, 5, &got) == 0 && got == 8);
    REQUIRE(call_i2((I2 *)fn(&p, "n3"), 4, 2, &got) == 0 && got == 19);
    REQUIRE(call_i2((I2 *)fn(&p, "n3"), 1, 5, &got) == 0 && got == 0);
    REQUIRE(call_i2((I2 *)fn(&p, "n4"), 200, 5, &got) == 0 && got == 11);
    REQUIRE(call_i2((I2 *)fn(&p, "n4"), 50, 5, &got) == 0 && got == 10);
    REQUIRE(call_i2((I2 *)fn(&p, "n4"), 1, 5, &got) == 0 && got == 3);
    REQUIRE(call_i2((I2 *)fn(&p, "n4"), 5, 5, &got) == 0 && got == 1);

    IrReference ref;
    ir_reference_init(&ref, &p.c);
    static const int64_t bs[] = { -1, 0, 5 };
    for (int f = 0; f <= 4; f++) {
        char name[8];
        snprintf(name, sizeof name, "n%d", f);
        u32 decl = decl_named(&p, name);
        I2 *native = (I2 *)native_entry(&p.n, decl);
        for (size_t k = 0; k < sizeof EDGES_64 / sizeof EDGES_64[0]; k++) {
            for (int j = 0; j < 3; j++) {
                u64 slots[2] = { (u64)EDGES_64[k], (u64)bs[j] };
                u64 want = 0;
                int want_trap = ir_reference_run(&ref, decl, slots, &want);
                int got_trap = call_i2(native, EDGES_64[k], bs[j], &got);
                if (want_trap != got_trap || (!want_trap && (int64_t)want != got)) {
                    fprintf(stderr, "bool_numbers: %s(%lld, %lld): reference %lld (trap %d), native %lld (trap %d)\n", name, (long long)EDGES_64[k], (long long)bs[j], (long long)want, want_trap, (long long)got, got_trap);
                    REQUIRE(false);
                }
            }
        }
    }
    ir_reference_free(&ref);
    release_program(&p);
    return true;
}

TEST_CASE(store_while_loaded)
{
    Program p;
    REQUIRE(check_text(
        &p,
        "fn f(a: int) -> int {\n"
        "    x := a\n"
        "    y := x\n"
        "    x = 5\n"
        "    return y * 10 + x\n"
        "}\n",
        false,
        false
    ));
    IrCode *code = &p.c.ir.code;
    const IrFunc *f = &p.c.ir.funcs.ptr[0];
    u32 first = f->first;
    while (code->ops.kind[first] != IR_STORE || code->ops.b[first] & IR_CONST ||
           code->ops.kind[first + 1] != IR_STORE || !(code->ops.b[first + 1] & IR_CONST)) {
        first++;
        REQUIRE(first + 1 < f->first + f->count);
    }
    u32 slot = code->ops.a[first], value = code->ops.b[first];
    code->ops.a[first] = code->ops.a[first + 1];
    code->ops.b[first] = code->ops.b[first + 1];
    code->ops.a[first + 1] = slot;
    code->ops.b[first + 1] = value;
    REQUIRE(jit_compile(&p.n, &p.c, CONVENTION_HOST, 0));
    REQUIRE(((I1 *)fn(&p, "f"))(CONTEXT, 7) == 75);
    release_program(&p);
    return true;
}

typedef uint64_t U1(void *, uint64_t);

static int
call_u1(U1 *f, uint64_t a, uint64_t *result)
{
    trap_kind = 0;
    if (sigsetjmp(trap_jump, 1) == 0) {
        *result = f(CONTEXT, a);
        return 0;
    }
    return trap_kind;
}

static const char *const DIVIDE_TYPES[] = { "i8", "i16", "i32", "int",
                                            "u8", "u16", "u32", "u64" };
static const int DIVIDE_BITS[] = { 8, 16, 32, 64, 8, 16, 32, 64 };

static const int64_t DIVISORS[] = {
    1,           2,          3,          4,         5,         6,
    7,           8,          9,          10,        11,        12,
    13,          16,         25,         31,        32,        60,
    64,          100,        127,        128,       255,       256,
    641,         1000,       4096,       65535,     65536,     INT32_MAX,
    0x80000000,  UINT32_MAX, 1000000007, 1ll << 62, INT64_MAX, INT64_MIN,
    -1,          -2,         -3,         -4,        -7,        -8,
    -10,         -100,       -128,       -32768,    INT32_MIN, -1000000007,
    -(1ll << 62)
};
static const uint64_t BIG_DIVISORS[] = { 0x8000000000000000ull,
                                         0x8000000000000001ull,
                                         0xFFFFFFFFFFFFFFFFull,
                                         0xFFFFFFFFFFFFFFFEull,
                                         0x9E3779B97F4A7C15ull };

static bool
divisor_fits(int k, int64_t d)
{
    int bits = DIVIDE_BITS[k];
    bool s = k < 4;
    if (bits == 64) {
        return s || d > 0;
    }
    if (s) {
        return d >= -(1ll << (bits - 1)) && d < (1ll << (bits - 1));
    }
    return d > 0 && d < (1ll << bits);
}

static int
divide_reference(int k, bool rem, uint64_t a, uint64_t d, uint64_t *out)
{
    int bits = DIVIDE_BITS[k];
    if (k >= 4) {
        *out = rem ? a % d : a / d;
        return 0;
    }
    int64_t x = (int64_t)a, y = (int64_t)d;
    int64_t lo = bits == 64 ? INT64_MIN : -(1ll << (bits - 1));
    if (x == lo && y == -1) {
        *out = 0;
        return rem ? 0 : TRAP_OVERFLOW;
    }
    *out = (uint64_t)(rem ? x % y : x / y);
    return 0;
}

TEST_CASE(constant_division)
{
    char *text = malloc(1 << 20);
    size_t len = 0;
    u32 count = 0;
    uint64_t divisors[8][64];
    u32 ndivisors[8] = { 0 };
    for (int k = 0; k < 8; k++) {
        for (size_t j = 0; j < sizeof DIVISORS / sizeof DIVISORS[0]; j++) {
            if (divisor_fits(k, DIVISORS[j])) {
                divisors[k][ndivisors[k]++] = (uint64_t)DIVISORS[j];
            }
        }
        if (k == 7) {
            for (size_t j = 0; j < sizeof BIG_DIVISORS / sizeof BIG_DIVISORS[0]; j++) {
                divisors[k][ndivisors[k]++] = BIG_DIVISORS[j];
            }
        }
        for (u32 j = 0; j < ndivisors[k]; j++) {
            for (int rem = 0; rem < 2; rem++) {
                const char *op = rem ? "%" : "/";
                char divisor[32];
                if (k < 4) {
                    snprintf(divisor, sizeof divisor, "(%lld)", (long long)divisors[k][j]);
                } else {
                    snprintf(divisor, sizeof divisor, "%llu", (unsigned long long)divisors[k][j]);
                }
                if (k == 3) {
                    len += (size_t)snprintf(
                        text + len,
                        (1 << 20) - len,
                        "fn q%u(a: int) -> int => a %s %s\n",
                        count++,
                        op,
                        divisor
                    );
                } else if (k == 7) {
                    len += (size_t)snprintf(
                        text + len,
                        (1 << 20) - len,
                        "fn q%u(a: u64) -> u64 => a %s %s\n",
                        count++,
                        op,
                        divisor
                    );
                } else {
                    len += (size_t)snprintf(
                        text + len,
                        (1 << 20) - len,
                        "fn q%u(a: int) -> int => int(%s(a) %s %s)\n",
                        count++,
                        DIVIDE_TYPES[k],
                        op,
                        divisor
                    );
                }
            }
        }
    }

    Program p;
    REQUIRE(build(&p, text));
    catch_traps();
    u64 rng = 7;
    u32 at = 0;
    bool ok = true;
    for (int k = 0; k < 8 && ok; k++) {
        int bits = DIVIDE_BITS[k];
        bool s = k < 4;
        uint64_t mask = bits == 64 ? ~0ull : (1ull << bits) - 1;
        uint64_t lo = s ? (uint64_t)(-(int64_t)(mask >> 1) - 1) : 0;
        uint64_t hi = s ? mask >> 1 : mask;
        for (u32 j = 0; j < ndivisors[k]; j++) {
            for (int rem = 0; rem < 2; rem++) {
                char name[16];
                snprintf(name, sizeof name, "q%u", at++);
                void *f = fn(&p, name);
                uint64_t d = divisors[k][j];
                for (int n = 0; n < 160 && ok; n++) {
                    uint64_t a;
                    switch (n) {
                        case 0: a = lo; break;
                        case 1: a = lo + 1; break;
                        case 2: a = hi; break;
                        case 3: a = hi - 1; break;
                        case 4: a = 0; break;
                        case 5: a = 1; break;
                        case 6: a = s ? (uint64_t)-1 : 2; break;
                        case 7: a = d; break;
                        case 8: a = d - 1; break;
                        case 9: a = d + 1; break;
                        case 10: a = 0 - d; break;
                        case 11: a = 2 * d; break;
                        case 12: a = 2 * d - 1; break;
                        default: {
                            uint64_t r = (uint64_t)random_below(&rng, 1 << 30) << 34 ^
                                         (uint64_t)random_below(&rng, 1 << 30) << 4 ^
                                         (uint64_t)random_below(&rng, 16);
                            a = n % 3 ? r >> random_below(&rng, 64) : r;
                            break;
                        }
                    }
                    a &= mask;
                    if (s && bits < 64 && (a >> (bits - 1)) & 1) {
                        a |= ~mask;
                    }
                    uint64_t want = 0, got = 0;
                    int want_trap = divide_reference(k, rem, a, d, &want);
                    int got_trap;
                    if (k == 7) {
                        got_trap = call_u1((U1 *)f, a, &got);
                    } else {
                        int64_t r = 0;
                        got_trap = call_i2((I2 *)f, (int64_t)a, 0, &r);
                        got = (uint64_t)r;
                    }
                    if (got_trap != want_trap || (!want_trap && got != want)) {
                        fprintf(
                            stderr,
                            "%s %s %llu: want %llu (trap %d), got %llu (trap "
                            "%d)\n",
                            DIVIDE_TYPES[k],
                            rem ? "%" : "/",
                            (unsigned long long)d,
                            (unsigned long long)want,
                            want_trap,
                            (unsigned long long)got,
                            got_trap
                        );
                        fprintf(stderr, "  dividend %lld\n", (long long)a);
                        ok = false;
                    }
                }
            }
        }
    }
    release_program(&p);
    free(text);
    REQUIRE(ok);
    return true;
}

typedef int64_t W1(void *, uint64_t);
typedef int64_t W9(void *, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, uint64_t);

TEST_CASE(narrow_parameters)
{
    Program p;
    REQUIRE(build(
        &p,
        "fn t(a: u32) -> int => int(a / 3)\n"
        "fn t_store(a: u32) -> int {\n"
        "    x := a\n"
        "    return int(x % 10)\n"
        "}\n"
        "fn g(x: int) -> int => x\n"
        "fn t_call(a: u32) -> int {\n"
        "    y := g(1)\n"
        "    return int(a / 3) + int(a / 7) + y - 1\n"
        "}\n"
        "fn t8(a: u8) -> int => int(a / 3)\n"
        "fn ti8(a: i8) -> int => int(a / 3)\n"
        "fn tb(a: bool) -> int {\n"
        "    if a {\n"
        "        return 1\n"
        "    }\n"
        "    return 0\n"
        "}\n"
        "fn t_stack(a: int, b: int, c: int, d: int, e: int, f: int, g: int, h: int, i: u32) -> int {\n"
        "    return a + b + c + d + e + f + g + h + int(i) * 10 + int(i / 3)\n"
        "}\n"
    ));
    REQUIRE(((W1 *)fn(&p, "t"))(CONTEXT, 0x100000009ull) == 3);
    REQUIRE(((W1 *)fn(&p, "t_store"))(CONTEXT, 0x100000009ull) == 9);
    REQUIRE(((W1 *)fn(&p, "t_call"))(CONTEXT, 0x100000009ull) == 4);
    REQUIRE(((W1 *)fn(&p, "t8"))(CONTEXT, 0xFFFFFF0Full) == 5);
    REQUIRE(((W1 *)fn(&p, "ti8"))(CONTEXT, 0x1F4ull) == -4);
    REQUIRE(((W1 *)fn(&p, "tb"))(CONTEXT, 0x100ull) == 0);
    W9 *t_stack = (W9 *)fn(&p, "t_stack");
    REQUIRE(t_stack(CONTEXT, 1, 2, 3, 4, 5, 6, 7, 8, 0x100000009ull) == 129);
    release_program(&p);
    return true;
}

typedef struct
{
    int64_t x, y;
} CPoint;

typedef struct
{
    int64_t a, b, c, d;
} CQuad;

static const char *const GLOBAL_FUNCTIONS[] = {
    "setNarrow",   "floats",      "flagMode",         "moveCorner", "tableAt",
    "tableSet",    "defaults",    "padAt",            "viewSum",    "viaPointer",
    "passBig",     "leftToRight", "leftToRightSmall", "scalarOrder", "localCopy",
    "copyAt",      "loopTable",   "passTable",
};

static const char *const STATEFUL_GLOBALS[] = { "bump", "getCounter", "narrow", "tableTrap" };

static const char *const ALIGNED_GLOBALS[] = {
    "counter", "small",  "byte",   "half", "word",  "wide", "bits", "ratio", "single",
    "flag",    "mode",   "origin", "corner", "grid", "table", "zeros", "raw", "pad",
    "after",   "view",   "big",    "copy", "tail",
};

static int64_t
globals_want(const char *name, int64_t a, int64_t b)
{
    static const int64_t table[] = { 10, 20, 30, 40 };

    if (strcmp(name, "setNarrow") == 0) {
        return -7000 + 255 + 30000 + 7 + ((int64_t)1 << 40) + 1 + b;
    }
    if (strcmp(name, "floats") == 0) {
        return 12 + 4 * a + 6 + b;
    }
    if (strcmp(name, "flagMode") == 0) {
        return b + ((a & 1) == 0 ? 1000 : 0) + (b <= 3 ? 100 : 0);
    }
    if (strcmp(name, "moveCorner") == 0) {
        return (a + 1) * 1000 + b;
    }
    if (strcmp(name, "tableAt") == 0) {
        return table[a & 3] + b;
    }
    if (strcmp(name, "tableSet") == 0 || strcmp(name, "passTable") == 0) {
        return 100 - table[a & 3] + b;
    }
    if (strcmp(name, "defaults") == 0) {
        return 770 + b;
    }
    if (strcmp(name, "padAt") == 0) {
        return 77 + a * 10 + b;
    }
    if (strcmp(name, "viewSum") == 0) {
        return a + 230 + b;
    }
    if (strcmp(name, "viaPointer") == 0) {
        return a * 100 + b;
    }
    if (strcmp(name, "passBig") == 0) {
        return a * 10 + b + 100000;
    }
    if (strcmp(name, "leftToRight") == 0 || strcmp(name, "leftToRightSmall") == 0) {
        return a * 1000 + a + 1;
    }
    if (strcmp(name, "scalarOrder") == 0) {
        return a * 100 + a + 1;
    }
    if (strcmp(name, "localCopy") == 0) {
        return a * 100 + 43 + b * 1000;
    }
    if (strcmp(name, "copyAt") == 0) {
        return a + 310 + b;
    }
    if (strcmp(name, "loopTable") == 0) {
        return 100 + b;
    }
    abort();
}

TEST_CASE(empty_globals)
{
    Program p;
    REQUIRE(build(&p, EMPTY_GLOBALS));

    void *empty = ((void *(*)(void *))fn(&p, "emptyAt"))(CONTEXT);
    void *none = ((void *(*)(void *))fn(&p, "noneAt"))(CONTEXT);
    REQUIRE(empty && none && empty != none);
    release_program(&p);
    return true;
}

TEST_CASE(aligns_arrays)
{
    static const char TEXT[] =
        "one: u8 = 1\n"
        "four := i32.[ 1, 2, 3, 4 ]\n"
        "two: u8 = 2\n"
        "key: [2]u64 = .[ 1, 2 ]\n"
        "three: u8 = 3\n"
        "few: [3]i32 = .[ 1, 2, 3 ]\n"
        "low: u8\n"
        "text: [16]u8\n"
        "high: u8\n"
        "grid: [2][4]u16\n";

    Program p;
    REQUIRE(build(&p, TEXT));

    const u32 *at = p.c.decls.value;
    REQUIRE(at[decl_named(&p, "four")] == 16);
    REQUIRE(at[decl_named(&p, "key")] == 48);
    REQUIRE(at[decl_named(&p, "few")] == 68);
    REQUIRE(at[decl_named(&p, "text")] == at[decl_named(&p, "low")] + 16);
    REQUIRE(at[decl_named(&p, "grid")] == at[decl_named(&p, "high")] + 16);
    REQUIRE(at[decl_named(&p, "text")] % 16 == 0);
    release_program(&p);
    return true;
}

TEST_CASE(globals)
{
    Program p;
    REQUIRE(build(&p, GLOBALS));

    const Ir *ir = &p.c.ir;
    for (size_t k = 0; k < sizeof ALIGNED_GLOBALS / sizeof ALIGNED_GLOBALS[0]; k++) {
        u32 decl = decl_named(&p, ALIGNED_GLOBALS[k]);
        u32 type = p.c.decls.type[decl];
        u32 at = p.c.decls.value[decl];
        REQUIRE(at % check_type_align(&p.c, type) == 0);
        REQUIRE(at + check_type_size(&p.c, type) <= ir->globals_size);
    }
    REQUIRE(p.c.decls.value[decl_named(&p, "after")] < ir->globals.len);
    REQUIRE(p.c.decls.value[decl_named(&p, "pad")] >= ir->globals.len);
    REQUIRE(p.c.decls.value[decl_named(&p, "zeros")] >= ir->globals.len);
    REQUIRE(p.c.decls.value[decl_named(&p, "grid")] < ir->globals.len);

    int64_t after = 0;
    memcpy(&after, p.n.globals + p.c.decls.value[decl_named(&p, "after")], sizeof after);
    REQUIRE(after == 77);

    I2 *get = (I2 *)fn(&p, "getCounter");
    I2 *bump = (I2 *)fn(&p, "bump");
    REQUIRE(get(CONTEXT, 0, 0) == 5);
    REQUIRE(((I2 *)fn(&p, "narrow"))(CONTEXT, 0, 0) == 3999994909);
    REQUIRE(bump(CONTEXT, 1, 0) == 60);
    REQUIRE(bump(CONTEXT, 2, 3) == 83);
    REQUIRE(get(CONTEXT, 0, 1) == 9);

    int64_t *counter = ((int64_t * (*)(void *)) fn(&p, "counterAt"))(CONTEXT);
    REQUIRE((u8 *)counter == p.n.globals + p.c.decls.value[decl_named(&p, "counter")]);
    *counter = 42;
    REQUIRE(get(CONTEXT, 0, 0) == 42);

    CPoint *corner = ((CPoint * (*)(void *)) fn(&p, "cornerAt"))(CONTEXT);
    REQUIRE(corner->x == 3 && corner->y == 4);
    corner->x = 11;
    corner->y = 12;
    CPoint c = ((CPoint(*)(void *))fn(&p, "cornerOf"))(CONTEXT);
    REQUIRE(c.x == 11 && c.y == 12);

    int64_t r = 0;
    REQUIRE(call_i2((I2 *)fn(&p, "tableAt"), 0, 0, &r) == 0 && r == 10);
    REQUIRE(call_i2((I2 *)fn(&p, "tableTrap"), 3, 1, &r) == 0 && r == 41);
    REQUIRE(call_i2((I2 *)fn(&p, "tableTrap"), 4, 0, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "tableTrap"), -1, 0, &r) == TRAP_BOUNDS);

    size_t count = sizeof GLOBAL_FUNCTIONS / sizeof GLOBAL_FUNCTIONS[0];
    REQUIRE(matches_by_hand(&p, GLOBAL_FUNCTIONS, count, globals_want));

    CQuad q = ((CQuad(*)(void *))fn(&p, "bigOf"))(CONTEXT);
    REQUIRE(q.a == 100 && q.c == 0 && q.d == 0);
    release_program(&p);

    REQUIRE(build(&p, GLOBALS));
    REQUIRE(agree_on_grid(&p, GLOBAL_FUNCTIONS, count));
    release_program(&p);

    REQUIRE(build(&p, GLOBALS));
    REQUIRE(agree_on_grid(&p, STATEFUL_GLOBALS, sizeof STATEFUL_GLOBALS / sizeof STATEFUL_GLOBALS[0]));
    release_program(&p);
    return true;
}

typedef int64_t S7(void *, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t);

enum
{
    WORD_RET = 0xD65F03C0u,
    WORD_ENTER_FRAME = 0x910003FDu,
    WORD_LEAVE_FRAME = 0x910003BFu,
    WORD_ADD_IMM = 0x91000000u,
    ADD_IMM_FIELDS = 0x007FFFFFu,
    WORD_SAVE_CONTEXT = 0xF9000BA0u,
    WORD_LOAD_CONTEXT = 0xF9400BA0u,
    WORD_PUSH_CONTEXT_FRAME = 0xA9BE7BFDu,
    WORD_PUSH_FRAME = 0xA9BF7BFDu,
    WORD_POP_CONTEXT_FRAME = 0xA8C27BFDu,
    WORD_MOV_X = 0xAA0003E0u,
    MOV_REGS = 0x001F001Fu,
};

static int64_t
c_h(void *context, int64_t x)
{
    see_context(context);
    return x * 3 + 1;
}

static CW
c_hw(void *context, const CW *w, int64_t k)
{
    see_context(context);
    return (CW){ w->a + k, w->b * k, w->c - k };
}

static int64_t
c_hs(void *context, Slice s, int64_t k)
{
    see_context(context);
    const uint8_t *bytes = s.ptr;
    return s.len * 100 + bytes[s.len - 1] * 10 + k;
}

static double
c_hf(void *context, double x, int64_t k)
{
    see_context(context);
    return x * (double)k + 0.5;
}

static int64_t
c_h7(void *context, int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, CPoint p)
{
    see_context(context);
    return a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * p.x + 7 * p.y;
}

#if defined(__aarch64__)
static u32
count_words(Program *p, const char *name, u32 word, u32 ignored)
{
    u32 n = 0;
    for (const u32 *at = fn(p, name); *at != WORD_RET; at++) {
        n += (*at & ~ignored) == word;
    }
    return n;
}

static bool
keeps_context(Program *p, const char *name, u32 loads)
{
    u32 saves = loads ? 1 : 0;
    return count_words(p, name, WORD_LOAD_CONTEXT, 0) == loads &&
           count_words(p, name, WORD_SAVE_CONTEXT, 0) == saves &&
           count_words(p, name, WORD_PUSH_CONTEXT_FRAME, 0) == saves &&
           count_words(p, name, WORD_POP_CONTEXT_FRAME, 0) == saves;
}
#endif

#if defined(__aarch64__)
static bool
computes_no_address(Program *p, const char *name)
{
    u32 frame = count_words(p, name, WORD_ENTER_FRAME, 0) + count_words(p, name, WORD_LEAVE_FRAME, 0);
    return count_words(p, name, WORD_ADD_IMM, ADD_IMM_FIELDS) == frame;
}
#else
static bool
computes_no_address(Program *p, const char *name)
{
    for (const u8 *at = fn(p, name); at[0] != 0x0F || at[1] != 0xB9; at++) {
        if (at[0] == 0x8D) {
            return false;
        }
    }
    return true;
}
#endif

TEST_CASE(hidden_context)
{
    Program p;
    REQUIRE(build_passing(&p, HIDDEN_CONTEXT));
    native_replace(&p.n, decl_named(&p, "h"), (void *)c_h);
    native_replace(&p.n, decl_named(&p, "hw"), (void *)c_hw);
    native_replace(&p.n, decl_named(&p, "hs"), (void *)c_hs);
    native_replace(&p.n, decl_named(&p, "hf"), (void *)c_hf);
    native_replace(&p.n, decl_named(&p, "h7"), (void *)c_h7);

    REQUIRE_ARM64_CODE(keeps_context(&p, "once", 0));
    REQUIRE_ARM64_CODE(keeps_context(&p, "twice", 1));
    REQUIRE_ARM64_CODE(keeps_context(&p, "nested", 1));
    REQUIRE_ARM64_CODE(keeps_context(&p, "looped", 1));
    REQUIRE_ARM64_CODE(keeps_context(&p, "evens", 1));
    REQUIRE_ARM64_CODE(keeps_context(&p, "arms", 1));
    REQUIRE_ARM64_CODE(keeps_context(&p, "mixed", 3));
    REQUIRE_ARM64_CODE(keeps_context(&p, "seven", 0));
    REQUIRE_ARM64_CODE(count_words(&p, "seven", WORD_MOV_X, MOV_REGS) == 0);

    lost_contexts = 0;
    for (int64_t x = 0; x < 20; x++) {
        int64_t evens = 0;
        for (int64_t i = 0; i < x; i += 2) {
            evens += 3 * i + 1;
        }
        REQUIRE(((I1 *)fn(&p, "once"))(CONTEXT, x) == 3 * x + 2);
        REQUIRE(((I1 *)fn(&p, "twice"))(CONTEXT, x) == 6 * x + 5);
        REQUIRE(((I1 *)fn(&p, "nested"))(CONTEXT, x) == 9 * x + 4);
        REQUIRE(((I1 *)fn(&p, "looped"))(CONTEXT, x) == 3 * x * (x - 1) / 2 + x);
        REQUIRE(((I1 *)fn(&p, "evens"))(CONTEXT, x) == evens);
        REQUIRE(((I1 *)fn(&p, "arms"))(CONTEXT, x) == (x > 0 ? 3 * x + 1 : 2));
        REQUIRE(((I1 *)fn(&p, "arms"))(CONTEXT, -x) == (x > 0 ? 6 * x + 2 : 2));
        REQUIRE(((I1 *)fn(&p, "chain"))(CONTEXT, x) == 9 * x + 7);
        REQUIRE(((I1 *)fn(&p, "mixed"))(CONTEXT, x) == 8 * x + 480);
        REQUIRE(((I1 *)fn(&p, "spreads"))(CONTEXT, x) == 3333 * x + 31741);
        CW w = ((CW(*)(void *, int64_t))fn(&p, "spread"))(CONTEXT, x);
        REQUIRE(w.a == 3 * x + 1 && w.b == 3 * x + 4 && w.c == 3 * x + 7);
        REQUIRE(((I1 *)fn(&p, "valued"))(CONTEXT, x) == (x > 3 ? 6 * x + 5 : 6 * x + 7));
        w = ((CW(*)(void *, int64_t))fn(&p, "widened"))(CONTEXT, x);
        REQUIRE(x > 3 ? w.a == x + 9 && w.b == 40 && w.c == -6 : w.a == x + 11 && w.b == 60 && w.c == -8);
    }
    REQUIRE(lost_contexts == 0);
    REQUIRE(((S7 *)fn(&p, "seven"))(CONTEXT, 1, 2, 3, 4, 5, 6, -7) == 42);
    release_program(&p);
    return true;
}

#ifdef __APPLE__
#define STDERR_NAME "__stderrp"
#else
#define STDERR_NAME "stderr"
#endif

static const char CALLS_INTO_C
    [] = "struct P { x: int, y: int }\n"
         "struct W { a: int, b: int, c: int }\n"
         "\n"
         "const table := W.{ 7, 8, 9 }\n"
         "\n"
         "extern fn labs(x: i64) -> i64\n"
         "extern fn memset(p: *[8]u8, c: i32, n: u64) -> *[8]u8\n"
         "extern fn strlen(s: [*]u8) -> u64\n"
         "extern fn atoi(s: cstring) -> i32\n"
         "extern fn chibi_c_eight(a: int, b: int, c: int, d: int, e: int, f: int, g: int, h: "
         "int) -> int\n"
         "extern fn chibi_c_mixed(a: i8, b: f64, c: u16, d: f32, e: i32, f: bool) -> f64\n"
         "extern fn chibi_c_registers(a: i8, b: u16, c: i32, d: bool, e: u32)\n"
         "extern fn chibi_c_u8() -> u8\n"
         "extern fn chibi_c_i8() -> i8\n"
         "extern fn chibi_c_u16() -> u16\n"
         "extern fn chibi_c_i16() -> i16\n"
         "extern fn chibi_c_u32() -> u32\n"
         "extern fn chibi_c_i32() -> i32\n"
         "extern fn chibi_c_bool(x: int) -> bool\n"
         "extern fn chibi_c_point(p: P, k: int) -> P\n"
         "extern fn chibi_c_scribble(w: W) -> int\n"
         "extern fn chibi_c_wide(k: int) -> W\n"
         "\n"
         "pub extern \"chibi_c_*\" {\n"
         "    fn tick()\n"
         "    seen: [5]u64\n"
         "    origin: P\n"
         "}\n"
         "\n"
         "extern \"chibi_c_ticks\" nticks: int\n"
         "extern " STDERR_NAME ": ?*u8\n"
         "\n"
         "fn h(x: int) -> int {\n"
         "    return x\n"
         "}\n"
         "\n"
         "fn after_c(x: int) -> int {\n"
         "    return h(labs(x)) + 1\n"
         "}\n"
         "\n"
         "fn only_c(x: int) -> int {\n"
         "    return labs(x) + labs(x - 10)\n"
         "}\n"
         "\n"
         "fn c_in_loop(n: int) -> int {\n"
         "    s := 0\n"
         "    for i in 0..n {\n"
         "        s += labs(i - 5)\n"
         "    }\n"
         "    return s\n"
         "}\n"
         "\n"
         "fn h_in_loop(n: int) -> int {\n"
         "    s := 0\n"
         "    for i in 0..n {\n"
         "        s += h(labs(i - 3))\n"
         "    }\n"
         "    return s\n"
         "}\n"
         "\n"
         "fn h_then_c(x: int) -> int {\n"
         "    return h(x) + labs(x - 100)\n"
         "}\n"
         "\n"
         "fn eight(x: int) -> int {\n"
         "    return chibi_c_eight(x + 1, x * 2, x - 3, 4, x + 5, 6, x * 7, x + 8)\n"
         "}\n"
         "\n"
         "fn mixed(x: int) -> f64 {\n"
         "    return chibi_c_mixed(i8(x) - 5, f64(x) * 0.5, u16(x) + 300, f32(x) + 1.5, i32(x) * "
         "-7, x > 3)\n"
         "}\n"
         "\n"
         "fn registers(x: int) {\n"
         "    chibi_c_registers(i8(x) - 10, u16(x) * 1000, i32(x) - 100, x > 2, u32(x) * "
         "200000000)\n"
         "}\n"
         "\n"
         "fn ret_u8() -> u8 {\n"
         "    return chibi_c_u8()\n"
         "}\n"
         "\n"
         "fn ret_i8() -> i8 {\n"
         "    return chibi_c_i8()\n"
         "}\n"
         "\n"
         "fn ret_u16() -> u16 {\n"
         "    return chibi_c_u16()\n"
         "}\n"
         "\n"
         "fn ret_i16() -> i16 {\n"
         "    return chibi_c_i16()\n"
         "}\n"
         "\n"
         "fn ret_u32() -> u32 {\n"
         "    return chibi_c_u32()\n"
         "}\n"
         "\n"
         "fn ret_i32() -> i32 {\n"
         "    return chibi_c_i32()\n"
         "}\n"
         "\n"
         "fn ret_bool(x: int) -> bool {\n"
         "    return chibi_c_bool(x)\n"
         "}\n"
         "\n"
         "fn narrow_math() -> int {\n"
         "    return int(chibi_c_u8() / 3) + int(chibi_c_i8() / 3) * 10 + int(chibi_c_u16() / 7) "
         "+ int(chibi_c_i16() / 3) + int(chibi_c_u32() / 5) + int(chibi_c_i32() / 2)\n"
         "}\n"
         "\n"
         "fn truth(x: int) -> int {\n"
         "    if chibi_c_bool(x) {\n"
         "        return 1\n"
         "    }\n"
         "    return 0\n"
         "}\n"
         "\n"
         "fn point(x: int) -> int {\n"
         "    p := chibi_c_point(P.{ x, x + 1 }, 3)\n"
         "    return p.x * 100 + p.y\n"
         "}\n"
         "\n"
         "fn scribble(x: int) -> int {\n"
         "    w := W.{ x, 2, 3 }\n"
         "    s := chibi_c_scribble(w)\n"
         "    return s * 1000 + w.a + w.b + w.c\n"
         "}\n"
         "\n"
         "fn from_table() -> int {\n"
         "    return chibi_c_scribble(table) * 10000 + chibi_c_scribble(table)\n"
         "}\n"
         "\n"
         "fn literal_length(x: int) -> int {\n"
         "    return int(strlen(\"chibi\")) * 100 + int(strlen(\"\")) + x\n"
         "}\n"
         "\n"
         "fn c_strings(x: int) -> int {\n"
         "    digits: [*]u8 = \"4096\"\n"
         "    k: cstring = \"27\"\n"
         "    return int(atoi(k)) * 10000 + int(atoi(cstring(digits))) + x\n"
         "}\n"
         "\n"
         "fn add_ticks(x: int) -> int {\n"
         "    nticks += x\n"
         "    return nticks\n"
         "}\n"
         "\n"
         "fn seen_at(i: int) -> u64 {\n"
         "    return seen[i]\n"
         "}\n"
         "\n"
         "fn move_origin(x: int) -> int {\n"
         "    origin.x += x\n"
         "    p := &origin\n"
         "    p.y = p.x * 2\n"
         "    return origin.y\n"
         "}\n"
         "\n"
         "fn error_stream() -> ?*u8 {\n"
         "    return " STDERR_NAME "\n"
         "}\n"
         "\n"
         "fn wide(x: int) -> int {\n"
         "    w := chibi_c_wide(x)\n"
         "    return w.a + w.b * 10 + w.c * 100\n"
         "}\n"
         "\n"
         "fn wide_moved(x: int) -> int {\n"
         "    w := chibi_c_wide(x * 2 + 5)\n"
         "    return w.a + w.b * 10 + w.c * 100\n"
         "}\n"
         "\n"
         "fn ticks(n: int) -> int {\n"
         "    for i in 0..n {\n"
         "        tick()\n"
         "    }\n"
         "    return n\n"
         "}\n"
         "\n"
         "fn fill(x: int) -> int {\n"
         "    buf: [8]u8\n"
         "    _ = memset(&buf, i32(x), 8)\n"
         "    s := 0\n"
         "    for b in buf {\n"
         "        s += int(b)\n"
         "    }\n"
         "    return s\n"
         "}\n"
         "\n"
         "struct Hooks { abs: extern fn(x: i64) -> i64, point: extern fn(p: P, k: int) -> P }\n"
         "\n"
         "fn through(f: extern fn(x: i64) -> i64, x: int) -> int {\n"
         "    return f(f(x) - 10)\n"
         "}\n"
         "\n"
         "fn value_eight(x: int) -> int {\n"
         "    f: extern fn(a: int, b: int, c: int, d: int, e: int, f: int, g: int, h: int) -> int = chibi_c_eight\n"
         "    return f(x + 1, x * 2, x - 3, 4, x + 5, 6, x * 7, x + 8)\n"
         "}\n"
         "\n"
         "fn value_mixed(x: int) -> f64 {\n"
         "    f: extern fn(a: i8, b: f64, c: u16, d: f32, e: i32, f: bool) -> f64 = chibi_c_mixed\n"
         "    return f(i8(x) - 5, f64(x) * 0.5, u16(x) + 300, f32(x) + 1.5, i32(x) * -7, x > 3)\n"
         "}\n"
         "\n"
         "fn value_structs(x: int) -> int {\n"
         "    hooks := Hooks.{ .abs = labs, .point = chibi_c_point }\n"
         "    p := hooks.point(P.{ x, x + 1 }, 3)\n"
         "    w: extern fn(k: int) -> W = chibi_c_wide\n"
         "    s: extern fn(w: W) -> int = chibi_c_scribble\n"
         "    v := w(x)\n"
         "    return (p.x * 100 + p.y) * 1000000 + (v.a + v.b * 10 + v.c * 100) + s(W.{ x, 2, 3 }) * 0\n"
         "}\n"
         "\n"
         "fn value_loop(n: int) -> int {\n"
         "    f: extern fn(x: i64) -> i64 = labs\n"
         "    count: extern fn() = tick\n"
         "    s := 0\n"
         "    for i in 0..n {\n"
         "        s += f(i - 5) + through(f, i)\n"
         "        count()\n"
         "    }\n"
         "    return s\n"
         "}\n";

typedef uint64_t R0(void *);
typedef uint64_t R1(void *, int64_t);
typedef void V1(void *, int64_t);
typedef double DI(void *, int64_t);

enum
{
    WORD_MOV_X7 = 0xAA0003E7u,
    MOV_FROM = 0x001F0000u,
};

uint64_t chibi_c_seen[5];
int64_t chibi_c_ticks;
CPoint chibi_c_origin = { 1, 2 };
struct
{
    int32_t value;
    bool present;
} chibi_c_maybe = { 9, true };

int64_t
chibi_c_eight(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, int64_t f, int64_t g, int64_t h)
{
    return a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + 8 * h;
}

double
chibi_c_mixed(int8_t a, double b, uint16_t c, float d, int32_t e, bool f)
{
    return a + b * 2 + c * 3 + d * 4 + e * 5 + (f ? 1000 : 0);
}

void
chibi_c_registers(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e)
{
    chibi_c_seen[0] = a;
    chibi_c_seen[1] = b;
    chibi_c_seen[2] = c;
    chibi_c_seen[3] = d;
    chibi_c_seen[4] = e;
}

uint64_t
chibi_c_u8(void)
{
    return 0xDEADBEEFCAFE0105u;
}

uint64_t
chibi_c_i8(void)
{
    return 0x123456789ABCDE80u;
}

uint64_t
chibi_c_u16(void)
{
    return 0xFFFFFFFFFFFF8001u;
}

uint64_t
chibi_c_i16(void)
{
    return 0x0000000100008000u;
}

uint64_t
chibi_c_u32(void)
{
    return 0xFFFFFFFF80000007u;
}

uint64_t
chibi_c_i32(void)
{
    return 0x00000001FFFFFFF9u;
}

uint64_t
chibi_c_bool(int64_t x)
{
    return 0xFFFFFFFFFFFFFF00u | (uint64_t)(x & 1);
}

CPoint
chibi_c_point(CPoint p, int64_t k)
{
    return (CPoint){ p.x + k, p.y * k };
}

int64_t
chibi_c_scribble(CW w)
{
    int64_t s = w.a + w.b * 10 + w.c * 100;
    volatile CW *v = &w;
    v->a = 900;
    v->b = 800;
    v->c = 700;
    return s;
}

CW
chibi_c_wide(int64_t k)
{
    return (CW){ k, k + 1, k + 2 };
}

typedef struct
{
    struct
    {
        int32_t value;
        bool present;
    } a;
    struct
    {
        uint8_t value;
        bool present;
    } b;
} CMb;

typedef struct
{
    struct
    {
        int32_t value;
        bool present;
    } a;
    struct
    {
        uint8_t value;
        bool present;
    } b;
    struct
    {
        float value;
        bool present;
    } c;
} CMw;

CMw
chibi_c_maybes(CMb m, CMw w, int64_t k)
{
    CMw r = w;
    r.a.present = m.b.present;
    r.a.value = m.b.present ? m.b.value + (int32_t)k : 0;
    if (m.a.present) {
        r.b.value = (uint8_t)(m.a.value * 2);
        r.b.present = true;
    }
    r.c.value = w.c.present ? w.c.value * 2.0f : 0.0f;
    return r;
}

typedef struct
{
    struct
    {
        float value;
        bool present;
    } a;
} CMf;

typedef struct
{
    struct
    {
        double value;
        bool present;
    } a;
} CMd;

CMd
chibi_c_halves(CMf f, CMd d, int64_t k)
{
    CMd r = { { 0.0, false } };
    if (f.a.present || d.a.present) {
        r.a.value = (f.a.present ? (double)f.a.value : 0.0) + (d.a.present ? d.a.value * 2.0 : 0.0) + (double)k;
        r.a.present = true;
    }
    return r;
}

CMf
chibi_c_half(CMd d, int64_t k)
{
    CMf r = { { (float)k * 0.75f, false } };
    if (d.a.present && k % 3 != 0) {
        r.a.value = (float)(d.a.value * 0.5);
        r.a.present = true;
    }
    return r;
}

void
chibi_c_tick(void)
{
    chibi_c_ticks++;
}

static const char *const C_CALL_LIMITS[][2] = {
    { "extern fn chibi_c_nowhere() -> int\n"
      "fn g() -> int {\n"
      "    return chibi_c_nowhere()\n"
      "}\n",
      "an `extern fn` names a C function that is not loaded" },
    { "extern chibi_c_nothing: int\n"
      "fn g() -> int {\n"
      "    return chibi_c_nothing\n"
      "}\n",
      "an `extern` global names a C variable that isn't loaded" },
};

TEST_CASE(calls_into_c)
{
    Program p;
    REQUIRE(build_passing(&p, CALLS_INTO_C));
    native_replace(&p.n, decl_named(&p, "h"), (void *)c_h);

    REQUIRE_ARM64_CODE(keeps_context(&p, "after_c", 1));
    REQUIRE_ARM64_CODE(keeps_context(&p, "only_c", 0));
    REQUIRE_ARM64_CODE(keeps_context(&p, "c_in_loop", 0));
    REQUIRE_ARM64_CODE(keeps_context(&p, "h_in_loop", 1));
    REQUIRE_ARM64_CODE(keeps_context(&p, "h_then_c", 0));
    REQUIRE_ARM64_CODE(keeps_context(&p, "eight", 0));
    REQUIRE_ARM64_CODE(count_words(&p, "eight", WORD_MOV_X7, MOV_FROM) == 0);

    lost_contexts = 0;
    for (int64_t x = 0; x < 20; x++) {
        int64_t around = 0, spread = 0;
        for (int64_t i = 0; i < x; i++) {
            around += llabs(i - 5);
            spread += 3 * llabs(i - 3) + 1;
        }
        REQUIRE(((I1 *)fn(&p, "after_c"))(CONTEXT, -x) == 3 * x + 2);
        REQUIRE(((I1 *)fn(&p, "only_c"))(CONTEXT, x) == x + llabs(x - 10));
        REQUIRE(((I1 *)fn(&p, "c_in_loop"))(CONTEXT, x) == around);
        REQUIRE(((I1 *)fn(&p, "h_in_loop"))(CONTEXT, x) == spread);
        REQUIRE(((I1 *)fn(&p, "h_then_c"))(CONTEXT, x) == 3 * x + 1 + 100 - x);
        REQUIRE(((I1 *)fn(&p, "eight"))(CONTEXT, x) == 70 * x + 133);
        REQUIRE(((DI *)fn(&p, "mixed"))(CONTEXT, x) == -26.0 * (double)x + 901 + (x > 3 ? 1000 : 0));
        REQUIRE(((I1 *)fn(&p, "truth"))(CONTEXT, x) == (x & 1));
        REQUIRE(((R1 *)fn(&p, "ret_bool"))(CONTEXT, x) == (uint64_t)(x & 1));
        REQUIRE(((I1 *)fn(&p, "point"))(CONTEXT, x) == 103 * x + 303);
        REQUIRE(((I1 *)fn(&p, "scribble"))(CONTEXT, x) == 1001 * x + 320005);
        REQUIRE(((I1 *)fn(&p, "wide"))(CONTEXT, x) == 111 * x + 210);
        REQUIRE(((I1 *)fn(&p, "wide_moved"))(CONTEXT, x) == 111 * (2 * x + 5) + 210);
        REQUIRE(((I1 *)fn(&p, "fill"))(CONTEXT, x) == 8 * x);
        REQUIRE(((I1 *)fn(&p, "literal_length"))(CONTEXT, x) == 500 + x);
        REQUIRE(((I1 *)fn(&p, "c_strings"))(CONTEXT, x) == 274096 + x);
        REQUIRE(((I1 *)fn(&p, "value_eight"))(CONTEXT, x) == 70 * x + 133);
        REQUIRE(((DI *)fn(&p, "value_mixed"))(CONTEXT, x) == -26.0 * (double)x + 901 + (x > 3 ? 1000 : 0));
        REQUIRE(((I1 *)fn(&p, "value_structs"))(CONTEXT, x) == (103 * x + 303) * 1000000 + 111 * x + 210);
        int64_t through_sum = 0;
        for (int64_t i = 0; i < x; i++) {
            through_sum += llabs(i - 5) + llabs(i - 10);
        }
        int64_t ticked = chibi_c_ticks;
        REQUIRE(((I1 *)fn(&p, "value_loop"))(CONTEXT, x) == through_sum);
        REQUIRE(chibi_c_ticks == ticked + x);

        ((V1 *)fn(&p, "registers"))(CONTEXT, x);
        REQUIRE((uint32_t)chibi_c_seen[0] == (uint32_t)(int32_t)(int8_t)(x - 10));
        REQUIRE((uint32_t)chibi_c_seen[1] == (uint32_t)(x * 1000));
        REQUIRE((uint32_t)chibi_c_seen[2] == (uint32_t)(int32_t)(x - 100));
        REQUIRE((uint32_t)chibi_c_seen[3] == (uint32_t)(x > 2));
        REQUIRE((uint32_t)chibi_c_seen[4] == (uint32_t)(x * 200000000u));

        int64_t before = chibi_c_ticks;
        REQUIRE(((I1 *)fn(&p, "ticks"))(CONTEXT, x) == x);
        REQUIRE(chibi_c_ticks == before + x);

        before = chibi_c_ticks;
        REQUIRE(((I1 *)fn(&p, "add_ticks"))(CONTEXT, x) == before + x);
        REQUIRE(chibi_c_ticks == before + x);
        REQUIRE(((R1 *)fn(&p, "seen_at"))(CONTEXT, x % 5) == chibi_c_seen[x % 5]);

        int64_t origin = chibi_c_origin.x + x;
        REQUIRE(((I1 *)fn(&p, "move_origin"))(CONTEXT, x) == 2 * origin);
        REQUIRE(chibi_c_origin.x == origin && chibi_c_origin.y == 2 * origin);

    }
    REQUIRE(lost_contexts == 0);
    REQUIRE(((R0 *)fn(&p, "error_stream"))(CONTEXT) == (uint64_t)(uintptr_t)stderr);

    REQUIRE(((R0 *)fn(&p, "ret_u8"))(CONTEXT) == 0x05u);
    REQUIRE(((R0 *)fn(&p, "ret_i8"))(CONTEXT) == 0xFFFFFF80u);
    REQUIRE(((R0 *)fn(&p, "ret_u16"))(CONTEXT) == 0x8001u);
    REQUIRE(((R0 *)fn(&p, "ret_i16"))(CONTEXT) == 0xFFFF8000u);
    REQUIRE(((R0 *)fn(&p, "ret_u32"))(CONTEXT) == 0x80000007u);
    REQUIRE(((R0 *)fn(&p, "ret_i32"))(CONTEXT) == 0xFFFFFFF9u);
    REQUIRE(((I0 *)fn(&p, "narrow_math"))(CONTEXT) == 429490068);
    REQUIRE(((I0 *)fn(&p, "from_table"))(CONTEXT) == 9870987);
    REQUIRE(((I0 *)fn(&p, "from_table"))(CONTEXT) == 9870987);
    release_program(&p);

    for (size_t k = 0; k < sizeof C_CALL_LIMITS / sizeof C_CALL_LIMITS[0]; k++) {
        REQUIRE(check_text(&p, C_CALL_LIMITS[k][0], false, false));
        REQUIRE(!jit_compile(&p.n, &p.c, CONVENTION_HOST, 0) && strcmp(p.n.error, C_CALL_LIMITS[k][1]) == 0);
        release_program(&p);
    }
    return true;
}

static const char STACK_ARGUMENTS[] =
    "struct P { a: int, b: int }\n"
    "struct V3 { x: f32, y: f32, z: f32 }\n"
    "struct W { a: int, b: int, c: int }\n"
    "\n"
    "const table := W.{ 4, 5, 6 }\n"
    "\n"
    "extern fn chibi_c_twelve(a: int, b: int, c: int, d: int, e: int, f: int, g: int, h: i8, i: "
    "u16, j: i32, k: bool, l: int) -> int\n"
    "extern fn chibi_c_structs(a: int, b: int, c: int, d: int, e: int, f: int, g: int, p: P, q: "
    "P, r: int) -> int\n"
    "extern fn chibi_c_floats(a: f64, b: f64, c: f64, d: f64, e: f64, f: f64, s: V3, t: f32, n: "
    "int, u: f64) -> f64\n"
    "extern fn chibi_c_last_w(a: int, b: int, c: int, d: int, e: int, f: int, g: int, h: int, w: "
    "W) -> int\n"
    "extern fn chibi_c_sum_w(w: W) -> int\n"
    "extern fn chibi_c_probe(a: int, b: int, c: int, d: int, e: int, f: int, g: int, h: int, i: "
    "i8, j: i16, k: i32, l: i8, m: int, n: u8) -> int\n"
    "extern fn chibi_c_fprobe(a: f64, b: f64, c: f64, d: f64, e: f64, f: f64, g: f64, h: f64, i: "
    "f32, j: f64, k: f32, l: f32) -> int\n"
    "\n"
    "fn id(x: int) -> int {\n"
    "    return x\n"
    "}\n"
    "\n"
    "fn twelve(a: int, b: int, c: int, d: int, e: int, f: int, g: int, h: i8, i: u16, j: i32, k: "
    "bool, l: int) -> int {\n"
    "    s := a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + 8 * int(h) + 9 * int(i) + 10 * "
    "int(j) + 12 * l\n"
    "    if k {\n"
    "        s += 1000\n"
    "    }\n"
    "    return s\n"
    "}\n"
    "\n"
    "fn kept(a: int, b: int, c: int, d: int, e: int, f: int, g: int, h: i8, i: u16, j: i32, k: "
    "bool, l: int) -> int {\n"
    "    s := id(a) + id(8 * int(h))\n"
    "    s += 9 * int(i) + 10 * int(j) + 12 * l\n"
    "    if k {\n"
    "        s += 1000\n"
    "    }\n"
    "    return s + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g\n"
    "}\n"
    "\n"
    "fn structs(a: int, b: int, c: int, d: int, e: int, f: int, p: P, q: P, r: int) -> int {\n"
    "    return a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * p.a + 8 * p.b + 9 * q.a + 10 * q.b "
    "+ 11 * r\n"
    "}\n"
    "\n"
    "fn hfa(a: f64, b: f64, c: f64, d: f64, e: f64, f: f64, s: V3, t: f32, n: int, u: f64) -> f64 "
    "{\n"
    "    return a + 2.0 * b + 3.0 * c + 4.0 * d + 5.0 * e + 6.0 * f + 7.0 * f64(s.x) + 8.0 * "
    "f64(s.y) + 9.0 * f64(s.z) + 10.0 * f64(t) + 11.0 * f64(n) + 12.0 * u\n"
    "}\n"
    "\n"
    "fn slice_at_seven(a: int, b: int, c: int, d: int, e: int, f: int, xs: []int, y: int) -> int "
    "{\n"
    "    return a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 100 * xs[0] + 1000 * xs.len + 10000 * y\n"
    "}\n"
    "\n"
    "fn big_last(a: int, b: int, c: int, d: int, e: int, f: int, g: int, w: W) -> int {\n"
    "    return a + 7 * g + 10 * w.a + 100 * w.b + 1000 * w.c\n"
    "}\n"
    "\n"
    "fn alias_last(q: *W, b: int, c: int, d: int, e: int, f: int, g: int, w: W) -> int {\n"
    "    q.a = 1000\n"
    "    return w.a + b + g\n"
    "}\n"
    "\n"
    "fn eight(a: int, b: int, c: int, d: int, e: int, f: int, g: int, h: int) -> int {\n"
    "    return a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + 8 * h\n"
    "}\n"
    "\n"
    "fn many(a0: int, a1: int, a2: int, a3: int, a4: int, a5: int, a6: int, a7: int, a8: int, a9: "
    "int, a10: int, a11: int, a12: int, a13: int, a14: int, a15: int, a16: int, a17: int, a18: "
    "int, a19: int, a20: int, a21: int, a22: int, a23: int, a24: int, a25: int, a26: int, a27: "
    "int, a28: int, a29: int, a30: int, a31: int, a32: int, w: W) -> int {\n"
    "    return a0 + 2 * a7 + 3 * a31 + 4 * a32 + 5 * w.a + 6 * w.c\n"
    "}\n"
    "\n"
    "fn struct_tail(a: int, b: int, c: int, d: int, e: int, f: int, p: P, q: P) -> int {\n"
    "    return a + 2 * f + 3 * p.a + 4 * p.b + 5 * q.a + 6 * q.b\n"
    "}\n"
    "\n"
    "fn pinned(a: int, b: int, c: int, d: int, e: int, f: int, g: int, h: i8, k: i16) -> int {\n"
    "    s := 0\n"
    "    for i in 0..3 {\n"
    "        s += id(int(h)) + int(k) * i\n"
    "    }\n"
    "    return s + a + 2 * g\n"
    "}\n"
    "\n"
    "fn call_eight(x: int) -> int {\n"
    "    return eight(x, 1, 2, 3, 4, 5, 6, x * 2)\n"
    "}\n"
    "\n"
    "fn call_twelve(x: int) -> int {\n"
    "    w := W.{ x, x + 1, x + 2 }\n"
    "    t := twelve(x, x + 1, x - 2, 3, x * 4, 5, x + 6, i8(x) - 7, u16(x) * 300, i32(x) * -9, x "
    "> 3, x * 11)\n"
    "    k := kept(x, x + 1, x - 2, 3, x * 4, 5, x + 6, i8(x) - 7, u16(x) * 300, i32(x) * -9, x > "
    "3, x * 11)\n"
    "    return t + k + w.a + w.c\n"
    "}\n"
    "\n"
    "fn call_c_twelve(x: int) -> int {\n"
    "    return chibi_c_twelve(x, x + 1, x - 2, 3, x * 4, 5, x + 6, i8(x) - 7, u16(x) * 300, "
    "i32(x) * -9, x > 3, x * 11)\n"
    "}\n"
    "\n"
    "fn call_structs(x: int) -> int {\n"
    "    return structs(x, 1, 2, 3, 4, 5, P.{ x, x + 1 }, P.{ 7, x * 2 }, x - 1)\n"
    "}\n"
    "\n"
    "fn call_c_structs(x: int) -> int {\n"
    "    return chibi_c_structs(x, 1, 2, 3, 4, 5, 6, P.{ x, x + 1 }, P.{ 7, x * 2 }, x - 1)\n"
    "}\n"
    "\n"
    "fn call_hfa(x: int) -> f64 {\n"
    "    return hfa(f64(x), 1.5, 2.0, 3.0, 4.0, 5.0, V3.{ f32(x), 0.5, 0.25 }, f32(x) * 2.0, x + 3, "
    "0.125)\n"
    "}\n"
    "\n"
    "fn call_c_floats(x: int) -> f64 {\n"
    "    return chibi_c_floats(f64(x), 1.5, 2.0, 3.0, 4.0, 5.0, V3.{ f32(x), 0.5, 0.25 }, f32(x) * "
    "2.0, x + 3, 0.125)\n"
    "}\n"
    "\n"
    "fn call_slice(xs: []int, x: int) -> int {\n"
    "    return slice_at_seven(x, 1, 2, 3, 4, 5, xs, x + 7)\n"
    "}\n"
    "\n"
    "fn call_big(x: int) -> int {\n"
    "    w := W.{ x, x + 1, x + 2 }\n"
    "    return big_last(1, 2, 3, 4, 5, 6, x, w) + big_last(1, 2, 3, 4, 5, 6, 7, table)\n"
    "}\n"
    "\n"
    "fn call_alias(x: int) -> int {\n"
    "    w := W.{ x, 2, 3 }\n"
    "    r := alias_last(&w, 1, 2, 3, 4, 5, 6, w)\n"
    "    return r * 10000 + w.a\n"
    "}\n"
    "\n"
    "fn call_c_last_w(x: int) -> int {\n"
    "    w := W.{ x, x + 1, x + 2 }\n"
    "    return chibi_c_last_w(1, 2, 3, 4, 5, 6, 7, x, w) + w.a\n"
    "}\n"
    "\n"
    "fn call_c_sum_w(x: int) -> int {\n"
    "    v := W.{ x, x + 1, x + 2 }\n"
    "    w := W.{ 5, x * 3, 7 }\n"
    "    s := chibi_c_sum_w(w)\n"
    "    s += 1000 * v.a + 10000 * v.b + 100000 * v.c\n"
    "    s += chibi_c_sum_w(v)\n"
    "    return s + 1000 * w.a + 10000 * w.b + 100000 * w.c\n"
    "}\n"
    "\n"
    "fn late_w(p: P, a1: int, a2: int, a3: int, a4: int, a5: int, a6: int, a7: int, a8: int, a9: int, "
    "a10: int, a11: int, a12: int, a13: int, a14: int, a15: int, a16: int, a17: int, a18: int, a19: int, "
    "a20: int, a21: int, a22: int, a23: int, a24: int, a25: int, a26: int, a27: int, a28: int, a29: int, "
    "a30: int, a31: int, w: W) -> int {\n"
    "    return p.a + 10 * p.b + 100 * w.a + 1000 * w.c + a1 + a31\n"
    "}\n"
    "\n"
    "fn call_late_w(x: int) -> int {\n"
    "    return late_w(.{ x, x + 1 }, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, "
    "20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, .{ x + 2, 0, x + 3 })\n"
    "}\n"
    "\n"
    "fn call_many(x: int) -> int {\n"
    "    return many(x, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, "
    "22, 23, 24, 25, 26, 27, 28, 29, 30, 31, x + 32, W.{ x, 0, x * 2 })\n"
    "}\n"
    "\n"
    "fn call_struct_tail(x: int) -> int {\n"
    "    return struct_tail(x, 1, 2, 3, 4, 5, P.{ x, x + 1 }, P.{ 7, x * 2 })\n"
    "}\n"
    "\n"
    "fn call_pinned(x: int) -> int {\n"
    "    return pinned(x, 1, 2, 3, 4, 5, 6, i8(x) - 7, i16(x) * -100)\n"
    "}\n"
    "\n"
    "fn probe(x: int) -> int {\n"
    "    return chibi_c_probe(1, 2, 3, 4, 5, 6, 7, 8, i8(x) - 3, i16(x) * -100, i32(x) * 100000, "
    "i8(x), x * 1000000000000, u8(x) + 200)\n"
    "}\n"
    "\n"
    "fn fprobe(x: int) -> int {\n"
    "    return chibi_c_fprobe(1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, f32(x) + 0.5, f64(x) * 0.25, "
    "f32(x) - 1.5, 2.75)\n"
    "}\n";

typedef int64_t T12(void *, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int8_t, uint16_t, int32_t, bool, int64_t);
typedef int64_t T12A(void *, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, uint64_t, uint64_t, uint64_t);
typedef int64_t TS(void *, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, CPoint, CPoint, int64_t);
typedef double TH(void *, double, double, double, double, double, double, CV3, float, int64_t, double);
typedef double THA(void *, double, double, double, double, double, double, double, double, double, double, int64_t, double);
typedef int64_t TL(void *, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, Slice, int64_t);
typedef int64_t TW(void *, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, const CW *);
typedef int64_t TSI(void *, Slice, int64_t);
typedef int64_t TST(void *, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, CPoint, CPoint);
typedef int64_t TPN(void *, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int8_t, int16_t);

uint64_t chibi_c_words[13];

static int64_t
twelve_value(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, int64_t f, int64_t g, int8_t h, uint16_t i, int32_t j, bool k, int64_t l)
{
    return a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + 8 * h + 9 * i + 10 * (int64_t)j + 12 * l + (k ? 1000 : 0);
}

int64_t
chibi_c_twelve(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, int64_t f, int64_t g, int8_t h, uint16_t i, int32_t j, bool k, int64_t l)
{
    return twelve_value(a, b, c, d, e, f, g, h, i, j, k, l);
}

int64_t
chibi_c_structs(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, int64_t f, int64_t g, CPoint p, CPoint q, int64_t r)
{
    return a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + 8 * p.x + 9 * p.y + 10 * q.x + 11 * q.y + 12 * r;
}

static double
floats_value(double a, double b, double c, double d, double e, double f, CV3 s, float t, int64_t n, double u)
{
    return a + 2.0 * b + 3.0 * c + 4.0 * d + 5.0 * e + 6.0 * f + 7.0 * s.x + 8.0 * s.y + 9.0 * s.z + 10.0 * t + 11.0 * (double)n + 12.0 * u;
}

double
chibi_c_floats(double a, double b, double c, double d, double e, double f, CV3 s, float t, int64_t n, double u)
{
    return floats_value(a, b, c, d, e, f, s, t, n, u);
}

int64_t
chibi_c_last_w(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, int64_t f, int64_t g, int64_t h, CW w)
{
    int64_t s = a + b + c + d + e + f + g + 8 * h + 10 * w.a + 100 * w.b + 1000 * w.c;
    volatile CW *v = &w;
    v->a = 900;
    v->b = 800;
    v->c = 700;
    return s;
}

int64_t
chibi_c_sum_w(CW w)
{
    int64_t s = w.a + 10 * w.b + 100 * w.c;
    volatile CW *v = &w;
    v->a = 900;
    v->b = 800;
    v->c = 700;
    return s;
}

int64_t
chibi_c_probe(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, int64_t f, int64_t g, int64_t h, uint64_t s0, uint64_t s1, uint64_t s2, uint64_t s3, uint64_t s4, uint64_t s5)
{
    uint64_t s[6] = { s0, s1, s2, s3, s4, s5 };
    memcpy(chibi_c_words, s, sizeof s);
    return a + b + c + d + e + f + g + h;
}

int64_t
chibi_c_fprobe(double a, double b, double c, double d, double e, double f, double g, double h, double s0, double s1, double s2, double s3)
{
    double s[4] = { s0, s1, s2, s3 };
    memcpy(chibi_c_words, s, sizeof s);
    return (int64_t)(a + b + c + d + e + f + g + h);
}

static float
low_float(uint64_t w)
{
    float f;
    uint32_t bits = (uint32_t)w;
    memcpy(&f, &bits, sizeof f);
    return f;
}

static float
high_float(uint64_t w)
{
    return low_float(w >> 32);
}

static double
word_double(uint64_t w)
{
    double d;
    memcpy(&d, &w, sizeof d);
    return d;
}

#if defined(__aarch64__)
static uint64_t
float_pair(float lo, float hi)
{
    uint32_t a, b;
    memcpy(&a, &lo, sizeof a);
    memcpy(&b, &hi, sizeof b);
    return a | (uint64_t)b << 32;
}
#endif

static int64_t
many_value(int64_t x)
{
    return 22 * x + 235;
}

static bool
chibi_calls_agree(Program *p, int64_t x)
{
    int8_t h = (int8_t)(x - 7);
    uint16_t i = (uint16_t)(x * 300);
    int32_t j = (int32_t)x * -9;
    int64_t t = twelve_value(x, x + 1, x - 2, 3, x * 4, 5, x + 6, h, i, j, x > 3, x * 11);
    int64_t xs[3] = { x * 5, 1, 2 };
    Slice s = { xs, 3 };
    CV3 v = { (float)x, 0.5f, 0.25f };
    double hfa = floats_value((double)x, 1.5, 2.0, 3.0, 4.0, 5.0, v, (float)x * 2.0f, x + 3, 0.125);
    int64_t structs = x + 2 + 6 + 12 + 20 + 30 + 7 * x + 8 * (x + 1) + 63 + 20 * x + 11 * (x - 1);
    int64_t sliced = x + 2 + 6 + 12 + 20 + 30 + 500 * x + 3000 + 10000 * (x + 7);
    int64_t big = 1 + 7 * x + 10 * x + 100 * (x + 1) + 1000 * (x + 2) + 1 + 49 + 40 + 500 + 6000;
    return ((I1 *)fn(p, "call_eight"))(CONTEXT, x) == 17 * x + 112 &&
           ((I1 *)fn(p, "call_twelve"))(CONTEXT, x) == 2 * t + 2 * x + 2 &&
           ((I1 *)fn(p, "call_structs"))(CONTEXT, x) == structs &&
           ((DI *)fn(p, "call_hfa"))(CONTEXT, x) == hfa &&
           ((TSI *)fn(p, "call_slice"))(CONTEXT, s, x) == sliced &&
           ((I1 *)fn(p, "call_big"))(CONTEXT, x) == big &&
           ((I1 *)fn(p, "call_alias"))(CONTEXT, x) == (x + 7) * 10000 + 1000 &&
           ((I1 *)fn(p, "call_many"))(CONTEXT, x) == many_value(x) &&
           ((I1 *)fn(p, "call_late_w"))(CONTEXT, x) == 1111 * x + 3242 &&
           ((I1 *)fn(p, "call_struct_tail"))(CONTEXT, x) == 20 * x + 49 &&
           ((I1 *)fn(p, "call_pinned"))(CONTEXT, x) == -296 * x - 9;
}

static bool
probes_agree(Program *p, int64_t x, Convention convention)
{
    bool ok = ((I1 *)fn(p, "probe"))(CONTEXT, x) == 36;
    if (convention == CONVENTION_APPLE) {
        ok &= (int8_t)chibi_c_words[0] == x - 3 && (int16_t)(chibi_c_words[0] >> 16) == x * -100 &&
              (int32_t)(chibi_c_words[0] >> 32) == x * 100000 && (int8_t)chibi_c_words[1] == x &&
              (int64_t)chibi_c_words[2] == x * 1000000000000 && (uint8_t)chibi_c_words[3] == x + 200;
    } else {
        ok &= (int8_t)chibi_c_words[0] == x - 3 && (int16_t)chibi_c_words[1] == x * -100 &&
              (int32_t)chibi_c_words[2] == x * 100000 && (int8_t)chibi_c_words[3] == x &&
              (int64_t)chibi_c_words[4] == x * 1000000000000 && (uint8_t)chibi_c_words[5] == x + 200;
    }

    ok &= ((I1 *)fn(p, "fprobe"))(CONTEXT, x) == 36;
    ok &= low_float(chibi_c_words[0]) == (float)x + 0.5f && word_double(chibi_c_words[1]) == (double)x * 0.25 &&
          low_float(chibi_c_words[2]) == (float)x - 1.5f;
    if (convention == CONVENTION_APPLE) {
        ok &= high_float(chibi_c_words[2]) == 2.75f;
    } else {
        ok &= low_float(chibi_c_words[3]) == 2.75f;
    }
    return ok;
}

static const char OPTIONAL_C_CALLS[] =
    "struct Mb { a: ?i32, b: ?u8 }\n"
    "struct Mw { a: ?i32, b: ?u8, c: ?f32 }\n"
    "struct Mf { a: ?f32 }\n"
    "struct Md { a: ?f64 }\n"
    "\n"
    "extern fn chibi_c_maybes(m: Mb, w: Mw, k: int) -> Mw\n"
    "extern fn chibi_c_halves(f: Mf, d: Md, k: int) -> Md\n"
    "extern fn chibi_c_half(d: Md, k: int) -> Mf\n"
    "\n"
    "extern chibi_c_maybe: ?i32\n"
    "\n"
    "fn swap_maybe(x: int) -> int {\n"
    "    v := int(chibi_c_maybe ?\? -1)\n"
    "    if x % 3 != 0 {\n"
    "        chibi_c_maybe = i32(x)\n"
    "    } else {\n"
    "        chibi_c_maybe = nil\n"
    "    }\n"
    "    return v\n"
    "}\n"
    "\n"
    "fn maybes(x: int) -> int {\n"
    "    m: Mb\n"
    "    if x % 2 == 0 {\n"
    "        m.a = i32(x)\n"
    "    }\n"
    "    if x % 3 != 0 {\n"
    "        m.b = u8(x & 127)\n"
    "    }\n"
    "    w := Mw.{ .b = 3 }\n"
    "    if x > 2 {\n"
    "        w.c = f32(x)\n"
    "    }\n"
    "    r := chibi_c_maybes(m, w, x)\n"
    "    return int(r.a ?\? -1) * 10000 + int(r.b ?\? 7) * 100 + int((r.c ?\? 9.0) * 2.0)\n"
    "}\n"
    "\n"
    "fn halves(x: int) -> int {\n"
    "    f: Mf\n"
    "    if x % 2 == 0 {\n"
    "        f.a = f32(x) * 0.5\n"
    "    }\n"
    "    d := Md.{ if x > 3 then f64(x) * 0.25 else nil }\n"
    "    r := chibi_c_halves(f, d, x)\n"
    "    h := chibi_c_half(r, x)\n"
    "    h2 := chibi_c_half(r, x + 3)\n"
    "    t := int((r.a ?\? -1.0) * 4.0) * 1000 + int((h.a ?\? -2.0) * 4.0)\n"
    "    return t + (if h.a != h2.a then 1000000000 else 0)\n"
    "}\n";

TEST_CASE(optional_c_calls)
{
    Program p;
    REQUIRE(build(&p, OPTIONAL_C_CALLS));
    for (int64_t x = 0; x < 20; x++) {
        int64_t maybe = chibi_c_maybe.present ? chibi_c_maybe.value : -1;
        REQUIRE(((I1 *)fn(&p, "swap_maybe"))(CONTEXT, x) == maybe);
        REQUIRE(chibi_c_maybe.present == (x % 3 != 0));
        REQUIRE(!chibi_c_maybe.present || chibi_c_maybe.value == x);

        int64_t ra = x % 3 != 0 ? (x & 127) + x : -1;
        int64_t rb = x % 2 == 0 ? (uint8_t)(x * 2) : 3;
        int64_t rc = x > 2 ? 4 * x : 18;
        REQUIRE(((I1 *)fn(&p, "maybes"))(CONTEXT, x) == ra * 10000 + rb * 100 + rc);

        bool present = x % 2 == 0 || x > 3;
        double sum = (x % 2 == 0 ? (double)x * 0.5 : 0.0) + (x > 3 ? (double)x * 0.5 : 0.0) + (double)x;
        int64_t whole = present ? (int64_t)(sum * 4.0) : -4;
        int64_t half = present && x % 3 != 0 ? (int64_t)((float)(sum * 0.5) * 4.0f) : -8;
        REQUIRE(((I1 *)fn(&p, "halves"))(CONTEXT, x) == whole * 1000 + half);
    }
    release_program(&p);
    return true;
}

TEST_CASE(stack_arguments)
{
    Program p;
    REQUIRE(build(&p, STACK_ARGUMENTS));
    REQUIRE_ARM64_CODE(count_words(&p, "twelve", WORD_PUSH_CONTEXT_FRAME, 0) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "twelve", WORD_SAVE_CONTEXT, 0) == 0);
    REQUIRE_ARM64_CODE(count_words(&p, "kept", WORD_PUSH_CONTEXT_FRAME, 0) == 1);

    for (int64_t x = 0; x < 20; x++) {
        int8_t h = (int8_t)(x - 7);
        uint16_t i = (uint16_t)(x * 300);
        int32_t j = (int32_t)x * -9;
        int64_t t = twelve_value(x, x + 1, x - 2, 3, x * 4, 5, x + 6, h, i, j, x > 3, x * 11);
        REQUIRE(((T12 *)fn(&p, "twelve"))(CONTEXT, x, x + 1, x - 2, 3, x * 4, 5, x + 6, h, i, j, x > 3, x * 11) == t);
        REQUIRE(((T12 *)fn(&p, "kept"))(CONTEXT, x, x + 1, x - 2, 3, x * 4, 5, x + 6, h, i, j, x > 3, x * 11) == t);
        REQUIRE(((I1 *)fn(&p, "call_c_twelve"))(CONTEXT, x) == t);

        CPoint a = { x, x + 1 }, b = { 7, x * 2 };
        int64_t structs = x + 2 + 6 + 12 + 20 + 30 + 7 * x + 8 * (x + 1) + 63 + 20 * x + 11 * (x - 1);
        REQUIRE(((TS *)fn(&p, "structs"))(CONTEXT, x, 1, 2, 3, 4, 5, a, b, x - 1) == structs);
        REQUIRE(((I1 *)fn(&p, "call_c_structs"))(CONTEXT, x) == x + 112 + 8 * x + 9 * (x + 1) + 70 + 22 * x + 12 * (x - 1));
        REQUIRE(((TST *)fn(&p, "struct_tail"))(CONTEXT, x, 1, 2, 3, 4, 5, a, b) == 20 * x + 49);
        REQUIRE(((TPN *)fn(&p, "pinned"))(CONTEXT, x, 1, 2, 3, 4, 5, 6, (int8_t)(x - 7), (int16_t)(x * -100)) == -296 * x - 9);

        CV3 v = { (float)x, 0.5f, 0.25f };
        double hfa = floats_value((double)x, 1.5, 2.0, 3.0, 4.0, 5.0, v, (float)x * 2.0f, x + 3, 0.125);
        REQUIRE(((TH *)fn(&p, "hfa"))(CONTEXT, (double)x, 1.5, 2.0, 3.0, 4.0, 5.0, v, (float)x * 2.0f, x + 3, 0.125) == hfa);
        REQUIRE(((DI *)fn(&p, "call_c_floats"))(CONTEXT, x) == hfa);

        int64_t xs[3] = { x * 5, 1, 2 };
        Slice s = { xs, 3 };
        int64_t sliced = x + 2 + 6 + 12 + 20 + 30 + 500 * x + 3000 + 10000 * (x + 7);
        REQUIRE(((TL *)fn(&p, "slice_at_seven"))(CONTEXT, x, 1, 2, 3, 4, 5, s, x + 7) == sliced);

        CW w = { x, x + 1, x + 2 };
        REQUIRE(((TW *)fn(&p, "big_last"))(CONTEXT, 1, 2, 3, 4, 5, 6, x, &w) == 1 + 7 * x + 10 * x + 100 * (x + 1) + 1000 * (x + 2));
        REQUIRE(((I1 *)fn(&p, "call_c_last_w"))(CONTEXT, x) == 28 + 8 * x + 10 * x + 100 * (x + 1) + 1000 * (x + 2) + x);

        int64_t five = 5 + 30 * x + 700, kept = 1000 * x + 10000 * (x + 1) + 100000 * (x + 2);
        int64_t sum = x + 10 * (x + 1) + 100 * (x + 2), rest = 5000 + 30000 * x + 700000;
        REQUIRE(((I1 *)fn(&p, "call_c_sum_w"))(CONTEXT, x) == five + kept + sum + rest);

        REQUIRE(chibi_calls_agree(&p, x));

        REQUIRE(probes_agree(&p, x, CONVENTION_HOST));
    }
    release_program(&p);

#if defined(__aarch64__)
    REQUIRE(check_text(&p, STACK_ARGUMENTS, false, false));
    REQUIRE(jit_compile(&p.n, &p.c, CONVENTION_APPLE, 0));
    for (int64_t x = 0; x < 20; x++) {
        REQUIRE(chibi_calls_agree(&p, x));

        int8_t h = (int8_t)(x - 7);
        uint16_t i = (uint16_t)(x * 300);
        int32_t j = (int32_t)x * -9;
        int64_t t = twelve_value(x, x + 1, x - 2, 3, x * 4, 5, x + 6, h, i, j, x > 3, x * 11);
        uint64_t packed = (uint8_t)h | (uint64_t)i << 16 | (uint64_t)(uint32_t)j << 32;
        REQUIRE(((T12A *)fn(&p, "twelve"))(CONTEXT, x, x + 1, x - 2, 3, x * 4, 5, x + 6, packed, x > 3, (uint64_t)(x * 11)) == t);
        REQUIRE(((T12A *)fn(&p, "kept"))(CONTEXT, x, x + 1, x - 2, 3, x * 4, 5, x + 6, packed, x > 3, (uint64_t)(x * 11)) == t);

        CV3 v = { (float)x, 0.5f, 0.25f };
        double hfa = floats_value((double)x, 1.5, 2.0, 3.0, 4.0, 5.0, v, (float)x * 2.0f, x + 3, 0.125);
        double first = word_double(float_pair(v.x, v.y));
        double second = word_double(float_pair(v.z, (float)x * 2.0f));
        REQUIRE(((THA *)fn(&p, "hfa"))(CONTEXT, (double)x, 1.5, 2.0, 3.0, 4.0, 5.0, -1.0, -2.0, first, second, x + 3, 0.125) == hfa);

        REQUIRE(probes_agree(&p, x, CONVENTION_APPLE));
    }
    release_program(&p);
#endif
    return true;
}

static const char VARIADIC_CALLS[] =
    "struct P { a: int, b: int }\n"
    "\n"
    "extern fn snprintf(buf: *[128]u8, n: u64, fmt: *[64]u8, ..) -> i32\n"
    "extern fn chibi_c_va(n: int, ..) -> f64\n"
    "extern fn chibi_c_vprobe(a: int, ..) -> int\n"
    "extern fn chibi_c_vpoint(p: P, n: int, ..) -> int\n"
    "extern fn chibi_c_probe(a: int, b: int, c: int, d: int, e: int, f: int, g: int, h: int, i: "
    "i32, ..) -> int\n"
    "\n"
    "fn format(buf: *[128]u8, fmt: *[64]u8, x: int) -> i32 {\n"
    "    return snprintf(buf, 128, fmt, x, i8(x) - 3, u16(x) + 7, f32(x) * 0.5, f64(x) / 4.0, x > "
    "2, 123456789012, 7, -1, x * 3, x * 5, 2.5)\n"
    "}\n"
    "\n"
    "fn answers(buf: *[128]u8, fmt: *[64]u8, x: int) -> i32 {\n"
    "    y := f64(x)\n"
    "    return snprintf(buf, 128, fmt, y < 5.0, y, x > 3, f32(x) == 7.0, y * 0.5, y >= 9.0, y != 4.0, x == 4)\n"
    "}\n"
    "\n"
    "fn pairs(x: int) -> f64 {\n"
    "    return chibi_c_va(10, x, 0.5, x + 1, f32(x), x * 4, 1.25, x - 5, 2.0, x + 6, 0.75, x * 7, "
    "f64(x), x + 8, 3.5, x * 9, 4.5, x - 10, 0.25, x + 11, 8.0)\n"
    "}\n"
    "\n"
    "fn vprobe(x: int) -> int {\n"
    "    return chibi_c_vprobe(x, x + 1, i8(x) - 3, f32(x) + 0.5, 2.5, u16(x) + 60000, 7)\n"
    "}\n"
    "\n"
    "fn vpoint(x: int) -> int {\n"
    "    return chibi_c_vpoint(P.{ x, x + 1 }, 3, x * 2, x + 5, x - 9)\n"
    "}\n"
    "\n"
    "fn vnamed(x: int) -> int {\n"
    "    return chibi_c_probe(1, 2, 3, 4, 5, 6, 7, 8, i32(x) - 5, 7, i8(x) - 3, x * 1000)\n"
    "}\n"
    "\n"
    "fn pairs_value(x: int) -> f64 {\n"
    "    f: extern fn(n: int, ..) -> f64 = chibi_c_va\n"
    "    return f(10, x, 0.5, x + 1, f32(x), x * 4, 1.25, x - 5, 2.0, x + 6, 0.75, x * 7, f64(x), x + 8, "
    "3.5, x * 9, 4.5, x - 10, 0.25, x + 11, 8.0)\n"
    "}\n"
    "\n"
    "fn vprobe_value(x: int) -> int {\n"
    "    f: extern fn(a: int, ..) -> int = chibi_c_vprobe\n"
    "    return f(x, x + 1, i8(x) - 3, f32(x) + 0.5, 2.5, u16(x) + 60000, 7)\n"
    "}\n";

typedef int32_t TF(void *, char *, const char *, int64_t);

double
chibi_c_va(int64_t n, ...)
{
    va_list ap;
    va_start(ap, n);
    double s = 0;
    for (int64_t i = 0; i < n; i++) {
        int64_t k = va_arg(ap, int64_t);
        double d = va_arg(ap, double);
        s = s * 2.0 + (double)k + d;
    }
    va_end(ap);
    return s;
}

int64_t
chibi_c_vpoint(CPoint p, int64_t n, ...)
{
    va_list ap;
    va_start(ap, n);
    int64_t s = p.x + 2 * p.y;
    for (int64_t i = 0; i < n; i++) {
        s = s * 10 + va_arg(ap, int64_t);
    }
    va_end(ap);
    return s;
}

int64_t
chibi_c_vprobe(int64_t a, int64_t x1, int64_t x2, int64_t x3, int64_t x4, int64_t x5, int64_t x6, int64_t x7, uint64_t s0, uint64_t s1, uint64_t s2, uint64_t s3, uint64_t s4, uint64_t s5)
{
    uint64_t w[13] = { (uint64_t)x1, (uint64_t)x2, (uint64_t)x3, (uint64_t)x4, (uint64_t)x5, (uint64_t)x6, (uint64_t)x7, s0, s1, s2, s3, s4, s5 };
    memcpy(chibi_c_words, w, sizeof w);
    return a;
}

static bool
named_then_variadic(Program *p, int64_t x)
{
    return ((I1 *)fn(p, "vnamed"))(CONTEXT, x) == 36 && (int32_t)chibi_c_words[0] == x - 5 &&
           (int32_t)chibi_c_words[1] == 7 && (int32_t)chibi_c_words[2] == x - 3 &&
           (int64_t)chibi_c_words[3] == x * 1000;
}

static bool
vprobe_agrees(Program *p, const char *name, int64_t x, Convention convention)
{
    bool ok = ((I1 *)fn(p, name))(CONTEXT, x) == x;
    if (convention == CONVENTION_APPLE) {
        return ok && (int64_t)chibi_c_words[7] == x + 1 && (int32_t)chibi_c_words[8] == x - 3 &&
               word_double(chibi_c_words[9]) == (double)((float)x + 0.5f) && word_double(chibi_c_words[10]) == 2.5 &&
               (int32_t)chibi_c_words[11] == x + 60000 && (int32_t)chibi_c_words[12] == 7;
    }
    return ok && (int64_t)chibi_c_words[0] == x + 1 && (int32_t)chibi_c_words[1] == x - 3 &&
           (int32_t)chibi_c_words[2] == x + 60000 && (int32_t)chibi_c_words[3] == 7;
}

TEST_CASE(variadic_calls)
{
    Program p;
    REQUIRE(build(&p, VARIADIC_CALLS));
    char fmt[64] = "%ld %d %d %.2f %.3f %d %ld %d %d %ld %ld %.1f";
    for (int64_t x = 0; x < 20; x++) {
        char buf[128] = { 0 }, want[128];
        int m = snprintf(want, sizeof want, fmt, (long)x, (int)(int8_t)(x - 3), (int)(uint16_t)(x + 7), (double)((float)x * 0.5f), (double)x / 4.0, (int)(x > 2), 123456789012L, 7, -1, (long)(x * 3), (long)(x * 5), 2.5);
        REQUIRE(((TF *)fn(&p, "format"))(CONTEXT, buf, fmt, x) == m);
        REQUIRE(strcmp(buf, want) == 0);

        char truths[64] = "%d %.1f %d %d %.1f %d %d %d";
        m = snprintf(want, sizeof want, truths, x < 5, (double)x, x > 3, x == 7, (double)x * 0.5, x >= 9, x != 4, x == 4);
        REQUIRE(((TF *)fn(&p, "answers"))(CONTEXT, buf, truths, x) == m);
        REQUIRE(strcmp(buf, want) == 0);

        int64_t k[10] = { x, x + 1, x * 4, x - 5, x + 6, x * 7, x + 8, x * 9, x - 10, x + 11 };
        double d[10] = { 0.5, (double)(float)x, 1.25, 2.0, 0.75, (double)x, 3.5, 4.5, 0.25, 8.0 };
        double s = 0;
        for (int i = 0; i < 10; i++) {
            s = s * 2.0 + (double)k[i] + d[i];
        }
        REQUIRE(((DI *)fn(&p, "pairs"))(CONTEXT, x) == s);
        REQUIRE(((DI *)fn(&p, "pairs_value"))(CONTEXT, x) == s);

        REQUIRE(vprobe_agrees(&p, "vprobe", x, CONVENTION_HOST));
        REQUIRE(vprobe_agrees(&p, "vprobe_value", x, CONVENTION_HOST));

        int64_t point = ((3 * x + 2) * 10 + 2 * x) * 10 + x + 5;
        REQUIRE(((I1 *)fn(&p, "vpoint"))(CONTEXT, x) == point * 10 + x - 9);
        REQUIRE(named_then_variadic(&p, x));
    }
    release_program(&p);

#if defined(__aarch64__)
    REQUIRE(check_text(&p, VARIADIC_CALLS, false, false));
    REQUIRE(jit_compile(&p.n, &p.c, CONVENTION_APPLE, 0));
    for (int64_t x = 0; x < 20; x++) {
        REQUIRE(vprobe_agrees(&p, "vprobe", x, CONVENTION_APPLE));
        REQUIRE(vprobe_agrees(&p, "vprobe_value", x, CONVENTION_APPLE));
        REQUIRE(named_then_variadic(&p, x));
    }
    release_program(&p);
#endif
    return true;
}

static const char CALLBACKS[] =
    "context { base: int = 1 }\n"
    "\n"
    "struct P { a: int, b: int }\n"
    "struct W { a: int, b: int, c: int }\n"
    "struct V3 { x: f32, y: f32, z: f32 }\n"
    "struct V4 { v: [4]f32 }\n"
    "struct D4 { x: f64, y: f64, z: f64, w: f64 }\n"
    "struct Hook { f: extern fn(x: int) -> int, n: int }\n"
    "\n"
    "extern fn qsort(base: *[8]int, n: u64, size: u64, cmp: extern fn(a: *int, b: *int) -> i32)\n"
    "extern fn chibi_c_twice(x: int) -> int\n"
    "extern fn chibi_c_each(f: extern fn(x: int) -> int, n: int) -> int\n"
    "extern fn chibi_c_same(a: extern fn(x: int) -> int, b: extern fn(x: int) -> int) -> bool\n"
    "extern fn chibi_c_note_sp()\n"
    "extern fn chibi_c_swap_hook(h: ?extern fn(x: int) -> int) -> ?extern fn(x: int) -> int\n"
    "extern fn chibi_c_fire_hook(x: int) -> int\n"
    "\n"
    "fn ascending(a: *int, b: *int) -> i32 {\n"
    "    if a.* < b.* {\n"
    "        return -1\n"
    "    }\n"
    "    if a.* > b.* {\n"
    "        return 1\n"
    "    }\n"
    "    return 0\n"
    "}\n"
    "\n"
    "fn descending(a: *int, b: *int) -> i32 {\n"
    "    return ascending(b, a)\n"
    "}\n"
    "\n"
    "fn sort(p: *[8]int, up: bool) {\n"
    "    if up {\n"
    "        qsort(p, 8, 8, ascending)\n"
    "    } else {\n"
    "        qsort(p, 8, 8, descending)\n"
    "    }\n"
    "}\n"
    "\n"
    "fn tap(x: int) -> int {\n"
    "    return x * 3 + context.base\n"
    "}\n"
    "\n"
    "fn each(n: int) -> int {\n"
    "    return chibi_c_each(tap, n) * 1000 + chibi_c_each(chibi_c_twice, n)\n"
    "}\n"
    "\n"
    "fn hooked(n: int) -> int {\n"
    "    f: extern fn(x: int) -> int = tap\n"
    "    h := Hook.{ .f = f, .n = n + 1 }\n"
    "    return chibi_c_each(h.f, h.n)\n"
    "}\n"
    "\n"
    "fn same(x: int) -> int {\n"
    "    s := x\n"
    "    if chibi_c_same(tap, tap) {\n"
    "        s += 1\n"
    "    }\n"
    "    if chibi_c_same(tap, chibi_c_twice) {\n"
    "        s += 10\n"
    "    }\n"
    "    f: extern fn(x: int) -> int = tap\n"
    "    if f == get_tap() {\n"
    "        s += 100\n"
    "    }\n"
    "    if f != get_twice() {\n"
    "        s += 1000\n"
    "    }\n"
    "    return s\n"
    "}\n"
    "\n"
    "fn get_tap() -> extern fn(x: int) -> int {\n"
    "    return tap\n"
    "}\n"
    "\n"
    "fn get_twice() -> extern fn(x: int) -> int {\n"
    "    return chibi_c_twice\n"
    "}\n"
    "\n"
    "fn hooks(n: int) -> int {\n"
    "    old := chibi_c_swap_hook(tap)\n"
    "    a := chibi_c_fire_hook(n)\n"
    "    mine := chibi_c_swap_hook(old)\n"
    "    b := chibi_c_fire_hook(n)\n"
    "    c := 0\n"
    "    if mine != nil {\n"
    "        c = chibi_c_each(mine, 2)\n"
    "        if mine == get_tap() {\n"
    "            c += 50\n"
    "        }\n"
    "    }\n"
    "    _ = chibi_c_swap_hook(bitcast(?extern fn(x: int) -> int, int(1)))\n"
    "    back := chibi_c_swap_hook(old)\n"
    "    return a * 1000000 + b * 10000 + c * 100 + bitcast(int, back)\n"
    "}\n"
    "\n"
    "fn seven(a: int, b: i8, c: u16, d: i32, e: u32, f: bool, g: *int) -> int {\n"
    "    s := a + int(b) * 10 + int(c) * 1000 + int(d) * 100000 + int(e) * 10000000 + g.*\n"
    "    if f {\n"
    "        s = -s\n"
    "    }\n"
    "    return s\n"
    "}\n"
    "\n"
    "fn get_seven() -> extern fn(a: int, b: i8, c: u16, d: i32, e: u32, f: bool, g: *int) -> int {\n"
    "    return seven\n"
    "}\n"
    "\n"
    "fn eight(a: int, b: int, c: int, d: int, e: int, f: int, g: int, h: i16) -> int {\n"
    "    chibi_c_note_sp()\n"
    "    return a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + 8 * int(h)\n"
    "}\n"
    "\n"
    "fn get_eight() -> extern fn(a: int, b: int, c: int, d: int, e: int, f: int, g: int, h: i16) -> int {\n"
    "    return eight\n"
    "}\n"
    "\n"
    "fn pair_late(a: int, b: int, c: int, d: int, e: int, f: int, p: P) -> int {\n"
    "    return a + b + c + d + e + f * 10 + p.a * 100 + p.b * 1000\n"
    "}\n"
    "\n"
    "fn get_pair_late() -> extern fn(a: int, b: int, c: int, d: int, e: int, f: int, p: P) -> int {\n"
    "    return pair_late\n"
    "}\n"
    "\n"
    "fn big(w: W, v: V3, k: int) -> f64 {\n"
    "    return f64(w.a + 2 * w.b + 3 * w.c + k) + f64(v.x) + 2.0 * f64(v.y) + 4.0 * f64(v.z)\n"
    "}\n"
    "\n"
    "fn get_big() -> extern fn(w: W, v: V3, k: int) -> f64 {\n"
    "    return big\n"
    "}\n"
    "\n"
    "fn four_late(a: int, q: D4, w: W, b: int, c: i16, d: int, e: i8, f: int, v: D4, g: int) -> f64 {\n"
    "    n := a + 2 * b + 3 * int(c) + 4 * d + 5 * int(e) + 6 * f + 7 * g + 8 * w.a + 9 * w.c\n"
    "    return f64(n) + q.x + 2.0 * q.w + 3.0 * v.y + 4.0 * v.z\n"
    "}\n"
    "\n"
    "fn get_four_late() -> extern fn(a: int, q: D4, w: W, b: int, c: i16, d: int, e: i8, f: int, v: D4, g: int) -> f64 {\n"
    "    return four_late\n"
    "}\n"
    "\n"
    "fn mixed(a: int, b: int, c: int, d: int, e: int, f: int, g: int, p: f64, q: f64, r: f64, s: "
    "f64, t: f64, u: f64, v: f64, w: f64, y: f64, h: int, k: i16, m: i8) -> f64 {\n"
    "    n := a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + 8 * h + 9 * int(k) + 10 * int(m)\n"
    "    return f64(n) + p + 2.0 * q + 3.0 * r + 4.0 * s + 5.0 * t + 6.0 * u + 7.0 * v + 8.0 * w + "
    "9.0 * y\n"
    "}\n"
    "\n"
    "fn get_mixed() -> extern fn(a: int, b: int, c: int, d: int, e: int, f: int, g: int, p: f64, "
    "q: f64, r: f64, s: f64, t: f64, u: f64, v: f64, w: f64, y: f64, h: int, k: i16, m: i8) -> f64 {\n"
    "    return mixed\n"
    "}\n"
    "\n"
    "fn hfa_late(a: int, b: int, c: int, d: int, e: int, f: int, g: int, h: int, p: f64, q: f64, "
    "r: f64, s: f64, t: f64, u: f64, v: V3) -> f64 {\n"
    "    n := a + b + c + d + e + f + g + 8 * h\n"
    "    return f64(n) + p + q + r + s + t + 6.0 * u + f64(v.x) + 2.0 * f64(v.y) + 4.0 * f64(v.z)\n"
    "}\n"
    "\n"
    "fn get_hfa_late() -> extern fn(a: int, b: int, c: int, d: int, e: int, f: int, g: int, h: "
    "int, p: f64, q: f64, r: f64, s: f64, t: f64, u: f64, v: V3) -> f64 {\n"
    "    return hfa_late\n"
    "}\n"
    "\n"
    "fn hfa4_late(a: f64, b: f64, c: f64, d: f64, e: f64, f: f64, v: V4) -> f64 {\n"
    "    n := a + 2.0 * b + 3.0 * c + 4.0 * d + 5.0 * e + 6.0 * f\n"
    "    return n + f64(v.v[0]) + 10.0 * f64(v.v[1]) + 100.0 * f64(v.v[2]) + 1000.0 * f64(v.v[3])\n"
    "}\n"
    "\n"
    "fn get_hfa4_late() -> extern fn(a: f64, b: f64, c: f64, d: f64, e: f64, f: f64, v: V4) -> f64 {\n"
    "    return hfa4_late\n"
    "}\n"
    "\n"
    "fn pair_result(a: int) -> P {\n"
    "    return P.{ a, a * 2 }\n"
    "}\n"
    "\n"
    "fn get_pair_result() -> extern fn(a: int) -> P {\n"
    "    return pair_result\n"
    "}\n"
    "\n"
    "fn big_small(a: int) -> W {\n"
    "    return W.{ a, a + 1, a + 2 }\n"
    "}\n"
    "\n"
    "fn get_big_small() -> extern fn(a: int) -> W {\n"
    "    return big_small\n"
    "}\n"
    "\n"
    "fn big_result(a: int, b: int, c: int, d: int, e: int, f: int, g: int, h: int) -> W {\n"
    "    return W.{ a + h, b * g, c - f + d * e }\n"
    "}\n"
    "\n"
    "fn get_big_result() -> extern fn(a: int, b: int, c: int, d: int, e: int, f: int, g: int, h: "
    "int) -> W {\n"
    "    return big_result\n"
    "}\n";

typedef int64_t FN1(int64_t);
typedef FN1 *GET1(void *);
typedef void SORT(void *, int64_t *, bool);
typedef int64_t FN7(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t *);
typedef FN7 *GET7(void *);
typedef int64_t FN8(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t);
typedef FN8 *GET8(void *);
typedef int64_t FNPL(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, CPoint);
typedef FNPL *GETPL(void *);
typedef double FNBIG(CW, CV3, int64_t);
typedef FNBIG *GETBIG(void *);
typedef double FNFOUR(int64_t, CD4, CW, int64_t, int64_t, int64_t, int64_t, int64_t, CD4, int64_t);
typedef FNFOUR *GETFOUR(void *);
typedef double FNMIX(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, double, double, double, double, double, double, double, double, double, int64_t, int64_t, int64_t);
typedef FNMIX *GETMIX(void *);
typedef double FNMIXA(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, double, double, double, double, double, double, double, double, double, int64_t, uint64_t);
typedef FNMIXA *GETMIXA(void *);
typedef double FNHFA(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, double, double, double, double, double, double, CV3);
typedef FNHFA *GETHFA(void *);
typedef double FNHFA4(double, double, double, double, double, double, CV4);
typedef FNHFA4 *GETHFA4(void *);
typedef CPoint FNPR(int64_t);
typedef FNPR *GETPR(void *);
typedef CW FNW(int64_t);
typedef FNW *GETW(void *);
typedef CW FNW8(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t);
typedef FNW8 *GETW8(void *);

int64_t
chibi_c_twice(int64_t x)
{
    return 2 * x;
}

int64_t
chibi_c_each(FN1 *f, int64_t n)
{
    int64_t s = 0;
    for (int64_t i = 0; i < n; i++) {
        s = s * 3 + f(i);
    }
    return s;
}

bool
chibi_c_same(FN1 *a, FN1 *b)
{
    return a == b;
}

static FN1 *c_hook;

FN1 *
chibi_c_swap_hook(FN1 *h)
{
    FN1 *old = c_hook;
    c_hook = h;
    return old;
}

int64_t
chibi_c_fire_hook(int64_t x)
{
    return c_hook ? c_hook(x) : -1;
}

static bool sp_misaligned;

void
chibi_c_note_sp(void)
{
#if defined(__x86_64__)
    uintptr_t sp = (uintptr_t)__builtin_frame_address(0);
#else
    uintptr_t sp;
    __asm__ volatile("mov %0, sp" : "=r"(sp));
#endif
    sp_misaligned |= (sp & 15) != 0;
}

static int64_t
fold_each(int64_t n, int64_t mul, int64_t add)
{
    int64_t s = 0;
    for (int64_t i = 0; i < n; i++) {
        s = s * 3 + i * mul + add;
    }
    return s;
}

static const void *tap_context;

static int64_t
c_tap(void *context, int64_t x)
{
    tap_context = context;
    return x + 100;
}

static bool
sorts(Program *p, int64_t x)
{
    int64_t xs[8] = { 5, -3, 9, 0, 9, -7, x, 2 - x };
    ((SORT *)fn(p, "sort"))(CONTEXT, xs, true);
    bool ok = true;
    for (int i = 1; i < 8; i++) {
        ok &= xs[i - 1] <= xs[i];
    }
    ((SORT *)fn(p, "sort"))(CONTEXT, xs, false);
    for (int i = 1; i < 8; i++) {
        ok &= xs[i - 1] >= xs[i];
    }
    return ok && xs[0] == (x > 9 ? x : 9);
}

static const uint64_t JUNK = 0x5A5A5A5A5A5A5A5Aull;

static bool
odd_layouts(Program *p, int64_t x)
{
    int64_t g = x * 77;
    int8_t b = (int8_t)(x - 5);
    uint16_t c = (uint16_t)(x * 3000 + 1);
    int32_t d = (int32_t)(x * -100000);
    uint32_t e = (uint32_t)(x * 200000000);
    int64_t s = x + b * 10 + c * 1000LL + d * 100000LL + e * 10000000LL + g;
    FN7 *seven = ((GET7 *)fn(p, "get_seven"))(CONTEXT);
    bool ok = seven(x, (int64_t)(JUNK << 8 | (uint8_t)b), (int64_t)(JUNK << 16 | c), (int64_t)(JUNK << 32 | (uint32_t)d), (int64_t)(JUNK << 32 | e), (int64_t)(JUNK << 8 | (x & 1)), &g) == ((x & 1) ? -s : s);

    int16_t h = (int16_t)(x * -700);
    FN8 *eight = ((GET8 *)fn(p, "get_eight"))(CONTEXT);
    ok &= eight(x, 1, 2, 3, x * 5, 6, 7, (int64_t)(JUNK << 16 | (uint16_t)h)) == x + 2 + 6 + 12 + 25 * x + 36 + 49 + 8 * h;

    FNPL *pair_late = ((GETPL *)fn(p, "get_pair_late"))(CONTEXT);
    CPoint pt = { x * 7, x - 3 };
    ok &= pair_late(1, 2, 3, 4, x, 6, pt) == 10 + x + 60 + 700 * x + 1000 * (x - 3);

    FNBIG *big = ((GETBIG *)fn(p, "get_big"))(CONTEXT);
    CW w = { x, x + 1, x + 2 };
    CV3 v = { (float)x + 0.5f, 0.25f, -1.0f };
    ok &= big(w, v, x * 9) == (double)(x + 2 * (x + 1) + 3 * (x + 2) + 9 * x) + ((double)x + 0.5) + 0.5 - 4.0;

    FNFOUR *four_late = ((GETFOUR *)fn(p, "get_four_late"))(CONTEXT);
    CD4 q = { 0.5, 100.0, 200.0, (double)x };
    CD4 u = { 300.0, (double)(x + 1), 0.25, 400.0 };
    int64_t c4 = (int64_t)(JUNK << 16 | (uint16_t)(x - 5));
    int64_t e4 = (int64_t)(JUNK << 8 | (uint8_t)(3 - x));
    double sum4 = (double)(x + 2 * 2 + 3 * (x - 5) + 4 * 4 + 5 * (3 - x) + 6 * 6 + 7 * (x * 3) + 8 * x + 9 * (x + 2));
    ok &= four_late(x, q, w, 2, c4, 4, e4, 6, u, x * 3) == sum4 + 0.5 + 2.0 * (double)x + 3.0 * (double)(x + 1) + 1.0;

    FNHFA *hfa_late = ((GETHFA *)fn(p, "get_hfa_late"))(CONTEXT);
    double want = (double)(1 + 2 + 3 + 4 + 5 + 6 + x + 8 * (x - 4)) + 0.5 + 1.5 + 2.5 + 3.5 + 4.5 + 6.0 * (double)x + ((double)x + 0.5) + 0.5 - 4.0;
    ok &= hfa_late(1, 2, 3, 4, 5, 6, x, x - 4, 0.5, 1.5, 2.5, 3.5, 4.5, (double)x, v) == want;

    FNHFA4 *hfa4_late = ((GETHFA4 *)fn(p, "get_hfa4_late"))(CONTEXT);
    CV4 v4 = { { 0.5f, (float)x, -2.0f, 0.25f } };
    ok &= hfa4_late(1.0, 2.0, 3.0, 4.0, 5.0, (double)x, v4) == 55.0 + 6.0 * (double)x + 0.5 + 10.0 * (double)x - 200.0 + 250.0;

    FNPR *pair_result = ((GETPR *)fn(p, "get_pair_result"))(CONTEXT);
    CPoint r = pair_result(x - 9);
    ok &= r.x == x - 9 && r.y == 2 * (x - 9);

    FNW *big_small = ((GETW *)fn(p, "get_big_small"))(CONTEXT);
    CW s3 = big_small(x * 4);
    ok &= s3.a == x * 4 && s3.b == x * 4 + 1 && s3.c == x * 4 + 2;

    FNW8 *big_result = ((GETW8 *)fn(p, "get_big_result"))(CONTEXT);
    CW s8 = big_result(x, 2, 3, 4, 5, 6, 7, 8);
    ok &= s8.a == x + 8 && s8.b == 14 && s8.c == 3 - 6 + 20;
    return ok;
}

static double
mixed_value(int64_t x, int16_t k, int8_t m)
{
    int64_t n = 1 + 2 * 2 + 3 * 3 + 4 * 4 + 5 * 5 + 6 * 6 + 7 * x + 8 * 8 + 9 * k + 10 * m;
    return (double)n + 0.5 + 2.0 + 3.0 * 0.25 + 4.0 + 5.0 * 1.5 + 6.0 * (double)x + 7.0 + 8.0 * 0.125 + 9.0 * (double)(x - 3);
}

static bool
mixed_agrees(Program *p, int64_t x, Convention convention)
{
    int16_t k = (int16_t)(x * -300);
    int8_t m = (int8_t)(x - 11);
    if (convention == CONVENTION_APPLE) {
        uint64_t packed = (uint16_t)k | (uint64_t)(uint8_t)m << 16 | JUNK << 24;
        FNMIXA *mixed = ((GETMIXA *)fn(p, "get_mixed"))(CONTEXT);
        return mixed(1, 2, 3, 4, 5, 6, x, 0.5, 1.0, 0.25, 1.0, 1.5, (double)x, 1.0, 0.125, (double)(x - 3), 8, packed) == mixed_value(x, k, m);
    }
    FNMIX *mixed = ((GETMIX *)fn(p, "get_mixed"))(CONTEXT);
    return mixed(1, 2, 3, 4, 5, 6, x, 0.5, 1.0, 0.25, 1.0, 1.5, (double)x, 1.0, 0.125, (double)(x - 3), 8, (int64_t)(JUNK << 16 | (uint16_t)k), (int64_t)(JUNK << 8 | (uint8_t)m)) == mixed_value(x, k, m);
}

TEST_CASE(callbacks)
{
    Program p;
    REQUIRE(build_passing(&p, CALLBACKS));
    for (int64_t x = 0; x < 20; x++) {
        REQUIRE(sorts(&p, x));
        REQUIRE(((I1 *)fn(&p, "each"))(CONTEXT, x % 6) == fold_each(x % 6, 3, 1) * 1000 + fold_each(x % 6, 2, 0));
        REQUIRE(((I1 *)fn(&p, "hooked"))(CONTEXT, x % 5) == fold_each(x % 5 + 1, 3, 1));
        REQUIRE(((I1 *)fn(&p, "same"))(CONTEXT, x) == x + 1101);
        REQUIRE(((I1 *)fn(&p, "hooks"))(CONTEXT, x % 7) == (3 * (x % 7) + 1) * 1000000 - 10000 + 5701);
        REQUIRE(odd_layouts(&p, x));

        REQUIRE(mixed_agrees(&p, x, CONVENTION_HOST));
    }
    REQUIRE(!sp_misaligned);
    REQUIRE(((GET1 *)fn(&p, "get_twice"))(CONTEXT) == chibi_c_twice);
    FN1 *tapped = ((GET1 *)fn(&p, "get_tap"))(CONTEXT);
    REQUIRE(tapped == ((GET1 *)fn(&p, "get_tap"))(CONTEXT));
    REQUIRE(tapped != chibi_c_twice && tapped(5) == 16);

    native_replace(&p.n, decl_named(&p, "tap"), (void *)c_tap);
    tap_context = NULL;
    REQUIRE(tapped(5) == 105 && tap_context == start_context(&p));
    REQUIRE(((I1 *)fn(&p, "each"))(CONTEXT, 4) == fold_each(4, 1, 100) * 1000 + fold_each(4, 2, 0));
    REQUIRE(((GET1 *)fn(&p, "get_tap"))(CONTEXT) == tapped);
    release_program(&p);

#if defined(__aarch64__)
    REQUIRE(check_text(&p, CALLBACKS, false, false));
    REQUIRE(jit_compile(&p.n, &p.c, CONVENTION_APPLE, 0));
    for (int64_t x = 0; x < 20; x++) {
        REQUIRE(sorts(&p, x));
        REQUIRE(odd_layouts(&p, x));

        REQUIRE(mixed_agrees(&p, x, CONVENTION_APPLE));
    }
    release_program(&p);
#endif
    REQUIRE(!sp_misaligned);
    return true;
}

static const char *const HUGE_ARGUMENTS[] = {
    "struct Big { a: [1 << 62]u64, b: u8 }\n"
    "fn f(x: Big) -> u8 {\n"
    "    return x.b\n"
    "}\n"
    "fn g(p: *Big) -> u8 {\n"
    "    return f(p.*)\n"
    "}\n",
    "struct S { a: [(1 << 32) - 1]u64 }\n"
    "fn take(x: S, y: S) -> u64 {\n"
    "    return 0\n"
    "}\n"
    "fn g(p: *S) -> u64 {\n"
    "    return take(p.*, p.*)\n"
    "}\n",
    "struct M { a: [1 << 21]u64, b: u8 }\n"
    "fn take(x: M) -> u64 {\n"
    "    return x.a[3]\n"
    "}\n"
    "fn g(p: *M) -> u64 {\n"
    "    return take(p.*)\n"
    "}\n",
};

#if defined(__x86_64__)
static const char HUGE_CALLBACK[] =
    "struct S { a: [(1 << 32) - 1]u64 }\n"
    "fn take(x: S, y: S) -> u64 {\n"
    "    return 0\n"
    "}\n"
    "fn g() -> extern fn(S, S) -> u64 {\n"
    "    return take\n"
    "}\n";
#endif

static const char UNUSED_LARGE_ARGUMENT[] =
    "struct M { a: [1 << 21]u64, b: u8 }\n"
    "fn take(x: M) -> u64 {\n"
    "    return 7\n"
    "}\n";

TEST_CASE(huge_arguments)
{
    for (size_t k = 0; k < sizeof HUGE_ARGUMENTS / sizeof HUGE_ARGUMENTS[0]; k++) {
        Program p;
        REQUIRE(check_text(&p, HUGE_ARGUMENTS[k], false, false));
        REQUIRE(!jit_compile(&p.n, &p.c, CONVENTION_HOST, 0));
        REQUIRE(strcmp(p.n.error, "a function's frame is larger than 16 MB") == 0);
        release_program(&p);
    }
    Program p;
    REQUIRE(build(&p, UNUSED_LARGE_ARGUMENT));
    release_program(&p);
#if defined(__x86_64__)
    REQUIRE(check_text(&p, HUGE_CALLBACK, false, false));
    REQUIRE(!jit_compile(&p.n, &p.c, CONVENTION_HOST, 0));
    REQUIRE(strcmp(p.n.error, "a function needs over 1 GB of stack arguments") == 0);
    release_program(&p);
#endif
    return true;
}

static const char LARGE_CALLBACK[] =
    "struct Large { a: [600]int }\n"
    "fn take(m: int, x: Large, k: int, y: Large) -> int {\n"
    "    return m + 10 * x.a[0] + 100 * x.a[599] + 1000 * k + 10000 * y.a[0] + 100000 * y.a[599]\n"
    "}\n"
    "fn give() -> extern fn(m: int, x: Large, k: int, y: Large) -> int {\n"
    "    return take\n"
    "}\n";

typedef struct {
    int64_t a[600];
} CLarge;

typedef int64_t TAKE_LARGE(int64_t, CLarge, int64_t, CLarge);
typedef TAKE_LARGE *GIVE_LARGE(void *);

TEST_CASE(large_callback)
{
    Program p;
    REQUIRE(build(&p, LARGE_CALLBACK));
    TAKE_LARGE *take = ((GIVE_LARGE *)fn(&p, "give"))(CONTEXT);
    CLarge x = { { 0 } }, y = { { 0 } };
    x.a[0] = 2;
    x.a[599] = 3;
    y.a[0] = 5;
    y.a[599] = 6;
    REQUIRE(take(1, x, 4, y) == 654321);
    release_program(&p);
    return true;
}

static const char THREAD_CALLBACK[] =
    "struct Job { n: int, here: ?*Arena, there: ?*Arena }\n"
    "fn work(job: *Job) -> ?*u8 {\n"
    "    xs := context.temp.array(int)\n"
    "    for i in 0..job.n {\n"
    "        xs.push(i)\n"
    "    }\n"
    "    job.n = xs[xs.len - 1]\n"
    "    job.there = context.temp\n"
    "    return nil\n"
    "}\n"
    "fn give(job: *Job) -> extern fn(job: *Job) -> ?*u8 {\n"
    "    job.here = context.temp\n"
    "    return work\n"
    "}\n";

typedef struct {
    int64_t n;
    void *here, *there;
} ThreadJob;

typedef void *RUN_JOB(void *);
typedef RUN_JOB *GIVE_JOB(void *, ThreadJob *);

TEST_CASE(thread_callback)
{
    Program p;
    REQUIRE(build(&p, THREAD_CALLBACK));
    ThreadJob job = { .n = 100000 };
    RUN_JOB *run = ((GIVE_JOB *)fn(&p, "give"))(CONTEXT, &job);

    pthread_t thread;
    REQUIRE(pthread_create(&thread, NULL, run, &job) == 0);
    REQUIRE(pthread_join(thread, NULL) == 0);
    REQUIRE(job.n == 99999 && job.there && job.there != job.here);
    release_program(&p);
    return true;
}

TEST_CASE(callback_stack_limit)
{
    static char text[16384];
    int at = snprintf(text, sizeof text, "fn many(");
    for (int i = 0; i < 520; i++) {
        at += snprintf(text + at, sizeof text - (size_t)at, "%sa%d: int", i ? ", " : "", i);
    }
    at += snprintf(text + at, sizeof text - (size_t)at, ") -> int {\n    return a0\n}\nextern fn take(f: extern fn(");
    for (int i = 0; i < 520; i++) {
        at += snprintf(text + at, sizeof text - (size_t)at, "%sint", i ? ", " : "");
    }
    snprintf(text + at, sizeof text - (size_t)at, ") -> int)\nfn give() {\n    take(many)\n}\n");

    Program p;
    REQUIRE(check_text(&p, text, false, false));
    REQUIRE(!jit_compile(&p.n, &p.c, CONVENTION_HOST, 0));
    REQUIRE(strcmp(p.n.error, "a callback for C needs over 4064 bytes of stack arguments") == 0);
    release_program(&p);
    return true;
}

static const char EXPORTS[] =
    "extern fn chibi_c_each(f: extern fn(x: int) -> int, n: int) -> int\n"
    "\n"
    "context { doubled: int = 2 }\n"
    "\n"
    "struct S2 { a: int, b: int }\n"
    "struct M2 { n: int, x: f64 }\n"
    "struct W3 { a: int, b: int, c: int }\n"
    "\n"
    "export fn spill_ints(a: int, b: int, c: int, d: int, s: S2, e: int) -> int {\n"
    "    return a + 2 * b + 3 * c + 4 * d + 5 * s.a + 6 * s.b + 7 * e\n"
    "}\n"
    "\n"
    "export fn spill_floats(a: int, b: int, c: int, d: int, e: int, m: M2, f1: f64, f2: f64, f3: f64, f4: f64, f5: f64, "
    "f6: f64, f7: f64, f8: f64) -> f64 {\n"
    "    return f64(a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * m.n) + m.x * 10.0 + f1 + 2.0 * f2 + 3.0 * f3 + 4.0 * f4 + "
    "5.0 * f5 + 6.0 * f6 + 7.0 * f7 + 8.0 * f8\n"
    "}\n"
    "\n"
    "export fn wide3(a: int, b: int) -> W3 {\n"
    "    return W3.{ a, b, a + b }\n"
    "}\n"
    "\n"
    "export fn heavy(a: int, w: W3, b: int, c: int, d: int, e: int, u: W3, f: int) -> W3 {\n"
    "    return W3.{ a + w.a * 10 + u.c * 100, b + c * 10 + w.c * 100 + u.a * 1000, d + e * 10 + f * 100 + w.b * 1000 + u.b * 10000 }\n"
    "}\n"
    "\n"
    "export fn add3(a: int, b: i32, c: u8) -> int {\n"
    "    return a + int(b) * 10 + int(c) * 1000\n"
    "}\n"
    "\n"
    "export fn nine(a: int, b: int, c: int, d: int, e: int, f: int, g: int, h: int, i: int) -> int {\n"
    "    return a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + 8 * h + 9 * i\n"
    "}\n"
    "\n"
    "export fn bump(p: *int) {\n"
    "    p.* += 1\n"
    "}\n"
    "\n"
    "export fn half(x: f64) -> f64 {\n"
    "    return x * 0.5\n"
    "}\n"
    "\n"
    "export fn step(x: int) -> int {\n"
    "    return context.doubled * x + 1\n"
    "}\n"
    "\n"
    "fn uses(n: int) -> int {\n"
    "    return chibi_c_each(step, n) * 1000 + step(n)\n"
    "}\n"
    "\n"
    "fn get_step() -> extern fn(x: int) -> int {\n"
    "    return step\n"
    "}\n";

typedef int64_t ADD3(int64_t, int64_t, int64_t);
typedef struct
{
    int64_t n;
    double x;
} CND;
typedef int64_t SPILLI(int64_t, int64_t, int64_t, int64_t, CPoint, int64_t);
typedef double SPILLF(int64_t, int64_t, int64_t, int64_t, int64_t, CND, double, double, double, double, double, double, double, double);
typedef CW WIDE3(int64_t, int64_t);
typedef CW HEAVY(int64_t, CW, int64_t, int64_t, int64_t, int64_t, CW, int64_t);
typedef int64_t NINE(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t);
typedef void BUMP(int64_t *);
typedef double HALF(double);

static void *
export_named(Program *p, const char *name)
{
    u32 decl = decl_named(p, name);
    for (u32 i = 0; i < p->c.ir.callbacks.len; i++) {
        if (p->c.ir.callbacks.ptr[i] == decl) {
            return native_export(&p->n, i);
        }
    }
    fprintf(stderr, "jit test: `%s` is not exported\n", name);
    abort();
}

TEST_CASE(exports)
{
    Program p;
    REQUIRE(build_passing(&p, EXPORTS));
    ADD3 *add3 = (ADD3 *)export_named(&p, "add3");
    NINE *nine = (NINE *)export_named(&p, "nine");
    BUMP *bump = (BUMP *)export_named(&p, "bump");
    HALF *half = (HALF *)export_named(&p, "half");
    FN1 *step = (FN1 *)export_named(&p, "step");
    SPILLI *spill_ints = (SPILLI *)export_named(&p, "spill_ints");
    SPILLF *spill_floats = (SPILLF *)export_named(&p, "spill_floats");
    WIDE3 *wide3 = (WIDE3 *)export_named(&p, "wide3");
    HEAVY *heavy = (HEAVY *)export_named(&p, "heavy");
    for (int64_t x = 0; x < 20; x++) {
        REQUIRE(spill_ints(1, 2, 3, 4, (CPoint){ x, 2 * x }, x + 1) == 37 + 24 * x);
        double f[8];
        for (int i = 0; i < 8; i++) {
            f[i] = (double)(i + 1) + 0.25 * (double)x;
        }
        double want = (double)(55 + 6 * x) + 0.5 * 10.0 + f[0] + 2.0 * f[1] + 3.0 * f[2] + 4.0 * f[3] + 5.0 * f[4] + 6.0 * f[5] + 7.0 * f[6] + 8.0 * f[7];
        REQUIRE(spill_floats(1, 2, 3, 4, 5, (CND){ x, 0.5 }, f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7]) == want);
        CW w = wide3(x, 2 * x + 1);
        REQUIRE(w.a == x && w.b == 2 * x + 1 && w.c == 3 * x + 1);
        CW h = heavy(x, (CW){ 1, 2, 3 }, 4, 5, 6, 7, (CW){ 8, 9, x }, x + 1);
        REQUIRE(h.a == x + 10 + 100 * x && h.b == 4 + 50 + 300 + 8000 && h.c == 6 + 70 + 100 * (x + 1) + 2000 + 90000);
        int32_t b = (int32_t)(x * -1000);
        uint8_t c = (uint8_t)(x * 13);
        REQUIRE(add3(x, (int64_t)(JUNK << 32 | (uint32_t)b), (int64_t)(JUNK << 8 | c)) == x + b * 10LL + c * 1000LL);
        REQUIRE(nine(1, 2, 3, 4, 5, 6, 7, x, 2 * x) == 140 + 8 * x + 18 * x);

        int64_t v = x * 7;
        bump(&v);
        REQUIRE(v == x * 7 + 1);
        REQUIRE(half((double)x) == (double)x * 0.5);
        REQUIRE(step(x) == 2 * x + 1);
        REQUIRE(((I1 *)fn(&p, "uses"))(start_context(&p), x % 6) == fold_each(x % 6, 2, 1) * 1000 + 2 * (x % 6) + 1);
    }
    REQUIRE(((GET1 *)fn(&p, "get_step"))(CONTEXT) == step);

    native_replace(&p.n, decl_named(&p, "step"), (void *)c_tap);
    tap_context = NULL;
    REQUIRE(step(5) == 105 && tap_context == start_context(&p));
    release_program(&p);
    return true;
}

TEST_CASE(kept_context)
{
    Program p;
    REQUIRE(build(&p, KEPT_CONTEXT));
    REQUIRE_ARM64_CODE(keeps_context(&p, "kc0", 0));
    REQUIRE_ARM64_CODE(keeps_context(&p, "kc_each", 0));

    for (int64_t a = -3; a < 9; a++) {
        for (int64_t b = -3; b < 9; b++) {
            int64_t own = 0, scaled = 0;
            for (int64_t i = 0; i < (a & 7); i++) {
                own = own * 3 + 2 * (i + 3);
            }
            for (int64_t i = 0; i < (b & 7); i++) {
                scaled = scaled * 3 + 4 * i + 3;
            }
            REQUIRE(((I2 *)fn(&p, "kc0"))(NULL, a, b) == 2 * (a + 3) + b + 3 + 3);
            REQUIRE(((I2 *)fn(&p, "kc1"))(NULL, a, b) == own + scaled + 5 * (b + 3) + 3);
            REQUIRE(((I2 *)fn(&p, "kc2"))(NULL, a, b) == 7 * ((a + 3) * b + 3) + 3 + 3);
        }
        REQUIRE(((FN1 *)export_named(&p, "kc_from_c"))(a) == 5 * (a + 3) + 3);
    }
    static const char *const names[] = { "kc0", "kc1", "kc2" };
    REQUIRE(agree_on_grid(&p, names, 3));
    release_program(&p);
    return true;
}

static const char MANY_POINTERS[] =
    "extern fn chibi_c_text() -> [*]u8\n"
    "extern fn chibi_c_find(s: [*]u8, c: u8) -> [*]u8\n"
    "extern fn chibi_c_count(s: [*]u8) -> int\n"
    "extern fn chibi_c_lengths(n: int, ..) -> int\n"
    "\n"
    "struct P3 { x: i32, y: i32, z: i32 }\n"
    "struct Buf { items: []int, n: int }\n"
    "\n"
    "fn get(p: [*]int, i: int) -> int {\n"
    "    return p[i]\n"
    "}\n"
    "\n"
    "fn put(p: [*]i32, i: i32, v: i32) {\n"
    "    p[i] = v\n"
    "}\n"
    "\n"
    "fn third(p: [*]P3, i: int) -> int {\n"
    "    return int(p[i].y) * 1000 + int((p + 1)[i].z)\n"
    "}\n"
    "\n"
    "fn moved(p: [*]u8, n: u32, m: i8) -> int {\n"
    "    q := p + n\n"
    "    return int(q[m])\n"
    "}\n"
    "\n"
    "fn length(s: [*]u8) -> int {\n"
    "    q := s\n"
    "    n := 0\n"
    "    while q[0] != 0 {\n"
    "        q += 1\n"
    "        n += 1\n"
    "    }\n"
    "    return n\n"
    "}\n"
    "\n"
    "fn after(s: [*]u8, c: u8) -> int {\n"
    "    return length(chibi_c_find(s, c) + 1) * 1000 + chibi_c_count(s)\n"
    "}\n"
    "\n"
    "fn lengths(s: [*]u8) -> int {\n"
    "    return chibi_c_lengths(2, s, s + 2)\n"
    "}\n"
    "\n"
    "fn view(a: int, b: int) -> int {\n"
    "    s := chibi_c_text()[a..b]\n"
    "    return s.len * 1000 + int(s[1])\n"
    "}\n"
    "\n"
    "fn ends(b: int, k: int) -> int {\n"
    "    p := chibi_c_text()\n"
    "    s := p[..b]\n"
    "    t := p[1..=b]\n"
    "    return s.len * 100 + t.len + int(t[k])\n"
    "}\n"
    "\n"
    "fn fixed(p: [*]u8) -> []u8 {\n"
    "    return p[2..5]\n"
    "}\n"
    "\n"
    "fn first(s: []int) -> [*]int {\n"
    "    return s.ptr\n"
    "}\n"
    "\n"
    "fn items(b: *Buf) -> [*]int {\n"
    "    return b.items.ptr + b.n\n"
    "}\n"
    "\n"
    "fn local(k: int) -> int {\n"
    "    a := int.[1, 2, 3, 4]\n"
    "    p: [*]int = &a\n"
    "    q := p + 2\n"
    "    q[k] = 50\n"
    "    return a[2] * 100 + a[3] + p[1] * 10000\n"
    "}\n"
    "\n"
    "fn same(p: [*]int, q: [*]int) -> bool {\n"
    "    return p == q\n"
    "}\n"
    "\n"
    "export fn main(argc: i32, argv: [*][*]u8) -> i32 {\n"
    "    n := 0\n"
    "    for i in 0..argc {\n"
    "        n += length(argv[i])\n"
    "    }\n"
    "    return i32(n) * 100 + argc\n"
    "}\n";

static const char TOP_LEVEL[] =
    "import \"std/os\"\n"
    "\n"
    "fn length(s: cstring) -> int {\n"
    "    p: [*]u8 = s\n"
    "    n := 0\n"
    "    while p[n] != 0 {\n"
    "        n += 1\n"
    "    }\n"
    "    return n\n"
    "}\n"
    "\n"
    "fn count() -> int {\n"
    "    return os.args.len\n"
    "}\n"
    "\n"
    "fn skip() {\n"
    "    os.args = os.args[1..]\n"
    "}\n"
    "\n"
    "fn skipped() -> int {\n"
    "    skip()\n"
    "    return count()\n"
    "}\n"
    "\n"
    "fn pick(a: []cstring, n: int) -> int {\n"
    "    return a.len * 10 + n\n"
    "}\n"
    "\n"
    "total := 0\n"
    "for a in os.args {\n"
    "    total += length(a)\n"
    "}\n"
    "if total == 0 {\n"
    "    return\n"
    "}\n"
    "both := pick(os.args, skipped())\n"
    "if count() == 0 {\n"
    "    return -1\n"
    "}\n"
    "return i32(total) * 1000 + i32(both)\n";

static const char *const MANY_GRID_FUNCTIONS[] = {
    "walk_many", "cut_many", "ends_many", "ptr_many", "same_many",
};

enum
{
    WORD_B_COND = 0x54000000u,
    B_COND_FIELDS = 0x00FFFFEFu,
};

typedef struct
{
    int32_t x, y, z;
} P3;

typedef struct
{
    Slice items;
    int64_t n;
} ManyBuf;

typedef int64_t MGET(void *, const int64_t *, int64_t);
typedef void MPUT(void *, int32_t *, int64_t, int64_t);
typedef int64_t MTHIRD(void *, const P3 *, int64_t);
typedef int64_t MMOVED(void *, const char *, uint64_t, uint64_t);
typedef int64_t MLEN(void *, const char *);
typedef int64_t MAFTER(void *, const char *, uint64_t);
typedef Slice MFIXED(void *, const char *);
typedef const int64_t *MFIRST(void *, Slice);
typedef const int64_t *MITEMS(void *, const ManyBuf *);
typedef bool MSAME(void *, const int64_t *, const int64_t *);
typedef int32_t MAIN(int32_t, char **);

static const char MANY_TEXT[] = "0123456789";

const char *
chibi_c_text(void)
{
    return MANY_TEXT;
}

const char *
chibi_c_find(const char *s, uint8_t c)
{
    return strchr(s, c);
}

int64_t
chibi_c_count(const char *s)
{
    return (int64_t)strlen(s);
}

int64_t
chibi_c_lengths(int64_t n, ...)
{
    va_list ap;
    va_start(ap, n);
    int64_t total = 0;
    for (int64_t i = 0; i < n; i++) {
        total += (int64_t)strlen(va_arg(ap, const char *));
    }
    va_end(ap);
    return total;
}

TEST_CASE(many_pointers)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, MANY_POINTERS));

    int64_t ints[] = { 10, 20, 30, 40 };
    REQUIRE(((MGET *)fn(&p, "get"))(CONTEXT, ints, 2) == 30);
    REQUIRE(((MGET *)fn(&p, "get"))(CONTEXT, ints + 3, -3) == 10);
    REQUIRE_ARM64_CODE(count_words(&p, "get", WORD_B_COND, B_COND_FIELDS) == 0);

    int32_t words[] = { 1, 2, 3, 4 };
    ((MPUT *)fn(&p, "put"))(
        CONTEXT,
        words + 2,
        (int64_t)(JUNK << 32 | (uint32_t)-1),
        (int64_t)(JUNK << 32 | 77u)
    );
    REQUIRE(words[1] == 77 && words[0] == 1 && words[2] == 3);

    P3 points[] = { { 1, 2, 3 }, { 4, 5, 6 }, { 7, 8, 9 }, { 10, 11, 12 } };
    REQUIRE(((MTHIRD *)fn(&p, "third"))(CONTEXT, points, 1) == 5009);
    REQUIRE(((MTHIRD *)fn(&p, "third"))(CONTEXT, points + 2, -1) == 5009);
    REQUIRE(((MTHIRD *)fn(&p, "third"))(CONTEXT, points, 2) == 8012);

    MMOVED *moved = (MMOVED *)fn(&p, "moved");
    REQUIRE(moved(CONTEXT, MANY_TEXT, JUNK << 32 | 5u, JUNK << 8 | (uint8_t)-2) == '3');
    REQUIRE(moved(CONTEXT, MANY_TEXT, JUNK << 32 | 2u, JUNK << 8 | 7u) == '9');

    REQUIRE(((MLEN *)fn(&p, "length"))(CONTEXT, "chibi") == 5);
    REQUIRE(((MLEN *)fn(&p, "length"))(CONTEXT, "") == 0);
    REQUIRE(((MAFTER *)fn(&p, "after"))(CONTEXT, "usr/lib/x", JUNK << 8 | '/') == 5009);
    REQUIRE(((MLEN *)fn(&p, "lengths"))(CONTEXT, "chibi") == 8);

    int64_t r = 0;
    REQUIRE(call_i2((I2 *)fn(&p, "view"), 2, 5, &r) == 0 && r == 3051);
    REQUIRE(call_i2((I2 *)fn(&p, "view"), 0, 2, &r) == 0 && r == 2049);
    REQUIRE(call_i2((I2 *)fn(&p, "view"), 4, 3, &r) == TRAP_ORDER);
    REQUIRE(call_i2((I2 *)fn(&p, "view"), 0, -1, &r) == TRAP_NEGATIVE_END);
    REQUIRE(call_i2((I2 *)fn(&p, "view"), -1, 2, &r) == TRAP_ORDER);
    REQUIRE(call_i2((I2 *)fn(&p, "view"), 3, 4, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "ends"), 5, 0, &r) == 0 && r == 554);
    REQUIRE(call_i2((I2 *)fn(&p, "ends"), 9, 8, &r) == 0 && r == 966);
    REQUIRE(call_i2((I2 *)fn(&p, "ends"), -1, 0, &r) == TRAP_NEGATIVE_END);
    REQUIRE(call_i2((I2 *)fn(&p, "ends"), 3, 3, &r) == TRAP_BOUNDS);
    REQUIRE(call_i2((I2 *)fn(&p, "ends"), INT64_MAX, 0, &r) == TRAP_OVERFLOW);

    Slice fixed = ((MFIXED *)fn(&p, "fixed"))(CONTEXT, MANY_TEXT);
    REQUIRE(fixed.ptr == MANY_TEXT + 2 && fixed.len == 3);
    REQUIRE(((MFIRST *)fn(&p, "first"))(CONTEXT, (Slice){ ints + 1, 2 }) == ints + 1);
    ManyBuf buf = { { ints, 4 }, 3 };
    REQUIRE(((MITEMS *)fn(&p, "items"))(CONTEXT, &buf) == ints + 3);

    I1 *local = (I1 *)fn(&p, "local");
    REQUIRE(local(CONTEXT, 0) == 25004);
    REQUIRE(local(CONTEXT, 1) == 20350);
    REQUIRE(local(CONTEXT, -1) == 500304);
    REQUIRE(local(CONTEXT, -2) == 20304);

    MSAME *same = (MSAME *)fn(&p, "same");
    REQUIRE(same(CONTEXT, ints, ints) && !same(CONTEXT, ints, ints + 1));

    char a0[] = "chibi", a1[] = "run", a2[] = "x";
    char *argv[] = { a0, a1, a2, NULL };
    MAIN *entry = (MAIN *)export_named(&p, "main");
    REQUIRE(entry(3, argv) == 903);
    REQUIRE(entry(1, argv) == 501);
    REQUIRE(entry(0, argv) == 0);
    release_program(&p);

    REQUIRE(build(&p, MANY_GRID));
    REQUIRE(agree_on_grid(&p, MANY_GRID_FUNCTIONS, sizeof MANY_GRID_FUNCTIONS / sizeof MANY_GRID_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const BIT_GRID_FUNCTIONS[] = {
    "grid_int", "grid_u64", "grid_u32", "grid_i32",
    "grid_u16", "grid_i16", "grid_u8", "grid_i8",
};

enum
{
    WORD_RBIT_X = 0xDAC00000u,
    WORD_CLZ_X = 0xDAC01000u,
    WORD_CLZ_W = 0x5AC01000u,
    WORD_SUB_W_16 = 0x51004000u,
    WORD_CNT_8B = 0x0E205800u,
    WORD_ADDV_8B = 0x0E31B800u,
    REGISTER_FIELDS = 0x3FFu,
};

TEST_CASE(bit_counts)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, BIT_COUNTS));

    I1 *u8s = (I1 *)fn(&p, "pack_u8");
    REQUIRE(u8s(CONTEXT, (int64_t)(JUNK << 8)) == 808);
    REQUIRE(u8s(CONTEXT, (int64_t)(JUNK << 8 | 1u)) == 10700);
    REQUIRE(u8s(CONTEXT, (int64_t)(JUNK << 8 | 0x80u)) == 10007);
    REQUIRE(u8s(CONTEXT, (int64_t)(JUNK << 8 | 0xFFu)) == 80000);
    REQUIRE(u8s(CONTEXT, (int64_t)(JUNK << 8 | 0x14u)) == 20302);

    I1 *i8s = (I1 *)fn(&p, "pack_i8");
    REQUIRE(i8s(CONTEXT, (int64_t)(JUNK << 8 | 0x80u)) == 10007);
    REQUIRE(i8s(CONTEXT, (int64_t)(JUNK << 8 | 0xFFu)) == 80000);
    REQUIRE(i8s(CONTEXT, (int64_t)(JUNK << 8)) == 808);
    REQUIRE(i8s(CONTEXT, (int64_t)(JUNK << 8 | 0x40u)) == 10106);
    REQUIRE(i8s(CONTEXT, (int64_t)(JUNK << 8 | 0x14u)) == 20302);

    I1 *u16s = (I1 *)fn(&p, "pack_u16");
    REQUIRE(u16s(CONTEXT, (int64_t)(JUNK << 16)) == 1616);
    REQUIRE(u16s(CONTEXT, (int64_t)(JUNK << 16 | 1u)) == 11500);
    REQUIRE(u16s(CONTEXT, (int64_t)(JUNK << 16 | 0x8000u)) == 10015);
    REQUIRE(u16s(CONTEXT, (int64_t)(JUNK << 16 | 0xFFFFu)) == 160000);
    REQUIRE(u16s(CONTEXT, (int64_t)(JUNK << 16 | 0x0F00u)) == 40408);

    I1 *i16s = (I1 *)fn(&p, "pack_i16");
    REQUIRE(i16s(CONTEXT, (int64_t)(JUNK << 16 | 0x8000u)) == 10015);
    REQUIRE(i16s(CONTEXT, (int64_t)(JUNK << 16 | 0xFFFFu)) == 160000);
    REQUIRE(i16s(CONTEXT, (int64_t)(JUNK << 16 | 0xFFFEu)) == 150001);
    REQUIRE(i16s(CONTEXT, (int64_t)(JUNK << 16)) == 1616);

    I1 *u32s = (I1 *)fn(&p, "pack_u32");
    REQUIRE(u32s(CONTEXT, (int64_t)(JUNK << 32)) == 3232);
    REQUIRE(u32s(CONTEXT, (int64_t)(JUNK << 32 | 1u)) == 13100);
    REQUIRE(u32s(CONTEXT, (int64_t)(JUNK << 32 | 0x80000000u)) == 10031);
    REQUIRE(u32s(CONTEXT, (int64_t)(JUNK << 32 | 0xFFFFFFFFu)) == 320000);
    REQUIRE(u32s(CONTEXT, (int64_t)(JUNK << 32 | 0x00F0F000u)) == 80812);

    I1 *i32s = (I1 *)fn(&p, "pack_i32");
    REQUIRE(i32s(CONTEXT, (int64_t)(JUNK << 32 | 0x80000000u)) == 10031);
    REQUIRE(i32s(CONTEXT, (int64_t)(JUNK << 32 | 0xFFFFFFFFu)) == 320000);
    REQUIRE(i32s(CONTEXT, (int64_t)(JUNK << 32)) == 3232);
    REQUIRE(i32s(CONTEXT, (int64_t)(JUNK << 32 | 0x40000000u)) == 10130);

    I1 *u64s = (I1 *)fn(&p, "pack_u64");
    REQUIRE(u64s(CONTEXT, 0) == 6464);
    REQUIRE(u64s(CONTEXT, 1) == 16300);
    REQUIRE(u64s(CONTEXT, INT64_MIN) == 10063);
    REQUIRE(u64s(CONTEXT, -1) == 640000);
    REQUIRE(u64s(CONTEXT, 0x0000F00000000000) == 41644);

    I1 *ints = (I1 *)fn(&p, "pack_int");
    REQUIRE(ints(CONTEXT, INT64_MIN) == 10063);
    REQUIRE(ints(CONTEXT, -1) == 640000);
    REQUIRE(ints(CONTEXT, 0) == 6464);
    REQUIRE(ints(CONTEXT, 0x00FF000000000000) == 80848);

    REQUIRE(((I1 *)fn(&p, "tz64"))(CONTEXT, INT64_MIN) == 63);
    REQUIRE(((I1 *)fn(&p, "ones64"))(CONTEXT, -1) == 64);
    REQUIRE(((I1 *)fn(&p, "lz16"))(CONTEXT, (int64_t)(JUNK << 16 | 0x00F0u)) == 8);
    REQUIRE_ARM64_CODE(count_words(&p, "tz64", WORD_RBIT_X, REGISTER_FIELDS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "tz64", WORD_CLZ_X, REGISTER_FIELDS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "tz64", WORD_B_COND, B_COND_FIELDS) == 0);
    REQUIRE_ARM64_CODE(count_words(&p, "ones64", WORD_CNT_8B, REGISTER_FIELDS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "ones64", WORD_ADDV_8B, REGISTER_FIELDS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "lz16", WORD_CLZ_W, REGISTER_FIELDS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "lz16", WORD_SUB_W_16, REGISTER_FIELDS) == 1);
    release_program(&p);

    REQUIRE(build(&p, BIT_GRID));
    REQUIRE(agree_on_grid(&p, BIT_GRID_FUNCTIONS, sizeof BIT_GRID_FUNCTIONS / sizeof BIT_GRID_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const OVERFLOW_GRID_FUNCTIONS[] = {
    "ov_int", "ov_u64", "ov_i32", "ov_u32", "ov_i16", "ov_u16", "ov_i8", "ov_u8",
};

typedef bool B2(void *, int64_t, int64_t);
typedef uint32_t U2(void *, int64_t, int64_t);

enum
{
    WORD_ADDS_X_ZR = 0xAB00001Fu,
    WORD_ADDS_X_ZR_1 = 0xB100041Fu,
    WORD_SUBS_X_ZR_1 = 0xF100041Fu,
    WORD_CMP_X_0 = 0xF100001Fu,
    WORD_CMP_ASR_63 = 0xEB80FC1Fu,
    WORD_CMP_UXTW = 0xEB20401Fu,
    WORD_CMP_SXTB = 0x6B20801Fu,
    WORD_SMULH = 0x9B407C00u,
    WORD_UMULH = 0x9BC07C00u,
    WORD_UMULL = 0x9BA07C00u,
    WORD_MUL_X = 0x9B007C00u,
    WORD_CSET_NE = 0x1A9F07E0u,
    WORD_CSET_VS = 0x1A9F77E0u,
    WORD_CSET_HS = 0x1A9F37E0u,
    SOURCE_FIELDS = 0x001F03E0u,
    THREE_REGISTERS = 0x001F03FFu,
    RN_FIELD = 0x000003E0u,
    RD_FIELD = 0x0000001Fu,
    CSET_FIELDS = 0x0000F01Fu,
};

TEST_CASE(overflow_tests)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, OVERFLOW_TESTS));

    I2 *carry = (I2 *)fn(&p, "carry");
    REQUIRE(carry(CONTEXT, -1, 1) == 1);
    REQUIRE(carry(CONTEXT, -1, 0) == 0);
    REQUIRE(carry(CONTEXT, INT64_MIN, INT64_MIN) == 1);
    REQUIRE(carry(CONTEXT, INT64_MIN, INT64_MAX) == 0);

    B2 *signed_add = (B2 *)fn(&p, "signed_add");
    REQUIRE(signed_add(CONTEXT, INT64_MAX, 1));
    REQUIRE(!signed_add(CONTEXT, INT64_MAX, 0));
    REQUIRE(signed_add(CONTEXT, INT64_MIN, -1));
    REQUIRE(!signed_add(CONTEXT, INT64_MIN, INT64_MAX));
    REQUIRE(signed_add(CONTEXT, -1, INT64_MIN));

    B2 *mul64 = (B2 *)fn(&p, "mul64");
    REQUIRE(mul64(CONTEXT, 3037000500, 3037000500));
    REQUIRE(!mul64(CONTEXT, 3037000499, 3037000499));
    REQUIRE(mul64(CONTEXT, INT64_MIN, -1));
    REQUIRE(mul64(CONTEXT, -1, INT64_MIN));
    REQUIRE(!mul64(CONTEXT, INT64_MIN, 1));
    REQUIRE(mul64(CONTEXT, 4611686018427387904, 2));
    REQUIRE(!mul64(CONTEXT, -4611686018427387904, 2));

    B2 *umul64 = (B2 *)fn(&p, "umul64");
    REQUIRE(umul64(CONTEXT, 4294967296, 4294967296));
    REQUIRE(!umul64(CONTEXT, 4294967295, 4294967297));
    REQUIRE(!umul64(CONTEXT, -1, 1));
    REQUIRE(umul64(CONTEXT, -1, 2));

    B2 *mulu32 = (B2 *)fn(&p, "mulu32");
    REQUIRE(mulu32(CONTEXT, (int64_t)(JUNK << 32 | 65536u), (int64_t)(JUNK << 32 | 65536u)));
    REQUIRE(!mulu32(CONTEXT, (int64_t)(JUNK << 32 | 65535u), (int64_t)(JUNK << 32 | 65537u)));

    B2 *borrow32 = (B2 *)fn(&p, "borrow32");
    REQUIRE(borrow32(CONTEXT, (int64_t)(JUNK << 32 | 5u), (int64_t)(JUNK << 32 | 6u)));
    REQUIRE(!borrow32(CONTEXT, (int64_t)(JUNK << 32 | 6u), (int64_t)(JUNK << 32 | 6u)));
    REQUIRE(!borrow32(CONTEXT, (int64_t)(JUNK << 32 | 0xFFFFFFFFu), (int64_t)(JUNK << 32)));

    B2 *mul16 = (B2 *)fn(&p, "mul16");
    REQUIRE(!mul16(CONTEXT, (int64_t)(JUNK << 16 | 255u), (int64_t)(JUNK << 16 | 257u)));
    REQUIRE(mul16(CONTEXT, (int64_t)(JUNK << 16 | 256u), (int64_t)(JUNK << 16 | 256u)));

    B2 *sub8 = (B2 *)fn(&p, "sub8");
    REQUIRE(sub8(CONTEXT, (int64_t)(JUNK << 8 | 0x80u), 1));
    REQUIRE(!sub8(CONTEXT, (int64_t)(JUNK << 8 | 0x81u), 1));
    REQUIRE(sub8(CONTEXT, 127, (int64_t)(JUNK << 8 | 0xFFu)));
    REQUIRE(sub8(CONTEXT, 0, (int64_t)(JUNK << 8 | 0x80u)));
    REQUIRE(!sub8(CONTEXT, (int64_t)(JUNK << 8 | 0xFFu), (int64_t)(JUNK << 8 | 0x80u)));

    B1 *add_one = (B1 *)fn(&p, "add_one");
    REQUIRE(add_one(CONTEXT, INT64_MAX));
    REQUIRE(!add_one(CONTEXT, INT64_MAX - 1));
    B1 *add_minus_one = (B1 *)fn(&p, "add_minus_one");
    REQUIRE(add_minus_one(CONTEXT, INT64_MIN));
    REQUIRE(!add_minus_one(CONTEXT, INT64_MIN + 1));

    I2 *checked_add = (I2 *)fn(&p, "checked_add");
    REQUIRE(checked_add(CONTEXT, 40, 2) == 42);
    REQUIRE(checked_add(CONTEXT, INT64_MAX, 1) == (INT64_MIN ^ 1));
    REQUIRE(checked_add(CONTEXT, INT64_MIN, -1) == (INT64_MAX ^ 1));
    U2 *wrapped_mul = (U2 *)fn(&p, "wrapped_mul");
    REQUIRE(wrapped_mul(CONTEXT, (int64_t)(JUNK << 32 | 65536u), (int64_t)(JUNK << 32 | 65536u)) == 0);
    REQUIRE(wrapped_mul(CONTEXT, 65535, 65537) == 4294967295u);
    REQUIRE(wrapped_mul(CONTEXT, 0xFFFFFFFF, 0xFFFFFFFF) == 1);
    I2 *from_pair = (I2 *)fn(&p, "from_pair");
    REQUIRE(from_pair(CONTEXT, 100, 30) == 140);
    REQUIRE(from_pair(CONTEXT, (int64_t)(JUNK << 16 | 0x8000u), 1) == 65535);
    REQUIRE(from_pair(CONTEXT, 32767, -1) == -65535);

    REQUIRE_ARM64_CODE(count_words(&p, "carry", WORD_ADDS_X_ZR, SOURCE_FIELDS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "carry", WORD_CSET_HS, RD_FIELD) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "carry", WORD_CSET_NE, CSET_FIELDS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "signed_add", WORD_ADDS_X_ZR, SOURCE_FIELDS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "signed_add", WORD_CSET_VS, RD_FIELD) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "mul64", WORD_SMULH, THREE_REGISTERS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "mul64", WORD_CMP_ASR_63, SOURCE_FIELDS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "mul64", WORD_CSET_NE, RD_FIELD) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "umul64", WORD_UMULH, THREE_REGISTERS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "umul64", WORD_CMP_X_0, RN_FIELD) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "umul64", WORD_MUL_X, THREE_REGISTERS) == 0);
    REQUIRE_ARM64_CODE(count_words(&p, "mulu32", WORD_UMULL, THREE_REGISTERS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "mulu32", WORD_CMP_UXTW, SOURCE_FIELDS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "sub8", WORD_CMP_SXTB, SOURCE_FIELDS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "add_one", WORD_ADDS_X_ZR_1, RN_FIELD) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "add_minus_one", WORD_SUBS_X_ZR_1, RN_FIELD) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "wrapped_mul", WORD_UMULL, THREE_REGISTERS) == 0);
    release_program(&p);

    REQUIRE(build(&p, OVERFLOW_GRID));
    REQUIRE(agree_on_grid(&p, OVERFLOW_GRID_FUNCTIONS, sizeof OVERFLOW_GRID_FUNCTIONS / sizeof OVERFLOW_GRID_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const MUL_HIGH_FUNCTIONS[] = { "mh_grid", "mh_hash" };

static u64
high_half(u64 a, u64 b)
{
    return (u64)((unsigned __int128)a * b >> 64);
}

static int64_t
mh_grid_want(int64_t a, int64_t b)
{
    static const u64 v[16] = {
        0, 1, 2, 3, 4294967295u, 4294967296u, 4294967297u, 6148914691236517205u,
        9223372036854775807u, 9223372036854775808u, 9223372036854775809u,
        12297829382473034410u, 18446744073709551613u, 18446744073709551614u,
        18446744073709551615u, 11400714819323198485u,
    };
    u64 x = v[a & 15];
    u64 y = v[b & 15];
    u64 h = high_half(x, y);
    u64 k = high_half(x, 11400714819323198485u);
    u64 m = high_half(3, y);
    u64 c = high_half(UINT64_MAX, UINT64_MAX);
    return (int64_t)(h ^ k * 3 ^ m * 5 ^ c);
}

static int64_t
mh_hash_want(int64_t a, int64_t b)
{
    u64 p = (u64)a ^ 0x2D358DCCAA6C78A5u;
    u64 q = (u64)b ^ 0x8BB84B93962EACC9u;
    return (int64_t)(p * q ^ high_half(p, q));
}

TEST_CASE(mul_high_tests)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, MUL_HIGH));
    REQUIRE(agree_on_grid(&p, MUL_HIGH_FUNCTIONS, sizeof MUL_HIGH_FUNCTIONS / sizeof MUL_HIGH_FUNCTIONS[0]));

    I2 *grid = (I2 *)fn(&p, "mh_grid");
    I2 *hash = (I2 *)fn(&p, "mh_hash");
    for (int64_t a = -3; a <= 20; a++) {
        for (int64_t b = -3; b <= 20; b++) {
            REQUIRE(grid(CONTEXT, a, b) == mh_grid_want(a, b));
            REQUIRE(hash(CONTEXT, a, b) == mh_hash_want(a, b));
        }
    }
    REQUIRE(hash(CONTEXT, INT64_MIN, INT64_MAX) == mh_hash_want(INT64_MIN, INT64_MAX));
    REQUIRE(hash(CONTEXT, -1, INT64_MIN) == mh_hash_want(-1, INT64_MIN));

    REQUIRE_ARM64_CODE(count_words(&p, "mh_hash", WORD_UMULH, THREE_REGISTERS) == 1);
    release_program(&p);
    return true;
}

static const char *const BITCAST_FUNCTIONS[] = {
    "bc_f32",  "bc_f64",     "bc_from",          "bc_ints",    "bc_pointers", "bc_misaligned",
    "bc_many", "bc_strided", "bc_float_pointer", "bc_special",
};

typedef struct
{
    const char *name;
    int64_t a;
    int64_t b;
    int64_t want;
    int trap;
} CallCase;

static const CallCase BITCAST_CASES[] = {
    { "bc_f32", 7, 2, 1075139925, 0 },
    { "bc_f32", -6, 1, 3233808384, 0 },
    { "bc_f32", 13, -3, 3230313131, 0 },
    { "bc_f64", 5, 1, 4609434218613702656, 0 },
    { "bc_f64", 0, 3, -4609434218613702656, 0 },
    { "bc_f64", -3, 12, -4599582594428829696, 0 },
    { "bc_from", 1, 2, 2717, 0 },
    { "bc_from", 5, 7, 2586, 0 },
    { "bc_from", -3, 11, 2851, 0 },
    { "bc_ints", 0, 0, 15032385920, 0 },
    { "bc_ints", 200, 40000, 15032269472, 0 },
    { "bc_ints", -3, -1, 15032385899, 0 },
    { "bc_pointers", 2, 5, 808, 0 },
    { "bc_pointers", 7, 15, 2323, 0 },
    { "bc_misaligned", 1, 0, 20, 0 },
    { "bc_misaligned", 1, 4, 0, TRAP_ALIGN },
    { "bc_misaligned", 3, 8, 40, 0 },
    { "bc_many", 1, 0, 84281099, 0 },
    { "bc_many", 1, 1, 0, TRAP_ALIGN },
    { "bc_many", 6, 2, 151653138, 0 },
    { "bc_strided", 0, 0, 16909060, 0 },
    { "bc_strided", 1, 4, 151653132, 0 },
    { "bc_strided", 2, 5, 84281096, 0 },
    { "bc_strided", 0, 2, 0, TRAP_ALIGN },
    { "bc_strided", 1, 6, 0, TRAP_ALIGN },
    { "bc_float_pointer", 0, 0, 11, 0 },
    { "bc_float_pointer", 2, 1, 33, 0 },
    { "bc_float_pointer", 3, 3, 44, 0 },
    { "bc_float_pointer", 1, 4, 0, TRAP_ALIGN },
    { "bc_float_pointer", 3, 5, 0, TRAP_ALIGN },
    { "bc_special", 0, 0, 32855, 0 },
    { "bc_special", 5, -7, 32860, 0 },
    { "bc_special", -100, 3, 32755, 0 },
};

TEST_CASE(bitcasts)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, BITCASTS));
    for (size_t k = 0; k < sizeof BITCAST_CASES / sizeof BITCAST_CASES[0]; k++) {
        CallCase t = BITCAST_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, BITCAST_FUNCTIONS, sizeof BITCAST_FUNCTIONS / sizeof BITCAST_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const OPTIONAL_FUNCTIONS[] = {
    "opt_list",          "opt_unwrap",      "opt_or_else",
    "opt_assign",        "opt_compare",     "opt_bitcast",
    "opt_struct",        "opt_chain",       "opt_global",
    "opt_copies",        "opt_high",        "opt_literal",
    "opt_narrow_list",   "opt_narrow_else", "opt_narrow_assign",
    "opt_narrow_loops",  "opt_narrow_or",   "opt_narrow_not",
    "opt_narrow_nested",
};

static const CallCase OPTIONAL_CASES[] = {
    { "opt_list", 0, 5, 0, 0 },
    { "opt_list", 3, 2, 363, 0 },
    { "opt_list", -2, 4, 182, 0 },
    { "opt_list", 5, -3, -29, 0 },
    { "opt_unwrap", 7, 1, 8, 0 },
    { "opt_unwrap", -4, 3, -3, 0 },
    { "opt_unwrap", 7, 0, 0, TRAP_NIL },
    { "opt_unwrap", 2, -5, 0, TRAP_NIL },
    { "opt_or_else", 5, 3, 5000, 0 },
    { "opt_or_else", 3, 5, 5107, 0 },
    { "opt_or_else", 4, 4, 4107, 0 },
    { "opt_or_else", -2, -7, -2000, 0 },
    { "opt_assign", 3, 5, 353, 0 },
    { "opt_assign", 4, 7, 747, 0 },
    { "opt_assign", -1, 2, -81, 0 },
    { "opt_assign", 0, -3, -303, 0 },
    { "opt_compare", 2, 2, 126, 0 },
    { "opt_compare", 2, 3, 62, 0 },
    { "opt_compare", -1, -1, 126, 0 },
    { "opt_bitcast", 6, 1, 62, 0 },
    { "opt_bitcast", -3, 9, -28, 0 },
    { "opt_bitcast", 6, 0, 0, TRAP_NIL },
    { "opt_bitcast", 6, -1, 0, TRAP_NIL },
    { "opt_struct", 5, 9, 5, 0 },
    { "opt_struct", 0, 9, 9, 0 },
    { "opt_struct", -4, -6, -6, 0 },
    { "opt_chain", 3, 9, 3, 0 },
    { "opt_chain", 1, 9, 9, 0 },
    { "opt_chain", 1, 2, 7, 0 },
    { "opt_chain", 5, 1, 5, 0 },
    { "opt_global", 5, 3, 45, 0 },
    { "opt_global", 3, 5, 44, 0 },
    { "opt_global", -2, -2, 39, 0 },
    { "opt_copies", 5, 3, 8, 0 },
    { "opt_copies", 5, 0, 110, 0 },
    { "opt_copies", -7, -2, 86, 0 },
    { "opt_high", 1, 2, 12, 0 },
    { "opt_high", 2, 3, 3, 0 },
    { "opt_high", 3, 5, 15, 0 },
    { "opt_high", 1, 0, 10, 0 },
    { "opt_high", 2, 4, 0, TRAP_NIL },
    { "opt_literal", 5, 9, 500507, 0 },
    { "opt_literal", 5, 0, 510605, 0 },
    { "opt_literal", -1, 2, 25535855, 0 },
    { "opt_literal", 200, 4, 20020007, 0 },
    { "opt_narrow_list", 0, 9, 0, 0 },
    { "opt_narrow_list", 3, 2, -184, 0 },
    { "opt_narrow_list", 3, 52, 52138, 0 },
    { "opt_narrow_list", 2, 70, 60000, 0 },
    { "opt_narrow_list", -1, 45, 375, 0 },
    { "opt_narrow_else", 3, 4, 300343, 0 },
    { "opt_narrow_else", 3, -1, 300032, 0 },
    { "opt_narrow_else", -2, 5, 1, 0 },
    { "opt_narrow_else", 0, 0, 1, 0 },
    { "opt_narrow_assign", 5, 3, 4205, 0 },
    { "opt_narrow_assign", 2, 7, 6895, 0 },
    { "opt_narrow_assign", 4, -1, 804, 0 },
    { "opt_narrow_assign", -3, -3, -600, 0 },
    { "opt_narrow_loops", 2, 1, 120220, 0 },
    { "opt_narrow_loops", 3, 0, 180305, 0 },
    { "opt_narrow_loops", 4, 5, -1000, 0 },
    { "opt_narrow_loops", 7, 6, 5, 0 },
    { "opt_narrow_loops", -1, 3, 19905, 0 },
    { "opt_narrow_or", 5, 3, 502, 0 },
    { "opt_narrow_or", 2, 9, 7, 0 },
    { "opt_narrow_or", 0, 4, 7, 0 },
    { "opt_narrow_or", 6, 0, 7, 0 },
    { "opt_narrow_or", -1, -8, -93, 0 },
    { "opt_narrow_not", 3, 4, 3344, 0 },
    { "opt_narrow_not", 3, 1, 311, 0 },
    { "opt_narrow_not", 3, -1, 41, 0 },
    { "opt_narrow_not", -2, 5, -69, 0 },
    { "opt_narrow_not", 5, 2, 522, 0 },
    { "opt_narrow_nested", 3, 1, 1334, 0 },
    { "opt_narrow_nested", -2, 5, 780, 0 },
    { "opt_narrow_nested", 4, 0, -1, 0 },
    { "opt_narrow_nested", 0, 2, 1000, 0 },
};

TEST_CASE(optionals)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, OPTIONALS));
    for (size_t k = 0; k < sizeof OPTIONAL_CASES / sizeof OPTIONAL_CASES[0]; k++) {
        CallCase t = OPTIONAL_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, OPTIONAL_FUNCTIONS, sizeof OPTIONAL_FUNCTIONS / sizeof OPTIONAL_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const STRING_FUNCTIONS[] = {
    "str_byte",   "str_named",  "str_escape_bytes", "str_nul",
    "str_optional", "str_struct", "str_pointer",
};

static const CallCase STRING_CASES[] = {
    { "str_byte", 0, 0, 10400, 0 },
    { "str_byte", 7, -3, 11897, 0 },
    { "str_byte", -2, 4, 3204, 0 },
    { "str_named", 1, 2, 101108, 0 },
    { "str_named", 5, 1, 44032, 0 },
    { "str_escape_bytes", 0, 0, 113000, 0 },
    { "str_escape_bytes", 1, 2, 92003, 0 },
    { "str_escape_bytes", 7, -3, 10008, 0 },
    { "str_escape_bytes", -2, 4, 159014, 0 },
    { "str_escape_bytes", 13, 3, 128016, 0 },
    { "str_escape_bytes", 5, 1, 8006, 0 },
    { "str_nul", 7, -3, 10, 0 },
    { "str_optional", 7, -3, 103114, 0 },
    { "str_optional", 0, 0, 101108, 0 },
    { "str_struct", 1, 2, 97123, 0 },
    { "str_struct", 7, -3, 101118, 0 },
    { "str_pointer", 13, 3, 120160, 0 },
};

TEST_CASE(strings)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, STRINGS));
    for (size_t k = 0; k < sizeof STRING_CASES / sizeof STRING_CASES[0]; k++) {
        CallCase t = STRING_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, STRING_FUNCTIONS, sizeof STRING_FUNCTIONS / sizeof STRING_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const VALUE_IF_FUNCTIONS[] = {
    "vif_pick",  "vif_small", "vif_side",  "vif_nested", "vif_float", "vif_f32",
    "vif_narrow", "vif_loop", "vif_arg",   "vif_const",  "vif_bool",  "vif_widen",
    "vif_spill", "vif_mixed", "vif_while", "vif_ptr",    "vif_slices", "vif_lists",
};

static const CallCase VALUE_IF_CASES[] = {
    { "vif_pick", 3, 5, 3, 0 },
    { "vif_pick", 7, -2, -2, 0 },
    { "vif_small", 5, 1, 200300, 0 },
    { "vif_small", 2, 2, 6700, 0 },
    { "vif_side", 5, 1, 50500, 0 },
    { "vif_side", 1, 4, 40004, 0 },
    { "vif_nested", -1, 0, 1, 0 },
    { "vif_nested", 0, 0, 2, 0 },
    { "vif_nested", 2, 5, 3, 0 },
    { "vif_nested", 5, 2, 4, 0 },
    { "vif_float", 4, 1, 100, 0 },
    { "vif_float", 3, 0, 25, 0 },
    { "vif_f32", 5, 1, 150, 0 },
    { "vif_f32", 1, 5, 25, 0 },
    { "vif_narrow", 1, 7, 8, 0 },
    { "vif_narrow", 0, 7, -1, 0 },
    { "vif_loop", 2, 0, 10, 0 },
    { "vif_loop", -3, 0, 35, 0 },
    { "vif_arg", 5, 1, 8, 0 },
    { "vif_arg", 1, 5, 9, 0 },
    { "vif_const", 3, 4, 304, 0 },
    { "vif_bool", 5, 1, 1, 0 },
    { "vif_bool", -5, -1, 0, 0 },
    { "vif_bool", 1, 5, 1, 0 },
    { "vif_widen", 70000, 3, 4464, 0 },
    { "vif_widen", 5, -2, -2, 0 },
    { "vif_spill", 9, 3, 16, 0 },
    { "vif_spill", 1, 5, 12, 0 },
    { "vif_mixed", 3, 4, 4, 0 },
    { "vif_mixed", -1, 4, -1, 0 },
    { "vif_mixed", 6, 4, -7, 0 },
    { "vif_while", 3, 9, 3, 0 },
    { "vif_while", -1, 4, 4, 0 },
    { "vif_while", 0, -2, 0, 0 },
    { "vif_ptr", 5, 1, 105001, 0 },
    { "vif_ptr", 1, 5, 1105, 0 },
    { "vif_slices", 5, 1, 2730673, 0 },
    { "vif_slices", 1, 5, 2304362, 0 },
    { "vif_slices", 2, 2, 2298684, 0 },
    { "vif_lists", 5, 1, 61181, 0 },
    { "vif_lists", 1, 5, 23075, 0 },
};

TEST_CASE(value_ifs)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, VALUE_IFS));
    for (size_t k = 0; k < sizeof VALUE_IF_CASES / sizeof VALUE_IF_CASES[0]; k++) {
        CallCase t = VALUE_IF_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, VALUE_IF_FUNCTIONS, sizeof VALUE_IF_FUNCTIONS / sizeof VALUE_IF_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const STRING_TABLE_FUNCTIONS[] = {
    "st_name",   "st_optional", "st_keyword", "st_pair",          "st_grid_byte",
    "st_nested", "st_pointer",  "st_escape",  "st_find",          "st_global",
    "st_global_struct", "st_global_slots", "st_global_box", "st_spare",
};

static const CallCase STRING_TABLE_CASES[] = {
    { "st_name", 1, 2, 111111, 0 },
    { "st_optional", 1, 2, 1101, 0 },
    { "st_optional", 0, 0, 970, 0 },
    { "st_keyword", 1, 2, 10104101, 0 },
    { "st_keyword", 1, 1, 11905119, 0 },
    { "st_keyword", 0, 0, 10502045, 0 },
    { "st_pair", 1, 2, 99102, 0 },
    { "st_grid_byte", 1, 2, 120, 0 },
    { "st_nested", 1, 2, 80134, 0 },
    { "st_pointer", 1, 2, 121002, 0 },
    { "st_escape", 1, 2, 1959, 0 },
    { "st_escape", 0, 1, 432, 0 },
    { "st_find", 1, 2, 33, 0 },
};

static const char *
global_string(Program *p, const char *name, u32 offset)
{
    const char *s;
    memcpy(&s, p->n.globals + p->c.decls.value[decl_named(p, name)] + offset, sizeof s);
    return s;
}

TEST_CASE(string_tables)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, STRING_TABLES));
    REQUIRE(strcmp(global_string(&p, "st_label", 0), "label") == 0);
    REQUIRE(strcmp(global_string(&p, "st_table", 24), "three") == 0);
    REQUIRE(strcmp(global_string(&p, "st_kw", 16), "al") == 0);
    REQUIRE(agree_on_grid(&p, STRING_TABLE_FUNCTIONS, sizeof STRING_TABLE_FUNCTIONS / sizeof STRING_TABLE_FUNCTIONS[0]));
    for (size_t k = 0; k < sizeof STRING_TABLE_CASES / sizeof STRING_TABLE_CASES[0]; k++) {
        CallCase t = STRING_TABLE_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    release_program(&p);
    return true;
}

static const char *const STRUCT_IF_FUNCTIONS[] = {
    "sif_pick", "sif_literal", "sif_alias", "sif_nested", "sif_field", "sif_big",
    "sif_named", "sif_array", "sif_const", "sif_arg", "sif_return", "sif_loop",
    "sif_chain", "sif_order", "sif_rows",
};

static const CallCase STRUCT_IF_CASES[] = {
    { "sif_pick", 3, 5, 3005, 0 },
    { "sif_pick", 7, -2, -1993, 0 },
    { "sif_literal", 7, -2, 8074, 0 },
    { "sif_literal", 3, 5, 3082, 0 },
    { "sif_alias", 3, 5, 3005, 0 },
    { "sif_alias", -2, -3, 2003, 0 },
    { "sif_nested", -1, 4, 999, 0 },
    { "sif_nested", 0, -2, 1998, 0 },
    { "sif_nested", 3, 5, 3008, 0 },
    { "sif_field", 7, -2, 74, 0 },
    { "sif_field", 3, 5, 53, 0 },
    { "sif_big", 3, 5, 54353, 0 },
    { "sif_big", 6, 1, 11676, 0 },
    { "sif_named", 7, -2, 683, 0 },
    { "sif_named", -1, 4, 94, 0 },
    { "sif_array", 3, 5, 351, 0 },
    { "sif_array", 7, -2, -128, 0 },
    { "sif_const", 7, -2, 4328, 0 },
    { "sif_const", -1, 4, 4320, 0 },
    { "sif_arg", 7, -2, 23, 0 },
    { "sif_arg", 3, 5, 12, 0 },
    { "sif_return", 7, -2, 700, 0 },
    { "sif_return", 3, 5, 5, 0 },
    { "sif_loop", 3, 5, 910, 0 },
    { "sif_loop", -1, 4, -292, 0 },
    { "sif_chain", 7, -2, 698, 0 },
    { "sif_chain", 3, 5, 301, 0 },
    { "sif_chain", 1, 8, 801, 0 },
    { "sif_chain", -1, 4, -96, 0 },
    { "sif_chain", -3, 2, 707, 0 },
    { "sif_chain", 0, -2, -101, 0 },
    { "sif_order", 7, -2, 7078, 0 },
    { "sif_order", 3, 5, 3056, 0 },
    { "sif_rows", 7, -2, 681, 0 },
    { "sif_rows", 5, 5, 789, 0 },
    { "sif_rows", 3, 5, 532, 0 },
};

TEST_CASE(struct_ifs)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, STRUCT_IFS));
    for (size_t k = 0; k < sizeof STRUCT_IF_CASES / sizeof STRUCT_IF_CASES[0]; k++) {
        CallCase t = STRUCT_IF_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, STRUCT_IF_FUNCTIONS, sizeof STRUCT_IF_FUNCTIONS / sizeof STRUCT_IF_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const OPTIONAL_FN_FUNCTIONS[] = {
    "ofn_round",  "ofn_unwrap",  "ofn_check",   "ofn_or_else",
    "ofn_assign", "ofn_compare", "ofn_pass",    "ofn_global",
    "ofn_narrow", "ofn_choose",  "ofn_pointer",
};

static const CallCase OPTIONAL_FN_CASES[] = {
    { "ofn_round", 3, 4, 304, 0 },
    { "ofn_round", 0, 7, 70, 0 },
    { "ofn_round", -2, 5, -195, 0 },
    { "ofn_round", 0, -3, -30, 0 },
    { "ofn_unwrap", 7, 2, 6, 0 },
    { "ofn_unwrap", 3, 3, 0, TRAP_NIL },
    { "ofn_unwrap", -4, 1, -4, 0 },
    { "ofn_check", 3, 4, 11, 0 },
    { "ofn_check", 0, 9, 0, TRAP_NIL },
    { "ofn_check", -2, 5, -11, 0 },
    { "ofn_or_else", 5, 3, 5, 0 },
    { "ofn_or_else", 0, 3, 3, 0 },
    { "ofn_or_else", 0, 0, 77, 0 },
    { "ofn_or_else", -1, 0, -1, 0 },
    { "ofn_assign", 7, 2, 70505, 0 },
    { "ofn_assign", 0, 0, 50512, 0 },
    { "ofn_assign", -1, 4, -9493, 0 },
    { "ofn_compare", 2, 2, 1011, 0 },
    { "ofn_compare", 2, 3, 10, 0 },
    { "ofn_compare", 0, 0, 101, 0 },
    { "ofn_compare", 0, 5, 0, 0 },
    { "ofn_compare", 4, 0, 110, 0 },
    { "ofn_pass", 5, 2, 5, 0 },
    { "ofn_pass", 0, -1, -1, 0 },
    { "ofn_pass", 1, 3, 10, 0 },
    { "ofn_global", 5, 3, 5, 0 },
    { "ofn_global", 3, 5, 41, 0 },
    { "ofn_global", 0, -2, 41, 0 },
    { "ofn_narrow", 0, 2, 3308, 0 },
    { "ofn_narrow", 5, 2, 2211, 0 },
    { "ofn_narrow", -1, -3, 2190, 0 },
    { "ofn_choose", 5, 2, 3, 0 },
    { "ofn_choose", 1, 4, 4, 0 },
    { "ofn_choose", -1, 0, 1000, 0 },
    { "ofn_pointer", 5, 3, 8, 0 },
    { "ofn_pointer", -2, 7, 5, 0 },
};

TEST_CASE(optional_fns)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, OPTIONAL_FNS));
    for (size_t k = 0; k < sizeof OPTIONAL_FN_CASES / sizeof OPTIONAL_FN_CASES[0]; k++) {
        CallCase t = OPTIONAL_FN_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, OPTIONAL_FN_FUNCTIONS, sizeof OPTIONAL_FN_FUNCTIONS / sizeof OPTIONAL_FN_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const REST_ARG_FUNCTIONS[] = {
    "rst_none",    "rst_one",    "rst_many",  "rst_stack", "rst_index", "rst_order",
    "rst_structs", "rst_nested", "rst_widen", "rst_loop",  "rst_copy",  "rst_slices",
    "rst_floats",  "rst_strings", "rst_alias", "rst_arrays", "rst_calls", "rst_void",
};

static const CallCase REST_ARG_CASES[] = {
    { "rst_none", 2, 5, 20, 0 },
    { "rst_none", 0, -3, 0, 0 },
    { "rst_none", 1, 300, 10, 0 },
    { "rst_one", 2, 5, 7, 0 },
    { "rst_one", 0, -3, -3, 0 },
    { "rst_one", 1, 300, 301, 0 },
    { "rst_many", 2, 5, 19, 0 },
    { "rst_many", 0, -3, -7, 0 },
    { "rst_many", 1, 300, 899, 0 },
    { "rst_stack", 2, 5, 40, 0 },
    { "rst_stack", 0, -3, 36, 0 },
    { "rst_stack", 1, 300, 38, 0 },
    { "rst_index", 2, 5, 5, 0 },
    { "rst_index", 0, -3, 10, 0 },
    { "rst_index", 1, 300, 20, 0 },
    { "rst_index", 3, 0, 0, TRAP_BOUNDS },
    { "rst_index", -1, 0, 0, TRAP_BOUNDS },
    { "rst_order", 2, 5, 122308, 0 },
    { "rst_order", 0, -3, 120306, 0 },
    { "rst_order", 1, 300, 121307, 0 },
    { "rst_structs", 2, 5, 215273, 0 },
    { "rst_structs", 0, -3, 7173, 0 },
    { "rst_structs", 1, 300, 413213, 0 },
    { "rst_nested", 2, 5, 312, 0 },
    { "rst_nested", 0, -3, 300, 0 },
    { "rst_nested", 1, 300, 605, 0 },
    { "rst_widen", 2, 5, 2005007009, 0 },
    { "rst_widen", 0, -3, 13007009, 0 },
    { "rst_widen", 1, 300, 1012007009, 0 },
    { "rst_loop", 2, 5, 24, 0 },
    { "rst_loop", 0, -3, -6, 0 },
    { "rst_loop", 1, 300, 906, 0 },
    { "rst_copy", 2, 5, 7100, 0 },
    { "rst_copy", 0, -3, -2900, 0 },
    { "rst_copy", 1, 300, 301100, 0 },
    { "rst_slices", 2, 5, 230, 0 },
    { "rst_slices", 0, -3, 30, 0 },
    { "rst_slices", 1, 300, 140, 0 },
    { "rst_floats", 2, 5, 93, 0 },
    { "rst_floats", 0, -3, 1093, 0 },
    { "rst_floats", 1, 300, 380, 0 },
    { "rst_strings", 2, 5, 65098125, 0 },
    { "rst_strings", 0, -3, 65098118, 0 },
    { "rst_strings", 1, 300, 65098420, 0 },
    { "rst_alias", 2, 5, 77211071, 0 },
    { "rst_alias", 0, -3, 77011051, 0 },
    { "rst_alias", 1, 300, 77111061, 0 },
    { "rst_arrays", 2, 5, 123425, 0 },
    { "rst_arrays", 0, -3, 123405, 0 },
    { "rst_arrays", 1, 300, 123414, 0 },
    { "rst_calls", 2, 5, 223411, 0 },
    { "rst_calls", 0, -3, 25611, 0 },
    { "rst_calls", 1, 300, 123411, 0 },
    { "rst_void", 2, 5, 1225, 0 },
    { "rst_void", 0, -3, 1017, 0 },
    { "rst_void", 1, 300, 1420, 0 },
};

TEST_CASE(rest_args)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, REST_ARGS));
    for (size_t k = 0; k < sizeof REST_ARG_CASES / sizeof REST_ARG_CASES[0]; k++) {
        CallCase t = REST_ARG_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, REST_ARG_FUNCTIONS, sizeof REST_ARG_FUNCTIONS / sizeof REST_ARG_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const INLINE_MARK_FUNCTIONS[] = {
    "inl_step",
    "inl_mix",
    "inl_calls",
    "inl_parity",
    "inl_rare",
    "inl_guard",
};

static const CallCase INLINE_MARK_CASES[] = {
    { "inl_step", 2, 5, 9, 0 },
    { "inl_step", 0, -3, -3, 0 },
    { "inl_step", 1, 300, 302, 0 },
    { "inl_step", 4611686018427387904, 0, 0, TRAP_OVERFLOW },
    { "inl_mix", 2, 5, 130, 0 },
    { "inl_mix", 0, -3, -66, 0 },
    { "inl_mix", 1, 300, 6610, 0 },
    { "inl_calls", 2, 5, 132, 0 },
    { "inl_calls", 0, -3, -65, 0 },
    { "inl_calls", 1, 300, 6611, 0 },
    { "inl_calls", 7, 1, 5132, 0 },
    { "inl_calls", -1, 0, 5030, 0 },
    { "inl_parity", 4, 6, 10, 0 },
    { "inl_parity", 3, 9, 1, 0 },
    { "inl_rare", 2, 5, 1995, 0 },
    { "inl_rare", -3, 7, -3007, 0 },
    { "inl_rare", 9223372036854776, 0, 0, TRAP_OVERFLOW },
    { "inl_guard", 5, 2, 4998, 0 },
    { "inl_guard", 2, 5, 9, 0 },
    { "inl_guard", 3, 3, 9, 0 },
    { "inl_guard", -1, -4, -996, 0 },
};

TEST_CASE(inline_marks)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, INLINE_MARKS));
    for (size_t k = 0; k < sizeof INLINE_MARK_CASES / sizeof INLINE_MARK_CASES[0]; k++) {
        CallCase t = INLINE_MARK_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, INLINE_MARK_FUNCTIONS, sizeof INLINE_MARK_FUNCTIONS / sizeof INLINE_MARK_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

enum
{
    WORD_STR_X_SP = 0xF90003E0u,
    Q_FIELDS = 0x003FFC1Fu,
};

static const char *const ASSERT_FUNCTIONS[] = {
    "as_range",
    "as_effects",
    "as_flag",
    "as_const",
};

static const CallCase ASSERT_CASES[] = {
    { "as_range", 2, 5, 25, 0 },
    { "as_range", 5, 2, 0, TRAP_ASSERT },
    { "as_range", 5, -1, 49, 0 },
    { "as_range", INT64_MIN, 0, 0, TRAP_ASSERT },
    { "as_effects", 1, 2, 203, 0 },
    { "as_effects", 13, 0, 0, TRAP_ASSERT },
    { "as_flag", 4, 5, 0, TRAP_ASSERT },
    { "as_flag", 4, 6, -2, 0 },
    { "as_const", 12, 12, 0, TRAP_ASSERT },
    { "as_const", 12, 11, 7, 0 },
};

TEST_CASE(asserts)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, ASSERTS));
    for (size_t k = 0; k < sizeof ASSERT_CASES / sizeof ASSERT_CASES[0]; k++) {
        CallCase t = ASSERT_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, ASSERT_FUNCTIONS, sizeof ASSERT_FUNCTIONS / sizeof ASSERT_FUNCTIONS[0]));
    REQUIRE_ARM64_CODE(count_words(&p, "as_range", WORD_STR_X_SP, Q_FIELDS) == 0);
    release_program(&p);
    return true;
}

static const char *const TARGET_FUNCTIONS[] = { "tg_arch", "tg_os", "tg_value" };

static const CallCase TARGET_CASES[] = {
    { "tg_arch", 5, 3, TARGET_ARCH_HOST == NAME_ARM64 ? 8 : 2, 0 },
    { "tg_os", 2, 10, TARGET_OS_HOST == NAME_MACOS ? 20 : 16, 0 },
    { "tg_value", 2, 1, 2 * ((TARGET_ARCH_HOST == NAME_ARM64 ? 11 : 7) + (TARGET_OS_HOST == NAME_MACOS ? 100 : 0)) - 1, 0 },
};

TEST_CASE(targets)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, TARGETS));
    for (size_t k = 0; k < sizeof TARGET_CASES / sizeof TARGET_CASES[0]; k++) {
        CallCase t = TARGET_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, TARGET_FUNCTIONS, sizeof TARGET_FUNCTIONS / sizeof TARGET_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const RELEASE_FAST_FUNCTIONS[] = {
    "rf_wrap", "rf_shift", "rf_convert", "rf_enum", "rf_assert", "rf_lanes", "rf_range",
};

static const CallCase RELEASE_FAST_CASES[] = {
    { "rf_wrap", 13, 12, 3074457345618258479, 0 },
    { "rf_wrap", 5, 0, -3074457345618258601, 0 },
    { "rf_shift", 13, 12, 40960, 0 },
    { "rf_shift", -3, -3, -6917529027641106426, 0 },
    { "rf_convert", -1, 7, 4294967301, 0 },
    { "rf_convert", -3, -3, 247, 0 },
    { "rf_enum", -3, -3, 328674, 0 },
    { "rf_enum", INT64_MIN, -1, 764, 0 },
    { "rf_div", 17, 5, 3, 0 },
    { "rf_div", -17, 5, -3, 0 },
    { "rf_float", -1, 7, -93, 0 },
    { "rf_float", 1, -3, 97, 0 },
    { "rf_assert", 5, 3, 12, 0 },
    { "rf_checked", 5, 3, 8, 0 },
    { "rf_lanes", 5, 3, 12000000578, 0 },
    { "rf_lanes", -3, 12, 135999995606, 0 },
    { "rf_lanes", 13, -2, 536871142, 0 },
    { "rf_range", 5, 3, 53, 0 },
    { "rf_range", 13, -3, 127, 0 },
};

TEST_CASE(release_fast)
{
    catch_traps();
    Program p;
    REQUIRE(check_text(&p, RELEASE_FAST_GRID, true, false));
    REQUIRE(jit_compile(&p.n, &p.c, CONVENTION_HOST, 0));
    for (size_t k = 0; k < sizeof RELEASE_FAST_CASES / sizeof RELEASE_FAST_CASES[0]; k++) {
        CallCase t = RELEASE_FAST_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, RELEASE_FAST_FUNCTIONS, sizeof RELEASE_FAST_FUNCTIONS / sizeof RELEASE_FAST_FUNCTIONS[0]));
    REQUIRE_ARM64_CODE(count_words(&p, "rf_range", WORD_STR_X_SP, Q_FIELDS) == 0);
    release_program(&p);

    for (u32 k = 0; k < NBACKEND_PROGRAMS; k++) {
        for (Passes passes = AS_WRITTEN; passes <= SPLIT_ALL; passes++) {
            REQUIRE(check_text_for(&p, passes, BACKEND_PROGRAMS[k], true, false) && compile_program(&p));
            release_program(&p);
        }
    }
    return true;
}

typedef int64_t I3(void *, int64_t, int64_t, int64_t);

static int
call_i3(I3 *f, const int64_t *args, int64_t *result)
{
    trap_kind = 0;
    if (sigsetjmp(trap_jump, 1) == 0) {
        *result = f(CONTEXT, args[0], args[1], args[2]);
        return 0;
    }
    return trap_kind;
}

static bool
vector_runs_agree(const char *text, const VectorRun *runs, size_t n, bool release_fast)
{
    Program p;
    if (!check_text(&p, text, release_fast, false)) {
        return false;
    }
    if (!jit_compile(&p.n, &p.c, CONVENTION_HOST, 0)) {
        fprintf(stderr, "jit test: %s\n", p.n.error);
        return false;
    }
    bool ok = true;
    for (size_t i = 0; ok && i < n; i++) {
        const VectorRun *r = &runs[i];
        int64_t got = 0;
        int trap = call_i3((I3 *)fn(&p, r->name), r->args, &got);
        if (trap != r->trap || (!trap && got != r->want)) {
            fprintf(
                stderr,
                "jit test: %s(%lld, %lld, %lld) gave %lld (trap %d), want "
                "%lld (trap %d)\n",
                r->name,
                (long long)r->args[0],
                (long long)r->args[1],
                (long long)r->args[2],
                (long long)got,
                trap,
                (long long)r->want,
                r->trap
            );
            ok = false;
        }
    }
    release_program(&p);
    return ok;
}

static int
call_i4(I4 *f, const int64_t *args, int64_t *result)
{
    trap_kind = 0;
    if (sigsetjmp(trap_jump, 1) == 0) {
        *result = f(CONTEXT, args[0], args[1], args[2], args[3]);
        return 0;
    }
    return trap_kind;
}

static bool
vector_grid_agrees(Program *p, const GridFunction *g)
{
    I4 *f = (I4 *)fn(p, g->name);
    u64 mask = g->bits == 64 ? ~0ull : (1ull << g->bits) - 1;
    int64_t step = g->lanes * g->bits / 128;
    for (int64_t a = 0; a < 16; a++) {
        for (int64_t b = a % step; b < 16; b += step) {
            for (int64_t op = 0; op < 20; op++) {
                int64_t args[4] = { a, b, op, (a * 3 + b + op) & (g->lanes - 1) };
                int64_t got = 0;
                int trap = call_i4(f, args, &got);
                u64 want = g->oracle(a, b, op, args[3]);
                if (trap || (((u64)got ^ want) & mask)) {
                    fprintf(
                        stderr,
                        "jit test: %s(%lld, %lld, %lld, %lld) gave %llu "
                        "(trap %d), want %llu\n",
                        g->name,
                        (long long)a,
                        (long long)b,
                        (long long)op,
                        (long long)args[3],
                        (unsigned long long)((u64)got & mask),
                        trap,
                        (unsigned long long)(want & mask)
                    );
                    return false;
                }
            }
        }
    }
    return true;
}

static const char VECTOR_SHAPES[] =
    "import \"std/mem\"\n"
    "import \"std/simd\"\n"
    "fn bytes_mask(p: [*]u8) -> int {\n"
    "    return simd.top_bits(mem.unaligned_load([16]u8, p))\n"
    "}\n"
    "fn mask(a: u8) -> u8 {\n"
    "    v: [16]u8 = a\n"
    "    m := simd.le((v | 0x20) -% 97, 25)\n"
    "    return m[3]\n"
    "}\n"
    "fn shifted(a: u8, b: i8) -> int {\n"
    "    x: [16]u8 = a\n"
    "    y: [16]i8 = b\n"
    "    s := (x << 2) >> 3\n"
    "    t := y >> 1\n"
    "    return int(s[0]) * 1000 + int(t[0])\n"
    "}\n"
    "fn constants(a: u16, b: u32) -> int {\n"
    "    x: [8]u16 = a\n"
    "    y: [4]u32 = b\n"
    "    p := x +% 5\n"
    "    q := y ^ 200\n"
    "    r := y +% 0x12345\n"
    "    z := x & 0\n"
    "    o := x | 65535\n"
    "    return int(p[1]) + int(q[2]) * 10 + int(r[3]) * 100 + int(z[0]) + int(o[1]) * 1000\n"
    "}\n"
    "fn product(a: int, k: int) -> int {\n"
    "    x: [2]i64 = a\n"
    "    y := x *% x\n"
    "    return y[k]\n"
    "}\n"
    "fn odd_home(a: int, b: u8) -> int {\n"
    "    n := a * 3\n"
    "    r := n + p: {\n"
    "        v: [16]u8 = b\n"
    "        w := (v ^ 1) +% (v | 2)\n"
    "        break p int(w[0])\n"
    "    }\n"
    "    return r\n"
    "}\n"
    "fn far(a: u8) -> int {\n"
    "    big: [70000]u8\n"
    "    big[69999] = a\n"
    "    v: [16]u8 = a\n"
    "    w := (v ^ 1) +% (v | 2)\n"
    "    return int(w[3]) + int(big[69999])\n"
    "}\n"
    "fn mixed_slots(a: u8) -> int {\n"
    "    s := u8.[1, 2, 3]\n"
    "    v: [16]u8 = a\n"
    "    t := i16.[4, 5]\n"
    "    w := v +% s[2]\n"
    "    return int(w[1]) + int(t[1])\n"
    "}\n"
    "fn odd_slot(a: u8, k: int) -> int {\n"
    "    n := int(a)\n"
    "    p := &n\n"
    "    v: [16]u8 = a\n"
    "    w := v +% u8(p.*)\n"
    "    return int(w[k])\n"
    "}\n"
    "fn bump(x: u8) -> u8 {\n"
    "    t: [16]u8 = x\n"
    "    u := (t ^ 255) +% 1\n"
    "    return u[0]\n"
    "}\n"
    "fn across(a: u8) -> int {\n"
    "    v: [16]u8 = a\n"
    "    w := v +% bump(a)\n"
    "    return int(w[0])\n"
    "}\n"
    "fn accumulate(n: int) -> int {\n"
    "    acc: [4]u32\n"
    "    step := u32.[1, 2, 3, 4]\n"
    "    for k in 0..n {\n"
    "        acc = acc +% step *% u32(k)\n"
    "    }\n"
    "    return int(acc[0]) + int(acc[3]) * 1000\n"
    "}\n"
    "fn dropped(a: u8) -> int {\n"
    "    v: [16]u8 = a\n"
    "    _ = v +% 1\n"
    "    w := v ^ 3\n"
    "    return int(w[0])\n"
    "}\n"
    "fn tree(x: u8, y: u8) -> int {\n"
    "    a: [16]u8 = x\n"
    "    b: [16]u8 = y\n"
    "    c := a +% 1\n"
    "    d := b -% 1\n"
    "    r := ((a | b) ^ (c & d)) +% ((a ^ c) | (b & d))\n"
    "    return int(r[7])\n"
    "}\n"
    "fn slot_numbers(a: u8, b: u8, c: u8, d: u8) -> int {\n"
    "    v: [16]u8 = a +% 1\n"
    "    w: [16]u8\n"
    "    x := v ^ w\n"
    "    return int(x[0])\n"
    "}\n"
    "fn address_numbers(a: u8, b: u8, c: u8, d: u8) -> int {\n"
    "    v: [16]u8 = a\n"
    "    s: [3]u8\n"
    "    w := v +% s[2]\n"
    "    return int(w[0])\n"
    "}\n"
    "fn spilled(a: int, b: u8) -> int {\n"
    "    v: [16]u8 = b\n"
    "    w := v +% u8(a * 2 + (a * 3 + (a * 5 + (a * 7 + (a * 11 + (a * 13 + (a * 17 + (a * 19 + a * 23))))))))\n"
    "    return int(w[8]) * 1000 + int(w[12])\n"
    "}\n"
    "fn halves_mask(p: [*]u8) -> int {\n"
    "    return simd.top_bits(mem.unaligned_load([8]i16, p))\n"
    "}\n"
    "fn words_mask(p: [*]u8) -> int {\n"
    "    return simd.top_bits(simd.gt(mem.unaligned_load([4]u32, p), 0x80000000))\n"
    "}\n"
    "fn longs_mask(p: [*]u8) -> int {\n"
    "    return simd.top_bits(mem.unaligned_load([2]i64, p))\n"
    "}\n"
    "fn lookup_store(p: [*]u8, q: [*]u8) {\n"
    "    t := mem.unaligned_load([16]u8, p)\n"
    "    mem.unaligned_store(q + 1, simd.lookup(t, mem.unaligned_load([16]u8, q)))\n"
    "}\n"
    "fn copy16(p: [*]u8, q: [*]u8) {\n"
    "    mem.unaligned_store(q, mem.unaligned_load([16]u8, p))\n"
    "}\n"
    "fn fill(q: [*]u8, a: u8) {\n"
    "    v: [16]u8 = a\n"
    "    mem.unaligned_store(q, v)\n"
    "    mem.unaligned_store(q + 16, v)\n"
    "    mem.unaligned_store(q + 32, v)\n"
    "    mem.unaligned_store(q + 48, v)\n"
    "    mem.unaligned_store(q + 64, v)\n"
    "    mem.unaligned_store(q + 80, v)\n"
    "    mem.unaligned_store(q + 96, v)\n"
    "    mem.unaligned_store(q + 112, v)\n"
    "    mem.unaligned_store(q + 128, v)\n"
    "}\n"
    "fn one_row(a: u8, k: int) -> u8 {\n"
    "    v: [16]u8 = a\n"
    "    m := [16]u8.[v +% 1]\n"
    "    return m[0][k]\n"
    "}\n";

typedef int64_t VMASK(void *, const uint8_t *);
typedef void VLOOK(void *, const uint8_t *, uint8_t *);
typedef void VFILL(void *, uint8_t *, int64_t);

typedef struct
{
    uint8_t a[16];
} V16;
typedef V16 VADD(void *, V16, V16);
typedef int64_t VSPREAD(void *, V16, double, V16, V16, V16, V16, V16, V16, V16, V16, int64_t, V16);
typedef int64_t VMIX(
    void *,
    int64_t,
    int64_t,
    int64_t,
    int64_t,
    int64_t,
    int64_t,
    int64_t,
    int64_t,
    V16,
    V16,
    V16,
    V16,
    V16,
    V16,
    V16,
    V16,
    V16,
    int8_t
);
typedef double VLEAF(void *, V16, double, V16, double);
typedef V16 VRSUM(void *, V16, int64_t);
typedef struct
{
    int64_t a, b;
} CPair;
typedef int64_t VPAIR(void *, CPair, V16, V16);
typedef int64_t VEIGHT(void *, double, double, double, double, double, double, double, double, V16);

enum
{
    WORD_STR_Q_SP = 0x3D8003E0u,
    WORD_LDR_Q_SP = 0x3DC003E0u,
    WORD_STR_Q_X8 = 0x3D800100u,
    WORD_LDR_Q_X8 = 0x3DC00100u,
    WORD_DUP_16B = 0x4E010C00u,
    WORD_DUP_4S_X16 = 0x4E040E00u,
    WORD_MOVI_16B_32 = 0x4F01E400u,
    WORD_MOVI_16B_97 = 0x4F03E420u,
    WORD_MOVI_16B_25 = 0x4F00E720u,
    WORD_MOVI_8H_5 = 0x4F0084A0u,
    WORD_MOVI_4S_200 = 0x4F060500u,
    WORD_MOVI_2D_ZERO = 0x6F00E400u,
    WORD_MOVI_2D_ONES = 0x6F07E7E0u,
    WORD_CMHS_16B = 0x6E203C00u,
    WORD_SHL_16B_2 = 0x4F0A5400u,
    WORD_USHR_16B_3 = 0x6F0D0400u,
    WORD_SSHR_16B_1 = 0x4F0F0400u,
    WORD_UMOV_D = 0x4E083C00u,
    UMOV_FIELDS = 0x001003FFu,
    WORD_INS_D1 = 0x4E181C00u,
    WORD_FMOV_D_X = 0x9E670000u,
    THREE_VECTORS = 0x001F03FFu,
    WORD_SUB_SP_128 = 0xD10203FFu,
    WORD_TBL = 0x4E000000u,
    WORD_USHR_16B_7 = 0x6F090400u,
    WORD_USHR_2D_63 = 0x6F410400u,
    WORD_USRA = 0x6F001400u,
    USRA_FIELDS = 0x007F03FFu,
    WORD_USRA_8H_7 = 0x6F191400u,
    WORD_USRA_4S_14 = 0x6F321400u,
    WORD_USRA_4S_15 = 0x6F311400u,
    WORD_USRA_2D_28 = 0x6F641400u,
    WORD_USRA_2D_30 = 0x6F621400u,
    WORD_USRA_2D_31 = 0x6F611400u,
    WORD_UMOV_B0 = 0x0E013C00u,
    WORD_UMOV_B8 = 0x0E113C00u,
    WORD_ORR_LSL_8 = 0x2A002000u,
    WORD_ORR_LSL_4 = 0x2A001000u,
    WORD_ORR_LSL_2 = 0x2A000800u,
    WORD_ORR_LSL_1 = 0x2A000400u,
    B_OFFSET = 0x03FFFFFFu,
};

static bool
vector_calls_agree(void)
{
    Program p;
    if (!build(&p, VECTOR_RUNS)) {
        return false;
    }
    V16 v[10];
    for (int k = 0; k < 10; k++) {
        for (int lane = 0; lane < 16; lane++) {
            v[k].a[lane] = (uint8_t)(lane * 3 + k * 17);
        }
    }

    bool ok = true;
    V16 sum = ((VADD *)fn(&p, "vadd"))(CONTEXT, v[0], v[1]);
    V16 rsum = ((VRSUM *)fn(&p, "rsum"))(CONTEXT, v[2], 4);
    for (int lane = 0; lane < 16; lane++) {
        ok &= sum.a[lane] == (uint8_t)(v[0].a[lane] + v[1].a[lane]);
        ok &= rsum.a[lane] == (uint8_t)(5 * v[2].a[lane] + 10);
    }

    VSPREAD *spread = (VSPREAD *)fn(&p, "spread");
    for (int64_t n = 0; n < 16; n += 5) {
        uint8_t want = 0;
        for (int k = 0; k < 10; k++) {
            want += (uint8_t)((k + 1) * v[k].a[n]);
        }
        ok &= spread(CONTEXT, v[0], 77.0, v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], n, v[9]) ==
              want + 77;
    }

    int64_t want = v[8].a[1] * 100000 - 300000000;
    uint8_t s0 = 0;
    for (int k = 0; k < 8; k++) {
        want += (k + 1) * (k * 11 + 12);
        s0 += (uint8_t)((k + 1) * v[k].a[0]);
    }
    want += s0 * 100;
    VMIX *mix = (VMIX *)fn(&p, "mix");
    int64_t mixed = mix(
        CONTEXT,
        12,
        23,
        34,
        45,
        56,
        67,
        78,
        89,
        v[0],
        v[1],
        v[2],
        v[3],
        v[4],
        v[5],
        v[6],
        v[7],
        v[8],
        -3
    );
    ok &= mixed == want;

    ok &= ((VLEAF *)fn(&p, "leaf"))(CONTEXT, v[3], 1.25, v[5], 2.5) ==
          5.0 + v[3].a[0] + v[5].a[1];
    ok &= ((VPAIR *)fn(&p, "with_pair"))(CONTEXT, (CPair){ 4, -9 }, v[6], v[7]) ==
          4000 - 90 + (uint8_t)(v[6].a[3] + v[7].a[3]);
    ok &= ((VEIGHT *)fn(&p, "eight_floats"))(CONTEXT, 1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.5, v[4]) ==
          208 + v[4].a[5] * 1000;

    release_program(&p);
    return ok;
}

TEST_CASE(vectors)
{
    catch_traps();
    REQUIRE(vector_runs_agree(VECTOR_BODY, VECTOR_BODY_RESULTS, NVECTOR_BODY_RESULTS, false));
    REQUIRE(vector_runs_agree(VECTOR_RUNS, VECTOR_RESULTS, NVECTOR_RESULTS, false));
    REQUIRE(vector_runs_agree(VECTOR_WIDE_RUNS, VECTOR_WIDE_RESULTS, NVECTOR_WIDE_RESULTS, false));
    REQUIRE(vector_calls_agree());

    Program p;
    REQUIRE(build(&p, VECTOR_GRID));
    for (size_t f = 0; f < NVECTOR_GRID_FUNCTIONS; f++) {
        REQUIRE(vector_grid_agrees(&p, &VECTOR_GRID_FUNCTIONS[f]));
    }
    release_program(&p);

    REQUIRE(build(&p, VECTOR_WIDE_GRID));
    for (size_t f = 0; f < NVECTOR_WIDE_GRID_FUNCTIONS; f++) {
        REQUIRE(vector_grid_agrees(&p, &VECTOR_WIDE_GRID_FUNCTIONS[f]));
    }
    release_program(&p);

    REQUIRE(build(&p, VECTOR_SHAPES));
    I1 *mask = (I1 *)fn(&p, "mask");
    REQUIRE(mask(CONTEXT, 65) == 255);
    REQUIRE(mask(CONTEXT, 122) == 255);
    REQUIRE(mask(CONTEXT, 64) == 0);
    REQUIRE(mask(CONTEXT, 123) == 0);
    REQUIRE_ARM64_CODE(count_words(&p, "mask", WORD_DUP_16B, REGISTER_FIELDS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "mask", WORD_STR_Q_SP, Q_FIELDS) == 2);
    REQUIRE_ARM64_CODE(count_words(&p, "mask", WORD_LDR_Q_SP, Q_FIELDS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "mask", WORD_MOVI_16B_32, RD_FIELD) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "mask", WORD_MOVI_16B_97, RD_FIELD) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "mask", WORD_MOVI_16B_25, RD_FIELD) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "mask", WORD_CMHS_16B, THREE_VECTORS) == 1);

    I2 *shifted = (I2 *)fn(&p, "shifted");
    REQUIRE(shifted(CONTEXT, 0xFF, -100) == 31 * 1000 - 50);
    REQUIRE(shifted(CONTEXT, 0x22, 99) == 17 * 1000 + 49);
    REQUIRE_ARM64_CODE(count_words(&p, "shifted", WORD_SHL_16B_2, REGISTER_FIELDS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "shifted", WORD_USHR_16B_3, REGISTER_FIELDS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "shifted", WORD_SSHR_16B_1, REGISTER_FIELDS) == 1);

    I2 *constants = (I2 *)fn(&p, "constants");
    REQUIRE(
        constants(CONTEXT, 65534, 0xFFFFFF00) ==
        3 + 4294967240ll * 10 + 74309ll * 100 + 65535000
    );
    REQUIRE(constants(CONTEXT, 7, 1) == 12 + 201 * 10 + 74566ll * 100 + 65535000);
    REQUIRE_ARM64_CODE(count_words(&p, "constants", WORD_MOVI_8H_5, RD_FIELD) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "constants", WORD_MOVI_4S_200, RD_FIELD) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "constants", WORD_DUP_4S_X16, RD_FIELD) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "constants", WORD_MOVI_2D_ZERO, RD_FIELD) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "constants", WORD_MOVI_2D_ONES, RD_FIELD) == 1);

    I2 *product = (I2 *)fn(&p, "product");
    REQUIRE(product(CONTEXT, 3, 0) == 9);
    REQUIRE(product(CONTEXT, -5, 1) == 25);
    REQUIRE(product(CONTEXT, 0x100000001, 1) == 0x200000001);
    REQUIRE_ARM64_CODE(count_words(&p, "product", WORD_UMOV_D, UMOV_FIELDS) == 4);
    REQUIRE_ARM64_CODE(count_words(&p, "product", WORD_INS_D1, REGISTER_FIELDS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "product", WORD_FMOV_D_X, REGISTER_FIELDS) == 1);

    REQUIRE(((I2 *)fn(&p, "odd_home"))(CONTEXT, 2, 5) == 17);
    REQUIRE(((I2 *)fn(&p, "odd_home"))(CONTEXT, -1, 255) == 250);
    REQUIRE_ARM64_CODE(count_words(&p, "odd_home", WORD_STR_Q_X8, RD_FIELD) == 0);
    REQUIRE_ARM64_CODE(count_words(&p, "odd_home", WORD_LDR_Q_X8, RD_FIELD) == 0);
    REQUIRE(((I1 *)fn(&p, "far"))(CONTEXT, 5) == 16);
    REQUIRE_ARM64_CODE(count_words(&p, "far", WORD_STR_Q_X8, RD_FIELD) >= 1);
    REQUIRE(((I1 *)fn(&p, "mixed_slots"))(CONTEXT, 5) == 13);
    REQUIRE_ARM64_CODE(count_words(&p, "mixed_slots", WORD_STR_Q_X8, RD_FIELD) == 0);
    REQUIRE_ARM64_CODE(count_words(&p, "mixed_slots", WORD_LDR_Q_X8, RD_FIELD) == 0);
    REQUIRE(((I2 *)fn(&p, "odd_slot"))(CONTEXT, 5, 3) == 10);
    REQUIRE(((I2 *)fn(&p, "odd_slot"))(CONTEXT, 200, 15) == 144);
    REQUIRE_ARM64_CODE(count_words(&p, "odd_slot", WORD_STR_Q_X8, RD_FIELD) == 0);
    REQUIRE_ARM64_CODE(count_words(&p, "odd_slot", WORD_LDR_Q_X8, RD_FIELD) == 0);

    REQUIRE(((I1 *)fn(&p, "across"))(CONTEXT, 5) == 0);
    REQUIRE(((I1 *)fn(&p, "across"))(CONTEXT, 200) == 0);
    REQUIRE(((I1 *)fn(&p, "accumulate"))(CONTEXT, 5) == 40010);
    REQUIRE(((I1 *)fn(&p, "accumulate"))(CONTEXT, 0) == 0);
    REQUIRE(((I1 *)fn(&p, "dropped"))(CONTEXT, 5) == 6);
    for (int64_t x = 0; x < 256; x += 15) {
        for (int64_t y = 0; y < 256; y += 17) {
            uint8_t c = (uint8_t)(x + 1), d = (uint8_t)(y - 1);
            uint8_t want = (uint8_t)(((x | y) ^ (c & d)) + ((x ^ c) | (y & d)));
            REQUIRE(((I2 *)fn(&p, "tree"))(CONTEXT, x, y) == want);
        }
    }
    REQUIRE_ARM64_CODE(count_words(&p, "tree", WORD_STR_Q_SP, Q_FIELDS) == 12);
    REQUIRE_ARM64_CODE(count_words(&p, "tree", WORD_LDR_Q_SP, Q_FIELDS) == 17);
    REQUIRE_ARM64_CODE(count_words(&p, "tree", WORD_SUB_SP_128, 0) == 1);

    REQUIRE(((I4 *)fn(&p, "slot_numbers"))(CONTEXT, 3, 0, 0, 0) == 4);
    REQUIRE(((I4 *)fn(&p, "address_numbers"))(CONTEXT, 7, 0, 0, 0) == 7);
    REQUIRE(((I2 *)fn(&p, "spilled"))(CONTEXT, 1, 250) == 94094);

    uint8_t raw[17] = { 0,    0x80, 0x01, 0xFF, 0x7F, 0x00, 0x90, 0x10, 0x40,
                        0x08, 0x88, 0x00, 0x00, 0x00, 0x80, 0x7F, 0xFF };
    REQUIRE(((VMASK *)fn(&p, "bytes_mask"))(CONTEXT, raw + 1) == 41509);
    REQUIRE(((VMASK *)fn(&p, "halves_mask"))(CONTEXT, raw + 1) == 212);
    REQUIRE(((VMASK *)fn(&p, "words_mask"))(CONTEXT, raw + 1) == 8);
    REQUIRE(((VMASK *)fn(&p, "longs_mask"))(CONTEXT, raw + 1) == 2);
    REQUIRE_ARM64_CODE(count_words(&p, "bytes_mask", WORD_USHR_16B_7, REGISTER_FIELDS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "bytes_mask", WORD_USRA_8H_7, REGISTER_FIELDS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "bytes_mask", WORD_USRA_4S_14, REGISTER_FIELDS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "bytes_mask", WORD_USRA_2D_28, REGISTER_FIELDS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "bytes_mask", WORD_UMOV_B0, REGISTER_FIELDS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "bytes_mask", WORD_UMOV_B8, REGISTER_FIELDS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "bytes_mask", WORD_ORR_LSL_8, THREE_VECTORS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "bytes_mask", WORD_STR_Q_SP, Q_FIELDS) == 0);
    REQUIRE_ARM64_CODE(count_words(&p, "halves_mask", WORD_USRA_4S_15, REGISTER_FIELDS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "halves_mask", WORD_USRA_2D_30, REGISTER_FIELDS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "halves_mask", WORD_ORR_LSL_4, THREE_VECTORS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "words_mask", WORD_USRA, USRA_FIELDS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "words_mask", WORD_USRA_2D_31, REGISTER_FIELDS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "words_mask", WORD_ORR_LSL_2, THREE_VECTORS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "words_mask", WORD_STR_Q_SP, Q_FIELDS) == 0);
    REQUIRE_ARM64_CODE(count_words(&p, "longs_mask", WORD_USHR_2D_63, REGISTER_FIELDS) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "longs_mask", WORD_USRA, USRA_FIELDS) == 0);
    REQUIRE_ARM64_CODE(count_words(&p, "longs_mask", WORD_ORR_LSL_1, THREE_VECTORS) == 1);

    uint8_t table[16] = { 9, 8, 7,   6,   5,   4,   3,   2,
                          1, 0, 200, 201, 202, 203, 204, 205 };
    uint8_t q[18] = { 3, 15, 16, 0,  255, 10, 9, 128,  1,
                      2, 14, 13, 17, 12,  11, 4, 0x55, 0x66 };
    static const uint8_t looked[16] = { 6, 205, 0,   9,   0, 200, 0,   0,
                                        8, 7,   204, 203, 0, 202, 201, 5 };
    ((VLOOK *)fn(&p, "lookup_store"))(CONTEXT, table, q);
    REQUIRE(q[0] == 3 && memcmp(q + 1, looked, sizeof looked) == 0 && q[17] == 0x66);
    REQUIRE_ARM64_CODE(count_words(&p, "lookup_store", WORD_TBL, THREE_VECTORS) == 1);

    uint8_t bytes[146];
    for (int k = 0; k < 146; k++) {
        bytes[k] = (uint8_t)(k * 7);
    }
    ((VLOOK *)fn(&p, "copy16"))(CONTEXT, bytes + 3, bytes + 20);
    REQUIRE(memcmp(bytes + 20, (uint8_t[]){ 21, 28, 35, 42, 49, 56, 63, 70 }, 8) == 0);
    REQUIRE(bytes[19] == 133 && bytes[35] == 126 && bytes[36] == 252);
    REQUIRE_ARM64_CODE(count_words(&p, "copy16", WORD_STR_Q_SP, Q_FIELDS) == 0);
    ((VFILL *)fn(&p, "fill"))(CONTEXT, bytes + 1, 9);
    REQUIRE(bytes[0] == 0 && bytes[1] == 9 && bytes[144] == 9 && bytes[145] == 247);
    REQUIRE_ARM64_CODE(count_words(&p, "fill", WORD_STR_X_SP, Q_FIELDS) == 0);

    REQUIRE(((I2 *)fn(&p, "one_row"))(CONTEXT, 5, 3) == 6);
    REQUIRE(((I2 *)fn(&p, "one_row"))(CONTEXT, 255, 15) == 0);
    REQUIRE_ARM64_CODE(count_words(&p, "one_row", WORD_STR_Q_SP, Q_FIELDS) == 2);
    REQUIRE_ARM64_CODE(count_words(&p, "one_row", WORD_LDR_Q_SP, Q_FIELDS) == 1);
    release_program(&p);
    return true;
}

static const char INT128_SHAPES[] =
    "struct One { x: u128 }\n"
    "\n"
    "fn wide(a: int) -> u128 {\n"
    "    return u128(bitcast(u64, a))\n"
    "}\n"
    "\n"
    "fn fold(x: u128) -> int {\n"
    "    return bitcast(int, u64(x >> 64)) +% bitcast(int, u64(x & 0xFFFF_FFFF_FFFF_FFFF))\n"
    "}\n"
    "\n"
    "fn leaf_divide(a: int, b: int) -> int {\n"
    "    k := a *% 3 +% b\n"
    "    q := (i128(a) << 64) / i128(b)\n"
    "    r := i128(a) % i128(b | 1)\n"
    "    return int(q >> 64) +% int(r) *% 1000 +% a *% 7 +% b +% k *% 100\n"
    "}\n"
    "\n"
    "fn leaf_locals(a: int, b: int) -> int {\n"
    "    c := a +% 1\n"
    "    d := b +% 2\n"
    "    e := a *% b\n"
    "    f := a -% b\n"
    "    g := a ^ b\n"
    "    h := a | b\n"
    "    q := int((i128(a) << 64) / i128(b | 1) >> 64)\n"
    "    return q +% c *% 3 +% d *% 5 +% e *% 7 +% f *% 11 +% g *% 13 +% h *% 17 +% a *% 19 +% b *% 23\n"
    "}\n"
    "\n"
    "fn crowded(a: int, b: int) -> int {\n"
    "    return (a +% 1) +% ((b +% 2) *% 3 +% ((a ^ b) *% 5 +% ((a | 3) *% 7 +% ((b & 12) *% 11 +% ((a -% b) *% 13 +% "
    "((a +% 9) *% 17 +% ((b -% 4) *% 19 +% int(i128(a) * i128(b) / i128(b | 1)))))))))\n"
    "}\n"
    "\n"
    "fn with_calls(a: int, b: int) -> int {\n"
    "    x := a *% 5\n"
    "    y := b *% 7\n"
    "    q := wide(a) * wide(b) / wide(b | 1)\n"
    "    s := i128(a) * i128(x) % i128(y | 1)\n"
    "    return fold(q) +% int(s) +% x +% y\n"
    "}\n"
    "\n"
    "fn ten(a: u128, b: u128, c: u128, d: u128, e: u128, f: u128, g: u128, h: u128, i: u128, j: u128) -> u128 {\n"
    "    return a +% b *% 3 +% c *% 5 +% d *% 7 +% e *% 11 +% f *% 13 +% g *% 17 +% h *% 19 +% i *% 23 +% j *% 29\n"
    "}\n"
    "\n"
    "fn call_ten(a: int, b: int) -> int {\n"
    "    x := wide(a)\n"
    "    y := wide(b)\n"
    "    return fold(ten(x, y, x << 64, y << 64, x +% 1, y +% 2, x << 32, y << 96, x *% 3, y << 120))\n"
    "}\n"
    "\n"
    "fn floats_wide(a: f64, b: f64, c: f64, d: f64, e: f64, f: f64, g: f64, h: f64, x: u128) -> int {\n"
    "    return int(a + b + c + d + e + f + g + h) +% fold(x)\n"
    "}\n"
    "\n"
    "fn call_floats_wide(a: int, b: int) -> int {\n"
    "    return floats_wide(1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, f64(a), wide(b) << 64)\n"
    "}\n"
    "\n"
    "fn one(s: One, k: int) -> One {\n"
    "    return One.{ .x = s.x +% wide(k) }\n"
    "}\n"
    "\n"
    "fn call_one(a: int, b: int) -> int {\n"
    "    s := one(One.{ .x = wide(a) << 64 }, b)\n"
    "    return fold(s.x)\n"
    "}\n"
    "\n"
    "fn vector_pick(a: int, b: int) -> int {\n"
    "    v: [16]u8 = u8(a & 255)\n"
    "    v[15] = 7\n"
    "    w: [16]u8 = u8(b & 255)\n"
    "    p := if a < b then v +% w else v -% w\n"
    "    return int(p[3]) + int(p[15]) * 1000\n"
    "}\n"
    "\n"
    "fn mixed_leaf(x: u128, k: int, y: u128, j: int) -> int {\n"
    "    return int(u64(x >> 64) & 0xFFFF) +% k *% 3 +% int(u64(y & 0xFFFF)) *% 5 +% j *% 7\n"
    "}\n"
    "\n"
    "fn call_mixed(a: int, b: int) -> int {\n"
    "    return mixed_leaf((wide(a) << 64) | 5, a, wide(b), b)\n"
    "}\n"
    "\n"
    "fn wide_pick(a: int, b: int) -> int {\n"
    "    c := a < b\n"
    "    x := if c then wide(a) << 64 else wide(b) *% 3\n"
    "    y := if wide(a) < wide(b) then x else x >> 1\n"
    "    return fold(y)\n"
    "}\n"
    "\n"
    "fn churn(a: int, b: int) -> int {\n"
    "    x := f64(a) * 1e20 + f64(b)\n"
    "    y := f64(i128(f64(i128(f64(i128(f64(i128(f64(i128(f64(i128(x))))))))))))\n"
    "    u := f32(u128(f64(u128(f32(u128(y * y / 1e8))))))\n"
    "    return int(i128(y) >> 40) +% int(u128(u) >> 70)\n"
    "}\n"
    "\n"
    "fn far_wide(a: int, b: int) -> int {\n"
    "    buf: [5000]u8\n"
    "    buf[b & 7] = u8(a & 255)\n"
    "    x := (wide(a) << 64) | wide(b)\n"
    "    y := x *% x +% (x >> 3)\n"
    "    q := i128(a) * i128(b) / i128(b | 1)\n"
    "    return fold(y) +% int(q) +% int(buf[b & 7])\n"
    "}\n"
    "\n"
    "fn wide_switch(a: int, b: int) -> int {\n"
    "    x := switch a & 7 {\n"
    "        0 => wide(a) << 64\n"
    "        1 => wide(b) *% 5\n"
    "        2 => wide(a) +% wide(b)\n"
    "        3 => wide(b) >> 1\n"
    "        _ => u128(7)\n"
    "    }\n"
    "    return fold(x)\n"
    "}\n"
    "\n"
    "fn lanes_switch(a: int, b: int) -> int {\n"
    "    v: [4]u32 = u32(a & 0xFFFF)\n"
    "    w: [4]u32 = u32(b & 0xFFFF)\n"
    "    p := switch b & 3 {\n"
    "        0 => v +% w\n"
    "        1 => v -% w\n"
    "        _ => w\n"
    "    }\n"
    "    return int(p[2])\n"
    "}\n";

static const char *const INT128_GRID_FUNCTIONS[] = {
    "wide_mul", "signed_mul", "divide", "divide_unsigned", "shifts", "counts", "floats",
    "values", "calls", "compares", "bit_ops", "overflows", "tables", "constant_members", "unaligned",
    "shift_counts", "narrows", "signs", "big_floats", "edge_constants", "blocks", "big_arrays",
};

static const char *const INT128_SHAPE_FUNCTIONS[] = {
    "leaf_divide", "leaf_locals", "crowded", "with_calls", "call_ten", "call_floats_wide", "call_one",
    "vector_pick", "call_mixed", "wide_pick", "churn", "far_wide", "wide_switch", "lanes_switch",
};

static const CallCase INT128_CASES[] = {
    { "leaf_divide", 100, 7, 33421, 0 },
    { "leaf_divide", -100, 7, -32008, 0 },
    { "leaf_divide", 5, 0, 0, TRAP_DIVIDE },
    { "leaf_divide", INT64_MIN, -1, 0, TRAP_OVERFLOW },
    { "leaf_divide", INT64_MIN, 2, 4611686018427386106, 0 },
    { "crowded", 13, 12, 849, 0 },
    { "crowded", -3, 5, 30, 0 },
    { "crowded", INT64_MIN, -3, 195, 0 },
    { "with_calls", 13, 12, 241, 0 },
    { "with_calls", -3, -2, -27, 0 },
    { "with_calls", INT64_MIN, 7, 50, 0 },
    { "call_ten", 13, 12, 6629300579929687447, 0 },
    { "call_ten", -1, -3, -6269010926112866326, 0 },
    { "call_floats_wide", 5, -9, 24, 0 },
    { "call_one", INT64_MAX, 1, INT64_MIN, 0 },
    { "wide_pick", -3, 5, -2, 0 },
    { "wide_pick", 5, -3, -7, 0 },
    { "vector_pick", 200, 100, 163100, 0 },
    { "vector_pick", 3, 1, 6002, 0 },
    { "vector_pick", 1, 3, 10004, 0 },
    { "call_mixed", 7, 9, 136, 0 },
    { "call_mixed", -1, 2, 65556, 0 },
    { "wide_switch", 8, 5, 8, 0 },
    { "wide_switch", 9, 5, 25, 0 },
    { "wide_switch", -6, 5, -1, 0 },
    { "wide_switch", 3, -1, 9223372036854775807, 0 },
    { "wide_switch", 4, 0, 7, 0 },
    { "wide_switch", -9, 2, 7, 0 },
    { "lanes_switch", 10, 4, 14, 0 },
    { "lanes_switch", 10, 5, 5, 0 },
    { "lanes_switch", 3, 5, 4294967294, 0 },
    { "lanes_switch", 10, 6, 6, 0 },
    { "lanes_switch", -1, 7, 7, 0 },
    { "lanes_switch", 70000, 4, 4468, 0 },
};

enum
{
    WORD_BL = 0x94000000u,
};

TEST_CASE(int128)
{
    catch_traps();
    REQUIRE(vector_runs_agree(INT128_PROGRAM, INT128_RUNS, NINT128_RUNS, false));
    REQUIRE(vector_runs_agree(INT128_RELEASE_FAST, INT128_RELEASE_FAST_RUNS, NINT128_RELEASE_FAST_RUNS, true));
    REQUIRE(vector_runs_agree(INT128_CHAIN, INT128_CHAIN_RUNS, 2, false));
    REQUIRE(vector_runs_agree(INT128_CHAIN_SHIFTED, INT128_CHAIN_SHIFTED_RUNS, 2, false));

    Program p;
    REQUIRE(build(&p, INT128_GRID));
    REQUIRE(agree_on_grid(&p, INT128_GRID_FUNCTIONS, sizeof INT128_GRID_FUNCTIONS / sizeof INT128_GRID_FUNCTIONS[0]));
    release_program(&p);

    REQUIRE(build(&p, INT128_SHAPES));
    for (size_t k = 0; k < sizeof INT128_CASES / sizeof INT128_CASES[0]; k++) {
        CallCase t = INT128_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, INT128_SHAPE_FUNCTIONS, sizeof INT128_SHAPE_FUNCTIONS / sizeof INT128_SHAPE_FUNCTIONS[0]));
    REQUIRE_ARM64_CODE(count_words(&p, "leaf_divide", WORD_BL, B_OFFSET) == 2);
    REQUIRE_ARM64_CODE(count_words(&p, "leaf_locals", WORD_BL, B_OFFSET) == 1);
    REQUIRE_ARM64_CODE(count_words(&p, "crowded", WORD_BL, B_OFFSET) == 2);
    REQUIRE_ARM64_CODE(count_words(&p, "mixed_leaf", WORD_MOV_X | 1u << 16, RD_FIELD) == 0);
    REQUIRE_ARM64_CODE(count_words(&p, "mixed_leaf", WORD_MOV_X | 2u << 16, RD_FIELD) == 0);
    release_program(&p);
    return true;
}

static const char *const MEMBERSHIP_FUNCTIONS[] = { "m0", "m1", "m2", "m3", "m4" };

static const CallCase MEMBERSHIP_CASES[] = {
    { "m0", 2, 1, 111, 0 },
    { "m0", 5, 3, 4, 0 },
    { "m1", '7', 200, 1, 0 },
    { "m1", 'z', -128, 10, 0 },
    { "m1", '\t', 0, 12, 0 },
    { "m2", 12, 5, 1, 0 },
    { "m2", 0, 0, 27, 0 },
    { "m3", -4, 1, 9, 0 },
    { "m3", 15, 0, 6, 0 },
    { "m4", 2, 5, 5, 0 },
    { "m4", 200, 4, 2, 0 },
};

TEST_CASE(membership)
{
    Program p;
    REQUIRE(build(&p, MEMBERSHIP));
    catch_traps();
    for (size_t i = 0; i < sizeof MEMBERSHIP_CASES / sizeof MEMBERSHIP_CASES[0]; i++) {
        const CallCase t = MEMBERSHIP_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, MEMBERSHIP_FUNCTIONS, sizeof MEMBERSHIP_FUNCTIONS / sizeof MEMBERSHIP_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const UNTYPED_ARM_FUNCTIONS[] = { "ua0", "ua1", "ua2", "ua3", "ua4", "ua5", "ua6", "ua7", "ua8", "ua9" };

static const CallCase UNTYPED_ARM_CASES[] = {
    { "ua0", 3, 5, 4500, 0 },
    { "ua0", 0, -2, -800, 0 },
    { "ua1", 1, 2, -194, 0 },
    { "ua1", 6, -3, 300, 0 },
    { "ua2", 1, 0, 20008, 0 },
    { "ua2", 3, 5, 34996, 0 },
    { "ua3", 1, 4, 3040, 0 },
    { "ua3", 7, 4, 3041, 0 },
    { "ua3", 9, 2, 3021, 0 },
    { "ua4", 2, 5, 20, 0 },
    { "ua4", 0, 7, 63, 0 },
    { "ua5", 0, 5, 408, 0 },
    { "ua5", 10, 3, 312, 0 },
    { "ua5", 1, -1, 25610, 0 },
    { "ua6", 1, 5, 4070, 0 },
    { "ua6", 3, 1, 3036, 0 },
    { "ua6", 0, 3, 3070, 0 },
    { "ua7", 1, 3, 21, 0 },
    { "ua7", 0, 3, 50, 0 },
    { "ua7", 2, 7, 23, 0 },
    { "ua8", 1, 3, 253, 0 },
    { "ua8", 3, 5, 56206, 0 },
    { "ua8", 3, -1, -3691, 0 },
    { "ua9", 7, 3, -993, 0 },
    { "ua9", 255, -1, 1255, 0 },
};

TEST_CASE(untyped_arms)
{
    Program p;
    REQUIRE(build(&p, UNTYPED_ARMS));
    catch_traps();
    for (size_t i = 0; i < sizeof UNTYPED_ARM_CASES / sizeof UNTYPED_ARM_CASES[0]; i++) {
        const CallCase t = UNTYPED_ARM_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, UNTYPED_ARM_FUNCTIONS, sizeof UNTYPED_ARM_FUNCTIONS / sizeof UNTYPED_ARM_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const ARRAY_DEFAULT_FUNCTIONS[] = { "ad0", "ad1", "ad2", "ad3", "ad4", "ad5" };

static const CallCase ARRAY_DEFAULT_CASES[] = {
    { "ad0", 0, 5, 2405, 0 },
    { "ad0", 1, -2, 3498, 0 },
    { "ad1", 0, 0, 4333, 0 },
    { "ad1", 1, 1, 14323, 0 },
    { "ad2", 0, 0, 122, 0 },
    { "ad2", 1, 1, 134, 0 },
    { "ad3", 0, 1, 322, 0 },
    { "ad3", 1, 0, 313, 0 },
    { "ad4", 2, 3, 1506, 0 },
    { "ad5", 3, 0, 701, 0 },
    { "ad5", 0, 9, 701, 0 },
};

TEST_CASE(array_defaults)
{
    Program p;
    REQUIRE(build(&p, ARRAY_DEFAULTS));
    catch_traps();
    for (size_t i = 0; i < sizeof ARRAY_DEFAULT_CASES / sizeof ARRAY_DEFAULT_CASES[0]; i++) {
        const CallCase t = ARRAY_DEFAULT_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, ARRAY_DEFAULT_FUNCTIONS, sizeof ARRAY_DEFAULT_FUNCTIONS / sizeof ARRAY_DEFAULT_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const STRUCT_OPTIONAL_FUNCTIONS[] = { "so0", "so1", "so2", "so3", "so4", "so5", "so6", "so7", "so8", "so9" };

static const CallCase STRUCT_OPTIONAL_CASES[] = {
    { "so0", 0, 0, -1001, 0 },
    { "so0", 3, 5, 18015, 0 },
    { "so1", 0, 0, 100000, 0 },
    { "so1", 3, 5, 13006, 0 },
    { "so1", 1, -1, 1002, 0 },
    { "so2", 0, 0, -1, 0 },
    { "so2", 3, 5, 1014, 0 },
    { "so3", 1, 0, 299908, 0 },
    { "so3", 0, 0, 0, TRAP_NIL },
    { "so4", 0, 0, 995, 0 },
    { "so4", 2, 6, 1009, 0 },
    { "so5", 0, 0, 120, 0 },
    { "so5", 2, 5, 8002, 0 },
    { "so5", 1, 4, 2120, 0 },
    { "so6", 0, 0, 14200, 0 },
    { "so6", 2, 3, 3214232, 0 },
    { "so6", 5, 6, 1564221, 0 },
    { "so7", 0, 0, 3504200, 0 },
    { "so7", 5, 6, 53564412, 0 },
    { "so8", 0, 0, -69999877, 0 },
    { "so8", 1, 3, 707210013, 0 },
    { "so8", 2, 5, 1414200123, 0 },
    { "so8", 3, 1, -97959877, 0 },
    { "so9", 1, 2, 190202, 0 },
    { "so9", 2, 0, 570808, 0 },
    { "so9", 3, 2, 191818, 0 },
    { "so9", 7, 1, 189902, 0 },
};

TEST_CASE(struct_optionals)
{
    Program p;
    REQUIRE(build(&p, STRUCT_OPTIONALS));
    catch_traps();
    for (size_t i = 0; i < sizeof STRUCT_OPTIONAL_CASES / sizeof STRUCT_OPTIONAL_CASES[0]; i++) {
        const CallCase t = STRUCT_OPTIONAL_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, STRUCT_OPTIONAL_FUNCTIONS, sizeof STRUCT_OPTIONAL_FUNCTIONS / sizeof STRUCT_OPTIONAL_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const ODD_WIDTH_FUNCTIONS[] = {
    "ow0", "ow1", "ow2", "ow3", "ow4", "ow5", "ow6", "ow7", "ow8", "ow9", "ow10", "ow11", "ow12", "ow13",
};

static const CallCase ODD_WIDTH_CASES[] = {
    { "ow0", 3, 4, 700, 0 },
    { "ow0", 30, 2, 0, TRAP_OVERFLOW },
    { "ow1", 9, 5, 4 + 14 * 32 + 4 * 1024 + 13 * 32768 + 22 * 1048576, 0 },
    { "ow1", 5, 9, 0, TRAP_OVERFLOW },
    { "ow2", 3, 2, -3 * 1000 + 9 * 10 + 6 + -4 * 100000, 0 },
    { "ow2", 14, 0, 0, TRAP_OVERFLOW },
    { "ow3", 5, 2, 20 + 1 * 64 + -1 * 4096, 0 },
    { "ow3", 5, 5, 0, TRAP_SHIFT },
    { "ow6", 40, 1, 0, TRAP_RANGE },
    { "ow9", 5, 0, 0, TRAP_RANGE },
    { "ow9", 6, 2, 63, 0 },
    { "ow10", 7, 0, 0, TRAP_DIVIDE },
    { "ow11", 1, 1, 0, TRAP_OVERFLOW },
    { "ow11", 0, 1, 1, 0 },
    { "ow13", 5, -3, 165527058189, 0 },
    { "ow13", -3, 2, 5970002, 0 },
};

TEST_CASE(odd_widths)
{
    Program p;
    REQUIRE(build(&p, ODD_WIDTHS));
    catch_traps();
    for (size_t i = 0; i < sizeof ODD_WIDTH_CASES / sizeof ODD_WIDTH_CASES[0]; i++) {
        const CallCase t = ODD_WIDTH_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, ODD_WIDTH_FUNCTIONS, sizeof ODD_WIDTH_FUNCTIONS / sizeof ODD_WIDTH_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const PACKED_FUNCTIONS[] = { "pk0", "pk1", "pk2", "pk3", "pk4", "pk5", "pk6", "pk7", "pk8" };

static const CallCase PACKED_CASES[] = {
    { "pk0", 2, 1, 12070, 0 },
    { "pk1", 5, 9, -15793107671, 0 },
    { "pk2", 4, 3, 10307363, 0 },
    { "pk3", 1, 77, 12910873865, 0 },
    { "pk4", 10, -3, -2999999999970, 0 },
    { "pk5", 1, 6, 3149890, 0 },
    { "pk6", 3, 4, 4099, 0 },
    { "pk6", 40, 0, 0, TRAP_RANGE },
    { "pk7", 5, 2, 608010050338818, 0 },
    { "pk7", 2, 7, 608030046146567, 0 },
    { "pk8", 2, 1, 92254764211265, 0 },
    { "pk8", -1, 5, 95850929126677, 0 },
};

TEST_CASE(packed_structs)
{
    Program p;
    REQUIRE(build(&p, PACKED_STRUCTS));
    catch_traps();
    for (size_t i = 0; i < sizeof PACKED_CASES / sizeof PACKED_CASES[0]; i++) {
        const CallCase t = PACKED_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, PACKED_FUNCTIONS, sizeof PACKED_FUNCTIONS / sizeof PACKED_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const OPEN_INDEX_FUNCTIONS[] = { "oi0", "oi1" };

static const CallCase OPEN_INDEX_CASES[] = {
    { "oi0", 1, 2, 13070705, 0 },
    { "oi0", 3, 1, 17050711, 0 },
    { "oi1", 2, 5, 8, 0 },
    { "oi1", 9, 0, 0, TRAP_BOUNDS },
};

TEST_CASE(open_index)
{
    Program p;
    REQUIRE(build(&p, OPEN_INDEX));
    catch_traps();
    for (size_t i = 0; i < sizeof OPEN_INDEX_CASES / sizeof OPEN_INDEX_CASES[0]; i++) {
        const CallCase t = OPEN_INDEX_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, OPEN_INDEX_FUNCTIONS, sizeof OPEN_INDEX_FUNCTIONS / sizeof OPEN_INDEX_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const STRING_DEFAULT_FUNCTIONS[] = { "sd0", "sd1", "sd2", "sd3" };

static const CallCase STRING_DEFAULT_CASES[] = {
    { "sd0", 5, 3, 5343, 0 },
    { "sd1", 0, 0, 113116114, 0 },
    { "sd1", 2, 1, 113116111, 0 },
    { "sd1", 3, 0, 0, TRAP_BOUNDS },
    { "sd2", 0, 2, 625, 0 },
    { "sd2", 3, 10, 630, 0 },
    { "sd3", 1, 0, 122003097, 0 },
    { "sd3", 0, 1, 122002120, 0 },
    { "sd3", 0, 0, 121001113, 0 },
};

TEST_CASE(string_defaults)
{
    Program p;
    REQUIRE(build(&p, STRING_DEFAULTS));
    catch_traps();
    for (size_t i = 0; i < sizeof STRING_DEFAULT_CASES / sizeof STRING_DEFAULT_CASES[0]; i++) {
        const CallCase t = STRING_DEFAULT_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, STRING_DEFAULT_FUNCTIONS, sizeof STRING_DEFAULT_FUNCTIONS / sizeof STRING_DEFAULT_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const COMPILE_TIME_FUNCTIONS[] = { "ct0", "ct1", "ct2", "ct3", "ct4", "ct5", "ct6", "ct7", "ct8", "ct9", "ct10", "ct11", "ct12", "ct13", "ct14", "ct15", "ct16", "ct17", "ct18", "ct19", "ct20", "ct21", "ct22", "ct23", "ct24", "ct25", "ct26", "ct27", "ct28", "ct29", "ct30", "ct31", "ct32", "ct33", "ct34", "ct35", "ct36", "ct37", "ct38", "ct39", "ct40", "ct41", "ct42", "ct43", "ct44", "ct45", "ct46", "ct47", "ct48", "ct49", "ct50", "ct51", "ct52", "ct53", "ct54", "ct55", "co0", "co1", "co2", "ct56", "ct57", "ct58", "ct59", "ct60", "ct61", "ct62" };

static const CallCase COMPILE_TIME_CASES[] = {
    { "ct0", 1, 0, 895, 0 },
    { "ct0", 2, 5, 1510, 0 },
    { "ct1", 10, 1, 56, 0 },
    { "ct1", 15, 0, 610, 0 },
    { "ct2", 3, 1, 43, 0 },
    { "ct3", 0, 1, 203, 0 },
    { "ct3", 5, 7, 1319, 0 },
    { "ct4", 0, 0, 50116, 0 },
    { "ct4", 1, 1, 31105, 0 },
    { "ct4", 2, 0, 52105, 0 },
    { "ct5", 0, 1, 111004, 0 },
    { "ct5", 1, 0, 117003, 0 },
    { "ct6", 0, 1, 2145, 0 },
    { "ct6", 7, -5, 19139, 0 },
    { "ct7", 1, 0, 780, 0 },
    { "ct7", 2, 5, 1045, 0 },
    { "ct8", 3, 1, 201, 0 },
    { "ct8", 100, 0, 1200, 0 },
    { "ct8", 0, 9, 9, 0 },
    { "ct8", 5, 0, 600, 0 },
    { "ct9", 1, 0, 597, 0 },
    { "ct9", 2, 3, 1197, 0 },
    { "ct10", 1, 0, 1235, 0 },
    { "ct10", 2, 1, 1251, 0 },
    { "ct11", 1, 0, 182, 0 },
    { "ct11", 2, 5, 245, 0 },
    { "ct12", 1, 0, 46, 0 },
    { "ct12", 2, 5, 85, 0 },
    { "ct13", 1, 0, 23, 0 },
    { "ct13", 11, 5, 1108, 0 },
    { "ct14", 1, 0, 26, 0 },
    { "ct14", 2, 5, 84, 0 },
    { "ct15", 1, 0, 901, 0 },
    { "ct15", 2, 5, 1002, 0 },
    { "ct16", 1, 0, 10, 0 },
    { "ct16", 2, 5, 58, 0 },
    { "ct17", 1, 0, 401, 0 },
    { "ct17", 2, 5, 852, 0 },
    { "ct18", 1, 0, 4, 0 },
    { "ct18", 2, 5, 13, 0 },
    { "ct19", 1, 0, 15100, 0 },
    { "ct19", 2, 5, 16105, 0 },
    { "ct20", 1, 0, 12587, 0 },
    { "ct20", 2, 5, 12597, 0 },
    { "ct21", 1, 0, 7, 0 },
    { "ct21", 2, 5, 514, 0 },
    { "ct22", 1, 0, 12, 0 },
    { "ct22", 2, 5, 518, 0 },
    { "ct23", 1, 0, 2030004, 0 },
    { "ct23", 2, 5, 2030010, 0 },
    { "ct24", 1, 0, 1365366, 0 },
    { "ct24", 2, 5, 1365372, 0 },
    { "ct25", 1, 0, 111, 0 },
    { "ct25", 2, 5, 611, 0 },
    { "ct26", 1, 0, 55108256791, 0 },
    { "ct26", 2, 5, 55108256806, 0 },
    { "ct27", 1, 0, 1160, 0 },
    { "ct27", 2, 5, 2210, 0 },
    { "ct28", 1, 0, 310, 0 },
    { "ct28", 2, 5, 321, 0 },
    { "ct29", 1, 0, 301027, 0 },
    { "ct29", 2, 5, 302042, 0 },
    { "ct30", 1, 0, 8486, 0 },
    { "ct30", 2, 5, 16566, 0 },
    { "ct31", 1, 0, 120002001, 0 },
    { "ct31", 2, 5, 120004120, 0 },
    { "ct32", 0, 0, 6400218, 0 },
    { "ct32", 1, 0, 6432218, 0 },
    { "ct32", 2, 5, 6464218, 0 },
    { "ct33", 1, 0, 20504088, 0 },
    { "ct33", 2, 5, 20508599, 0 },
    { "ct33", 3, 9, 20512199, 0 },
    { "ct34", 1, 0, 1110483116, 0 },
    { "ct34", 2, 5, 1110483561, 0 },
    { "ct34", 7, 3, 1110487779, 0 },
    { "ct35", 1, 0, 1296010018, 0 },
    { "ct35", 2, 5, 1296070522, 0 },
    { "ct35", 3, 9, 1296120926, 0 },
    { "ct36", 1, 0, 12040810, 0 },
    { "ct36", 2, 5, 12041425, 0 },
    { "ct36", 3, 9, 12041939, 0 },
    { "ct37", 1, 0, 4001017, 0 },
    { "ct37", 2, 5, 8049041, 0 },
    { "ct37", 3, 9, 12144100, 0 },
    { "ct38", 1, 0, 1430501039, 0 },
    { "ct38", 2, 5, 1630506061, 0 },
    { "ct38", 3, 9, 1830510080, 0 },
    { "ct39", 1, 0, 16102801, 0 },
    { "ct39", 2, 5, 16108851, 0 },
    { "ct39", 3, 9, 16113891, 0 },
    { "ct40", 1, 0, 604099, 0 },
    { "ct40", 2, 5, 816179, 0 },
    { "ct40", 3, 9, 1026249, 0 },
    { "ct41", 1, 0, 406269, 0 },
    { "ct41", 2, 5, 574894, 0 },
    { "ct41", 3, 9, 780418, 0 },
    { "ct42", 1, 0, 1229, 0 },
    { "ct42", -2, 3, 1329, 0 },
    { "ct42", 7, 8, 1429, 0 },
    { "ct42", 7, -1, 0, TRAP_EMPTY },
    { "ct42", 7, 9, 0, TRAP_END },
    { "ct42", 7, 10, 0, TRAP_BOUNDS },
    { "ct43", 1, 0, 70205714, 0 },
    { "ct43", 2, 5, 80206671, 0 },
    { "ct43", 3, 9, 90207669, 0 },
    { "ct44", 1, 2, 15243, 0 },
    { "ct44", 5, -3, 13151, 0 },
    { "ct45", 1, 0, 202, 0 },
    { "ct45", 3, 0, 0, TRAP_BOUNDS },
    { "ct45", -1, 0, 0, TRAP_BOUNDS },
    { "ct45", 2, 1, 302, 0 },
    { "ct45", 3, 1, 0, TRAP_BOUNDS },
    { "ct45", 3, 2, 4, 0 },
    { "ct45", 4, 2, 0, TRAP_BOUNDS },
    { "ct45", -1, 2, 0, TRAP_BOUNDS },
    { "ct45", 0, 3, 1, 0 },
    { "ct45", 3, 3, 0, TRAP_ORDER },
    { "ct45", 4, 4, 0, TRAP_END },
    { "ct45", 0, 5, 0, TRAP_ROOM },
    { "ct45", 1, 5, 805, 0 },
    { "ct45", 13, 5, 1705, 0 },
    { "ct45", 0, 12, 0, 0 },
    { "ct45", -1, 6, 0, TRAP_NEGATIVE },
    { "ct45", 5, 6, 5, 0 },
    { "ct45", -1, 7, 0, TRAP_NEGATIVE },
    { "ct45", 2, 7, 205, 0 },
    { "ct45", 0, 8, 103, 0 },
    { "ct45", 1, 8, 0, TRAP_BOUNDS },
    { "ct45", 3, 9, 0, 0 },
    { "ct45", 4, 9, 0, TRAP_EMPTY },
    { "ct46", 1, 2, 1244617, 0 },
    { "ct46", 5, -3, 1352961, 0 },
    { "ct46", -7, 4, 1027901, 0 },
    { "ct47", 1, 4, 442, 0 },
    { "ct47", 999, 6990, 19192, 0 },
    { "ct47", -7, -52, 98, 0 },
    { "ct48", 1, 4, 809, 0 },
    { "ct48", 999, 6990, 27752, 0 },
    { "ct48", -7, -52, 596, 0 },
    { "ct49", 1, 4, 1457, 0 },
    { "ct49", 999, 6990, 108238, 0 },
    { "ct49", -7, -52, 643, 0 },
    { "ct50", 1, 4, 3506, 0 },
    { "ct50", 999, 6990, 3463, 0 },
    { "ct50", -7, -52, 3555, 0 },
    { "ct51", 1, 3, 604994277170829332, 0 },
    { "ct51", -7, 9, 580591958794835764, 0 },
    { "ct51", 1, 2, 0, TRAP_LENGTHS },
    { "ct52", 1, 3, 3147670, 0 },
    { "ct52", 999, -5, 3750462, 0 },
    { "ct53", 1, 3, 800189, 0 },
    { "ct53", -7, 9, 25810276, 0 },
    { "ct54", 3, 0, 0, 0 },
    { "ct54", 5, 1, 0, 0 },
    { "ct54", 48, 2, 0, 0 },
    { "ct55", 1, 0, 228228230, 0 },
    { "ct55", 2, 5, 235217230, 0 },
    { "co0", 0, 0, 4420, 0 },
    { "co0", 1, 5, 3425, 0 },
    { "co1", 0, 0, -200009990, 0 },
    { "co1", 1, 5, -194999986, 0 },
    { "co2", 1, 1, 131, 0 },
    { "co2", 2, 1, 30, 0 },
    { "ct56", 1, 0, 2116342, 0 },
    { "ct56", 2, 5, 2185027, 0 },
    { "ct56", -7, 9, 2099763, 0 },
    { "ct56", 1000000007, -3, 16444002231359, 0 },
    { "ct56", INT64_MIN, 255, 4301177, 0 },
    { "ct57", 3, 5, 1540388614816, 0 },
    { "ct57", 1000, -2, 85805335639424, 0 },
    { "ct57", -7, 63, 77545996406671, 0 },
    { "ct57", 255, 4, 75207238326138, 0 },
    { "ct57", INT64_MIN, INT64_MAX, 17998658587660, 0 },
    { "ct58", 3, 5, 1139140, 0 },
    { "ct58", 1000, -2, 84015623, 0 },
    { "ct58", -7, 63, 88443338, 0 },
    { "ct58", 1, 4, 424928, 0 },
    { "ct58", INT64_MIN, INT64_MAX, 2138528, 0 },
    { "ct59", 3, 5, 6303328155, 0 },
    { "ct59", 1000, -2, 439900277042, 0 },
    { "ct59", -7, 63, 467967473617, 0 },
    { "ct59", 1, 4, 2555663436, 0 },
    { "ct59", INT64_MIN, INT64_MAX, 699817387, 0 },
    { "ct60", 3, 5, 4963316, 0 },
    { "ct60", 1000, -2, 114287023, 0 },
    { "ct60", -7, 63, 164028663, 0 },
    { "ct60", 1, 4, 3972939, 0 },
    { "ct60", INT64_MIN, INT64_MAX, 89603499, 0 },
    { "ct61", 3, 5, 442805063, 0 },
    { "ct61", 1000, -2, 4352951630, 0 },
    { "ct61", -7, 63, 3484854063, 0 },
    { "ct61", 9, 5, 509804359, 0 },
    { "ct61", 10, 5, 520875335, 0 },
    { "ct61", INT64_MIN, INT64_MAX, 1791894351, 0 },
    { "ct62", 3, 5, 14456044, 0 },
    { "ct62", 1000, -2, 8138386, 0 },
    { "ct62", -7, 63, 12229247, 0 },
    { "ct62", 4, 4, 11037744, 0 },
    { "ct62", INT64_MIN, INT64_MAX, 13951285, 0 },
};

TEST_CASE(compile_time_calls)
{
    Program p;
    REQUIRE(build(&p, COMPILE_TIME_CALLS));
    catch_traps();
    for (size_t i = 0; i < sizeof COMPILE_TIME_CASES / sizeof COMPILE_TIME_CASES[0]; i++) {
        const CallCase t = COMPILE_TIME_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, COMPILE_TIME_FUNCTIONS, sizeof COMPILE_TIME_FUNCTIONS / sizeof COMPILE_TIME_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const METHOD_FUNCTIONS[] = { "mc0", "mc1", "mc2", "mc3", "mc4", "mc5", "mc6", "mc7", "mc8", "mc9", "mc10", "mc11" };

static const CallCase METHOD_CASES[] = {
    { "mc0", 4, 9, 32, 0 },
    { "mc1", 12, 5, 30, 0 },
    { "mc1", -7, 40, 66, 0 },
    { "mc2", 20, 33, 329, 0 },
    { "mc2", 33, 20, 342, 0 },
    { "mc3", 11, 100, 522, 0 },
    { "mc4", 5, 6, 30902, 0 },
    { "mc4", 2, 13, 16048, 0 },
    { "mc5", 3, 2, 13832, 0 },
    { "mc5", -2, 7, 10742, 0 },
    { "mc6", 5, 3, 17778, 0 },
    { "mc6", 3, 5, 14461, 0 },
    { "mc6", -7, 40, 2991, 0 },
    { "mc7", 4, 5, 84, 0 },
    { "mc7", -7, 3, -82, 0 },
    { "mc8", 4, 5, 52046, 0 },
    { "mc8", -7, 3, -4491, 0 },
    { "mc8", 100, -2, 528775, 0 },
    { "mc9", 5, 3, 100000001000003135, 0 },
    { "mc9", 3, 5, 200000007000003123, 0 },
    { "mc9", 100, 8, 100000001000004091, 0 },
    { "mc9", 0, 2, 200000000000000102, 0 },
    { "mc9", 256, 1, 100000000000000080, 0 },
    { "mc9", -1, 7, 200000007000092895, 0 },
    { "mc10", 5, 3, 22746216885, 0 },
    { "mc10", 3, 5, 23776316830, 0 },
    { "mc10", 100, 8, 67746366255, 0 },
    { "mc10", 0, 2, 23776265120, 0 },
    { "mc10", 256, 1, 149246317943, 0 },
    { "mc10", -1, 7, 19766216764, 0 },
    { "mc10", -4000000000, 15, -2000000026218784828, 0 },
    { "mc11", 5, 3, 34087560, 0 },
    { "mc11", 3, 5, 33201346, 0 },
    { "mc11", 100, 8, 109895712, 0 },
    { "mc11", -7, 40, 36255129, 0 },
    { "mc11", -1, -2, 27973793, 0 },
};

TEST_CASE(method_calls)
{
    Program p;
    REQUIRE(build(&p, METHOD_CALLS));
    catch_traps();
    for (size_t i = 0; i < sizeof METHOD_CASES / sizeof METHOD_CASES[0]; i++) {
        const CallCase t = METHOD_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, METHOD_FUNCTIONS, sizeof METHOD_FUNCTIONS / sizeof METHOD_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const UNNAMED_FUNCTIONS[] = { "um0", "um1", "um2", "um3", "um4", "um5", "um6", "um7" };

static const CallCase UNNAMED_CASES[] = {
    { "um0", 5, 7, 5399, 0 },
    { "um0", -3, 300, -161801, 0 },
    { "um0", 70001, 2, 198599, 0 },
    { "um1", 5, 7, 242, 0 },
    { "um1", -3, 300, 202218, 0 },
    { "um1", 70001, 2, 14910, 0 },
    { "um2", 5, 7, 936906, 0 },
    { "um2", -3, 300, 714877, 0 },
    { "um2", 70001, 2, 921551, 0 },
    { "um3", 5, 7, 24, 0 },
    { "um3", -3, 300, 1503359, 0 },
    { "um3", 70001, 2, 102669, 0 },
    { "um4", 5, 7, 9283, 0 },
    { "um4", -3, 300, 15297, 0 },
    { "um4", 70001, 2, 9589, 0 },
    { "um5", 5, 7, 228, 0 },
    { "um5", -3, 300, 22811, 0 },
    { "um5", 70001, 2, 10041, 0 },
    { "um6", 5, 7, -4625196817004101570, 0 },
    { "um6", -3, 300, 4625196817614897483, 0 },
    { "um6", 70001, 2, -4625196817003891587, 0 },
    { "um7", 5, 7, 1501, 0 },
    { "um7", -3, 300, 2360795, 0 },
    { "um7", 70001, 2, 55043, 0 },
};

TEST_CASE(unnamed_members)
{
    Program p;
    REQUIRE(build(&p, UNNAMED_MEMBERS));
    catch_traps();
    for (size_t i = 0; i < sizeof UNNAMED_CASES / sizeof UNNAMED_CASES[0]; i++) {
        const CallCase t = UNNAMED_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, UNNAMED_FUNCTIONS, sizeof UNNAMED_FUNCTIONS / sizeof UNNAMED_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const CHECKED_FUNCTIONS[] = { "ck_overloads", "ck_joins", "ck_forms", "ck_lanes", "ck_proven", "ck_defers", "ck_in", "ck_wrapped", "ck_values", "ck_sides", "ck_early", "ck_passed", "ck_shown" };

static const CallCase CHECKED_CASES[] = {
    { "ck_overloads", 7, 5, 2461350015014928, 0 },
    { "ck_overloads", 1, 16, 246028, 0 },
    { "ck_overloads", -1, 3, 246028, 0 },
    { "ck_joins", 4, 6, 485100207, 0 },
    { "ck_joins", 1, 2, 5, 0 },
    { "ck_joins", 101, 9, 12221990110, 0 },
    { "ck_joins", 6, 65537, 726770205, 0 },
    { "ck_forms", 8, 3, 1008313, 0 },
    { "ck_forms", 1, 5, 54000205, 0 },
    { "ck_forms", 1, 16, 1000210, 0 },
    { "ck_forms", 2, 2, 24002312, 0 },
    { "ck_forms", 3, 1, 89003311, 0 },
    { "ck_forms", 4, -1, 1004305, 0 },
    { "ck_forms", 5, 9, 34005311, 0 },
    { "ck_lanes", 9, 4, 1, 0 },
    { "ck_lanes", 9, 1, 90009, 0 },
    { "ck_lanes", 1023, 2, 20462046, 0 },
    { "ck_proven", 5, 3, 10, 0 },
    { "ck_proven", 7, 16, 32782, 0 },
    { "ck_proven", -1, 5, 0, TRAP_NIL },
    { "ck_proven", 5, 8, 0, TRAP_ASSERT },
    { "ck_defers", 0, 1, -1, 0 },
    { "ck_defers", 5, 1, 51259, 0 },
    { "ck_defers", 5, 2, 51253, 0 },
    { "ck_in", 1, 1, 5, 0 },
    { "ck_in", 4, 3, 6, 0 },
    { "ck_in", 4, 4, 11, 0 },
    { "ck_in", 7, 5, 8, 0 },
    { "ck_wrapped", 5, 3, 500300453, 0 },
    { "ck_wrapped", 3, 5, 300500699, 0 },
    { "ck_wrapped", 255, 16, 25501601770, 0 },
    { "ck_values", 8, 12, 40126000410, 0 },
    { "ck_values", 9, 14, 0, TRAP_NIL },
    { "ck_values", 31, 14, 40313103113, 0 },
    { "ck_values", 2, 7, -1, 0 },
    { "ck_values", 8, 7, 8070800621, 0 },
    { "ck_values", 4, 7, 4076100521, 0 },
    { "ck_values", 4, 9, -2, 0 },
    { "ck_values", 10, 9, 10091001021, 0 },
    { "ck_values", 10, 3, 0, TRAP_NIL },
    { "ck_values", 5, 103, -3, 0 },
    { "ck_sides", 2, 2, 20, 0 },
    { "ck_sides", 5, 4, 5000514, 0 },
    { "ck_sides", 2, 14, 14140616, 0 },
    { "ck_sides", 2, 7, 707, 0 },
    { "ck_sides", 3, 5, 505, 0 },
    { "ck_sides", 11, 5, 5116, 0 },
    { "ck_early", 1, 2, 78969641, 0 },
    { "ck_early", 2, 1, 64569532, 0 },
    { "ck_early", 5, 4, 42330067, 0 },
    { "ck_early", 4, 5, 4502, 0 },
    { "ck_early", 7, 10, 288969871, 0 },
    { "ck_early", 3, -1, 28335005, 0 },
    { "ck_early", -3, 6, 4589, 0 },
    { "ck_early", 300, 517, 4942, 0 },
    { "ck_early", 6, 6, 198169669, 0 },
    { "ck_passed", 1, 2, 170528, 0 },
    { "ck_passed", 2, 0, 181828, 0 },
    { "ck_passed", 5, 4, 271928, 0 },
    { "ck_passed", 250, -1, 7615428, 0 },
    { "ck_passed", 7, 300, 1496528, 0 },
    { "ck_passed", -3, 6, 326528, 0 },
    { "ck_shown", 1, 2, 100134, 0 },
    { "ck_shown", 2, 0, 234, 0 },
    { "ck_shown", 5, 4, 100534, 0 },
    { "ck_shown", 250, -1, 25034, 0 },
    { "ck_shown", 7, 300, 100734, 0 },
    { "ck_shown", -3, 6, 25334, 0 },
};

TEST_CASE(checked_optionals)
{
    Program p;
    REQUIRE(build(&p, CHECKED_OPTIONALS));
    catch_traps();
    for (size_t i = 0; i < sizeof CHECKED_CASES / sizeof CHECKED_CASES[0]; i++) {
        const CallCase t = CHECKED_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, CHECKED_FUNCTIONS, sizeof CHECKED_FUNCTIONS / sizeof CHECKED_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const EXIT_FUNCTIONS[] = { "ee0", "ee1", "ee2", "ee3", "ee4", "ee5", "ee6", "ee7", "ee8", "ee9", "ee10", "ee11", "ee12", "ee13", "ee14", "ee15" };

static const CallCase EXIT_CASES[] = {
    { "ee0", 5, 8, 31, 0 },
    { "ee0", 5, 7, 32, 0 },
    { "ee0", 5, 4, 31, 0 },
    { "ee0", 8, 5, 15, 0 },
    { "ee0", 6, 12, 37, 0 },
    { "ee1", 4, 8, 20, 0 },
    { "ee1", 4, 5, 16, 0 },
    { "ee1", 4, 6, 7, 0 },
    { "ee1", 3, 9, 10, 0 },
    { "ee1", 2, 9, 11, 0 },
    { "ee2", 4, 0, 140, 0 },
    { "ee2", 4, 2, 3, 0 },
    { "ee2", 4, 4, 4, 0 },
    { "ee2", 4, 6, 633, 0 },
    { "ee2", 4, 7, 4, 0 },
    { "ee2", 3, 8, 8, 0 },
    { "ee3", 1, 2, 3455, 0 },
    { "ee3", 5, 0, 24, 0 },
    { "ee3", 3, 4, 10, 0 },
    { "ee3", 1, 5, 3, 0 },
    { "ee3", 4, 6, 4, 0 },
    { "ee4", 2, 5, 36, 0 },
    { "ee4", 4, 3, 7, 0 },
    { "ee4", 6, 1, 7, 0 },
    { "ee4", 8, 6, -1, 0 },
    { "ee4", 3, 7, 7, 0 },
    { "ee4", 0, 3, 47, 0 },
    { "ee5", 0, 3, 8, 0 },
    { "ee5", 0, 7, 14, 0 },
    { "ee5", 0, -1, 3, 0 },
    { "ee5", 1, 3, 1, 0 },
    { "ee5", 0, 4, 11, 0 },
    { "ee5", 2, 3, 25, 0 },
    { "ee5", 8, 5, 33, 0 },
    { "ee5", 4, 3, 44, 0 },
    { "ee6", 3, 5, 34, 0 },
    { "ee6", 7, 1, 25, 0 },
    { "ee6", 12, 5, 34, 0 },
    { "ee6", 5, 8, 52, 0 },
    { "ee6", 6, -3, 8, 0 },
    { "ee7", 6, 4, 708, 0 },
    { "ee7", 6, 3, 322, 0 },
    { "ee7", 4, 5, 56, 0 },
    { "ee7", 5, 6, 617, 0 },
    { "ee7", 8, 2, 92, 0 },
    { "ee7", 2, 7, 318, 0 },
    { "ee8", 4, 2, 1, 0 },
    { "ee8", 4, 3, 2, 0 },
    { "ee8", 5, 2, 5, 0 },
    { "ee8", 5, 3, 3, 0 },
    { "ee9", 9, 4, 5, 0 },
    { "ee9", 6, 4, 6, 0 },
    { "ee9", 12, 4, 7, 0 },
    { "ee9", 8, 4, 8, 0 },
    { "ee9", 0, 5, 10, 0 },
    { "ee9", 0, 6, 12, 0 },
    { "ee9", 0, 4, 11, 0 },
    { "ee10", 5, 5, 11, 0 },
    { "ee10", 6, 6, 11, 0 },
    { "ee10", 4, 2, 0, 0 },
    { "ee10", 3, 8, 1, 0 },
    { "ee10", 7, 7, 10, 0 },
    { "ee10", -1, 225, 100, 0 },
    { "ee10", 8, 98, 0, 0 },
    { "ee10", 9, 9, 10, 0 },
    { "ee11", 1, 1, 7, 0 },
    { "ee11", 1, 2, 5, 0 },
    { "ee11", 2, 1, 0, 0 },
    { "ee11", 2, 2, 2, 0 },
    { "ee12", 7, 1, 8, 0 },
    { "ee12", 7, 2, 9, 0 },
    { "ee12", 7, 3, 10, 0 },
    { "ee12", 7, 4, 11, 0 },
    { "ee12", 7, 0, 12, 0 },
    { "ee12", 7, 9, 7, 0 },
    { "ee12", 8, 9, 3, 0 },
    { "ee13", 0, 0, 8395861769222634625, 0 },
    { "ee13", 0, 255, 256, 0 },
    { "ee13", 255, 255, 1023, 0 },
    { "ee13", 255, 0, 8395861769222634624, 0 },
    { "ee13", 7, 9, -2161905222613436673, 0 },
    { "ee13", 9, 7, 1955397962104704323, 0 },
    { "ee13", -1, -2, 1017, 0 },
    { "ee13", -2, -1, 255, 0 },
    { "ee13", 127, -128, -5104337396016702399, 0 },
    { "ee13", -128, 127, -3360299095444511553, 0 },
    { "ee13", 2309, 60, -6067612167502620823, 0 },
    { "ee13", 2563, 74565, 2410107683230526326, 0 },
    { "ee13", 100, 103, 1152865933981698664, 0 },
    { "ee13", 100, 102, 5557527585555393718, 0 },
    { "ee13", -128, -125, -2824793679752465190, 0 },
    { "ee13", 3, -1, -160170388309344908, 0 },
    { "ee13", 12, 34, 3495331598408475703, 0 },
    { "ee13", 4611686018427387904, -4611686018427387904, 8395861769222634625, 0 },
    { "ee13", INT64_MIN, INT64_MAX, 256, 0 },
    { "ee14", 0, 0, 0, 0 },
    { "ee14", 0, 255, 0, 0 },
    { "ee14", 255, 255, -2, 0 },
    { "ee14", 255, 0, -12, 0 },
    { "ee14", 7, 9, 2922, 0 },
    { "ee14", 9, 7, 0, 0 },
    { "ee14", -1, -2, 0, 0 },
    { "ee14", -2, -1, -29, 0 },
    { "ee14", 127, -128, 0, 0 },
    { "ee14", -128, 127, 5230558685217508714, 0 },
    { "ee14", 2309, 60, -247267109544533206, 0 },
    { "ee14", 2563, 74565, 2212767018, 0 },
    { "ee14", 100, 103, 995042, 0 },
    { "ee14", 100, 102, 39657, 0 },
    { "ee14", -128, -125, -1255774, 0 },
    { "ee14", 3, -1, 0, 0 },
    { "ee14", 12, 34, 6330204414115047695, 0 },
    { "ee14", 4611686018427387904, -4611686018427387904, 0, 0 },
    { "ee14", INT64_MIN, INT64_MAX, 0, 0 },
    { "ee15", 0, 0, 9223372034585894790, 0 },
    { "ee15", 0, 255, 40971390277645, 0 },
    { "ee15", 255, 255, -9043829888786055610, 0 },
    { "ee15", 255, 0, -1869527278319, 0 },
    { "ee15", 7, 9, -9223127267073043263, 0 },
    { "ee15", 9, 7, -9223265807022321642, 0 },
    { "ee15", -1, -2, -326335569467916, 0 },
    { "ee15", -2, -1, -3745448185542302, 0 },
    { "ee15", 127, -128, -723740675602799, 0 },
    { "ee15", -128, 127, 20263053397645, 0 },
    { "ee15", 2309, 60, 2981488577906446, 0 },
    { "ee15", 2563, 74565, -7120790339944920963, 0 },
    { "ee15", 100, 103, 1927118883123784573, 0 },
    { "ee15", 100, 102, -8841755219922092099, 0 },
    { "ee15", -128, -125, -20506484834855, 0 },
    { "ee15", 3, -1, 9222446397842376006, 0 },
    { "ee15", 12, 34, -9100613702016573599, 0 },
    { "ee15", 4611686018427387904, -4611686018427387904, -4611686020696268922, 0 },
    { "ee15", INT64_MIN, INT64_MAX, 9223371591571293453, 0 },
};

TEST_CASE(early_exits)
{
    Program p;
    REQUIRE(build(&p, EARLY_EXITS));
    catch_traps();
    for (size_t i = 0; i < sizeof EXIT_CASES / sizeof EXIT_CASES[0]; i++) {
        const CallCase t = EXIT_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, EXIT_FUNCTIONS, sizeof EXIT_FUNCTIONS / sizeof EXIT_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const PLACE_FUNCTIONS[] = {
    "cp_fields", "cp_small", "cp_globals", "cp_elements", "cp_walk", "cp_loops", "cp_held", "cp_filled", "cp_arguments", "cp_receivers", "cp_pointers", "cp_chains", "cp_values", "cp_copies",
};

static const CallCase PLACE_CASES[] = {
    { "cp_fields", 0, 0, -1, 0 },
    { "cp_fields", -1, -1, 318607575, 0 },
    { "cp_fields", -1, -2, 317607574, 0 },
    { "cp_fields", 1, 4, 3970501, 0 },
    { "cp_fields", 1, 5, 4970502, 0 },
    { "cp_fields", 1, 6, 5970503, 0 },
    { "cp_fields", 3, 4, 4981502, 0 },
    { "cp_small", 0, 0, 30, 0 },
    { "cp_small", -1, 0, 11, 0 },
    { "cp_small", 0, -1, 21, 0 },
    { "cp_small", 0, 1, 20, 0 },
    { "cp_small", -1, -1, 3, 0 },
    { "cp_small", 2, -1, 1, 0 },
    { "cp_small", 255, 1, 2, 0 },
    { "cp_globals", 0, 0, -1, 0 },
    { "cp_globals", -1, -1, 3192740, 0 },
    { "cp_globals", -1, 3, 2580616, 0 },
    { "cp_globals", 3, -1, 672736, 0 },
    { "cp_globals", 3, 3, 60612, 0 },
    { "cp_globals", 5, -1, 692738, 0 },
    { "cp_globals", 5, 3, 80614, 0 },
    { "cp_elements", 0, 0, 0, 0 },
    { "cp_elements", 0, -1, 48113054, 0 },
    { "cp_elements", 0, 1, 4, 0 },
    { "cp_elements", 1, 0, 2, 0 },
    { "cp_elements", -1, 1, 2033256, 0 },
    { "cp_elements", 0, 2, 153, 0 },
    { "cp_elements", 1, -1, 1775716241, 0 },
    { "cp_walk", 0, 0, 0, 0 },
    { "cp_walk", 0, -1, 255, 0 },
    { "cp_walk", 0, 1, 16, 0 },
    { "cp_walk", 0, -2, 239, 0 },
    { "cp_walk", 0, 2, 32, 0 },
    { "cp_walk", -1, 2, 135168, 0 },
    { "cp_walk", 0, 3, 48, 0 },
    { "cp_loops", 0, 0, -1, 0 },
    { "cp_loops", -1, -1, 108661, 0 },
    { "cp_loops", -1, -2, 108261, 0 },
    { "cp_loops", 3, -1, 102399, 0 },
    { "cp_loops", -1, 4, 41259, 0 },
    { "cp_loops", 3, -2, 101999, 0 },
    { "cp_loops", -1, 6, 42859, 0 },
    { "cp_held", 0, 0, -1, 0 },
    { "cp_held", -1, -1, 296076, 0 },
    { "cp_held", -1, 1, 48014, 0 },
    { "cp_held", 1, -1, 218070, 0 },
    { "cp_held", 1, 1, 34008, 0 },
    { "cp_held", 1, 3, 42010, 0 },
    { "cp_held", 3, -1, 268072, 0 },
    { "cp_filled", 0, 0, 51200, 0 },
    { "cp_filled", -1, 0, 16153855, 0 },
    { "cp_filled", 0, -1, 1846015, 0 },
    { "cp_filled", 0, 1, 307200, 0 },
    { "cp_filled", 0, -2, 1587454, 0 },
    { "cp_filled", -2, 1, 281854, 0 },
    { "cp_filled", -2, -2, 1561854, 0 },
    { "cp_arguments", 0, 0, 102, 0 },
    { "cp_arguments", -1, 0, 255102, 0 },
    { "cp_arguments", 0, -1, -1, 0 },
    { "cp_arguments", 0, 1, 103, 0 },
    { "cp_arguments", 1, 0, 1102, 0 },
    { "cp_arguments", -2, 0, 254102, 0 },
    { "cp_arguments", 0, -2, 356, 0 },
    { "cp_receivers", 0, 0, 215, 0 },
    { "cp_receivers", -1, 0, 39, 0 },
    { "cp_receivers", 0, -1, 32655, 0 },
    { "cp_receivers", 0, 1, 279, 0 },
    { "cp_receivers", 1, 0, 19447, 0 },
    { "cp_receivers", 1, -1, 32623, 0 },
    { "cp_receivers", 1, 1, 19511, 0 },
    { "cp_pointers", 0, 0, -1, 0 },
    { "cp_pointers", -1, -1, 3186464, 0 },
    { "cp_pointers", -1, -2, 3176465, 0 },
    { "cp_pointers", 1, 4, 40098, 0 },
    { "cp_pointers", 3, 4, 50201, 0 },
    { "cp_pointers", 3, 5, 60200, 0 },
    { "cp_pointers", 3, 6, 70199, 0 },
    { "cp_chains", 0, 0, -1, 0 },
    { "cp_chains", 0, -1, 16383, 0 },
    { "cp_chains", -1, -1, 130815, 0 },
    { "cp_chains", -2, -1, 130303, 0 },
    { "cp_chains", -2, -2, 130302, 0 },
    { "cp_chains", -1, 4, 130564, 0 },
    { "cp_chains", -1, 5, 130565, 0 },
    { "cp_values", 0, 0, -506500, 0 },
    { "cp_values", -1, 0, 6393772, 0 },
    { "cp_values", 0, -1, -506728, 0 },
    { "cp_values", 1, 0, 93502, 0 },
    { "cp_values", -2, 0, -506229, 0 },
    { "cp_values", 0, 2, -506498, 0 },
    { "cp_values", 1, 2, 93504, 0 },
    { "cp_copies", 0, 0, -1, 0 },
    { "cp_copies", -1, -1, 1563263, 0 },
    { "cp_copies", -1, -2, 1563262, 0 },
    { "cp_copies", 1, 4, 100005, 0 },
    { "cp_copies", 1, 5, 100006, 0 },
    { "cp_copies", 1, 6, 100007, 0 },
    { "cp_copies", 3, 4, 301006, 0 },
};

TEST_CASE(checked_places)
{
    Program p;
    REQUIRE(build(&p, CHECKED_PLACES));
    catch_traps();
    for (size_t i = 0; i < sizeof PLACE_CASES / sizeof PLACE_CASES[0]; i++) {
        const CallCase t = PLACE_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, PLACE_FUNCTIONS, sizeof PLACE_FUNCTIONS / sizeof PLACE_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const CALLED_FUNCTIONS[] = { "cl_fields", "cl_loops", "cl_forced", "cl_rows", "cl_deferred" };

static const CallCase CALLED_CASES[] = {
    { "cl_fields", 0, 0, -1, 0 },
    { "cl_fields", -1, -1, 885713, 0 },
    { "cl_fields", 1, 4, 4029, 0 },
    { "cl_fields", 3, 6, 16043, 0 },
    { "cl_fields", 9, 12, 52085, 0 },
    { "cl_fields", 255, 14, 644471, 0 },
    { "cl_fields", 1, 12, -1, 0 },
    { "cl_loops", 0, 4, -1, 0 },
    { "cl_loops", -1, -1, 6906, 0 },
    { "cl_loops", 2, 4, 114, 0 },
    { "cl_loops", 3, 4, 115, 0 },
    { "cl_loops", 6, 7, 209, 0 },
    { "cl_loops", 7, 44, 1172, 0 },
    { "cl_loops", 3, 0, -1, 0 },
    { "cl_forced", 0, 0, 0, 0 },
    { "cl_forced", 1, 0, 321, 0 },
    { "cl_forced", 2, 0, 642, 0 },
    { "cl_forced", 3, 7, 963, 0 },
    { "cl_forced", 3, 6, 0, TRAP_NIL },
    { "cl_forced", 3, 5, 0, TRAP_NIL },
    { "cl_forced", 3, 3, 0, TRAP_NIL },
    { "cl_forced", 5, 0, 0, TRAP_NIL },
    { "cl_rows", 0, 0, 12, 0 },
    { "cl_rows", -1, -1, 78105, 0 },
    { "cl_rows", 1, 5, 6019, 0 },
    { "cl_rows", 6, 63, 69087, 0 },
    { "cl_rows", 15, 32, 47074, 0 },
    { "cl_deferred", 0, 0, -1, 0 },
    { "cl_deferred", 0, 4, 4005, 0 },
    { "cl_deferred", 1, 4, 4008, 0 },
    { "cl_deferred", -1, -1, 318513, 0 },
    { "cl_deferred", 200, 100, 100301, 0 },
    { "cl_deferred", 201, 100, 136304, 0 },
};

TEST_CASE(called_places)
{
    Program p;
    REQUIRE(build(&p, CALLED_PLACES));
    catch_traps();
    for (size_t i = 0; i < sizeof CALLED_CASES / sizeof CALLED_CASES[0]; i++) {
        const CallCase t = CALLED_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, CALLED_FUNCTIONS, sizeof CALLED_FUNCTIONS / sizeof CALLED_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const LANE_FUNCTIONS[] = {
    "la0", "la1", "la2", "la3", "la4", "la5", "la6", "la7", "la8", "la9", "la10", "la11",
    "la12", "la13", "la14", "la15", "la16", "la17", "la18", "la19", "la20", "la21",
};

static const CallCase LANE_CASES[] = {
    { "la0", 3, 1, 6998010, 0 },
    { "la0", 5, -3, 14986004, 0 },
    { "la0", -3, 12, -16968967, 0 },
    { "la1", 3, 1, 480206, 0 },
    { "la1", -3, 12, -477594, 0 },
    { "la1", 13, 4, 0, TRAP_OVERFLOW },
    { "la2", 3, 1, 1334849, 0 },
    { "la2", 5, -3, 495718, 0 },
    { "la2", -3, 12, 553197, 0 },
    { "la3", 1, 2, 1122609, 0 },
    { "la3", 13, 4, 4260161, 0 },
    { "la3", 7, 12, 0, TRAP_SHIFT },
    { "la4", 3, 1, 2404813, 0 },
    { "la4", 5, -3, 4812417, 0 },
    { "la4", -3, 12, 401, 0 },
    { "la5", 3, 1, 4007004, 0 },
    { "la5", 5, -3, -1000, 0 },
    { "la5", -3, 12, 14029014, 0 },
    { "la6", 3, 1, -90656394240, 0 },
    { "la6", 5, -3, -174339219840, 0 },
    { "la6", -3, 12, 153418513760, 0 },
    { "la7", 3, 1, 2311114, 0 },
    { "la7", 5, -3, 6667618, 0 },
    { "la7", -3, 12, 2311257, 0 },
    { "la8", 3, 1, 345, 0 },
    { "la8", 0, 0, 106, 0 },
    { "la8", 4, 0, 474, 0 },
    { "la8", 1, 1, 342, 0 },
    { "la9", 3, 1, -99504, 0 },
    { "la9", 5, -3, 400300100, 0 },
    { "la9", -3, 12, -1000998416, 0 },
    { "la10", 3, 1, 9000000, 0 },
    { "la10", 5, -3, 225000000, 0 },
    { "la10", -3, 12, 900000000, 0 },
    { "la11", 5, -3, 6872677, 0 },
    { "la11", 7, 1, 6877747, 0 },
    { "la12", 1, 2, 1060848, 0 },
    { "la12", 2, 7, 0, TRAP_OVERFLOW },
    { "la13", 5, -3, 3082987, 0 },
    { "la13", 13, 4, 0, TRAP_RANGE },
    { "la14", 1, 2, 6040406, 0 },
    { "la14", 3, 3, 13020306, 0 },
    { "la14", 2, 1, 6010000, 0 },
    { "la14", 5, -3, 4039600, 0 },
    { "la15", 3, 1, 15816008966, 0 },
    { "la15", 5, -3, -242007078, 0 },
    { "la15", -3, 12, -28854946913, 0 },
    { "la16", 3, 1, 1714784037, 0 },
    { "la16", 5, -3, 2223764037, 0 },
    { "la16", -3, 12, -938537088, 0 },
    { "la17", 3, 1, 7010008999, 0 },
    { "la17", 5, -3, 3006012997, 0 },
    { "la17", -3, 12, 18020997004, 0 },
    { "la18", 3, 1, 63829023120, 0 },
    { "la18", 5, -3, 217443003120, 0 },
    { "la18", -3, 12, 979003072120, 0 },
    { "la19", 3, 1, 12030221, 0 },
    { "la19", 5, -3, 13990117, 0 },
    { "la19", -3, 12, 6140502, 0 },
    { "la20", 3, 1, 2099231721, 0 },
    { "la20", 5, -3, 2897634069, 0 },
    { "la20", -3, 12, -295975336, 0 },
    { "la21", 3, 1, 10052087061, 0 },
    { "la21", 5, -3, 14084041115, 0 },
    { "la21", -3, 12, -10023878993, 0 },
};

TEST_CASE(lane_operators)
{
    Program p;
    REQUIRE(build(&p, LANE_OPERATORS));
    catch_traps();
    for (size_t i = 0; i < sizeof LANE_CASES / sizeof LANE_CASES[0]; i++) {
        const CallCase t = LANE_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, LANE_FUNCTIONS, sizeof LANE_FUNCTIONS / sizeof LANE_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const MATH_NAMES[] = {
    "ma0", "ma1", "ma2", "ma3", "ma4", "ma5", "ma6", "ma7", "ma8", "ma9", "ma10", "ma11",
    "ma12", "ma13", "ma14", "ma15",
};

static const CallCase MATH_CASES[] = {
    { "ma0", 3, 1, 7211162, 0 },
    { "ma0", 5, -3, 3351239, 0 },
    { "ma0", -3, 12, -4787772, 0 },
    { "ma1", 3, 1, 8, 0 },
    { "ma1", 5, -3, 10, 0 },
    { "ma1", -3, 12, 43, 0 },
    { "ma2", 3, 1, 67901, 0 },
    { "ma2", 5, -3, 116498, 0 },
    { "ma2", -3, 12, 87803, 0 },
    { "ma2", 12, 11, 190531, 0 },
    { "ma3", 3, 1, 218985337999851520, 0 },
    { "ma3", 5, -3, 509207504622714891, 0 },
    { "ma3", -3, 12, 390799447681925130, 0 },
    { "ma3", 1, 0, 865253561796132864, 0 },
    { "ma3", 2, 6, 891976628396097536, 0 },
    { "ma3", 6, 2, 487780743393574912, 0 },
    { "ma3", 4, 3, -268076824091688960, 0 },
    { "ma4", 3, 1, -72057591887221733, 0 },
    { "ma4", 5, -3, -3210159979, 0 },
    { "ma4", -3, 12, -72057593097202122, 0 },
    { "ma4", 0, 1, -72057594037926044, 0 },
    { "ma4", 13, 2, -72057590775327200, 0 },
    { "ma5", 3, 1, 7302897168884026, 0 },
    { "ma5", 5, -3, 6215719267937679, 0 },
    { "ma5", -3, 12, 6232488012716487, 0 },
    { "ma6", 3, 1, -74828, 0 },
    { "ma6", 5, -3, -132735, 0 },
    { "ma6", -3, 12, 88843, 0 },
    { "ma7", 3, 1, -13909435984, 0 },
    { "ma7", 5, -3, -13914935294, 0 },
    { "ma7", -3, 12, -11771953022, 0 },
    { "ma8", 3, 1, 35959580018253529, 0 },
    { "ma8", 5, -3, 35908342117543008, 0 },
    { "ma8", -3, 12, 35839011565107190, 0 },
    { "ma8", 4, 1, 35959580018219613, 0 },
    { "ma9", 3, 1, 97398, 0 },
    { "ma9", 5, -3, 113437, 0 },
    { "ma9", -3, 12, 136558, 0 },
    { "ma10", 3, 1, 2313777835, 0 },
    { "ma10", 5, -3, 2515801221, 0 },
    { "ma10", -3, 12, 3323888807, 0 },
    { "ma11", 3, 1, 3090, 0 },
    { "ma11", 5, -3, 7488, 0 },
    { "ma11", -3, 12, 34485, 0 },
    { "ma12", 3, 1, -232, 0 },
    { "ma12", 5, -3, -705, 0 },
    { "ma12", -3, 12, 836, 0 },
    { "ma13", 3, 1, 34979836, 0 },
    { "ma13", 5, -3, 34979805, 0 },
    { "ma13", -3, 12, 34980011, 0 },
    { "ma14", 3, 1, 59826, 0 },
    { "ma14", 5, -3, 101738, 0 },
    { "ma14", -3, 12, 207406, 0 },
    { "ma15", 3, 1, 6858, 0 },
    { "ma15", 5, -3, 9899, 0 },
    { "ma15", -3, 12, 4791, 0 },
    { "ma15", 0, 0, 0, 0 },
    { "ma1", INT64_MIN, 1, 0, TRAP_OVERFLOW },
    { "ma1", 1, INT64_MIN, 0, TRAP_OVERFLOW },
};

TEST_CASE(math_functions)
{
    Program p;
    REQUIRE(build(&p, MATH_FUNCTIONS));
    catch_traps();
    for (size_t i = 0; i < sizeof MATH_CASES / sizeof MATH_CASES[0]; i++) {
        const CallCase t = MATH_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, MATH_NAMES, sizeof MATH_NAMES / sizeof MATH_NAMES[0]));
    release_program(&p);
    return true;
}

static const char *const PACKED_LANE_NAMES[] = {
    "pk0", "pk1", "pk2", "pk3", "pk4", "pk5", "pk6", "pk7", "pk8", "pk9", "pk10", "pk11", "pk12", "pk13",
};

static const CallCase PACKED_LANE_CASES[] = {
    { "pk0", 3, 1, 49556241726178656, 0 },
    { "pk0", 5, -3, 22924943099526293, 0 },
    { "pk0", -3, 12, 56904966498015526, 0 },
    { "pk0", 0, 1, 23072707689867364, 0 },
    { "pk0", 2, 6, 68836191974643996, 0 },
    { "pk1", 3, 1, 49059693028746324, 0 },
    { "pk1", 5, -3, 5468836993459890, 0 },
    { "pk1", -3, 12, 69862761055046561, 0 },
    { "pk1", 0, 1, 21887832092209788, 0 },
    { "pk1", 2, 6, 65529497629740267, 0 },
    { "pk2", 3, 1, 23868842882104152, 0 },
    { "pk2", 5, -3, 12203650686148970, 0 },
    { "pk2", -3, 12, 67289896969939687, 0 },
    { "pk2", 0, 1, 66286925492195321, 0 },
    { "pk2", 2, 6, 5928532957246669, 0 },
    { "pk3", 3, 1, 28357610390091896, 0 },
    { "pk3", 5, -3, 63895519191160, 0 },
    { "pk3", -3, 12, 5740734503606392, 0 },
    { "pk3", 0, 1, 5277974317987960, 0 },
    { "pk3", 2, 6, 22898133674694776, 0 },
    { "pk4", 3, 1, 71981435865930787, 0 },
    { "pk4", 5, -3, 14140245447613475, 0 },
    { "pk4", -3, 12, 52081150316821539, 0 },
    { "pk4", 0, 1, 61456555652807715, 0 },
    { "pk4", 2, 6, 20899538893749283, 0 },
    { "pk5", 3, 1, 67949150297817937, 0 },
    { "pk5", 5, -3, 18456273744827217, 0 },
    { "pk5", -3, 12, 4717178428486481, 0 },
    { "pk5", 0, 1, 7713163801944913, 0 },
    { "pk5", 2, 6, 23711645717205841, 0 },
    { "pk6", 3, 1, 58085205803878041, 0 },
    { "pk6", 5, -3, 67605696545107011, 0 },
    { "pk6", -3, 12, 71553146950807109, 0 },
    { "pk6", 0, 1, 58760633742575055, 0 },
    { "pk6", 2, 6, 10408065161934864, 0 },
    { "pk7", 3, 1, 66600859677578409, 0 },
    { "pk7", 5, -3, 24545651856256607, 0 },
    { "pk7", -3, 12, 33082928632374594, 0 },
    { "pk7", 0, 1, 41369623552897071, 0 },
    { "pk7", 2, 6, 43842011853870583, 0 },
    { "pk8", 3, 1, 6142004685137650, 0 },
    { "pk8", 5, -3, 69352507279031394, 0 },
    { "pk8", -3, 12, 12927201404032513, 0 },
    { "pk8", 0, 1, 10931447886081891, 0 },
    { "pk8", 2, 6, 9062701707016464, 0 },
    { "pk9", 3, 1, 4642956964329480, 0 },
    { "pk9", 5, -3, 9513653757408963, 0 },
    { "pk9", -3, 12, 66692282161319952, 0 },
    { "pk9", 0, 1, 13342280046362650, 0 },
    { "pk9", 2, 6, 61398708780609204, 0 },
    { "pk10", 3, 1, 230087669411365, 0 },
    { "pk10", 5, -3, 14569148161916453, 0 },
    { "pk10", -3, 12, 52295675072646693, 0 },
    { "pk10", 0, 1, 37535719149882917, 0 },
    { "pk10", 2, 6, 45031234089266725, 0 },
    { "pk11", 3, 1, 45099579227436277, 0 },
    { "pk11", 5, -3, 3089727436451355, 0 },
    { "pk11", -3, 12, 15300139748670681, 0 },
    { "pk11", 0, 1, 64240458843179481, 0 },
    { "pk11", 2, 6, 5603513575027957, 0 },
    { "pk12", 3, 1, 60994561716723123, 0 },
    { "pk12", 5, -3, 71690996369662100, 0 },
    { "pk12", -3, 12, 31280848276662125, 0 },
    { "pk12", 0, 1, 57501239392300354, 0 },
    { "pk12", 2, 6, 21819791589349920, 0 },
    { "pk13", 3, 1, 712988820515157, 0 },
    { "pk13", 5, -3, 64155566006325328, 0 },
    { "pk13", -3, 12, 68098433277744302, 0 },
    { "pk13", 0, 1, 1307531360703830, 0 },
    { "pk13", 2, 6, 58967054921448371, 0 },
};

TEST_CASE(packed_lanes)
{
    Program p;
    REQUIRE(build(&p, PACKED_LANES));
    catch_traps();
    for (size_t i = 0; i < sizeof PACKED_LANE_CASES / sizeof PACKED_LANE_CASES[0]; i++) {
        const CallCase t = PACKED_LANE_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, PACKED_LANE_NAMES, sizeof PACKED_LANE_NAMES / sizeof PACKED_LANE_NAMES[0]));
    release_program(&p);
    return true;
}

static const char *const LOOP_READ_NAMES[] = {
    "lr0", "lr1", "lr2", "lr3", "lr4", "lr5", "lr6", "lr7", "lr8", "lr9",
    "lr10", "lr11", "lr12", "lr13", "lr14",
};

static const CallCase LOOP_READ_CASES[] = {
    { "lr0", 3, 1, 271451444, 0 },
    { "lr0", 5, -3, -895013952, 0 },
    { "lr0", -3, 12, 3481686480, 0 },
    { "lr0", 0, 3, 864504930, 0 },
    { "lr0", 1, 2, 570433384, 0 },
    { "lr0", 0, 0, -2978526, 0 },
    { "lr1", 3, 1, 871822, 0 },
    { "lr1", 5, -3, 742936, 0 },
    { "lr1", -3, 12, 1182921, 0 },
    { "lr1", 0, 3, 762915, 0 },
    { "lr1", 1, 2, 774031, 0 },
    { "lr1", 0, 0, 536238, 0 },
    { "lr2", 3, 1, 54520368571166977, 0 },
    { "lr2", 5, -3, 90199708953247045, 0 },
    { "lr2", -3, 12, -52660703717651352, 0 },
    { "lr2", 0, 3, 429153427734375, 0 },
    { "lr2", 1, 2, 18411874761352534, 0 },
    { "lr2", 0, 0, 0, 0 },
    { "lr3", 3, 1, 8608, 0 },
    { "lr3", 5, -3, 605, 0 },
    { "lr3", -3, 12, 605, 0 },
    { "lr3", 0, 3, 605, 0 },
    { "lr3", 1, 2, 13606, 0 },
    { "lr3", 0, 0, 605, 0 },
    { "lr4", 3, 1, 0, TRAP_BOUNDS },
    { "lr4", 5, -3, 0, 0 },
    { "lr4", -3, 12, 0, TRAP_BOUNDS },
    { "lr4", 0, 3, 14, 0 },
    { "lr4", 1, 2, 11, 0 },
    { "lr4", 0, 0, 0, 0 },
    { "lr5", 3, 1, 0, TRAP_BOUNDS },
    { "lr5", 5, -3, 0, TRAP_ASSERT },
    { "lr5", -3, 12, 0, TRAP_BOUNDS },
    { "lr5", 0, 3, 6, 0 },
    { "lr5", 1, 2, 0, TRAP_BOUNDS },
    { "lr5", 0, 0, 0, TRAP_ASSERT },
    { "lr6", 3, 1, 30468, 0 },
    { "lr6", 5, -3, 29604, 0 },
    { "lr6", -3, 12, 32644, 0 },
    { "lr6", 0, 3, 30100, 0 },
    { "lr6", 1, 2, 30084, 0 },
    { "lr6", 0, 0, 28852, 0 },
    { "lr7", 3, 1, 372027, 0 },
    { "lr7", 5, -3, 308357, 0 },
    { "lr7", -3, 12, 547053, 0 },
    { "lr7", 0, 3, 403596, 0 },
    { "lr7", 1, 2, 387745, 0 },
    { "lr7", 0, 0, 355644, 0 },
    { "lr8", 3, 1, 2254, 0 },
    { "lr8", 5, -3, 2034, 0 },
    { "lr8", -3, 12, 2811, 0 },
    { "lr8", 0, 3, 2172, 0 },
    { "lr8", 1, 2, 2165, 0 },
    { "lr8", 0, 0, 1863, 0 },
    { "lr9", 3, 1, 1703070, 0 },
    { "lr9", 5, -3, 2493342, 0 },
    { "lr9", -3, 12, -670112, 0 },
    { "lr9", 0, 3, 508198, 0 },
    { "lr9", 1, 2, 905700, 0 },
    { "lr9", 0, 0, 501100, 0 },
    { "lr10", 3, 1, 3601849414666, 0 },
    { "lr10", 5, -3, 3573095699190, 0 },
    { "lr10", -3, 12, 3679653585954, 0 },
    { "lr10", 0, 3, 3611152087320, 0 },
    { "lr10", 1, 2, 3605232204722, 0 },
    { "lr10", 0, 0, 3585781161900, 0 },
    { "lr11", 3, 1, 0, 0 },
    { "lr11", 5, -3, 0, TRAP_BOUNDS },
    { "lr11", -3, 12, 0, 0 },
    { "lr11", 0, 3, 0, TRAP_BOUNDS },
    { "lr11", 1, 2, 5, 0 },
    { "lr11", 0, 0, 30, 0 },
    { "lr12", 3, 1, 1719, 0 },
    { "lr12", 5, -3, 1881, 0 },
    { "lr12", -3, 12, -13752, 0 },
    { "lr12", 0, 3, 6174, 0 },
    { "lr12", 1, 2, 1557, 0 },
    { "lr12", 0, 0, 1476, 0 },
    { "lr13", 3, 1, 1559, 0 },
    { "lr13", 5, -3, 1802, 0 },
    { "lr13", -3, 12, 1802, 0 },
    { "lr13", 0, 3, 1667, 0 },
    { "lr13", 1, 2, 1748, 0 },
    { "lr13", 0, 0, 704, 0 },
    { "lr14", 3, 1, 525, 0 },
    { "lr14", 5, -3, 290, 0 },
    { "lr14", -3, 12, -174, 0 },
    { "lr14", 0, 3, 0, 0 },
    { "lr14", 1, 2, 94, 0 },
    { "lr14", 0, 0, 0, 0 },
};

TEST_CASE(loop_reads)
{
    Program p;
    REQUIRE(build(&p, LOOP_READS));
    catch_traps();
    for (size_t i = 0; i < sizeof LOOP_READ_CASES / sizeof LOOP_READ_CASES[0]; i++) {
        const CallCase t = LOOP_READ_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, LOOP_READ_NAMES, sizeof LOOP_READ_NAMES / sizeof LOOP_READ_NAMES[0]));
    release_program(&p);
    return true;
}

static const char *const NUMBER_FIELD_NAMES[] = {
    "nf0", "nf1", "nf2", "nf3", "nf4", "nf5", "nf6", "nf7", "nf8", "nf9",
    "nf10", "nf11", "nf12", "nf13", "nf14", "nf15", "nf16", "nf17", "nf18", "nf19",
    "nf20", "nf21", "nf22", "nf23", "nf24",
};

TEST_CASE(number_fields)
{
    Program p;
    REQUIRE(build(&p, NUMBER_FIELDS));
    catch_traps();
    REQUIRE(agree_on_grid(&p, NUMBER_FIELD_NAMES, sizeof NUMBER_FIELD_NAMES / sizeof NUMBER_FIELD_NAMES[0]));
    release_program(&p);
    return true;
}

TEST_CASE(many_loop_writes)
{
    enum {
        FIELDS = 70,
        EACH = 14,
    };
    char text[24576];
    size_t cap = sizeof text;
    size_t len = (size_t)snprintf(text, cap, "struct Pair {\n    x: int,\n    y: int,\n}\n\nstruct Wide {\n");
    for (int k = 0; k < FIELDS; k++) {
        len += (size_t)snprintf(text + len, cap - len, "    c%d: int,\n", k);
    }
    len += (size_t)snprintf(text + len, cap - len, "}\n\nstruct Nest {\n");
    for (int k = 0; k < FIELDS; k++) {
        len += (size_t)snprintf(text + len, cap - len, "    s%d: Pair,\n", k);
    }
    len += (size_t)snprintf(text + len, cap - len, "}\n\nstruct Deep0 {\n    n: Pair,\n}\n");
    for (int k = 1; k < FIELDS; k++) {
        len += (size_t)snprintf(text + len, cap - len, "\nstruct Deep%d {\n    n: Deep%d,\n}\n", k, k - 1);
    }

    for (int k = 0; k < FIELDS; k++) {
        if (k % EACH == 0) {
            len += (size_t)snprintf(text + len, cap - len, "\nfn set%d(w: *Wide, i: int) {\n", k / EACH);
        }
        len += (size_t)snprintf(text + len, cap - len, "    w.c%d = i\n%s", k, k % EACH == EACH - 1 ? "}\n" : "");
    }
    len += (size_t)snprintf(text + len, cap - len, "\nfn set(w: *Wide, i: int) {\n");
    for (int k = 0; k < FIELDS / EACH; k++) {
        len += (size_t)snprintf(text + len, cap - len, "    set%d(w, i)\n", k);
    }

    len += (size_t)snprintf(
        text + len, cap - len,
        "}\n\nfn mw0(n: int, b: int) -> int {\n    w: Wide\n    p := &w\n    q := &w\n    sum := 0\n"
        "    for i in 0..n & 7 {\n        sum = (sum *%% 3 +%% p.c1) *%% 3 +%% p.c69\n"
    );
    for (int k = 0; k < FIELDS; k++) {
        len += (size_t)snprintf(text + len, cap - len, "        q.c%d = i +%% b\n", k);
    }
    len += (size_t)snprintf(
        text + len, cap - len,
        "    }\n    return sum\n}\n\n"
        "fn mw1(n: int, b: int) -> int {\n    w: Wide\n    p := &w\n    sum := 0\n"
        "    for i in 0..n & 7 {\n        sum = (sum *%% 3 +%% p.c1) *%% 3 +%% p.c69\n        set(&w, i +%% b)\n    }\n    return sum\n}\n\n"
        "fn mw2(n: int, b: int) -> int {\n    w: Nest\n    o: Nest\n    p := &w\n    q := &w\n    sum := 0\n"
        "    for i in 0..n & 7 {\n        sum = (sum *%% 3 +%% p.s1.x) *%% 3 +%% p.s69.y\n"
        "        o.s1.x = i +%% b\n        o.s69.y = i\n        q.* = o\n    }\n    return sum\n}\n\n"
        "fn mw3(n: int, b: int) -> int {\n    w: Deep69\n    o: Deep69\n    from := &o"
    );
    for (int k = 0; k < FIELDS; k++) {
        len += (size_t)snprintf(text + len, cap - len, ".n");
    }
    len += (size_t)snprintf(text + len, cap - len, "\n    p := &w");
    for (int k = 0; k < FIELDS; k++) {
        len += (size_t)snprintf(text + len, cap - len, ".n");
    }
    len += (size_t)snprintf(
        text + len, cap - len,
        "\n    q := &w\n    sum := 0\n    for i in 0..n & 7 {\n        sum = (sum *%% 3 +%% p.x) *%% 3 +%% p.y\n"
        "        from.* = .{ i +%% b, i }\n        q.* = o\n    }\n    return sum\n}\n"
    );
    assert(len < cap);

    static const char *const NAMES[] = { "mw0", "mw1", "mw2", "mw3" };
    Program p;
    REQUIRE(build(&p, text));
    catch_traps();
    int64_t got = 0;
    REQUIRE(call_i2((I2 *)fn(&p, "mw3"), 3, 4, &got) == 0);
    REQUIRE(got == (4 * 3 + 0) * 9 + 5 * 3 + 1);
    REQUIRE(agree_on_grid(&p, NAMES, sizeof NAMES / sizeof NAMES[0]));
    release_program(&p);
    return true;
}

TEST_CASE(many_loop_reads)
{
    enum {
        COLUMNS = 70,
    };
    char text[16384];
    size_t cap = sizeof text;
    size_t len = (size_t)snprintf(text, cap, "struct Row {\n");
    for (int k = 0; k < COLUMNS; k++) {
        len += (size_t)snprintf(text + len, cap - len, "    c%d: int,\n", k);
    }
    len += (size_t)snprintf(
        text + len, cap - len,
        "}\n\nstruct Table {\n    rows: @soa []Row,\n}\n\nstruct Holder {\n    table: *Table,\n}\n\n"
        "fn many(n: int, b: int) -> int {\n    rows: @soa [12]Row\n    for i in 0..12 {\n"
    );
    for (int k = 0; k < COLUMNS; k++) {
        len += (size_t)snprintf(text + len, cap - len, "        rows[i].c%d = i *%% b + %d\n", k, k);
    }
    len += (size_t)snprintf(text + len, cap - len, "    }\n    t := Table.{ .rows = rows[0..] }\n    h := Holder.{ .table = &t }\n    p := &h\n    sum := 0\n    for i in 0..n {\n        q := p.table\n");
    for (int k = 0; k < COLUMNS; k++) {
        len += (size_t)snprintf(text + len, cap - len, "        sum = sum +%% q.rows[i].c%d\n", k);
    }
    len += (size_t)snprintf(text + len, cap - len, "    }\n    return sum\n}\n");
    assert(len < cap);

    static const char *const NAMES[] = { "many" };
    Program p;
    REQUIRE(build(&p, text));
    catch_traps();
    int64_t got = 0;
    REQUIRE(call_i2((I2 *)fn(&p, "many"), 11, 3, &got) == 0);
    REQUIRE(got == 3 * COLUMNS * 55 + 11 * (COLUMNS * (COLUMNS - 1) / 2));
    REQUIRE(call_i2((I2 *)fn(&p, "many"), 13, 3, &got) == TRAP_BOUNDS);
    REQUIRE(agree_on_grid(&p, NAMES, 1));
    release_program(&p);
    return true;
}

static const char *const FUNCTION_VALUE_NAMES[] = {
    "fv1", "fv2", "fv3", "fv4", "fv5", "fv6", "fv7", "fv8",
    "fv9", "fv10", "fv11", "fv12", "fv13", "fv14", "fv15", "fv16",
    "fv17", "fv18", "fv19", "fv20", "fv21", "fv22",
};

static const CallCase FUNCTION_VALUE_CASES[] = {
    { "fv1", 3, 1, 10, 0 },
    { "fv1", 5, 4, 19, 0 },
    { "fv1", -3, 12, 6, 0 },
    { "fv1", 0, 3, 3, 0 },
    { "fv1", 1, 2, 4, 0 },
    { "fv1", 0, 0, 0, 0 },
    { "fv2", 3, 1, 12, 0 },
    { "fv2", 5, 4, 0, TRAP_BOUNDS },
    { "fv2", -3, 12, 0, TRAP_BOUNDS },
    { "fv2", 0, 3, 6, 0 },
    { "fv2", 1, 2, 6, 0 },
    { "fv2", 0, 0, 0, 0 },
    { "fv3", 3, 1, 79909, 0 },
    { "fv3", 5, 4, 271215, 0 },
    { "fv3", -3, 12, -87697, 0 },
    { "fv3", 0, 3, 61400, 0 },
    { "fv3", 1, 2, 60601, 0 },
    { "fv3", 0, 0, 1100, 0 },
    { "fv4", 3, 1, -14, 0 },
    { "fv4", 5, 4, 167, 0 },
    { "fv4", -3, 12, 1419, 0 },
    { "fv4", 0, 3, -35, 0 },
    { "fv4", 1, 2, 37, 0 },
    { "fv4", 0, 0, 0, TRAP_NIL },
    { "fv5", 3, 1, -19937, 0 },
    { "fv5", 5, 4, 5697, 0 },
    { "fv5", -3, 12, 279, 0 },
    { "fv5", 0, 3, -18014, 0 },
    { "fv5", 1, 2, 1185, 0 },
    { "fv5", 0, 0, 1005, 0 },
    { "fv6", 3, 1, -69911, 0 },
    { "fv6", 5, 4, 80855, 0 },
    { "fv6", -3, 12, -69911, 0 },
    { "fv6", 0, 3, -69911, 0 },
    { "fv6", 1, 2, -69911, 0 },
    { "fv6", 0, 0, -69911, 0 },
    { "fv7", 3, 1, 1003367, 0 },
    { "fv7", 5, 4, 12026, 0 },
    { "fv7", -3, 12, 27162, 0 },
    { "fv7", 0, 3, 8862, 0 },
    { "fv7", 1, 2, 1001065, 0 },
    { "fv7", 0, 0, 999909, 0 },
    { "fv8", 3, 1, -299, 0 },
    { "fv8", 5, 4, -296, 0 },
    { "fv8", -3, 12, 4412, 0 },
    { "fv8", 0, 3, 4403, 0 },
    { "fv8", 1, 2, -298, 0 },
    { "fv8", 0, 0, -780, 0 },
    { "fv9", 3, 1, 97, 0 },
    { "fv9", 5, 4, -103, 0 },
    { "fv9", -3, 12, -292, 0 },
    { "fv9", 0, 3, 0, 0 },
    { "fv9", 1, 2, -103, 0 },
    { "fv9", 0, 0, 0, 0 },
    { "fv10", 3, 1, 4294967240, 0 },
    { "fv10", 5, 4, 4294967339, 0 },
    { "fv10", -3, 12, 308, 0 },
    { "fv10", 0, 3, 215, 0 },
    { "fv10", 1, 2, 194, 0 },
    { "fv10", 0, 0, 200, 0 },
    { "fv11", 3, 1, 1712, 0 },
    { "fv11", 5, 4, 1942, 0 },
    { "fv11", -3, 12, 2071, 0 },
    { "fv11", 0, 3, 1671, 0 },
    { "fv11", 1, 2, 1664, 0 },
    { "fv11", 0, 0, 1485, 0 },
    { "fv12", 3, 1, 5999, 0 },
    { "fv12", 5, 4, 14996, 0 },
    { "fv12", -3, 12, 25988, 0 },
    { "fv12", 0, 3, 7997, 0 },
    { "fv12", 1, 2, 8998, 0 },
    { "fv12", 0, 0, 2000, 0 },
    { "fv13", 3, 1, 100010, 0 },
    { "fv13", 5, 4, 100110, 0 },
    { "fv13", -3, 12, 100110, 0 },
    { "fv13", 0, 3, 10010, 0 },
    { "fv13", 1, 2, 100010, 0 },
    { "fv13", 0, 0, 10111, 0 },
    { "fv14", 3, 1, 696, 0 },
    { "fv14", 5, 4, 1835, 0 },
    { "fv14", -3, 12, 2627, 0 },
    { "fv14", 0, 3, 258, 0 },
    { "fv14", 1, 2, 280, 0 },
    { "fv14", 0, 0, 0, 0 },
    { "fv15", 3, 1, -22828, 0 },
    { "fv15", 5, 4, -13135, 0 },
    { "fv15", -3, 12, 9343, 0 },
    { "fv15", 0, 3, -17246, 0 },
    { "fv15", 1, 2, -20187, 0 },
    { "fv15", 0, 0, -26129, 0 },
    { "fv16", 3, 1, 121563, 0 },
    { "fv16", 5, 4, 148811862, 0 },
    { "fv16", -3, 12, -80301186, 0 },
    { "fv16", 0, 3, 658056, 0 },
    { "fv16", 1, 2, 1124804, 0 },
    { "fv16", 0, 0, 33, 0 },
    { "fv17", 3, 1, 1910, 0 },
    { "fv17", 5, 4, 4856, 0 },
    { "fv17", -3, 12, 7176, 0 },
    { "fv17", 0, 3, 2112, 0 },
    { "fv17", 1, 2, 1812, 0 },
    { "fv17", 0, 0, 0, 0 },
    { "fv18", 3, 1, 912, 0 },
    { "fv18", 5, 4, 1012, 0 },
    { "fv18", -3, 12, -456, 0 },
    { "fv18", 0, 3, 1106, 0 },
    { "fv18", 1, 2, -94, 0 },
    { "fv18", 0, 0, 0, 0 },
    { "fv19", 3, 1, -49038, 0 },
    { "fv19", 5, 4, -137642, 0 },
    { "fv19", -3, 12, -113386, 0 },
    { "fv19", 0, 3, -149824, 0 },
    { "fv19", 1, 2, -80706, 0 },
    { "fv19", 0, 0, 1430, 0 },
    { "fv20", 3, 1, 486, 0 },
    { "fv20", 5, 4, 82, 0 },
    { "fv20", -3, 12, 106, 0 },
    { "fv20", 0, 3, 55, 0 },
    { "fv20", 1, 2, 327, 0 },
    { "fv20", 0, 0, 91, 0 },
    { "fv21", 3, 1, 302, 0 },
    { "fv21", 5, 4, 1058, 0 },
    { "fv21", -3, 12, -1224, 0 },
    { "fv21", 0, 3, 716, 0 },
    { "fv21", 1, 2, 396, 0 },
    { "fv21", 0, 0, 0, 0 },
    { "fv22", 3, 1, 11207, 0 },
    { "fv22", 5, 4, 161511, 0 },
    { "fv22", -3, 12, 1442327, 0 },
    { "fv22", 0, 3, 91401, 0 },
    { "fv22", 1, 2, 41303, 0 },
    { "fv22", 0, 0, 1101, 0 },
};

static const char FUNCTION_VALUES_EARLY[] =
    "\n"
    "fn fv_all() -> [5760]int {\n"
    "    out: [5760]int\n"
    "    n := 0\n"
    "    for a in -3..15 {\n"
    "        x := if a == 14 then -9223372036854775807 - 1 else a\n"
    "        for b in -3..13 {\n"
    "            for v in int.[ fv1(x, b), fv2(b & 3, x), fv3(x, b), fv4(x, b | 1), fv5(x, b), fv6(x, b), fv7(x, b), fv8(x, b), fv9(x, b), fv11(x, b), fv12(x, b), fv13(x, b), fv14(x, b), fv16(x, b), fv17(x, b), fv18(x, b), fv19(x, b), fv20(x, b), fv21(x, b), fv22(x, b) ] {\n"
    "                out[n] = v\n"
    "                n += 1\n"
    "            }\n"
    "        }\n"
    "    }\n"
    "    return out\n"
    "}\n"
    "\n"
    "const FV_ALL := fv_all()\n"
    "\n"
    "fn fv_differ(a: int, b: int) -> int {\n"
    "    now := fv_all()\n"
    "    n := 0\n"
    "    for v, i in FV_ALL {\n"
    "        n += int(v != now[i])\n"
    "    }\n"
    "    return n\n"
    "}\n";

TEST_CASE(function_values)
{
    Program p;
    REQUIRE(build(&p, FUNCTION_VALUES));
    catch_traps();
    for (size_t i = 0; i < sizeof FUNCTION_VALUE_CASES / sizeof FUNCTION_VALUE_CASES[0]; i++) {
        const CallCase t = FUNCTION_VALUE_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, FUNCTION_VALUE_NAMES, sizeof FUNCTION_VALUE_NAMES / sizeof FUNCTION_VALUE_NAMES[0]));
    release_program(&p);

    size_t len = strlen(FUNCTION_VALUES);
    char *text = malloc(len + sizeof FUNCTION_VALUES_EARLY);
    memcpy(text, FUNCTION_VALUES, len);
    memcpy(text + len, FUNCTION_VALUES_EARLY, sizeof FUNCTION_VALUES_EARLY);
    REQUIRE(build(&p, text));
    REQUIRE(((I2 *)fn(&p, "fv_differ"))(CONTEXT, 0, 0) == 0);
    release_program(&p);
    free(text);
    return true;
}

static const char *const FUNCTION_LITERAL_NAMES[] = {
    "fl1", "fl2", "fl3", "fl4", "fl5", "fl6", "fl7",
};

static const CallCase FUNCTION_LITERAL_CASES[] = {
    { "fl1", 3, -1, 43, 0 },
    { "fl1", 5, 4, 190, 0 },
    { "fl1", 4, 11, 452, 0 },
    { "fl2", 3, -1, 1074490, 0 },
    { "fl2", 5, 4, 1195644, 0 },
    { "fl2", 4, 11, 1381086, 0 },
    { "fl3", 3, -1, 3783, 0 },
    { "fl3", 5, 4, 3882, 0 },
    { "fl3", 4, 11, 2002, 0 },
    { "fl4", 3, -1, 6227, 0 },
    { "fl4", 5, 4, 53598, 0 },
    { "fl4", 4, 11, 367650, 0 },
    { "fl5", 3, -1, 10026, 0 },
    { "fl5", 5, 4, 10051, 0 },
    { "fl5", 4, 11, 10048, 0 },
    { "fl6", 3, -1, -7701, 0 },
    { "fl6", 5, 4, 604, 0 },
    { "fl6", 4, 11, 511, 0 },
    { "fl7", 3, -1, 397, 0 },
    { "fl7", 5, 4, 512, 0 },
    { "fl7", 4, 11, 1112, 0 },
};

TEST_CASE(function_literals)
{
    Program p;
    REQUIRE(build(&p, FUNCTION_LITERALS));
    catch_traps();
    for (size_t i = 0; i < sizeof FUNCTION_LITERAL_CASES / sizeof FUNCTION_LITERAL_CASES[0]; i++) {
        const CallCase t = FUNCTION_LITERAL_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, FUNCTION_LITERAL_NAMES, sizeof FUNCTION_LITERAL_NAMES / sizeof FUNCTION_LITERAL_NAMES[0]));
    release_program(&p);
    return true;
}

static const char *const CAPTURED_LOCAL_NAMES[] = {
    "cl1", "cl2", "cl3", "cl4", "cl5", "cl6", "cl7", "cl8", "cl9",
};

static const CallCase CAPTURED_LOCAL_CASES[] = {
    { "cl1", 5, 3, 1210879228, 0 },
    { "cl1", 3, 4, 1363096801, 0 },
    { "cl1", -2, 1, 4651885149, 0 },
    { "cl2", 5, 3, 4295287947, 0 },
    { "cl2", 3, 4, 2659639721, 0 },
    { "cl2", -2, 1, -1436873163, 0 },
    { "cl3", 5, 3, 1758, 0 },
    { "cl3", 3, 4, 499, 0 },
    { "cl3", -2, 1, -123, 0 },
    { "cl4", 5, 3, 833, 0 },
    { "cl4", 3, 4, 353, 0 },
    { "cl4", -2, 1, 340, 0 },
    { "cl5", 5, 3, 3041, 0 },
    { "cl5", 3, 4, 3036, 0 },
    { "cl5", -2, 1, 3018, 0 },
    { "cl6", 5, 3, 6181, 0 },
    { "cl6", 3, 4, 5646, 0 },
    { "cl6", -2, 1, -475, 0 },
    { "cl7", 5, 3, 1188, 0 },
    { "cl7", 3, 4, 391, 0 },
    { "cl7", -2, 1, 3292, 0 },
    { "cl8", 5, 3, 1260, 0 },
    { "cl8", 3, 4, 766, 0 },
    { "cl8", -2, 1, -184, 0 },
    { "cl9", 5, 3, 1570, 0 },
    { "cl9", 3, 4, 1404, 0 },
    { "cl9", -2, 1, -1, 0 },
};

TEST_CASE(captured_locals)
{
    Program p;
    REQUIRE(build(&p, CAPTURED_LOCALS));
    catch_traps();
    for (size_t i = 0; i < sizeof CAPTURED_LOCAL_CASES / sizeof CAPTURED_LOCAL_CASES[0]; i++) {
        const CallCase t = CAPTURED_LOCAL_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, CAPTURED_LOCAL_NAMES, sizeof CAPTURED_LOCAL_NAMES / sizeof CAPTURED_LOCAL_NAMES[0]));
    release_program(&p);
    return true;
}

static const char *const ELEMENT_LOOP_NAMES[] = {
    "el1", "el2", "el3", "el4", "el5", "el6", "el7", "el8", "el9",
};

static const CallCase ELEMENT_LOOP_CASES[] = {
    { "el1", 5, 3, 8646, 0 },
    { "el1", 3, 4, 7375, 0 },
    { "el1", -2, 1, -131, 0 },
    { "el1", 0, 0, 1140, 0 },
    { "el2", 5, 3, 34154144434831, 0 },
    { "el2", 3, 4, 470996121996, 0 },
    { "el2", -2, 1, -660317670995, 0 },
    { "el2", 0, 0, 131696173711, 0 },
    { "el3", 5, 3, 205921332868344, 0 },
    { "el3", 3, 4, 203614056296395, 0 },
    { "el3", -2, 1, 41335604069209, 0 },
    { "el3", 0, 0, 43642880641158, 0 },
    { "el4", 5, 3, 866, 0 },
    { "el4", 3, 4, 883, 0 },
    { "el4", -2, 1, 18, 0 },
    { "el4", 0, 0, 1, 0 },
    { "el5", 5, 3, 1407930333273675182, 0 },
    { "el5", 3, 4, -884614496032096210, 0 },
    { "el5", -2, 1, 1022669961599383941, 0 },
    { "el5", 0, 0, 3315214790905155333, 0 },
    { "el6", 5, 3, -159808154475, 0 },
    { "el6", 3, 4, -171382936176, 0 },
    { "el6", -2, 1, -200319905700, 0 },
    { "el6", 0, 0, -188745124000, 0 },
    { "el7", 5, 3, 45671, 0 },
    { "el7", 3, 4, 41825, 0 },
    { "el7", -2, 1, 9945, 0 },
    { "el7", 0, 0, 13900, 0 },
    { "el8", 5, 3, 1116, 0 },
    { "el8", 3, 4, 989, 0 },
    { "el8", -2, 1, 204, 0 },
    { "el8", 0, 0, 331, 0 },
    { "el9", 5, 3, 1159291461497, 0 },
    { "el9", 3, 4, 834416817466, 0 },
    { "el9", -2, 1, -12773248049, 0 },
    { "el9", 0, 0, 312101395982, 0 },
};

TEST_CASE(element_loops)
{
    Program p;
    REQUIRE(build(&p, ELEMENT_LOOPS));
    catch_traps();
    for (size_t i = 0; i < sizeof ELEMENT_LOOP_CASES / sizeof ELEMENT_LOOP_CASES[0]; i++) {
        const CallCase t = ELEMENT_LOOP_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, ELEMENT_LOOP_NAMES, sizeof ELEMENT_LOOP_NAMES / sizeof ELEMENT_LOOP_NAMES[0]));
    release_program(&p);
    return true;
}

static const char *const MOVED_ARGUMENT_NAMES[] = {
    "mv1", "mv2", "mv3", "mv4",
};

static const CallCase MOVED_ARGUMENT_CASES[] = {
    { "mv1", 5, 3, 50497800, 0 },
    { "mv1", 3, 4, 48861207, 0 },
    { "mv1", -2, 1, 36701274, 0 },
    { "mv2", 5, 3, 1511162, 0 },
    { "mv2", 3, 4, 979047, 0 },
    { "mv2", -2, 1, -471520, 0 },
    { "mv3", 5, 3, 411555, 0 },
    { "mv3", 3, 4, 205141, 0 },
    { "mv3", -2, 1, -16243, 0 },
    { "mv4", 5, 3, 90579702, 0 },
    { "mv4", 3, 4, 117410801, 0 },
    { "mv4", -2, 1, 26832968, 0 },
};

TEST_CASE(moved_arguments)
{
    Program p;
    REQUIRE(build(&p, MOVED_ARGUMENTS));
    catch_traps();
    for (size_t i = 0; i < sizeof MOVED_ARGUMENT_CASES / sizeof MOVED_ARGUMENT_CASES[0]; i++) {
        const CallCase t = MOVED_ARGUMENT_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, MOVED_ARGUMENT_NAMES, sizeof MOVED_ARGUMENT_NAMES / sizeof MOVED_ARGUMENT_NAMES[0]));
    release_program(&p);
    return true;
}

static const char *const SORTED_ITEM_NAMES[] = {
    "si1", "si2", "si3", "si4", "si5", "si6", "si7", "si8", "si10", "si11",
};

static const CallCase SORTED_ITEM_CASES[] = {
    { "si1", 5, 3, 3065116372747512956, 0 },
    { "si2", 5, 3, 5279171602733094, 0 },
    { "si3", 5, 3, 23088183559, 0 },
    { "si4", 5, 3, -261029594432947860, 0 },
    { "si6", 5, 3, -7737911800589159950, 0 },
    { "si7", 5, 3, 5732898938717276653, 0 },
    { "si8", 5, 3, 694951333866241538, 0 },
    { "si9", 5, 3, 8, 0 },
    { "si10", 5, 3, -968888967253435670, 0 },
    { "si11", 5, 3, 9, 0 },
    { "si1", 43, 30, -6121426222995022570, 0 },
    { "si2", 43, 30, -2529746727744110280, 0 },
    { "si3", 43, 30, -6552641060961231161, 0 },
    { "si4", 43, 30, -6890552820519741752, 0 },
    { "si6", 43, 30, 2209736669915336243, 0 },
    { "si7", 43, 30, -4742368770037218527, 0 },
    { "si8", 43, 30, 6958539293761604006, 0 },
    { "si9", 43, 30, 8, 0 },
    { "si10", 43, 30, -3977065218864284160, 0 },
    { "si11", 43, 30, 90, 0 },
    { "si1", -2, 17, 8671341463226829646, 0 },
    { "si2", -2, 17, 8452228281703290790, 0 },
    { "si3", -2, 17, -9173314514282702533, 0 },
    { "si4", -2, 17, -8927677780250240738, 0 },
    { "si6", -2, 17, -342178459293336398, 0 },
    { "si7", -2, 17, 3533596648410658778, 0 },
    { "si8", -2, 17, -3521298348460875791, 0 },
    { "si9", -2, 17, 8, 0 },
    { "si10", -2, 17, 7547552571128166544, 0 },
    { "si11", -2, 17, 327929, 0 },
    { "si1", 0, 0, -4926194094393728608, 0 },
    { "si2", 0, 0, 0, 0 },
    { "si3", 0, 0, 1, 0 },
    { "si4", 0, 0, 4735615620584162668, 0 },
    { "si6", 0, 0, 1217449209716047787, 0 },
    { "si7", 0, 0, -3729356662755923652, 0 },
    { "si8", 0, 0, 0, 0 },
    { "si9", 0, 0, 8, 0 },
    { "si10", 0, 0, 6607053051170705664, 0 },
    { "si11", 0, 0, 0, 0 },
};

TEST_CASE(sorted_items)
{
    Program p;
    REQUIRE(build(&p, SORTED_ITEMS));
    catch_traps();
    for (size_t i = 0; i < sizeof SORTED_ITEM_CASES / sizeof SORTED_ITEM_CASES[0]; i++) {
        const CallCase t = SORTED_ITEM_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, SORTED_ITEM_NAMES, sizeof SORTED_ITEM_NAMES / sizeof SORTED_ITEM_NAMES[0]));
    release_program(&p);
    return true;
}

static const char *const FOLDED_ADDRESS_NAMES[] = {
    "fa0", "fa1", "fa2", "fa3", "fa4", "fa5", "fa6", "fa7", "fa8", "fa9", "fa10", "fa11", "fa12",
};

static const CallCase FOLDED_ADDRESS_CASES[] = {
    { "fa0", 5, 3, 10613417058429791, 0 },
    { "fa1", 5, 3, 39144174794594400, 0 },
    { "fa2", 5, 3, -15512789887543, 0 },
    { "fa3", 5, 3, 9802413215177236, 0 },
    { "fa4", 5, 3, 38580946977124985, 0 },
    { "fa5", 5, 3, 722762, 0 },
    { "fa6", 5, 3, 15271911, 0 },
    { "fa7", 5, 3, -119202119577696, 0 },
    { "fa8", 5, 3, -123133854136958, 0 },
    { "fa9", 5, 3, 15523676366185831, 0 },
    { "fa10", 5, 3, 49414858424, 0 },
    { "fa11", 5, 3, 2250063448452, 0 },
    { "fa12", 5, 3, 246877509895, 0 },
    { "fa0", -2, 11, 67413234130364955, 0 },
    { "fa1", -2, 11, 54295859563613841, 0 },
    { "fa2", -2, 11, -1276116858581640, 0 },
    { "fa3", -2, 11, 2689478678235342111, 0 },
    { "fa4", -2, 11, -4549778002013448020, 0 },
    { "fa5", -2, 11, 256306910, 0 },
    { "fa6", -2, 11, 757576342, 0 },
    { "fa7", -2, 11, 13433256490824324, 0 },
    { "fa8", -2, 11, -121592156461899, 0 },
    { "fa9", -2, 11, 1957404871354005, 0 },
    { "fa10", -2, 11, 49414858928, 0 },
    { "fa11", -2, 11, 1709267750806, 0 },
    { "fa12", -2, 11, 1013274348179, 0 },
    { "fa0", 0, 0, -10101620336555943, 0 },
    { "fa1", 0, 0, 14924558732502198, 0 },
    { "fa2", 0, 0, 6110535251697975, 0 },
    { "fa3", 0, 0, 1792760633837994, 0 },
    { "fa4", 0, 0, 9034337588957871, 0 },
    { "fa5", 0, 0, 129469, 0 },
    { "fa6", 0, 0, 36, 0 },
    { "fa7", 0, 0, -118101290564537, 0 },
    { "fa8", 0, 0, -123232237299717, 0 },
    { "fa9", 0, 0, -115540541574523, 0 },
    { "fa10", 0, 0, 49414858120, 0 },
    { "fa11", 0, 0, 916635232397, 0 },
    { "fa12", 0, 0, 2000689208, 0 },
};

static bool
reaches_far(Program *p)
{
    static int64_t places[24];
    int64_t at = (int64_t)&places[16];
    int64_t near = 0, far = 0;
    REQUIRE(call_i2((I2 *)fn(p, "fa_near"), at - 0xFEFFE8, 42, &near) == 0);
    REQUIRE(near == 4275 && places[18] == 5 && places[19] == 42);
    REQUIRE(call_i2((I2 *)fn(p, "fa_far"), at - 0x1007FF0, 42, &far) == 0);
    REQUIRE(far == 721 && places[16] == 42 && places[18] == 3);
    return true;
}

TEST_CASE(folded_addresses)
{
    Program p;
    REQUIRE(build(&p, FOLDED_ADDRESSES));
    catch_traps();
    for (size_t i = 0; i < sizeof FOLDED_ADDRESS_CASES / sizeof FOLDED_ADDRESS_CASES[0]; i++) {
        const CallCase t = FOLDED_ADDRESS_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, FOLDED_ADDRESS_NAMES, sizeof FOLDED_ADDRESS_NAMES / sizeof FOLDED_ADDRESS_NAMES[0]));
    REQUIRE(computes_no_address(&p, "fa_direct"));
    REQUIRE(reaches_far(&p));
    release_program(&p);
    return true;
}

static const char *const OVERLAPPING_COPY_NAMES[] = {
    "ol0", "ol1", "ol2", "ol3", "ol4", "ol5", "ol6", "ol7", "ol8",
};

static const CallCase OVERLAPPING_COPY_CASES[] = {
    { "ol0", 5, 3, -7128174685709734080, 0 },
    { "ol1", 5, 3, -4619471727739217730, 0 },
    { "ol2", 5, 3, 459869, 0 },
    { "ol3", 5, 3, -9149266631714116088, 0 },
    { "ol4", 5, 3, 1457943194422814073, 0 },
    { "ol5", 5, 3, -6591408670697695607, 0 },
    { "ol6", 5, 3, 6762267340816016860, 0 },
    { "ol7", 5, 3, -9102597600174786684, 0 },
    { "ol8", 5, 3, 5609565161395711980, 0 },
    { "ol0", -2, 11, 3270862466192623904, 0 },
    { "ol1", -2, 11, 2846382458669056019, 0 },
    { "ol2", -2, 11, 461588, 0 },
    { "ol3", -2, 11, -1127977950913627383, 0 },
    { "ol4", -2, 11, -8873349360789218812, 0 },
    { "ol5", -2, 11, 6359738964240442257, 0 },
    { "ol6", -2, 11, -462941265592226230, 0 },
    { "ol7", -2, 11, 2541460223457425164, 0 },
    { "ol8", -2, 11, 5013840995143592275, 0 },
    { "ol0", 0, 0, 7413022902557392768, 0 },
    { "ol1", 0, 0, 2875358760214726465, 0 },
    { "ol2", 0, 0, 458752, 0 },
    { "ol3", 0, 0, 0, 0 },
    { "ol4", 0, 0, -1040994816600416971, 0 },
    { "ol5", 0, 0, -384283521660651187, 0 },
    { "ol6", 0, 0, -7782832174293574050, 0 },
    { "ol7", 0, 0, 8742595687342446448, 0 },
    { "ol8", 0, 0, 7399933507492801804, 0 },
    { "ol0", 11, 7, -1353103642369859840, 0 },
    { "ol1", 11, 7, 3664302273571172860, 0 },
    { "ol2", 11, 7, 461295, 0 },
    { "ol3", 11, 7, -628993219542820846, 0 },
    { "ol4", 11, 7, -802702228336853116, 0 },
    { "ol5", 11, 7, 7904609476211606375, 0 },
    { "ol6", 11, 7, 8666328570461804567, 0 },
    { "ol7", 11, 7, 8499587757755216066, 0 },
    { "ol8", 11, 7, 5173844207401847122, 0 },
};

#if defined(__aarch64__)
enum
{
    WORD_LDR_B_AT = 0x3C606800u,
    LDR_B_AT_REGS = 0x001F03FFu,
};

static bool
checks_for_overlap(Program *p, const char *name)
{
    return count_words(p, name, WORD_LDR_B_AT, LDR_B_AT_REGS) != 0;
}
#else
static u32
count_pairs(Program *p, const char *name, u8 first, u8 second)
{
    const u8 *start = fn(p, name);
    const u8 *end = p->n.code + p->n.code_size;
    for (u32 f = 0; f < p->c.ir.funcs.len; f++) {
        const u8 *entry = native_entry(&p->n, p->c.ir.funcs.ptr[f].decl);
        end = entry > start && entry < end ? entry : end;
    }

    u32 n = 0;
    for (const u8 *at = start; at + 1 < end; at++) {
        n += at[0] == first && at[1] == second;
    }
    return n;
}

static bool
checks_for_overlap(Program *p, const char *name)
{
    return count_pairs(p, name, 0xF3, 0xA4) != 0;
}
#endif

TEST_CASE(overlapping_copies)
{
    Program p;
    REQUIRE(build(&p, OVERLAPPING_COPIES));
    catch_traps();
    for (size_t i = 0; i < sizeof OVERLAPPING_COPY_CASES / sizeof OVERLAPPING_COPY_CASES[0]; i++) {
        const CallCase t = OVERLAPPING_COPY_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, OVERLAPPING_COPY_NAMES, sizeof OVERLAPPING_COPY_NAMES / sizeof OVERLAPPING_COPY_NAMES[0]));
    REQUIRE(checks_for_overlap(&p, "ol_grow"));
    REQUIRE(!checks_for_overlap(&p, "ol_kept"));
    REQUIRE(!checks_for_overlap(&p, "ol_between"));
    release_program(&p);
    return true;
}

static const char *const SPLIT_LOCALS_NAMES[] = {
    "sp0", "sp1", "sp2", "sp3", "sp4", "sp5", "sp6", "sp7", "sp8", "sp9", "sp10", "sp11", "sp12", "sp13", "sp14", "sp15", "sp16", "sp17", "sp18", "sp19", "sp20", "sp21", "sp22", "sp23", "sp24", "sp25", "sp26", "sp27", "sp28", "sp29", "sp30", "sp31", "sp32", "sp33", "sp34", "sp35",
};

static const CallCase SPLIT_LOCALS_CASES[] = {
    { "sp0", 5, 3, 7203, 0 },
    { "sp1", 5, 3, 46061159128, 0 },
    { "sp2", 5, 3, 2208, 0 },
    { "sp3", 5, 3, 3106899857, 0 },
    { "sp4", 5, 3, 6419763994, 0 },
    { "sp5", 5, 3, 134129870058, 0 },
    { "sp6", 5, 3, 7952, 0 },
    { "sp7", 5, 3, 11491, 0 },
    { "sp8", 5, 3, 2562, 0 },
    { "sp9", 5, 3, 2070, 0 },
    { "sp10", 5, 3, 24026, 0 },
    { "sp11", 5, 3, 41739535, 0 },
    { "sp12", 5, 3, 1539, 0 },
    { "sp13", 5, 3, 30807, 0 },
    { "sp14", 5, 3, 3874, 0 },
    { "sp15", 5, 3, 1898, 0 },
    { "sp16", 5, 3, -65920760458778, 0 },
    { "sp17", 5, 3, 5919394, 0 },
    { "sp18", 5, 3, 566230, 0 },
    { "sp19", 5, 3, 5153, 0 },
    { "sp20", 5, 3, 463, 0 },
    { "sp21", 5, 3, 423, 0 },
    { "sp22", 5, 3, 5014343, 0 },
    { "sp23", 5, 3, 28326, 0 },
    { "sp24", 5, 3, 13367, 0 },
    { "sp25", 5, 3, 13698, 0 },
    { "sp26", 5, 3, 45435, 0 },
    { "sp27", 5, 3, 66, 0 },
    { "sp28", 5, 3, 3885, 0 },
    { "sp29", 5, 3, 3071, 0 },
    { "sp30", 5, 3, 279459, 0 },
    { "sp31", 5, 3, 7789, 0 },
    { "sp32", 5, 3, 21536, 0 },
    { "sp33", 5, 3, 8576, 0 },
    { "sp34", 5, 3, 1986, 0 },
    { "sp35", 5, 3, 23269, 0 },
    { "sp0", 11, 7, 10479, 0 },
    { "sp1", 11, 7, 56362434485, 0 },
    { "sp2", 11, 7, 2896, 0 },
    { "sp3", 11, 7, 4059379555, 0 },
    { "sp4", 11, 7, 4925526, 0 },
    { "sp5", 11, 7, 134130499670, 0 },
    { "sp6", 11, 7, 12784, 0 },
    { "sp7", 11, 7, 14969, 0 },
    { "sp8", 11, 7, 10770, 0 },
    { "sp9", 11, 7, 79906, 0 },
    { "sp10", 11, 7, 101528, 0 },
    { "sp11", 11, 7, 34736703, 0 },
    { "sp12", 11, 7, 1775, 0 },
    { "sp13", 11, 7, 30221, 0 },
    { "sp14", 11, 7, 5446, 0 },
    { "sp15", 11, 7, 2138, 0 },
    { "sp16", 11, 7, -65921870422470, 0 },
    { "sp17", 11, 7, 11626456, 0 },
    { "sp18", 11, 7, 556090, 0 },
    { "sp19", 11, 7, 10537, 0 },
    { "sp20", 11, 7, 735, 0 },
    { "sp21", 11, 7, -199, 0 },
    { "sp22", 11, 7, 326646903, 0 },
    { "sp23", 11, 7, 54484, 0 },
    { "sp24", 11, 7, 12012, 0 },
    { "sp25", 11, 7, 14288, 0 },
    { "sp26", 11, 7, 42844, 0 },
    { "sp27", 11, 7, 191, 0 },
    { "sp28", 11, 7, 3871, 0 },
    { "sp29", 11, 7, 4041, 0 },
    { "sp30", 11, 7, 505945, 0 },
    { "sp31", 11, 7, 9219, 0 },
    { "sp32", 11, 7, 30533, 0 },
    { "sp33", 11, 7, 14976, 0 },
    { "sp34", 11, 7, 3854, 0 },
    { "sp35", 11, 7, 52159, 0 },
};

TEST_CASE(split_locals)
{
    Program p;
    REQUIRE(build(&p, SPLIT_LOCALS));
    catch_traps();
    for (size_t i = 0; i < sizeof SPLIT_LOCALS_CASES / sizeof SPLIT_LOCALS_CASES[0]; i++) {
        const CallCase t = SPLIT_LOCALS_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, SPLIT_LOCALS_NAMES, sizeof SPLIT_LOCALS_NAMES / sizeof SPLIT_LOCALS_NAMES[0]));
    release_program(&p);
    return true;
}

static const char *const LOOP_VECTORS_NAMES[] = {
    "vl0", "vl1", "vl2", "vl3", "vl4", "vl5", "vl6", "vl7", "vl8", "vl9",
};

static const CallCase LOOP_VECTORS_CASES[] = {
    { "vl0", 5, 3, -6673715873692230688, 0 },
    { "vl1", 5, 3, 1948299041878181044, 0 },
    { "vl2", 5, 3, -4743430203934211676, 0 },
    { "vl3", 5, 3, -6378597115692942667, 0 },
    { "vl4", 5, 3, 5620524775867831204, 0 },
    { "vl5", 5, 3, 5481393432887134815, 0 },
    { "vl6", 5, 3, 1720970109538940928, 0 },
    { "vl7", 5, 3, 6649743862093555680, 0 },
    { "vl8", 5, 3, 1422990796181567544, 0 },
    { "vl9", 5, 3, -6608709207657252864, 0 },
    { "vl0", 10, 6, -788239469400132680, 0 },
    { "vl1", 10, 6, 7604919318101081504, 0 },
    { "vl2", 10, 6, -9052365719267678960, 0 },
    { "vl3", 10, 6, -6058439520122343746, 0 },
    { "vl4", 10, 6, 6042447902784635106, 0 },
    { "vl5", 10, 6, -3671036505290439882, 0 },
    { "vl6", 10, 6, 583729102571463464, 0 },
    { "vl7", 10, 6, -1471788788461916796, 0 },
    { "vl8", 10, 6, -3386524851472157176, 0 },
    { "vl9", 10, 6, 1369596738713310008, 0 },
};

TEST_CASE(loop_vectors)
{
    Program p;
    REQUIRE(build(&p, LOOP_VECTORS));
    catch_traps();
    for (size_t i = 0; i < sizeof LOOP_VECTORS_CASES / sizeof LOOP_VECTORS_CASES[0]; i++) {
        const CallCase t = LOOP_VECTORS_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, LOOP_VECTORS_NAMES, sizeof LOOP_VECTORS_NAMES / sizeof LOOP_VECTORS_NAMES[0]));
    release_program(&p);
    return true;
}

static const char *const CONTEXT_CHANGES_NAMES[] = {
    "cx0", "cx1", "cx2", "cx3", "cx4", "cx5", "cx6", "cx7", "cx8", "cx9", "cx10", "cx11", "cx12", "cx13", "cx14", "cx15", "cx16", "cx17",
};

static const CallCase CONTEXT_CHANGES_CASES[] = {
    { "cx0", 3, 2, 1625518720771593254, 0 },
    { "cx1", 3, 2, 2862122037865005424, 0 },
    { "cx2", 3, 2, -8257969982686378487, 0 },
    { "cx3", 3, 2, 1452727437618552941, 0 },
    { "cx4", 3, 2, 3510251901233349036, 0 },
    { "cx5", 3, 2, 7627793409518631996, 0 },
    { "cx6", 3, 2, 803869573752443177, 0 },
    { "cx7", 3, 2, -6514195506847301531, 0 },
    { "cx8", 3, 2, 4881539188426685994, 0 },
    { "cx9", 3, 2, 2368091795761447157, 0 },
    { "cx10", 3, 2, 20242891254, 0 },
    { "cx11", 3, 2, 3012604124663048140, 0 },
    { "cx12", 3, 2, -7602777312699373858, 0 },
    { "cx13", 3, 2, -2011955833411978332, 0 },
    { "cx14", 3, 2, -4225562579741699805, 0 },
    { "cx15", 3, 2, -6009783677332476258, 0 },
    { "cx16", 3, 2, 125284128, 0 },
    { "cx17", 3, 2, 102, 0 },
    { "cx0", 6, 3, 2919027065450462567, 0 },
    { "cx1", 6, 3, 5368142365470282290, 0 },
    { "cx2", 6, 3, -3938396080866529676, 0 },
    { "cx3", 6, 3, 1898588759088244736, 0 },
    { "cx4", 6, 3, -3752607017393037235, 0 },
    { "cx5", 6, 3, -5884741197092291607, 0 },
    { "cx6", 6, 3, 833923715485934744, 0 },
    { "cx7", 6, 3, -2942466791678157535, 0 },
    { "cx8", 6, 3, 4883803545768609171, 0 },
    { "cx9", 6, 3, 2520783192894364645, 0 },
    { "cx10", 6, 3, 25891210497832357, 0 },
    { "cx11", 6, 3, -3957801419871196478, 0 },
    { "cx12", 6, 3, 3237256671511517361, 0 },
    { "cx13", 6, 3, -4348014341596898094, 0 },
    { "cx14", 6, 3, -6556934436539434279, 0 },
    { "cx15", 6, 3, 1219287923062732213, 0 },
    { "cx16", 6, 3, 167303344, 0 },
    { "cx17", 6, 3, 195, 0 },
    { "cx0", 5, 1, 5799561406283282643, 0 },
    { "cx1", 5, 1, -8120332811641501730, 0 },
    { "cx2", 5, 1, 6483229843466981486, 0 },
    { "cx3", 5, 1, -4522784668985133282, 0 },
    { "cx4", 5, 1, 8781941205121052513, 0 },
    { "cx5", 5, 1, 1619525272913521933, 0 },
    { "cx6", 5, 1, 823048929621976687, 0 },
    { "cx7", 5, 1, -7862776457337842436, 0 },
    { "cx8", 5, 1, 4883048864250501232, 0 },
    { "cx9", 5, 1, 2354982035884693442, 0 },
    { "cx10", 5, 1, 162248290049, 0 },
    { "cx11", 5, 1, 6134737678088822510, 0 },
    { "cx12", 5, 1, -2144081937627735797, 0 },
    { "cx13", 5, 1, 7482177844427378303, 0 },
    { "cx14", 5, 1, -7862776457337842435, 0 },
    { "cx15", 5, 1, -5948225020074885147, 0 },
    { "cx16", 5, 1, 97579497, 0 },
    { "cx17", 5, 1, 164, 0 },
    { "cx0", 8, 0, 3688416668349263126, 0 },
    { "cx1", 8, 0, 2192718448904511, 0 },
    { "cx2", 8, 0, 7737267846683945841, 0 },
    { "cx3", 8, 0, -4225562579741699807, 0 },
    { "cx4", 8, 0, 2520676318296112242, 0 },
    { "cx5", 8, 0, -4603554597592884540, 0 },
    { "cx6", 8, 0, 852074984691492554, 0 },
    { "cx7", 8, 0, 3991882578285659804, 0 },
    { "cx8", 8, 0, 4885311957269028825, 0 },
    { "cx9", 8, 0, 2369788603459172486, 0 },
    { "cx10", 8, 0, 0, 0 },
    { "cx11", 8, 0, 4503347844922040188, 0 },
    { "cx12", 8, 0, 6574359309300408120, 0 },
    { "cx13", 8, 0, -3995303700740752508, 0 },
    { "cx14", 8, 0, 1625518720771593254, 0 },
    { "cx15", 8, 0, 1441420229633414406, 0 },
    { "cx16", 8, 0, 72737783, 0 },
    { "cx17", 8, 0, 257, 0 },
};

TEST_CASE(context_changes)
{
    Program p;
    REQUIRE(build(&p, CONTEXT_CHANGES));
    catch_traps();
    for (size_t i = 0; i < sizeof CONTEXT_CHANGES_CASES / sizeof CONTEXT_CHANGES_CASES[0]; i++) {
        const CallCase t = CONTEXT_CHANGES_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, CONTEXT_CHANGES_NAMES, sizeof CONTEXT_CHANGES_NAMES / sizeof CONTEXT_CHANGES_NAMES[0]));
    release_program(&p);
    return true;
}

static const char *const CONSTANT_ADDRESSES_NAMES[] = {
    "ca0", "ca1", "ca2", "ca3", "ca4", "ca5", "ca6", "ca7", "ca8",
};

static const CallCase CONSTANT_ADDRESSES_CASES[] = {
    { "ca0", 3, 2, -2170538383144451077, 0 },
    { "ca1", 3, 2, 1015422078082216885, 0 },
    { "ca2", 3, 2, 998284014, 0 },
    { "ca3", 3, 2, 437776918, 0 },
    { "ca4", 3, 2, 2562625639624, 0 },
    { "ca5", 3, 2, 7611584010703124, 0 },
    { "ca6", 3, 2, 6500286418847417644, 0 },
    { "ca7", 3, 2, 1630142825570277, 0 },
    { "ca8", 3, 2, 7798591135, 0 },
    { "ca0", 6, 3, 6873998974166609619, 0 },
    { "ca1", 6, 3, -5415403726864599225, 0 },
    { "ca2", 6, 3, 998283958, 0 },
    { "ca3", 6, 3, 437776888, 0 },
    { "ca4", 6, 3, 2462684746476806, 0 },
    { "ca5", 6, 3, -5415403711938469660, 0 },
    { "ca6", 6, 3, 6500286429059743645, 0 },
    { "ca7", 6, 3, -5415175775350188614, 0 },
    { "ca8", 6, 3, 6023583765, 0 },
    { "ca0", 5, 1, -2170538383144451175, 0 },
    { "ca1", 5, 1, 32755550905870272, 0 },
    { "ca2", 5, 1, 998283930, 0 },
    { "ca3", 5, 1, 437776917, 0 },
    { "ca4", 5, 1, 79441379432680, 0 },
    { "ca5", 5, 1, -5415403711938256907, 0 },
    { "ca6", 5, 1, -2170538383096477055, 0 },
    { "ca7", 5, 1, 18864890222, 0 },
    { "ca8", 5, 1, 6023583762, 0 },
    { "ca0", 8, 0, 6873998974166609717, 0 },
    { "ca1", 8, 0, -1856818869473992707, 0 },
    { "ca2", 8, 0, 998284020, 0 },
    { "ca3", 8, 0, 437776885, 0 },
    { "ca4", 8, 0, 79441431855850, 0 },
    { "ca5", 8, 0, 7100311103598153, 0 },
    { "ca6", 8, 0, 6500286429059744482, 0 },
    { "ca7", 8, 0, 1629812972301223, 0 },
    { "ca8", 8, 0, 6023583781, 0 },
};

TEST_CASE(constant_addresses)
{
    Program p;
    REQUIRE(build(&p, CONSTANT_ADDRESSES));
    catch_traps();
    for (size_t i = 0; i < sizeof CONSTANT_ADDRESSES_CASES / sizeof CONSTANT_ADDRESSES_CASES[0]; i++) {
        const CallCase t = CONSTANT_ADDRESSES_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, CONSTANT_ADDRESSES_NAMES, sizeof CONSTANT_ADDRESSES_NAMES / sizeof CONSTANT_ADDRESSES_NAMES[0]));
    release_program(&p);
    return true;
}

static const char *const OWN_ALLOCATORS_NAMES[] = {
    "al0", "al1", "al2", "al3", "al4", "al5", "al6", "al7", "al8", "al9", "al10", "al11", "al12", "al13",
};

static const CallCase OWN_ALLOCATORS_CASES[] = {
    { "al0", 3, 2, 3703260, 0 },
    { "al1", 3, 2, 678785, 0 },
    { "al2", 3, 2, 9763804627, 0 },
    { "al3", 3, 2, 94, 0 },
    { "al4", 3, 2, 15214368668, 0 },
    { "al5", 3, 2, 379458819888, 0 },
    { "al6", 3, 2, 20109168843780, 0 },
    { "al7", 3, 2, 16808293260985782, 0 },
    { "al8", 3, 2, 2401116, 0 },
    { "al9", 3, 2, 3735737677, 0 },
    { "al10", 3, 2, 3346676308802409762, 0 },
    { "al11", 3, 2, 176298626, 0 },
    { "al12", 3, 2, 2866821, 0 },
    { "al13", 3, 2, 3610162762, 0 },
    { "al0", 2, 3, 683472316, 0 },
    { "al1", 2, 3, 3176240, 0 },
    { "al2", 2, 3, 7988528247, 0 },
    { "al3", 2, 3, 63, 0 },
    { "al4", 2, 3, 471674093542, 0 },
    { "al5", 2, 3, 12241667435, 0 },
    { "al6", 2, 3, 20106762988929, 0 },
    { "al7", 2, 3, 435577792674632662, 0 },
    { "al8", 2, 3, 14750992, 0 },
    { "al9", 2, 3, 181999109, 0 },
    { "al10", 2, 3, -3007015863188841783, 0 },
    { "al11", 2, 3, 72957492, 0 },
    { "al12", 2, 3, 61693, 0 },
    { "al13", 2, 3, 88777188, 0 },
    { "al0", 4, 1, 136751850, 0 },
    { "al1", 4, 1, 127012, 0 },
    { "al2", 4, 1, 897136267, 0 },
    { "al3", 4, 1, 125, 0 },
    { "al4", 4, 1, 490756042, 0 },
    { "al5", 4, 1, 0, 0 },
    { "al6", 4, 1, 20111799799427, 0 },
    { "al7", 4, 1, 12621, 0 },
    { "al8", 4, 1, 1762178, 0 },
    { "al9", 4, 1, 58882900431, 0 },
    { "al10", 4, 1, 271920061568675978, 0 },
    { "al11", 4, 1, 3379899757, 0 },
    { "al12", 4, 1, 118394366, 0 },
    { "al13", 4, 1, 138510722273, 0 },
    { "al1", 14, 0, 0, TRAP_MEMORY },
    { "al1", -1, 0, 0, TRAP_NEGATIVE },
    { "al2", 1, -1, 0, TRAP_NEGATIVE },
    { "al3", 1, 2, 0, TRAP_ALLOCATOR },
};

TEST_CASE(own_allocators)
{
    Program p;
    REQUIRE(build(&p, OWN_ALLOCATORS));
    catch_traps();
    for (size_t i = 0; i < sizeof OWN_ALLOCATORS_CASES / sizeof OWN_ALLOCATORS_CASES[0]; i++) {
        const CallCase t = OWN_ALLOCATORS_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, OWN_ALLOCATORS_NAMES, sizeof OWN_ALLOCATORS_NAMES / sizeof OWN_ALLOCATORS_NAMES[0]));
    release_program(&p);
    return true;
}

static const char *const ARENAS_NAMES[] = {
    "ar0", "ar1", "ar2", "ar3", "ar4", "ar5", "ar6", "ar7", "ar8", "ar9", "ar10", "ar11", "ar12", "ar13", "ar14",
};

static const CallCase ARENAS_CASES[] = {
    { "ar0", 0, 0, 1, 0 },
    { "ar1", 0, 0, 0, 0 },
    { "ar2", 0, 0, 809441, 0 },
    { "ar3", 0, 0, 76226, 0 },
    { "ar4", 0, 0, 33, 0 },
    { "ar5", 0, 0, -1756490, 0 },
    { "ar6", 0, 0, 57118, 0 },
    { "ar7", 0, 0, 7, 0 },
    { "ar8", 0, 0, 1001, 0 },
    { "ar9", 0, 0, 64001, 0 },
    { "ar10", 0, 0, 16110489, 0 },
    { "ar11", 0, 0, 194222, 0 },
    { "ar12", 0, 0, 202, 0 },
    { "ar13", 0, 0, 50246929525107565, 0 },
    { "ar14", 0, 0, 19710784267495, 0 },
    { "ar0", 5, 3, 7955376, 0 },
    { "ar1", 5, 3, -1925491044515212598, 0 },
    { "ar2", 5, 3, 31288845368616, 0 },
    { "ar3", 5, 3, 76319, 0 },
    { "ar4", 5, 3, -1836299795146621677, 0 },
    { "ar5", 5, 3, 7779610, 0 },
    { "ar6", 5, 3, 57128, 0 },
    { "ar7", 5, 3, -2106462294375235054, 0 },
    { "ar8", 5, 3, 17182, 0 },
    { "ar9", 5, 3, 128128, 0 },
    { "ar10", 5, 3, 7536993, 0 },
    { "ar11", 5, 3, -3831861785737534985, 0 },
    { "ar12", 5, 3, 341599, 0 },
    { "ar13", 5, 3, 50246980938248515, 0 },
    { "ar14", 5, 3, 74675534860005, 0 },
    { "ar0", -3, -3, 6742319662323715456, 0 },
    { "ar1", -3, -3, -3354176669500831618, 0 },
    { "ar2", -3, -3, 71386980562817, 0 },
    { "ar3", -3, -3, 84069, 0 },
    { "ar4", -3, -3, -8321363351931021946, 0 },
    { "ar5", -3, -3, 26847842, 0 },
    { "ar6", -3, -3, 57128, 0 },
    { "ar7", -3, -3, 2808178937938361544, 0 },
    { "ar8", -3, -3, 4001, 0 },
    { "ar9", -3, -3, 256256, 0 },
    { "ar10", -3, -3, 7998273, 0 },
    { "ar11", -3, -3, -4701346948966779659, 0 },
    { "ar12", -3, -3, 897737015811589290, 0 },
    { "ar13", -3, -3, 50246898677222995, 0 },
    { "ar14", -3, -3, -14524179721025, 0 },
    { "ar0", 13, 12, 47425993123490, 0 },
    { "ar1", 13, 12, 4431506757130469468, 0 },
    { "ar2", 13, 12, 71386980562817, 0 },
    { "ar3", 13, 12, 76598, 0 },
    { "ar4", 13, 12, 8509396967306183479, 0 },
    { "ar5", 13, 12, 26846850, 0 },
    { "ar6", 13, 12, 57128, 0 },
    { "ar7", 13, 12, -255052105990854143, 0 },
    { "ar8", 13, 12, 4001, 0 },
    { "ar9", 13, 12, 288224, 0 },
    { "ar10", 13, 12, 8305793, 0 },
    { "ar11", 13, 12, -2821221759625937214, 0 },
    { "ar12", 13, 12, 8855209846081976, 0 },
    { "ar13", 13, 12, -4640945464564144979, 0 },
    { "ar14", 13, 12, 167015533523505, 0 },
    { "ar0", 7, -1, 389817437, 0 },
    { "ar1", 7, -1, 4727584723660212350, 0 },
    { "ar2", 7, -1, 68602887621022049, 0 },
    { "ar3", 7, -1, 84131, 0 },
    { "ar4", 7, -1, -5680225019528916379, 0 },
    { "ar5", 7, -1, 12550140, 0 },
    { "ar6", 7, -1, 57132, 0 },
    { "ar7", 7, -1, -6396205258711281527, 0 },
    { "ar8", 7, -1, 23526, 0 },
    { "ar9", 7, -1, 160160, 0 },
    { "ar10", 7, -1, 7680513, 0 },
    { "ar11", 7, -1, -271848276920463391, 0 },
    { "ar12", 7, -1, -7366024108848791174, 0 },
    { "ar13", 7, -1, 50247001503504895, 0 },
    { "ar14", 7, -1, 91218276020505, 0 },
    { "ar0", 4, 8, 343233, 0 },
    { "ar1", 4, 8, 647228282130647964, 0 },
    { "ar2", 4, 8, 3716599893929, 0 },
    { "ar3", 4, 8, 76474, 0 },
    { "ar4", 4, 8, 380666088, 0 },
    { "ar5", 4, 8, 7776633, 0 },
    { "ar6", 4, 8, 57126, 0 },
    { "ar7", 4, 8, 2768438611777786519, 0 },
    { "ar8", 4, 8, 2001, 0 },
    { "ar9", 4, 8, 128096, 0 },
    { "ar10", 4, 8, 6864409, 0 },
    { "ar11", 4, 8, 8217225448371440324, 0 },
    { "ar12", 4, 8, 526892274, 0 },
    { "ar13", 4, 8, -4641038789748642729, 0 },
    { "ar14", 4, 8, 69544448362295, 0 },
    { "ar0", 12, 5, 2792744022847, 0 },
    { "ar1", 12, 5, -6058090697183251676, 0 },
    { "ar2", 12, 5, 1922859265936, 0 },
    { "ar3", 12, 5, 76381, 0 },
    { "ar4", 12, 5, 699825280148587417, 0 },
    { "ar5", 12, 5, 26847841, 0 },
    { "ar6", 12, 5, 57126, 0 },
    { "ar7", 12, 5, -7971667709837554198, 0 },
    { "ar8", 12, 5, 2001, 0 },
    { "ar9", 12, 5, 256224, 0 },
    { "ar10", 12, 5, 6556889, 0 },
    { "ar11", 12, 5, -7834211687175424329, 0 },
    { "ar12", 12, 5, 34876372992, 0 },
    { "ar13", 12, 5, -4640955901370622519, 0 },
    { "ar14", 12, 5, 149323310695515, 0 },
};

TEST_CASE(arenas)
{
    Program p;
    REQUIRE(build(&p, ARENAS));
    catch_traps();
    for (size_t i = 0; i < sizeof ARENAS_CASES / sizeof ARENAS_CASES[0]; i++) {
        const CallCase t = ARENAS_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, ARENAS_NAMES, sizeof ARENAS_NAMES / sizeof ARENAS_NAMES[0]));
    release_program(&p);
    return true;
}

static const char *const VARIABLE_ADDRESSES_NAMES[] = {
    "gv0", "gv1", "gv2", "gv3", "gv4", "gv5", "gv6", "gv7", "gv8", "gv9", "gv10",
};

static const CallCase VARIABLE_ADDRESSES_CASES[] = {
    { "gv0", 0, 0, 50710, 0 },
    { "gv1", 0, 0, 576480100, 0 },
    { "gv2", 0, 0, 23041, 0 },
    { "gv3", 0, 0, 16, 0 },
    { "gv4", 0, 0, 7050158, 0 },
    { "gv5", 0, 0, 136260, 0 },
    { "gv6", 0, 0, 11, 0 },
    { "gv7", 0, 0, 5536344, 0 },
    { "gv8", 0, 0, 61, 0 },
    { "gv9", 0, 0, 15392, 0 },
    { "gv10", 0, 0, 17509790, 0 },
    { "gv0", 3, 2, 70410, 0 },
    { "gv1", 3, 2, 11798514, 0 },
    { "gv2", 3, 2, 386580611072, 0 },
    { "gv3", 3, 2, 9725, 0 },
    { "gv4", 3, 2, 19058292, 0 },
    { "gv5", 3, 2, 13, 0 },
    { "gv6", 3, 2, 300229, 0 },
    { "gv7", 3, 2, 5536375, 0 },
    { "gv8", 3, 2, 181, 0 },
    { "gv9", 3, 2, 24008, 0 },
    { "gv10", 3, 2, 21883763, 0 },
    { "gv0", 6, -3, 20110, 0 },
    { "gv1", 6, -3, 82303879, 0 },
    { "gv2", 6, -3, 6556396632521310208, 0 },
    { "gv3", 6, -3, 33413, 0 },
    { "gv4", 6, -3, 31038146, 0 },
    { "gv5", 6, -3, 200904, 0 },
    { "gv6", 6, -3, 599720, 0 },
    { "gv7", 6, -3, 5536606, 0 },
    { "gv8", 6, -3, 141, 0 },
    { "gv9", 6, -3, 32843, 0 },
    { "gv10", 6, -3, 10948628, 0 },
    { "gv0", -1, 5, 100810, 0 },
    { "gv1", -1, 5, 11848935, 0 },
    { "gv2", -1, 5, 360287970189639770, 0 },
    { "gv3", -1, 5, 273096, 0 },
    { "gv4", -1, 5, 3070340, 0 },
    { "gv5", -1, 5, 46, 0 },
    { "gv6", -1, 5, -99471, 0 },
    { "gv7", -1, 5, 5536364, 0 },
    { "gv8", -1, 5, 262, 0 },
    { "gv9", -1, 5, 10666, 0 },
    { "gv10", -1, 5, 28444817, 0 },
    { "gv0", 13, 12, 53010, 0 },
    { "gv1", 13, 12, 576508912, 0 },
    { "gv2", 13, 12, 25345942043492352, 0 },
    { "gv3", 13, 12, 238750, 0 },
    { "gv4", 13, 12, 59098872, 0 },
    { "gv5", 13, 12, 23, 0 },
    { "gv6", 13, 12, 1301211, 0 },
    { "gv7", 13, 12, 5536475, 0 },
    { "gv8", 13, 12, 22, 0 },
    { "gv9", 13, 12, 52910, 0 },
    { "gv10", 13, 12, 20133137, 0 },
    { "gv0", -3, -3, 50110, 0 },
    { "gv1", -3, -3, 82347097, 0 },
    { "gv2", -3, -3, 25610924345786368, 0 },
    { "gv3", -3, -3, 54755, 0 },
    { "gv4", -3, -3, -4962016, 0 },
    { "gv5", -3, -3, 38, 0 },
    { "gv6", -3, -3, -300280, 0 },
    { "gv7", -3, -3, 5536408, 0 },
    { "gv8", -3, -3, 101, 0 },
    { "gv9", -3, -3, 4884, 0 },
    { "gv10", -3, -3, 16853771, 0 },
};

TEST_CASE(variable_addresses)
{
    Program p;
    REQUIRE(build(&p, VARIABLE_ADDRESSES));
    catch_traps();
    for (size_t i = 0; i < sizeof VARIABLE_ADDRESSES_CASES / sizeof VARIABLE_ADDRESSES_CASES[0]; i++) {
        const CallCase t = VARIABLE_ADDRESSES_CASES[i];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, VARIABLE_ADDRESSES_NAMES, sizeof VARIABLE_ADDRESSES_NAMES / sizeof VARIABLE_ADDRESSES_NAMES[0]));
    release_program(&p);
    return true;
}

static const char *const STRING_VIEW_FUNCTIONS[] = {
    "sv_index", "sv_constant", "sv_literal", "sv_each", "sv_receiver", "sv_fill", "sv_copy", "sv_mismatch", "sv_equal", "sv_count", "sv_slice", "sv_bytes", "sv_loop", "sv_word", "sv_pass", "sv_cstring",
};

static const CallCase STRING_VIEW_CASES[] = {
    { "sv_index", 0, 5, 10417, 0 },
    { "sv_index", 11, -2, 10010, 0 },
    { "sv_index", 12, 0, 0, TRAP_BOUNDS },
    { "sv_index", -1, 0, 0, TRAP_BOUNDS },
    { "sv_constant", 0, 5, 10453, 0 },
    { "sv_constant", 4, 9, 11149, 0 },
    { "sv_constant", 12, 0, 0, TRAP_BOUNDS },
    { "sv_constant", -1, 0, 0, TRAP_BOUNDS },
    { "sv_literal", 0, 0, 1040490, 0 },
    { "sv_literal", 4, 7, 1110520, 0 },
    { "sv_literal", 11, -1, 1000517, 0 },
    { "sv_literal", 12, 0, 0, TRAP_BOUNDS },
    { "sv_literal", 13, 0, 0, TRAP_BOUNDS },
    { "sv_literal", -1, 0, 0, TRAP_BOUNDS },
    { "sv_each", 0, 0, 5654, 0 },
    { "sv_each", 3, 5, 5644, 0 },
    { "sv_each", -2, -9, 5641, 0 },
    { "sv_receiver", 0, 0, 116335, 0 },
    { "sv_receiver", 1, 6, 116263, 0 },
    { "sv_receiver", 2, -1, 116350, 0 },
    { "sv_fill", 1, 2, 199456, 0 },
    { "sv_fill", 0, 6, 999999, 0 },
    { "sv_fill", 6, 0, 123456, 0 },
    { "sv_fill", 4, 3, 0, TRAP_END },
    { "sv_copy", 0, 3, 456456, 0 },
    { "sv_copy", 2, 0, 121236, 0 },
    { "sv_copy", 0, 2, 345456, 0 },
    { "sv_copy", 4, 0, 0, TRAP_END },
    { "sv_mismatch", 2, 2, 453456, 0 },
    { "sv_mismatch", 3, 3, 456456, 0 },
    { "sv_mismatch", 2, 3, 0, TRAP_LENGTHS },
    { "sv_mismatch", 3, 2, 0, TRAP_LENGTHS },
    { "sv_equal", 0, 3, 0, 0 },
    { "sv_equal", 0, 0, 10, 0 },
    { "sv_equal", 3, 3, 11, 0 },
    { "sv_equal", 1, 2, 1, 0 },
    { "sv_count", 2, 3, 399, 0 },
    { "sv_count", 0, 8, 897, 0 },
    { "sv_count", 8, 0, 0, 0 },
    { "sv_count", 7, 2, 0, TRAP_END },
    { "sv_count", -1, 2, 0, TRAP_ORDER },
    { "sv_slice", 2, 3, 6399, 0 },
    { "sv_slice", 7, 1, 1204, 0 },
    { "sv_slice", 6, 3, 0, TRAP_END },
    { "sv_slice", 3, 4, 0, TRAP_BOUNDS },
    { "sv_bytes", 65, 0, 65148, 0 },
    { "sv_bytes", 200, 1, 72149, 0 },
    { "sv_loop", 0, 2, 109, 0 },
    { "sv_loop", 1, -1, 778, 0 },
    { "sv_loop", 13, 0, 6044614, 0 },
    { "sv_loop", 8, 1, 239250227378, 0 },
    { "sv_word", 0, 3, 51123, 0 },
    { "sv_word", 1, -4, 52117, 0 },
    { "sv_pass", 5, 1, 3104, 0 },
    { "sv_pass", 2, 0, 1097, 0 },
    { "sv_pass", 3, 7, 2105, 0 },
    { "sv_cstring", 1, 0, 120110227, 0 },
    { "sv_cstring", 6, 9, 116102116, 0 },
    { "sv_cstring", 3, -1, 110227, 0 },
};

TEST_CASE(string_views)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, STRING_VIEWS));
    REQUIRE(strcmp(global_string(&p, "sv_table", 32), "hello, world") == 0);
    REQUIRE(strcmp(global_string(&p, "sv_words", 24), "yz") == 0);

    int64_t n = 0;
    memcpy(&n, p.n.globals + p.c.decls.value[decl_named(&p, "sv_table")] + 40, sizeof n);
    REQUIRE(n == 12);

    for (size_t k = 0; k < sizeof STRING_VIEW_CASES / sizeof STRING_VIEW_CASES[0]; k++) {
        CallCase t = STRING_VIEW_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, STRING_VIEW_FUNCTIONS, sizeof STRING_VIEW_FUNCTIONS / sizeof STRING_VIEW_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const TUPLE_FUNCTIONS[] = {
    "tp_div", "tp_swap", "tp_mixed", "tp_globals", "tp_early", "tp_held", "tp_node", "tp_list", "tp_optional", "tp_span", "tp_late", "tp_elems",
};

static const CallCase TUPLE_CASES[] = {
    { "tp_div", 47, 5, 9002, 0 },
    { "tp_div", -13, 4, -3001, 0 },
    { "tp_div", 7, 0, 0, TRAP_DIVIDE },
    { "tp_div", INT64_MIN, -1, 0, TRAP_OVERFLOW },
    { "tp_swap", 3, 4, 70431, 0 },
    { "tp_swap", -2, 9, 70881, 0 },
    { "tp_mixed", 300, 7, 7088, 0 },
    { "tp_mixed", -1, -3, -2490, 0 },
    { "tp_globals", 1, 2, 102985, 0 },
    { "tp_globals", 6, -3, 597752, 0 },
    { "tp_early", 5, 8, 523, 0 },
    { "tp_early", -3, 0, -293, 0 },
    { "tp_held", 2, 31, 15035, 0 },
    { "tp_held", 0, -1, 15011, 0 },
    { "tp_held", 3, 0, 0, TRAP_BOUNDS },
    { "tp_held", -1, 0, 0, TRAP_BOUNDS },
    { "tp_node", 7, 9, 712, 0 },
    { "tp_node", -4, 2, -395, 0 },
    { "tp_list", 3, 9, 90309, 0 },
    { "tp_list", 12, -2, 121198, 0 },
    { "tp_optional", 6, 11, 1106, 0 },
    { "tp_optional", 2, 5, -2, 0 },
    { "tp_optional", INT64_MIN, 0, 0, TRAP_OVERFLOW },
    { "tp_span", 0, 2, 1432, 0 },
    { "tp_span", 1, -3, 13625, 0 },
    { "tp_late", 7, 3, 907035, 0 },
    { "tp_late", -5, -6, 894945, 0 },
    { "tp_late", 1, 40000, 0, TRAP_RANGE },
    { "tp_elems", 1, 2, 351210352112, 0 },
    { "tp_elems", 3, 3, 531210253113, 0 },
    { "tp_elems", -1, 4, 531240253084, 0 },
};

TEST_CASE(tuples)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, TUPLES));
    for (size_t k = 0; k < sizeof TUPLE_CASES / sizeof TUPLE_CASES[0]; k++) {
        CallCase t = TUPLE_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, TUPLE_FUNCTIONS, sizeof TUPLE_FUNCTIONS / sizeof TUPLE_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const NAMED_RESULT_FUNCTIONS[] = {
    "nr_div", "nr_find", "nr_kinds", "nr_addr", "nr_fibs", "nr_switch", "nr_nested", "nr_order",
};

static const CallCase NAMED_RESULT_CASES[] = {
    { "nr_div", 47, 5, 9002, 0 },
    { "nr_div", -13, 4, -3001, 0 },
    { "nr_div", 7, 0, 0, TRAP_DIVIDE },
    { "nr_div", INT64_MIN, -1, 0, TRAP_OVERFLOW },
    { "nr_find", 10, 9, 41, 0 },
    { "nr_find", 1, 3, 0, 0 },
    { "nr_find", -3, 5, 31, 0 },
    { "nr_find", 0, 1, 1, 0 },
    { "nr_find", 0, 16, 0, 0 },
    { "nr_kinds", 2, 3, 543906, 0 },
    { "nr_kinds", -1, -2, 240252, 0 },
    { "nr_kinds", 1, 4, 442908, 0 },
    { "nr_kinds", INT64_MAX, 0, 0, TRAP_OVERFLOW },
    { "nr_addr", 10, 3, 14, 0 },
    { "nr_addr", -4, 6, -20, 0 },
    { "nr_addr", INT64_MAX, -1, 0, TRAP_OVERFLOW },
    { "nr_fibs", 10, 1, 255, 0 },
    { "nr_fibs", 0, -5, -4, 0 },
    { "nr_fibs", 64, 2, 3, 0 },
    { "nr_fibs", 63, 0, 30282620817249, 0 },
    { "nr_switch", 4, 7, 7, 0 },
    { "nr_switch", 5, 7, 16, 0 },
    { "nr_switch", 6, 7, 14, 0 },
    { "nr_switch", -1, 7, 14, 0 },
    { "nr_switch", 1, INT64_MAX, 0, TRAP_OVERFLOW },
    { "nr_nested", 3, 9, 9031, 0 },
    { "nr_nested", 5, -1, 127050, 0 },
    { "nr_nested", -2, 200, 71981, 0 },
    { "nr_order", 7, 2, 28, 0 },
    { "nr_order", 2, 7, 27, 0 },
    { "nr_order", 4, 4, 44, 0 },
    { "nr_order", INT64_MAX, 0, 0, TRAP_OVERFLOW },
};

TEST_CASE(named_results)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, NAMED_RESULTS));
    for (size_t k = 0; k < sizeof NAMED_RESULT_CASES / sizeof NAMED_RESULT_CASES[0]; k++) {
        CallCase t = NAMED_RESULT_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, NAMED_RESULT_FUNCTIONS, sizeof NAMED_RESULT_FUNCTIONS / sizeof NAMED_RESULT_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const DEFER_FUNCTIONS[] = {
    "df_order", "df_loops", "df_label", "df_value", "df_results", "df_pinned", "df_globals", "df_nested",
    "df_slices", "df_opt", "df_arms", "df_calls", "df_vec", "df_assert", "df_unread", "df_placed",
};

static const CallCase DEFER_CASES[] = {
    { "df_order", 7, 2, 321009, 0 },
    { "df_order", 3, 1, 5421007, 0 },
    { "df_order", -4, 0, 5420992, 0 },
    { "df_order", INT64_MIN, 0, 0, TRAP_OVERFLOW },
    { "df_loops", 1, 7, 5803, 0 },
    { "df_loops", 0, 5, 1802, 0 },
    { "df_loops", 9, 6, 17906, 0 },
    { "df_label", 6, 1, 277081, 0 },
    { "df_label", 15, 3, 418569, 0 },
    { "df_label", 2, 0, 801497, 0 },
    { "df_value", 4, 5, 4104, 0 },
    { "df_value", 4, 1, 10105, 0 },
    { "df_value", INT64_MAX, 0, 0, TRAP_OVERFLOW },
    { "df_results", 9, 2, 1003, 0 },
    { "df_results", 2, 9, 209, 0 },
    { "df_results", INT64_MAX, 0, 0, TRAP_OVERFLOW },
    { "df_pinned", 3, 4, 304, 0 },
    { "df_globals", 6, 1, 651, 0 },
    { "df_nested", 0, 3, 51449, 0 },
    { "df_nested", 1, 2, 532449, 0 },
    { "df_nested", 2, 1, 549, 0 },
    { "df_nested", 3, 0, 59, 0 },
    { "df_slices", 1, 50, 507, 0 },
    { "df_slices", 5, 50, 27, 0 },
    { "df_slices", 2, -7, -64, 0 },
    { "df_opt", 4, 3, 10, 0 },
    { "df_opt", 4, 2, 3, 0 },
    { "df_arms", 0, 1, 125, 0 },
    { "df_arms", 1, 1, 135, 0 },
    { "df_arms", 1, 0, 1435, 0 },
    { "df_arms", 2, 0, 75, 0 },
    { "df_calls", 4, 5, 17, 0 },
    { "df_calls", INT64_MAX, 0, 0, TRAP_OVERFLOW },
    { "df_vec", 200, 100, 800, 0 },
    { "df_vec", -1, -1, 1530, 0 },
    { "df_assert", 2, 2, 4, 0 },
    { "df_assert", 1, 2, 0, TRAP_ASSERT },
    { "df_unread", 4, 1, 9044, 0 },
    { "df_unread", INT64_MAX, 0, 0, TRAP_OVERFLOW },
    { "df_placed", 1, 1, 1123456789, 0 },
    { "df_placed", 2, 0, 212345689, 0 },
};

TEST_CASE(defers)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, DEFERS));
    for (size_t k = 0; k < sizeof DEFER_CASES / sizeof DEFER_CASES[0]; k++) {
        CallCase t = DEFER_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, DEFER_FUNCTIONS, sizeof DEFER_FUNCTIONS / sizeof DEFER_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const VALUE_OPTIONAL_FUNCTIONS[] = {
    "vo_basic", "vo_assign", "vo_calls", "vo_floats", "vo_many", "vo_narrow", "vo_trap",
    "vo_bools", "vo_enum", "vo_loop", "vo_defer", "vo_nested", "vo_through", "vo_wide",
    "vo_ufloat", "vo_fl32", "vo_pressure", "vo_loop2", "vo_equal", "vo_params", "vo_mixed",
};

static const CallCase VALUE_OPTIONAL_CASES[] = {
    { "vo_basic", 5, 2, 505, 0 },
    { "vo_basic", -1, 7, 6, 0 },
    { "vo_assign", 2, 1030, 8, 0 },
    { "vo_assign", 9, 4, 16, 0 },
    { "vo_assign", 1, -1, 1024, 0 },
    { "vo_calls", 4, 5, 90, 0 },
    { "vo_calls", 4, 1, 40, 0 },
    { "vo_calls", 0, 7, 70, 0 },
    { "vo_calls", 0, 0, -1, 0 },
    { "vo_floats", 3, 8, 6008, 0 },
    { "vo_floats", -2, 1, -4002, 0 },
    { "vo_many", 2, 3, -63320302, 0 },
    { "vo_many", 5, -2, 93678995, 0 },
    { "vo_narrow", -3, -2, -20000030, 0 },
    { "vo_narrow", 2, 7, -990000060, 0 },
    { "vo_narrow", 9, 4, -120000000, 0 },
    { "vo_trap", 9, 4, 10, 0 },
    { "vo_bools", 1, 3, 1, 0 },
    { "vo_bools", 1, 0, 12, 0 },
    { "vo_bools", 0, 5, 10, 0 },
    { "vo_enum", 0, 0, 0, 0 },
    { "vo_enum", 1, 0, 10, 0 },
    { "vo_enum", 2, 0, 20, 0 },
    { "vo_enum", 3, 0, 11, 0 },
    { "vo_loop", 3, 9, 10, 0 },
    { "vo_loop", 2, 0, -5, 0 },
    { "vo_defer", 4, 5, 9, 0 },
    { "vo_defer", 6, -2, 4, 0 },
    { "vo_nested", 4, 1, 403, 0 },
    { "vo_nested", 1, 4, 160, 0 },
    { "vo_nested", 0, 0, 3, 0 },
    { "vo_through", 5, 9, 5004, 0 },
    { "vo_through", 0, 2, 100, 0 },
    { "vo_wide", 3, 4, 1519, 0 },
    { "vo_wide", -1, 4, 6, 0 },
    { "vo_wide", -5, 0, -1, 0 },
    { "vo_ufloat", 1, 2, 20, 0 },
    { "vo_ufloat", -1, 5, 5, 0 },
    { "vo_ufloat", -3, 0, -7, 0 },
    { "vo_fl32", 6, 2, 12004, 0 },
    { "vo_fl32", 0, -3, -3997, 0 },
    { "vo_fl32", 1, 1, 4004, 0 },
    { "vo_pressure", 5, 3, 8632, 0 },
    { "vo_pressure", -2, 8, 24619, 0 },
    { "vo_loop2", 2, 7, 330, 0 },
    { "vo_loop2", -9, 3, -100, 0 },
    { "vo_equal", 4, 4, 11, 0 },
    { "vo_equal", 1, 0, 2, 0 },
    { "vo_equal", 5, 6, 10, 0 },
    { "vo_equal", 1, 6, 0, 0 },
    { "vo_params", 5, 2, 530, 0 },
    { "vo_params", 1, 2, 42, 0 },
    { "vo_mixed", 5, 2, 28, 0 },
    { "vo_mixed", 1, 4, 16, 0 },
    { "vo_trap", 3, 5, 0, TRAP_NIL },
    { "vo_many", INT64_MIN, 0, 0, TRAP_RANGE },
    { "vo_narrow", INT64_MIN, 0, 0, TRAP_RANGE },
    { "vo_floats", INT64_MIN, 0, 0, TRAP_RANGE },
    { "vo_defer", INT64_MAX, 1, 0, TRAP_OVERFLOW },
    { "vo_params", INT64_MIN, 0, 0, TRAP_OVERFLOW },
    { "vo_mixed", INT64_MIN, -1, 0, TRAP_OVERFLOW },
};

TEST_CASE(value_optionals)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, VALUE_OPTIONALS));
    for (size_t k = 0; k < sizeof VALUE_OPTIONAL_CASES / sizeof VALUE_OPTIONAL_CASES[0]; k++) {
        CallCase t = VALUE_OPTIONAL_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, VALUE_OPTIONAL_FUNCTIONS, sizeof VALUE_OPTIONAL_FUNCTIONS / sizeof VALUE_OPTIONAL_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const STORED_OPTIONAL_FUNCTIONS[] = {
    "so_fields", "so_copy", "so_small", "so_arrays", "so_pointers", "so_globals",
    "so_constants", "so_trap", "so_narrow", "so_floats", "so_slices", "so_nested", "so_rest",
    "so_tuples", "so_fconst",
};

static const CallCase STORED_OPTIONAL_CASES[] = {
    { "so_fields", 5, 2, 152190331, 0 },
    { "so_fields", -1, 7, 1007171203, 0 },
    { "so_fields", 3, 3, 93232013, 0 },
    { "so_copy", 5, 2, 5299330, 0 },
    { "so_copy", -1, 7, -6000600, 0 },
    { "so_copy", 3, 3, -6590659, 0 },
    { "so_small", 5, 2, 1056, 0 },
    { "so_small", -1, 7, -29, 0 },
    { "so_small", 12, 4, 2446, 0 },
    { "so_arrays", 5, 2, 365345, 0 },
    { "so_arrays", -1, 7, 527822, 0 },
    { "so_arrays", 0, 9, 743511, 0 },
    { "so_pointers", 5, 2, 253, 0 },
    { "so_pointers", -1, 7, 683, 0 },
    { "so_pointers", 0, 0, -117, 0 },
    { "so_globals", 5, 2, 40766199, 0 },
    { "so_globals", -1, 7, 40760179, 0 },
    { "so_globals", 12, 4, 40773193, 0 },
    { "so_constants", 5, 2, 100710538, 0 },
    { "so_constants", -1, 7, 100610472, 0 },
    { "so_constants", 0, 9, 3610483, 0 },
    { "so_trap", -1, 7, 6, 0 },
    { "so_trap", 12, 4, 16, 0 },
    { "so_narrow", 5, 2, 21, 0 },
    { "so_narrow", 3, 3, -3, 0 },
    { "so_floats", 5, 2, 137, 0 },
    { "so_floats", -1, 7, -17, 0 },
    { "so_floats", 0, 9, -14, 0 },
    { "so_slices", 5, 2, 20497, 0 },
    { "so_slices", 0, 9, 103057, 0 },
    { "so_nested", 5, 2, 5115, 0 },
    { "so_nested", -1, 7, -4776, 0 },
    { "so_nested", 12, 4, 12122, 0 },
    { "so_rest", 5, 2, 53524021, 0 },
    { "so_rest", -1, 7, 53774071, 0 },
    { "so_rest", 12, 4, 53444041, 0 },
    { "so_tuples", 5, 2, 5192, 0 },
    { "so_tuples", -1, 7, -753, 0 },
    { "so_tuples", 12, 4, 12184, 0 },
    { "so_tuples", 0, INT64_MAX, 0, TRAP_OVERFLOW },
    { "so_fconst", 5, 2, 122, 0 },
    { "so_fconst", -1, 7, 134, 0 },
    { "so_fconst", 12, 4, 189, 0 },
    { "so_trap", 5, 2, 0, TRAP_NIL },
    { "so_trap", 3, 3, 0, TRAP_NIL },
    { "so_fields", INT64_MIN, 3, 0, TRAP_OVERFLOW },
    { "so_nested", INT64_MAX, 0, 0, TRAP_RANGE },
    { "so_small", INT64_MAX, 0, 0, TRAP_OVERFLOW },
};

TEST_CASE(stored_optionals)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, STORED_OPTIONALS));
    for (size_t k = 0; k < sizeof STORED_OPTIONAL_CASES / sizeof STORED_OPTIONAL_CASES[0]; k++) {
        CallCase t = STORED_OPTIONAL_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, STORED_OPTIONAL_FUNCTIONS, sizeof STORED_OPTIONAL_FUNCTIONS / sizeof STORED_OPTIONAL_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const OPTIONAL_BRANCH_FUNCTIONS[] = {
    "ob_or", "ob_if", "ob_floats", "ob_slices", "ob_strings", "ob_small", "ob_equal",
    "ob_defer", "ob_store", "ob_constant", "ob_nested", "ob_loop", "ob_spill", "ob_items",
};

static const CallCase OPTIONAL_BRANCH_CASES[] = {
    { "ob_or", 5, 2, 555051, 0 },
    { "ob_or", -1, 7, 777071, 0 },
    { "ob_or", 12, 4, 1324122, 0 },
    { "ob_if", 5, 2, 504970500019994, 0 },
    { "ob_if", 3, 3, 303030600030003, 0 },
    { "ob_if", -1, 7, 698049600070007, 0 },
    { "ob_floats", 5, 2, 25025025125, 0 },
    { "ob_floats", -1, 7, 35035025150, 0 },
    { "ob_floats", 2, 6, 10030025150, 0 },
    { "ob_slices", 5, 2, 116486143930102614, 0 },
    { "ob_slices", -1, 7, 388905321451911, 0 },
    { "ob_slices", 2, 6, 388422386455532, 0 },
    { "ob_strings", 5, 2, 454323, 0 },
    { "ob_strings", 0, 9, 533319, 0 },
    { "ob_strings", 3, 3, 555333, 0 },
    { "ob_small", 5, 2, 1315, 0 },
    { "ob_small", 3, 3, 2413, 0 },
    { "ob_small", 12, 4, 1332, 0 },
    { "ob_small", 2, 6, 1412, 0 },
    { "ob_equal", 5, 2, 10980, 0 },
    { "ob_equal", 7, 7, 9370, 0 },
    { "ob_equal", -1, 7, 10260, 0 },
    { "ob_equal", 3, 3, 9410, 0 },
    { "ob_defer", 5, 2, 13222, 0 },
    { "ob_defer", 0, 9, 19322, 0 },
    { "ob_defer", 12, 4, 5322, 0 },
    { "ob_store", 5, 2, -7942, 0 },
    { "ob_store", -1, 7, 74078, 0 },
    { "ob_store", 12, 4, 124128, 0 },
    { "ob_constant", 5, 2, -943, 0 },
    { "ob_constant", -1, 7, -1013, 0 },
    { "ob_nested", 5, 2, 25, 0 },
    { "ob_nested", -1, 7, 74, 0 },
    { "ob_nested", 12, 4, 123, 0 },
    { "ob_loop", 5, 2, 12, 0 },
    { "ob_loop", 3, 3, 15, 0 },
    { "ob_loop", 7, 7, 14, 0 },
    { "ob_spill", 5, 2, 2412, 0 },
    { "ob_spill", 0, 0, 1020, 0 },
    { "ob_spill", 1, -1, 3427, 0 },
    { "ob_spill", -1, 7, 2327, 0 },
    { "ob_spill", 7, 7, 317, 0 },
    { "ob_items", 5, 2, 36346, 0 },
    { "ob_items", -1, 7, 36467, 0 },
    { "ob_equal", INT64_MAX, INT64_MAX, 9370, 0 },
    { "ob_or", INT64_MAX, 0, 0, TRAP_OVERFLOW },
    { "ob_if", INT64_MAX, INT64_MAX, 0, TRAP_OVERFLOW },
    { "ob_floats", INT64_MAX, 0, 0, TRAP_RANGE },
    { "ob_loop", INT64_MAX, 1, 0, TRAP_OVERFLOW },
    { "ob_defer", 1, INT64_MAX, 0, TRAP_OVERFLOW },
};

TEST_CASE(optional_branches)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, OPTIONAL_BRANCHES));
    for (size_t k = 0; k < sizeof OPTIONAL_BRANCH_CASES / sizeof OPTIONAL_BRANCH_CASES[0]; k++) {
        CallCase t = OPTIONAL_BRANCH_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, OPTIONAL_BRANCH_FUNCTIONS, sizeof OPTIONAL_BRANCH_FUNCTIONS / sizeof OPTIONAL_BRANCH_FUNCTIONS[0]));
    REQUIRE_ARM64_CODE(count_words(&p, "ob_pick2", WORD_MOV_X, MOV_REGS) == 4);
    release_program(&p);
    return true;
}

static const char *const ERROR_UNION_FUNCTIONS[] = {
    "er_basic", "er_propagate", "er_void", "er_floats", "er_small", "er_pointers", "er_ifs",
    "er_defer", "er_loop", "er_nested", "er_values", "er_argcalls", "er_order", "er_scan",
    "er_wide", "er_sets", "er_union", "er_store", "er_run", "er_any", "er_fwd",
    "er_inferred", "er_optional", "er_handled", "er_arms", "er_rally",
    "er_tried", "er_hopped", "er_widened", "er_undone", "er_tidied", "er_rounded",
    "er_sure",
};

static const CallCase ERROR_UNION_CASES[] = {
    { "er_basic", 5, 2, 2000003, 0 },
    { "er_basic", -1, 7, -1006998, 0 },
    { "er_basic", 12, 4, 2999800, 0 },
    { "er_basic", 3, 3, 1001002, 0 },
    { "er_basic", 7, 0, -1000200, 0 },
    { "er_propagate", 5, 2, 4, 0 },
    { "er_propagate", -1, 7, -2, 0 },
    { "er_propagate", 12, 4, 14, 0 },
    { "er_propagate", 7, 0, 6, 0 },
    { "er_propagate", 150, 3, 152, 0 },
    { "er_void", 5, 2, 0, 0 },
    { "er_void", -1, 7, 4, 0 },
    { "er_void", 3, 3, 3, 0 },
    { "er_void", 150, 3, 111, 0 },
    { "er_void", -150, 200, 1012, 0 },
    { "er_floats", 5, 2, 250005000300, 0 },
    { "er_floats", -1, 7, -99982500200, 0 },
    { "er_floats", 12, 4, 600010000700, 0 },
    { "er_floats", 3, 3, 150007500225, 0 },
    { "er_floats", 7, 0, 350000000350, 0 },
    { "er_small", 5, 2, 4999811, 0 },
    { "er_small", -1, 7, 6999302, 0 },
    { "er_small", 12, 4, 11999611, 0 },
    { "er_small", 3, 3, 2999701, 0 },
    { "er_small", 7, 0, 7000310, 0 },
    { "er_pointers", 5, 2, 1301040011, 0 },
    { "er_pointers", 12, 4, 1301540011, 0 },
    { "er_pointers", 3, 3, 5301040111, 0 },
    { "er_pointers", 1, -1, 311040010, 0 },
    { "er_pointers", 2, 6, 301140011, 0 },
    { "er_ifs", 5, 2, 2002005, 0 },
    { "er_ifs", -1, 7, -5007008, 0 },
    { "er_ifs", 12, 4, 6003012, 0 },
    { "er_ifs", 3, 3, 1000993, 0 },
    { "er_ifs", 7, 0, 2999007, 0 },
    { "er_defer", 5, 2, 2021, 0 },
    { "er_defer", -1, 7, -1999, 0 },
    { "er_defer", 12, 4, 3021, 0 },
    { "er_defer", 3, 3, 1021, 0 },
    { "er_defer", 7, 0, -999, 0 },
    { "er_loop", 5, 2, 279, 0 },
    { "er_loop", -1, 7, 1, 0 },
    { "er_loop", 12, 4, 63, 0 },
    { "er_loop", 150, 3, 6295, 0 },
    { "er_loop", 1, -1, 7, 0 },
    { "er_nested", 5, 2, 20002, 0 },
    { "er_nested", -1, 7, -70001, 0 },
    { "er_nested", 12, 4, 30003, 0 },
    { "er_nested", 3, 3, 10001, 0 },
    { "er_nested", 7, 0, 0, 0 },
    { "er_values", 5, 2, 1234, 0 },
    { "er_values", -1, 7, 3334, 0 },
    { "er_values", 12, 4, 1144, 0 },
    { "er_values", 3, 3, 3234, 0 },
    { "er_values", -150, 200, 3344, 0 },
    { "er_argcalls", 5, 2, 517, 0 },
    { "er_argcalls", -1, 7, -1, 0 },
    { "er_argcalls", 12, 4, 1232, 0 },
    { "er_argcalls", 3, 3, 330, 0 },
    { "er_argcalls", 7, 0, 693, 0 },
    { "er_order", 5, 2, 7005, 0 },
    { "er_order", -1, 7, 99, 0 },
    { "er_order", 12, 4, 15012, 0 },
    { "er_order", 3, 3, 4003, 0 },
    { "er_order", 7, 0, 8107, 0 },
    { "er_scan", 5, 2, 3003, 0 },
    { "er_scan", -1, 7, 3007, 0 },
    { "er_scan", 299, 4, 3005, 0 },
    { "er_scan", 300, 3, 3003, 0 },
    { "er_scan", 0, 0, 3001, 0 },
    { "er_wide", 5, 2, 299997, 0 },
    { "er_wide", -1, 7, -7400, 0 },
    { "er_wide", 12, 4, 299992, 0 },
    { "er_wide", 3, 3, 0, 0 },
    { "er_wide", 299, 4, 299705, 0 },
    { "er_sets", 5, 2, 12, 0 },
    { "er_sets", -1, 7, -1, 0 },
    { "er_sets", 12, 4, 28, 0 },
    { "er_sets", 7, 0, -3, 0 },
    { "er_sets", 150, 2, -2, 0 },
    { "er_sets", 50, 1, -4, 0 },
    { "er_sets", 2, -1, -6, 0 },
    { "er_sets", 3, 1, -5, 0 },
    { "er_union", 5, 2, 2010, 0 },
    { "er_union", -1, 7, 4030, 0 },
    { "er_union", 3, 3, 3020, 0 },
    { "er_union", -5, -9, 1011, 0 },
    { "er_store", 5, 2, 112, 0 },
    { "er_store", -1, 7, 127, 0 },
    { "er_store", 12, 4, 124, 0 },
    { "er_store", 3, 3, 113, 0 },
    { "er_store", 7, 0, 210, 0 },
    { "er_run", 5, 2, 12, 0 },
    { "er_run", -1, 7, -1, 0 },
    { "er_run", 7, 0, -1, 0 },
    { "er_run", 60, 2, -40, 0 },
    { "er_any", 5, 2, 5, 0 },
    { "er_any", -1, 7, 1, 0 },
    { "er_any", 7, 0, 3, 0 },
    { "er_fwd", 5, 2, 12, 0 },
    { "er_fwd", -1, 7, -93, 0 },
    { "er_fwd", 7, 0, 14, 0 },
    { "er_fwd", 150, 1, -199, 0 },
    { "er_inferred", 5, 2, 100, 0 },
    { "er_inferred", -1, 7, -3998, 0 },
    { "er_inferred", 60, 100, -1002, 0 },
    { "er_inferred", 9, 9, 299, 0 },
    { "er_inferred", 12, 45, 715, 0 },
    { "er_inferred", 3, -6, 96, 0 },
    { "er_optional", 5, 2, 2, 0 },
    { "er_optional", 7, 3, -1, 0 },
    { "er_optional", -1, -9, -9, 0 },
    { "er_handled", 7, 0, 0, 0 },
    { "er_handled", -5, 0, 0, 0 },
    { "er_handled", -5, 2, -2, 0 },
    { "er_handled", 9, 2, 5, 0 },
    { "er_arms", -5, 0, 30, 0 },
    { "er_arms", -5, 2, 40, 0 },
    { "er_arms", 9, 2, 4, 0 },
    { "er_rally", 3, 5, -7, 0 },
    { "er_rally", 3, 100, 106, 0 },
    { "er_rally", -1, 2, 4, 0 },
    { "er_rally", 8, 0, -7, 0 },
    { "er_rally", 6, -2500, -497, 0 },
    { "er_tried", 7, 0, -1, 0 },
    { "er_tried", -5, 2, -2, 0 },
    { "er_tried", 1000, 3, -3, 0 },
    { "er_tried", 9, 2, 5, 0 },
    { "er_tried", 300, -2, -149, 0 },
    { "er_hopped", 7, 0, -1, 0 },
    { "er_hopped", -5, 2, -2, 0 },
    { "er_hopped", 7, 3, 1, 0 },
    { "er_hopped", 0, 3, -1, 0 },
    { "er_hopped", 4, -3, -2, 0 },
    { "er_hopped", 5, 2, 1, 0 },
    { "er_widened", 9, 2, 4, 0 },
    { "er_widened", 9, 0, -1, 0 },
    { "er_widened", -1, 300, 44, 0 },
    { "er_widened", 0, -1, 255, 0 },
    { "er_widened", 7, -2, -3, 0 },
    { "er_undone", 7, 0, -979, 0 },
    { "er_undone", -5, 2, -1979, 0 },
    { "er_undone", 9, 2, 4001, 0 },
    { "er_undone", 200, 2, -2479, 0 },
    { "er_undone", 60, 2, 30001, 0 },
    { "er_undone", 30, 1, -679, 0 },
    { "er_tidied", 3, 3, -297, 0 },
    { "er_tidied", 7, 0, -99, 0 },
    { "er_tidied", -5, 2, -198, 0 },
    { "er_tidied", 9, 2, 800, 0 },
    { "er_rounded", 0, 1, 2, 0 },
    { "er_rounded", 3, 2, -11133, 0 },
    { "er_rounded", 1, 2, 3, 0 },
    { "er_rounded", -3, 2, -10133, 0 },
    { "er_rounded", 2, 6, 104, 0 },
    { "er_sure", 5, 2, 5010, 0 },
    { "er_sure", -1, 7, 7280, 0 },
    { "er_sure", 12, 4, 12082, 0 },
    { "er_sure", 4, 2, 4049, 0 },
    { "er_sure", 3, 0, 3001, 0 },
    { "er_basic", INT64_MAX, 1, 0, TRAP_OVERFLOW },
    { "er_void", INT64_MAX, 1, 0, TRAP_OVERFLOW },
    { "er_floats", INT64_MAX, 1, 0, TRAP_RANGE },
    { "er_small", INT64_MIN, 1, 0, TRAP_OVERFLOW },
    { "er_ifs", INT64_MAX, 1, 0, TRAP_OVERFLOW },
    { "er_loop", INT64_MAX, 1, 0, TRAP_OVERFLOW },
    { "er_nested", INT64_MAX, 1, 0, TRAP_OVERFLOW },
    { "er_argcalls", INT64_MIN, -1, 0, TRAP_OVERFLOW },
    { "er_order", INT64_MAX, 1, 0, TRAP_OVERFLOW },
    { "er_wide", INT64_MIN, 1, 0, TRAP_OVERFLOW },
    { "er_sets", 5, INT64_MAX, 0, TRAP_OVERFLOW },
};

TEST_CASE(error_unions)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, ERROR_UNIONS));
    for (size_t k = 0; k < sizeof ERROR_UNION_CASES / sizeof ERROR_UNION_CASES[0]; k++) {
        CallCase t = ERROR_UNION_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, ERROR_UNION_FUNCTIONS, sizeof ERROR_UNION_FUNCTIONS / sizeof ERROR_UNION_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const LARGE_FAILURE_FUNCTIONS[] = {
    "lf_tried", "lf_caught", "lf_handled", "lf_blocks", "lf_ifs", "lf_switches", "lf_labeled",
    "lf_inferred", "lf_defers", "lf_loops", "lf_stores", "lf_results", "lf_arguments", "lf_values",
    "lf_recursion", "lf_bigs", "lf_constants", "lf_order", "lf_nothing", "lf_chained", "lf_beside",
    "lf_known",
};

static const CallCase LARGE_FAILURE_CASES[] = {
    { "lf_tried", 1, -9, -1, 0 },
    { "lf_tried", 8, 12, 12199, 0 },
    { "lf_tried", 6, 1, 1015, 0 },
    { "lf_tried", 12, -4, -4673, 0 },
    { "lf_caught", 4, 0, 4459, 0 },
    { "lf_caught", 5, 8, 77683, 0 },
    { "lf_caught", 11, 8, 3248, 0 },
    { "lf_caught", -9, 6, 31401512, 0 },
    { "lf_blocks", -3, 101, -178, 0 },
    { "lf_blocks", 5, 8, -85, 0 },
    { "lf_blocks", -9, 12, -89, 0 },
    { "lf_blocks", 1, -2, -75, 0 },
    { "lf_labeled", -3, 1, 4, 0 },
    { "lf_labeled", 12, 100, 3, 0 },
    { "lf_labeled", 7, 10, 0, 0 },
    { "lf_labeled", 4, 4, 5, 0 },
    { "lf_defers", 11, -2, -3, 0 },
    { "lf_defers", -2, 7, -162, 0 },
    { "lf_defers", 1, 1, 25, 0 },
    { "lf_defers", 0, -1, 20, 0 },
    { "lf_results", 4, 5, 151, 0 },
    { "lf_results", 6, 5, 217, 0 },
    { "lf_results", 5, 0, 190, 0 },
    { "lf_results", 2, -2, -84, 0 },
    { "lf_recursion", -3, -1, -31, 0 },
    { "lf_recursion", 10, -2, 1639, 0 },
    { "lf_recursion", 10, 101, 1453, 0 },
    { "lf_recursion", 4, 8, 430, 0 },
    { "lf_constants", 1, 11, 31180, 0 },
    { "lf_constants", 1, 5, 31174, 0 },
    { "lf_constants", 12, 100, 31274, 0 },
    { "lf_constants", 11, 4, 31185, 0 },
    { "lf_order", 10, 7, 24806, 0 },
    { "lf_order", -3, 2, 118, 0 },
    { "lf_order", 11, 3, 4420, 0 },
    { "lf_order", -3, 1, 94, 0 },
    { "lf_nothing", 4, 12, 47513447, 0 },
    { "lf_nothing", 12, 6, 69856587, 0 },
    { "lf_nothing", -9, 100, 547052, 0 },
    { "lf_nothing", -3, 100, 276422, 0 },
    { "lf_chained", -9, -3, 7633, 0 },
    { "lf_chained", 12, 2, 35819, 0 },
    { "lf_chained", 5, -1, 14224130, 0 },
    { "lf_chained", 2, 2, 7809, 0 },
    { "lf_beside", 2, 6, 19856, 0 },
    { "lf_beside", 1, 7, 18, 0 },
    { "lf_beside", 101, 6, 4318, 0 },
    { "lf_beside", 1, 4, 71, 0 },
    { "lf_known", 10, 12, 160018, 0 },
    { "lf_known", -3, -9, 160022, 0 },
    { "lf_known", -4, 8, 160000, 0 },
    { "lf_known", -4, -3, 160013, 0 },
};

TEST_CASE(large_failures)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, LARGE_FAILURES));
    for (size_t k = 0; k < sizeof LARGE_FAILURE_CASES / sizeof LARGE_FAILURE_CASES[0]; k++) {
        CallCase t = LARGE_FAILURE_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, LARGE_FAILURE_FUNCTIONS, sizeof LARGE_FAILURE_FUNCTIONS / sizeof LARGE_FAILURE_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const WIDE_OPTIONAL_FUNCTIONS[] = {
    "wo_checked", "wo_defaults", "wo_filled", "wo_unwrapped", "wo_joined", "wo_inferred", "wo_equal",
    "wo_levels", "wo_methods", "wo_lates", "wo_lists", "wo_generic", "wo_failures", "wo_captured",
    "wo_deferred", "wo_globals", "wo_constants", "wo_arguments", "wo_foes", "wo_nested", "wo_every",
    "wo_worlds", "wo_levels_left", "wo_pointed", "wo_kept",
};

static const CallCase WIDE_OPTIONAL_CASES[] = {
    { "wo_checked", 1, 5, 15984235056970, 0 },
    { "wo_checked", 3, 2, 274209930, 0 },
    { "wo_checked", 6, 9, 15984235057133, 0 },
    { "wo_checked", 5, 3, 274209988, 0 },
    { "wo_defaults", 5, 3, 50557679911, 0 },
    { "wo_defaults", -1, 64, 3010363180805279, 0 },
    { "wo_defaults", 2, 7, 2994379223064689, 0 },
    { "wo_defaults", 10, 4, 50554732392, 0 },
    { "wo_filled", 10, 4, 65229019595, 0 },
    { "wo_filled", 7, -3, 65229027475, 0 },
    { "wo_filled", 8, 8, 3884143021539384, 0 },
    { "wo_filled", 13, 1, 5393305445205, 0 },
    { "wo_unwrapped", 13, 1, 89477939, 0 },
    { "wo_unwrapped", 1, 5, 89478129, 0 },
    { "wo_unwrapped", 3, 2, 89478237, 0 },
    { "wo_unwrapped", 6, 9, 89477854, 0 },
    { "wo_joined", 6, 9, 2289509693442737, 0 },
    { "wo_joined", 5, 3, 106142042614241, 0 },
    { "wo_joined", -1, 64, 2285744786756368, 0 },
    { "wo_joined", 2, 7, 2289509902126199, 0 },
    { "wo_inferred", 2, 7, 111889604946978, 0 },
    { "wo_inferred", 10, 4, -147, 0 },
    { "wo_inferred", 7, -3, -317, 0 },
    { "wo_inferred", 8, 8, -279, 0 },
    { "wo_equal", 8, 8, 728, 0 },
    { "wo_equal", 13, 1, 4089, 0 },
    { "wo_equal", 1, 5, 4092, 0 },
    { "wo_equal", 3, 2, 2345, 0 },
    { "wo_levels", 3, 2, 105804, 0 },
    { "wo_levels", 6, 9, 101, 0 },
    { "wo_levels", 5, 3, -1, 0 },
    { "wo_levels", -1, 64, 105831, 0 },
    { "wo_methods", -1, 64, -8182, 0 },
    { "wo_methods", 2, 7, 104430193223628, 0 },
    { "wo_methods", 10, 4, 3795, 0 },
    { "wo_methods", 7, -3, 116014309024, 0 },
    { "wo_lates", 7, -3, 105345987089877, 0 },
    { "wo_lates", 8, 8, 105257046558264, 0 },
    { "wo_lates", 13, 1, 105345987093857, 0 },
    { "wo_lates", 1, 5, 5401365014064883, 0 },
    { "wo_lists", 1, 5, 1631367591107967741, 0 },
    { "wo_lists", 3, 2, 4376573629141586015, 0 },
    { "wo_lists", 6, 9, 1631367591107984548, 0 },
    { "wo_lists", 5, 3, 4376573629141589102, 0 },
    { "wo_generic", 5, 3, 60267196, 0 },
    { "wo_generic", -1, 64, 113950558, 0 },
    { "wo_generic", 2, 7, 88092001, 0 },
    { "wo_generic", 10, 4, 95480138, 0 },
    { "wo_failures", 10, 4, 3926591034414, 0 },
    { "wo_failures", 7, -3, 3926606673584, 0 },
    { "wo_failures", 8, 8, 2865781, 0 },
    { "wo_failures", 13, 1, 1260966215932, 0 },
    { "wo_captured", 13, 1, 165170369208098, 0 },
    { "wo_captured", 1, 5, 25, 0 },
    { "wo_captured", 6, 9, 1523, 0 },
    { "wo_captured", 5, 3, 165170369207852, 0 },
    { "wo_deferred", 6, 9, 170498445633760, 0 },
    { "wo_deferred", 5, 3, 4440503034490, 0 },
    { "wo_deferred", 8, 8, 6825972215768522, 0 },
    { "wo_globals", 2, 7, 22670673, 0 },
    { "wo_globals", 10, 4, 22671897, 0 },
    { "wo_globals", 7, -3, 22680123, 0 },
    { "wo_globals", 8, 8, -4392, 0 },
    { "wo_constants", 8, 8, 4981, 0 },
    { "wo_constants", 13, 1, 6825953820202596, 0 },
    { "wo_arguments", 3, 2, 8425417655498, 0 },
    { "wo_arguments", 6, 9, 146953078332423, 0 },
    { "wo_arguments", 5, 3, 8425417661278, 0 },
    { "wo_arguments", -1, 64, 146952988853092, 0 },
    { "wo_foes", -1, 64, 5328165875398, 0 },
    { "wo_foes", 2, 7, 5328076728883, 0 },
    { "wo_foes", 10, 4, 89926296, 0 },
    { "wo_foes", 7, -3, 178951756, 0 },
    { "wo_nested", 5, 3, 15984229297011, 0 },
    { "wo_nested", 4, 4, 19851, 0 },
    { "wo_nested", 6, 9, 15984229278319, 0 },
    { "wo_nested", 3, 2, 15984229294175, 0 },
    { "wo_every", 5, 3, 90658945, 0 },
    { "wo_every", 4, 4, 117410179, 0 },
    { "wo_every", 6, 9, 174730114, 0 },
    { "wo_every", 3, 2, 90568487, 0 },
    { "wo_worlds", 5, 3, 5085286573759801027, 0 },
    { "wo_worlds", 4, 4, -8885842758414335019, 0 },
    { "wo_worlds", 6, 9, -6385216070501291167, 0 },
    { "wo_worlds", 3, 2, -9203937532138800608, 0 },
    { "wo_levels_left", 5, 3, -1425, 0 },
    { "wo_levels_left", 4, 4, -1140, 0 },
    { "wo_levels_left", 6, 9, -1710, 0 },
    { "wo_levels_left", 3, 2, -855, 0 },
    { "wo_pointed", 5, 3, -7820308058365954080, 0 },
    { "wo_pointed", 4, 4, 36476658784625449, 0 },
    { "wo_pointed", 6, 9, 89983687269, 0 },
    { "wo_pointed", 3, 2, 1398803061923733958, 0 },
    { "wo_kept", 1, 5, 68856498750, 0 },
    { "wo_kept", 3, 2, 68861822103, 0 },
    { "wo_kept", 6, 9, 68855481800, 0 },
    { "wo_kept", 5, 3, 68842688285, 0 },
};

TEST_CASE(wide_optionals)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, WIDE_OPTIONALS));
    for (size_t k = 0; k < sizeof WIDE_OPTIONAL_CASES / sizeof WIDE_OPTIONAL_CASES[0]; k++) {
        CallCase t = WIDE_OPTIONAL_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, WIDE_OPTIONAL_FUNCTIONS, sizeof WIDE_OPTIONAL_FUNCTIONS / sizeof WIDE_OPTIONAL_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const ADDRESSED_OPTIONAL_FUNCTIONS[] = {
    "ad_filled", "ad_best", "ad_fields", "ad_inside", "ad_lates", "ad_captured", "ad_deferred",
    "ad_named", "ad_placed", "ad_shared", "ad_indexed", "ad_counted", "ad_trusted",
};

static const CallCase ADDRESSED_OPTIONAL_CASES[] = {
    { "ad_filled", 1, 5, 937, 0 },
    { "ad_filled", 5, 3, 1431, 0 },
    { "ad_filled", 10, 4, 2133, 0 },
    { "ad_filled", 13, 1, 2453, 0 },
    { "ad_best", 3, 2, 128, 0 },
    { "ad_best", -1, 64, -11, 0 },
    { "ad_best", 7, -3, 589613, 0 },
    { "ad_best", 0, 6, 60, 0 },
    { "ad_fields", 6, 9, 1198819, 0 },
    { "ad_fields", 2, 7, 1336103, 0 },
    { "ad_fields", 8, 8, 632526, 0 },
    { "ad_fields", -6, 11, 1378551, 0 },
    { "ad_inside", 5, 3, 2883621, 0 },
    { "ad_inside", 10, 4, 5858224, 0 },
    { "ad_inside", 13, 1, 6381477, 0 },
    { "ad_inside", 1, 5, 1271715, 0 },
    { "ad_lates", -1, 64, -76167, 0 },
    { "ad_lates", 7, -3, 4166699, 0 },
    { "ad_lates", 0, 6, 629498, 0 },
    { "ad_lates", 3, 2, 390364, 0 },
    { "ad_captured", 2, 7, 165, 0 },
    { "ad_captured", 8, 8, 394, 0 },
    { "ad_captured", -6, 11, -71, 0 },
    { "ad_captured", 6, 9, 335, 0 },
    { "ad_deferred", 10, 4, 82, 0 },
    { "ad_deferred", 13, 1, 45, 0 },
    { "ad_deferred", 1, 5, 45, 0 },
    { "ad_deferred", 5, 3, 45, 0 },
    { "ad_named", 7, -3, 1295, 0 },
    { "ad_named", 0, 6, 239, 0 },
    { "ad_named", 3, 2, 112, 0 },
    { "ad_named", -1, 64, -267, 0 },
    { "ad_placed", 8, 8, 379, 0 },
    { "ad_placed", -6, 11, 34, 0 },
    { "ad_placed", 6, 9, 250, 0 },
    { "ad_placed", 2, 7, 145, 0 },
    { "ad_shared", 13, 1, 206, 0 },
    { "ad_shared", 1, 5, 263, 0 },
    { "ad_shared", 5, 3, 194, 0 },
    { "ad_shared", 10, 4, 652, 0 },
    { "ad_indexed", 0, 6, 11579, 0 },
    { "ad_indexed", 3, 2, 6944, 0 },
    { "ad_indexed", -1, 64, -2981, 0 },
    { "ad_indexed", 7, -3, 2639, 0 },
    { "ad_counted", -6, 11, -398580, 0 },
    { "ad_counted", 6, 9, 605253, 0 },
    { "ad_counted", 2, 7, 34446, 0 },
    { "ad_counted", 8, 8, 231276, 0 },
    { "ad_trusted", 1, 5, 3, 0 },
    { "ad_trusted", 5, 3, 7, 0 },
    { "ad_trusted", 10, 4, 5, 0 },
    { "ad_trusted", 13, 1, 15, 0 },
};

TEST_CASE(addressed_optionals)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, ADDRESSED_OPTIONALS));
    for (size_t k = 0; k < sizeof ADDRESSED_OPTIONAL_CASES / sizeof ADDRESSED_OPTIONAL_CASES[0]; k++) {
        CallCase t = ADDRESSED_OPTIONAL_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, ADDRESSED_OPTIONAL_FUNCTIONS, sizeof ADDRESSED_OPTIONAL_FUNCTIONS / sizeof ADDRESSED_OPTIONAL_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const STORED_FAILURE_FUNCTIONS[] = {
    "sf_small", "sf_rooms", "sf_defaults", "sf_joined", "sf_inferred", "sf_maybe", "sf_inside",
    "sf_lists", "sf_defers", "sf_order", "sf_unwrapped", "sf_nested", "sf_numbers", "sf_columns",
};

static const CallCase STORED_FAILURE_CASES[] = {
    { "sf_small", 1, 5, -833, 0 },
    { "sf_small", 5, 3, 930, 0 },
    { "sf_small", 10, 4, -3569, 0 },
    { "sf_small", 13, 1, 19468, 0 },
    { "sf_rooms", 3, 2, 7666167, 0 },
    { "sf_rooms", -1, 64, 56227050, 0 },
    { "sf_rooms", 7, -3, 12016506, 0 },
    { "sf_rooms", 0, 6, 1085571, 0 },
    { "sf_defaults", 6, 9, -234178, 0 },
    { "sf_defaults", 2, 7, -234864, 0 },
    { "sf_defaults", 8, 8, -234521, 0 },
    { "sf_defaults", -6, 11, -233492, 0 },
    { "sf_joined", 5, 3, 1289, 0 },
    { "sf_joined", 10, 4, 1578, 0 },
    { "sf_joined", 13, 1, 3837, 0 },
    { "sf_joined", 1, 5, 311, 0 },
    { "sf_inferred", -1, 64, -43, 0 },
    { "sf_inferred", 7, -3, 28007, 0 },
    { "sf_inferred", 0, 6, 41, 0 },
    { "sf_inferred", 3, 2, 45, 0 },
    { "sf_maybe", 2, 7, -1669280, 0 },
    { "sf_maybe", 8, 8, -1627797, 0 },
    { "sf_maybe", -6, 11, -1669049, 0 },
    { "sf_maybe", 6, 9, -1657266, 0 },
    { "sf_inside", 10, 4, 193, 0 },
    { "sf_inside", 13, 1, 3497, 0 },
    { "sf_inside", 1, 5, 3497, 0 },
    { "sf_inside", 5, 3, 3462, 0 },
    { "sf_lists", 7, -3, 13787, 0 },
    { "sf_lists", 0, 6, 123160, 0 },
    { "sf_lists", 3, 2, 103766, 0 },
    { "sf_lists", -1, 64, -799000, 0 },
    { "sf_defers", 8, 8, 4942, 0 },
    { "sf_defers", -6, 11, -49, 0 },
    { "sf_defers", 6, 9, 1463, 0 },
    { "sf_defers", 2, 7, -329, 0 },
    { "sf_order", 13, 1, -2610844, 0 },
    { "sf_order", 1, 5, -2632348, 0 },
    { "sf_order", 5, 3, -1966620, 0 },
    { "sf_order", 10, 4, 7009732, 0 },
    { "sf_unwrapped", 0, 6, 7, 0 },
    { "sf_unwrapped", 3, 2, 286, 0 },
    { "sf_unwrapped", -1, 64, -86, 0 },
    { "sf_unwrapped", 7, -3, 659, 0 },
    { "sf_nested", -6, 11, 94, 0 },
    { "sf_nested", 6, 9, -30, 0 },
    { "sf_nested", 2, 7, 59, 0 },
    { "sf_nested", 8, 8, 70, 0 },
    { "sf_numbers", 1, 5, 68663, 0 },
    { "sf_numbers", 5, 3, 68667, 0 },
    { "sf_numbers", 10, 4, 3794, 0 },
    { "sf_numbers", 13, 1, 68663, 0 },
    { "sf_columns", 3, 2, 726, 0 },
    { "sf_columns", -1, 64, -469, 0 },
    { "sf_columns", 7, -3, 196, 0 },
    { "sf_columns", 0, 6, 624, 0 },
};

TEST_CASE(stored_failures)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, STORED_FAILURES));
    for (size_t k = 0; k < sizeof STORED_FAILURE_CASES / sizeof STORED_FAILURE_CASES[0]; k++) {
        CallCase t = STORED_FAILURE_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, STORED_FAILURE_FUNCTIONS, sizeof STORED_FAILURE_FUNCTIONS / sizeof STORED_FAILURE_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const TAGGED_UNION_FUNCTIONS[] = {
    "tu_shown", "tu_writes", "tu_tests", "tu_pointers", "tu_places", "tu_overlap", "tu_steps",
    "tu_defers", "tu_inside", "tu_generics", "tu_tags", "tu_constants", "tu_fields", "tu_parts",
};

static const CallCase TAGGED_UNION_CASES[] = {
    { "tu_shown", 1, 5, 1129, 0 },
    { "tu_shown", -1, 64, 32, 0 },
    { "tu_shown", 8, 8, 32256, 0 },
    { "tu_shown", 12, 10, 247, 0 },
    { "tu_writes", 13, 1, 14256644, 0 },
    { "tu_writes", 6, 9, 10387824, 0 },
    { "tu_writes", 9, 1, 11903664, 0 },
    { "tu_writes", 10, 4, 12584631, 0 },
    { "tu_tests", 7, -3, 34, 0 },
    { "tu_tests", -6, 11, 745, 0 },
    { "tu_tests", 1, 5, 123, 0 },
    { "tu_tests", -1, 64, 48, 0 },
    { "tu_pointers", 2, 7, 4607, 0 },
    { "tu_pointers", 5, 5, 71560, 0 },
    { "tu_pointers", 13, 1, 10427, 0 },
    { "tu_pointers", 6, 9, 4161, 0 },
    { "tu_places", 4, 5, 916100611, 0 },
    { "tu_places", 5, 3, 3033086938, 0 },
    { "tu_places", 7, -3, 5715391403, 0 },
    { "tu_places", -6, 11, 1108534967, 0 },
    { "tu_overlap", 12, 10, 96029, 0 },
    { "tu_overlap", 3, 2, 23396, 0 },
    { "tu_overlap", 2, 7, 32109, 0 },
    { "tu_overlap", 5, 5, 43020, 0 },
    { "tu_steps", 10, 4, 350850129, 0 },
    { "tu_steps", 0, 6, 47334502, 0 },
    { "tu_steps", 4, 5, 7176376, 0 },
    { "tu_steps", 5, 3, 16744502, 0 },
    { "tu_defers", -1, 64, 261, 0 },
    { "tu_defers", 8, 8, 64003, 0 },
    { "tu_defers", 12, 10, 134, 0 },
    { "tu_defers", 3, 2, 134, 0 },
    { "tu_inside", 6, 9, 1681507, 0 },
    { "tu_inside", 9, 1, 1681745, 0 },
    { "tu_inside", 10, 4, 11766064, 0 },
    { "tu_inside", 0, 6, 11765098, 0 },
    { "tu_generics", -6, 11, 21, 0 },
    { "tu_generics", 1, 5, 2290, 0 },
    { "tu_generics", -1, 64, 350, 0 },
    { "tu_generics", 8, 8, 1121, 0 },
    { "tu_tags", 5, 5, 36041, 0 },
    { "tu_tags", 13, 1, 34320, 0 },
    { "tu_tags", 6, 9, 36385, 0 },
    { "tu_tags", 9, 1, 37081, 0 },
    { "tu_constants", 5, 3, 22909140, 0 },
    { "tu_constants", 7, -3, 23189371, 0 },
    { "tu_constants", -6, 11, 22944812, 0 },
    { "tu_constants", 1, 5, 22862149, 0 },
    { "tu_fields", 1, 5, 54177, 0 },
    { "tu_fields", 5, 6, 48436, 0 },
    { "tu_fields", 7, 700, 63528, 0 },
    { "tu_fields", 9, 2, 49101, 0 },
    { "tu_parts", 3, 2, 465, 0 },
    { "tu_parts", 3, 5, 17, 0 },
    { "tu_parts", 5, 3, 315, 0 },
    { "tu_parts", 4, 10, 40, 0 },
    { "tu_parts", 9, 1, 65, 0 },
    { "tu_parts", 7, 8, 57, 0 },
    { "tu_parts", 2, 6, 48, 0 },
    { "tu_parts", -6, 11, 85, 0 },
};

TEST_CASE(tagged_unions)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, TAGGED_UNIONS));
    for (size_t k = 0; k < sizeof TAGGED_UNION_CASES / sizeof TAGGED_UNION_CASES[0]; k++) {
        CallCase t = TAGGED_UNION_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, TAGGED_UNION_FUNCTIONS, sizeof TAGGED_UNION_FUNCTIONS / sizeof TAGGED_UNION_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const NAMED_ARGUMENT_FUNCTIONS[] = {
    "nm_order", "nm_defaults", "nm_places", "nm_methods", "nm_generics", "nm_checked", "nm_fails", "nm_compiled", "nm_many",
};

static const CallCase NAMED_ARGUMENT_CASES[] = {
    { "nm_order", 1, 2, 239671234567, 0 },
    { "nm_order", 6, 4, 250251234567, 0 },
    { "nm_order", 3, 3, 259181234567, 0 },
    { "nm_order", -5, 12, 269051234567, 0 },
    { "nm_order", 500, 77, 819681234567, 0 },
    { "nm_order", 1099511627776, -1, 7086976742402131335, 0 },
    { "nm_defaults", 1, 2, 1624457, 0 },
    { "nm_defaults", 6, 4, 5924660, 0 },
    { "nm_defaults", 3, 3, 3424557, 0 },
    { "nm_defaults", -5, 12, 718225457, 0 },
    { "nm_defaults", 500, 77, 380925560, 0 },
    { "nm_defaults", 1099511627776, -1, 409330560, 0 },
    { "nm_places", 1, 2, 7759644, 0 },
    { "nm_places", 6, 4, 36474690, 0 },
    { "nm_places", 3, 3, 19485116, 0 },
    { "nm_places", -5, 12, 149908208, 0 },
    { "nm_places", 500, 77, 2558522127, 0 },
    { "nm_places", 1099511627776, -1, 5077110390060250013, 0 },
    { "nm_methods", 1, 2, 95832, 0 },
    { "nm_methods", 6, 4, 101476, 0 },
    { "nm_methods", 3, 3, 98004, 0 },
    { "nm_methods", -5, 12, 603622, 0 },
    { "nm_methods", 500, 77, 133764, 0 },
    { "nm_methods", 1099511627776, -1, 93774, 0 },
    { "nm_generics", 1, 2, 2555931, 0 },
    { "nm_generics", 6, 4, 8796088, 0 },
    { "nm_generics", 3, 3, 4835978, 0 },
    { "nm_generics", -5, 12, 303756251, 0 },
    { "nm_generics", 500, 77, 302930897, 0 },
    { "nm_generics", 1099511627776, -1, 32985380309159, 0 },
    { "nm_checked", 1, 2, 3011101, 0 },
    { "nm_checked", 6, 4, 21133150, 0 },
    { "nm_checked", 3, 3, 9072113, 0 },
    { "nm_checked", -5, 12, 177072169, 0 },
    { "nm_checked", 500, 77, 3, 0 },
    { "nm_checked", 1099511627776, -1, 3, 0 },
    { "nm_fails", 1, 2, -89, 0 },
    { "nm_fails", 6, 4, -87, 0 },
    { "nm_fails", 3, 3, -89, 0 },
    { "nm_fails", -5, 12, -89, 0 },
    { "nm_fails", 500, 77, 11013, 0 },
    { "nm_fails", 1099511627776, -1, -87, 0 },
    { "nm_compiled", 1, 2, 1528, 0 },
    { "nm_compiled", 6, 4, 1708, 0 },
    { "nm_compiled", 3, 3, 1573, 0 },
    { "nm_compiled", -5, 12, 1978, 0 },
    { "nm_compiled", 500, 77, 5938, 0 },
    { "nm_compiled", 1099511627776, -1, 5938, 0 },
    { "nm_many", 1, 2, -347661, 0 },
    { "nm_many", 6, 4, -361849, 0 },
    { "nm_many", 3, 3, -353740, 0 },
    { "nm_many", -5, 12, -2434391, 0 },
    { "nm_many", 500, 77, -1512056, 0 },
    { "nm_many", 1099511627776, -1, -2407030, 0 },
};

TEST_CASE(named_arguments)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, NAMED_ARGUMENTS));
    for (size_t k = 0; k < sizeof NAMED_ARGUMENT_CASES / sizeof NAMED_ARGUMENT_CASES[0]; k++) {
        CallCase t = NAMED_ARGUMENT_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, NAMED_ARGUMENT_FUNCTIONS, sizeof NAMED_ARGUMENT_FUNCTIONS / sizeof NAMED_ARGUMENT_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const UNNAMED_STRUCT_FUNCTIONS[] = {
    "un_fields", "un_tuples", "un_nested", "un_order", "un_places", "un_stored", "un_checked", "un_calls", "un_results", "un_many", "un_compiled",
};

static const CallCase UNNAMED_STRUCT_CASES[] = {
    { "un_fields", 1, 2, 66854, 0 },
    { "un_fields", 6, 4, 278450, 0 },
    { "un_fields", 3, 3, 136182, 0 },
    { "un_fields", -5, 12, -208386, 0 },
    { "un_fields", 500, 77, 24148282, 0 },
    { "un_fields", 1099511627776, -1, 40083795902244714, 0 },
    { "un_tuples", 1, 2, 583, 0 },
    { "un_tuples", 6, 4, 3456, 0 },
    { "un_tuples", 3, 3, 1714, 0 },
    { "un_tuples", -5, 12, 15281, 0 },
    { "un_tuples", 500, 77, 263363, 0 },
    { "un_tuples", 1099511627776, -1, 539860209238649, 0 },
    { "un_nested", 1, 2, 289, 0 },
    { "un_nested", 6, 4, 825, 0 },
    { "un_nested", 3, 3, 516, 0 },
    { "un_nested", -5, 12, 427, 0 },
    { "un_nested", 500, 77, 45932, 0 },
    { "un_nested", 1099511627776, -1, 90159953477650, 0 },
    { "un_order", 1, 2, 348450123456, 0 },
    { "un_order", 6, 4, 688810123456, 0 },
    { "un_order", 3, 3, 516090123456, 0 },
    { "un_order", -5, 12, 1892770123456, 0 },
    { "un_order", 500, 77, 14694370123456, 0 },
    { "un_order", 1099511627776, -1, -3844385360984016192, 0 },
    { "un_places", 1, 2, 7759627, 0 },
    { "un_places", 6, 4, 36474586, 0 },
    { "un_places", 3, 3, 19485078, 0 },
    { "un_places", -5, 12, 149908183, 0 },
    { "un_places", 500, 77, 2558517809, 0 },
    { "un_places", 1099511627776, -1, 5077110390060249999, 0 },
    { "un_stored", 1, 2, 595, 0 },
    { "un_stored", 6, 4, 1229, 0 },
    { "un_stored", 3, 3, 859, 0 },
    { "un_stored", -5, 12, 661, 0 },
    { "un_stored", 500, 77, 54953, 0 },
    { "un_stored", 1099511627776, -1, 108851651162673, 0 },
    { "un_checked", 1, 2, 550, 0 },
    { "un_checked", 6, 4, 2599, 0 },
    { "un_checked", 3, 3, 1106, 0 },
    { "un_checked", -5, 12, 19582, 0 },
    { "un_checked", 500, 77, 1176, 0 },
    { "un_checked", 1099511627776, -1, 200, 0 },
    { "un_calls", 1, 2, 570, 0 },
    { "un_calls", 6, 4, 1386, 0 },
    { "un_calls", 3, 3, 918, 0 },
    { "un_calls", -5, 12, 930, 0 },
    { "un_calls", 500, 77, 68550, 0 },
    { "un_calls", 1099511627776, -1, 131941395333246, 0 },
    { "un_results", 1, 2, 61, 0 },
    { "un_results", 6, 4, 153, 0 },
    { "un_results", 3, 3, 104, 0 },
    { "un_results", -5, 12, 119, 0 },
    { "un_results", 500, 77, 6960, 0 },
    { "un_results", 1099511627776, -1, 13194139533338, 0 },
    { "un_many", 1, 2, 1911, 0 },
    { "un_many", 6, 4, 4629, 0 },
    { "un_many", 3, 3, 3114, 0 },
    { "un_many", -5, 12, 6561737, 0 },
    { "un_many", 500, 77, 197544, 0 },
    { "un_many", 1099511627776, -1, 219902325554766, 0 },
    { "un_compiled", 1, 2, 1806, 0 },
    { "un_compiled", 6, 4, 7662, 0 },
    { "un_compiled", 3, 3, 4149, 0 },
    { "un_compiled", -5, 12, -5184, 0 },
    { "un_compiled", 500, 77, 585861, 0 },
    { "un_compiled", 1099511627776, -1, 1286428604498547, 0 },
};

TEST_CASE(unnamed_structs)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, UNNAMED_STRUCTS));
    for (size_t k = 0; k < sizeof UNNAMED_STRUCT_CASES / sizeof UNNAMED_STRUCT_CASES[0]; k++) {
        CallCase t = UNNAMED_STRUCT_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, UNNAMED_STRUCT_FUNCTIONS, sizeof UNNAMED_STRUCT_FUNCTIONS / sizeof UNNAMED_STRUCT_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const RUN_TIME_TYPE_FUNCTIONS[] = {
    "rt_kind", "rt_size", "rt_name", "rt_walk", "rt_find", "rt_field_count", "rt_field", "rt_pick", "rt_generic", "rt_maybe", "rt_try",
    "rt_find_absent", "rt_any_elem", "rt_any_fields", "rt_unknown", "rt_unknown_size",
};

static const CallCase RUN_TIME_TYPE_CASES[] = {
    { "rt_kind", 0, 0, 2, 0 },
    { "rt_size", 0, 0, 808, 0 },
    { "rt_name", 0, 0, 610878, 0 },
    { "rt_walk", 0, 3, 9, 0 },
    { "rt_find", 0, 0, 1, 0 },
    { "rt_find", 0, 1, -1, 0 },
    { "rt_kind", 1, 0, 2, 0 },
    { "rt_size", 1, 0, 101, 0 },
    { "rt_name", 1, 0, 20020, 0 },
    { "rt_walk", 1, 3, 2, 0 },
    { "rt_find", 1, 0, 1, 0 },
    { "rt_find", 1, 1, -1, 0 },
    { "rt_kind", 2, 0, 2, 0 },
    { "rt_size", 2, 0, 404, 0 },
    { "rt_name", 2, 0, 608983, 0 },
    { "rt_walk", 2, 3, 5, 0 },
    { "rt_find", 2, 0, 1, 0 },
    { "rt_find", 2, 1, -1, 0 },
    { "rt_kind", 3, 0, 3, 0 },
    { "rt_size", 3, 0, 404, 0 },
    { "rt_name", 3, 0, 606100, 0 },
    { "rt_walk", 3, 3, 5, 0 },
    { "rt_find", 3, 0, 1, 0 },
    { "rt_find", 3, 1, -1, 0 },
    { "rt_kind", 4, 0, 3, 0 },
    { "rt_size", 4, 0, 808, 0 },
    { "rt_name", 4, 0, 606195, 0 },
    { "rt_walk", 4, 3, 9, 0 },
    { "rt_find", 4, 0, 1, 0 },
    { "rt_find", 4, 1, -1, 0 },
    { "rt_kind", 5, 0, 1, 0 },
    { "rt_size", 5, 0, 101, 0 },
    { "rt_name", 5, 0, 1952379, 0 },
    { "rt_walk", 5, 3, 2, 0 },
    { "rt_find", 5, 0, 1, 0 },
    { "rt_find", 5, 1, -1, 0 },
    { "rt_kind", 6, 0, 4, 0 },
    { "rt_size", 6, 0, 808, 0 },
    { "rt_name", 6, 0, 10383395, 0 },
    { "rt_walk", 6, 3, 9, 0 },
    { "rt_find", 6, 0, 1, 0 },
    { "rt_find", 6, 1, -1, 0 },
    { "rt_kind", 7, 0, 10, 0 },
    { "rt_size", 7, 0, 1608, 0 },
    { "rt_name", 7, 0, 2051938, 0 },
    { "rt_walk", 7, 3, 23, 0 },
    { "rt_find", 7, 0, 1, 0 },
    { "rt_find", 7, 1, -1, 0 },
    { "rt_kind", 8, 0, 17, 0 },
    { "rt_size", 8, 0, 808, 0 },
    { "rt_name", 8, 0, 13780227, 0 },
    { "rt_walk", 8, 3, 15, 0 },
    { "rt_find", 8, 0, 1, 0 },
    { "rt_find", 8, 1, -1, 0 },
    { "rt_kind", 9, 0, 6, 0 },
    { "rt_size", 9, 0, 808, 0 },
    { "rt_name", 9, 0, 2498251, 0 },
    { "rt_walk", 9, 3, 9, 0 },
    { "rt_find", 9, 0, 1, 0 },
    { "rt_find", 9, 1, -1, 0 },
    { "rt_kind", 10, 0, 5, 0 },
    { "rt_size", 10, 0, 202, 0 },
    { "rt_name", 10, 0, 13055127, 0 },
    { "rt_walk", 10, 3, 3, 0 },
    { "rt_find", 10, 0, 1, 0 },
    { "rt_find", 10, 1, -1, 0 },
    { "rt_kind", 11, 0, 5, 0 },
    { "rt_size", 11, 0, 202, 0 },
    { "rt_name", 11, 0, 9823493, 0 },
    { "rt_walk", 11, 3, 3, 0 },
    { "rt_find", 11, 0, 1, 0 },
    { "rt_find", 11, 1, -1, 0 },
    { "rt_kind", 12, 0, 15, 0 },
    { "rt_size", 12, 0, 101, 0 },
    { "rt_name", 12, 0, 12667434, 0 },
    { "rt_walk", 12, 3, 20, 0 },
    { "rt_find", 12, 0, 1, 0 },
    { "rt_find", 12, 1, -1, 0 },
    { "rt_kind", 13, 0, 12, 0 },
    { "rt_size", 13, 0, 1608, 0 },
    { "rt_name", 13, 0, 12302729, 0 },
    { "rt_walk", 13, 3, 196, 0 },
    { "rt_find", 13, 0, 1, 0 },
    { "rt_find", 13, 1, -1, 0 },
    { "rt_kind", 14, 0, 12, 0 },
    { "rt_size", 14, 0, 4008, 0 },
    { "rt_name", 14, 0, 12380134, 0 },
    { "rt_walk", 14, 3, 4757, 0 },
    { "rt_find", 14, 0, 1, 0 },
    { "rt_find", 14, 1, -1, 0 },
    { "rt_kind", 15, 0, 18, 0 },
    { "rt_size", 15, 0, 202, 0 },
    { "rt_name", 15, 0, 12161497, 0 },
    { "rt_walk", 15, 3, 46, 0 },
    { "rt_find", 15, 0, 1, 0 },
    { "rt_find", 15, 1, -1, 0 },
    { "rt_kind", 16, 0, 16, 0 },
    { "rt_size", 16, 0, 4808, 0 },
    { "rt_name", 16, 0, 12297567, 0 },
    { "rt_walk", 16, 3, 6380, 0 },
    { "rt_find", 16, 0, 1, 0 },
    { "rt_find", 16, 1, -1, 0 },
    { "rt_kind", 17, 0, 16, 0 },
    { "rt_size", 17, 0, 808, 0 },
    { "rt_name", 17, 0, 12313845, 0 },
    { "rt_walk", 17, 3, 147, 0 },
    { "rt_find", 17, 0, 1, 0 },
    { "rt_find", 17, 1, -1, 0 },
    { "rt_kind", 18, 0, 12, 0 },
    { "rt_size", 18, 0, 4008, 0 },
    { "rt_name", 18, 0, 2699295, 0 },
    { "rt_walk", 18, 3, 395, 0 },
    { "rt_find", 18, 0, 1, 0 },
    { "rt_find", 18, 1, -1, 0 },
    { "rt_kind", 19, 0, 12, 0 },
    { "rt_size", 19, 0, 4008, 0 },
    { "rt_name", 19, 0, 8215468, 0 },
    { "rt_walk", 19, 3, 1580, 0 },
    { "rt_find", 19, 0, 1, 0 },
    { "rt_find", 19, 1, -1, 0 },
    { "rt_kind", 20, 0, 12, 0 },
    { "rt_size", 20, 0, 2404, 0 },
    { "rt_name", 20, 0, 8570860, 0 },
    { "rt_walk", 20, 3, 291, 0 },
    { "rt_find", 20, 0, 1, 0 },
    { "rt_find", 20, 1, -1, 0 },
    { "rt_kind", 21, 0, 7, 0 },
    { "rt_size", 21, 0, 808, 0 },
    { "rt_name", 21, 0, 11456609, 0 },
    { "rt_walk", 21, 3, 597, 0 },
    { "rt_find", 21, 0, 1, 0 },
    { "rt_find", 21, 1, -1, 0 },
    { "rt_kind", 22, 0, 17, 0 },
    { "rt_size", 22, 0, 808, 0 },
    { "rt_name", 22, 0, 1654912, 0 },
    { "rt_walk", 22, 3, 15, 0 },
    { "rt_find", 22, 0, 1, 0 },
    { "rt_find", 22, 1, -1, 0 },
    { "rt_kind", 23, 0, 8, 0 },
    { "rt_size", 23, 0, 808, 0 },
    { "rt_name", 23, 0, 94430, 0 },
    { "rt_walk", 23, 3, 828, 0 },
    { "rt_find", 23, 0, 1, 0 },
    { "rt_find", 23, 1, -1, 0 },
    { "rt_kind", 24, 0, 8, 0 },
    { "rt_size", 24, 0, 1608, 0 },
    { "rt_name", 24, 0, 903905, 0 },
    { "rt_walk", 24, 3, 44, 0 },
    { "rt_find", 24, 0, 1, 0 },
    { "rt_find", 24, 1, -1, 0 },
    { "rt_kind", 25, 0, 8, 0 },
    { "rt_size", 25, 0, 2408, 0 },
    { "rt_name", 25, 0, 8689004, 0 },
    { "rt_walk", 25, 3, 613, 0 },
    { "rt_find", 25, 0, 1, 0 },
    { "rt_find", 25, 1, -1, 0 },
    { "rt_kind", 26, 0, 10, 0 },
    { "rt_size", 26, 0, 1608, 0 },
    { "rt_name", 26, 0, 3609511, 0 },
    { "rt_walk", 26, 3, 605, 0 },
    { "rt_find", 26, 0, 1, 0 },
    { "rt_find", 26, 1, -1, 0 },
    { "rt_kind", 27, 0, 11, 0 },
    { "rt_size", 27, 0, 3208, 0 },
    { "rt_name", 27, 0, 10196092, 0 },
    { "rt_walk", 27, 3, 60, 0 },
    { "rt_find", 27, 0, 1, 0 },
    { "rt_find", 27, 1, -1, 0 },
    { "rt_kind", 28, 0, 11, 0 },
    { "rt_size", 28, 0, 1202, 0 },
    { "rt_name", 28, 0, 1439146, 0 },
    { "rt_walk", 28, 3, 61, 0 },
    { "rt_find", 28, 0, 1, 0 },
    { "rt_find", 28, 1, -1, 0 },
    { "rt_kind", 29, 0, 11, 0 },
    { "rt_size", 29, 0, 1204, 0 },
    { "rt_name", 29, 0, 6647125, 0 },
    { "rt_walk", 29, 3, 28, 0 },
    { "rt_find", 29, 0, 1, 0 },
    { "rt_find", 29, 1, -1, 0 },
    { "rt_kind", 30, 0, 20, 0 },
    { "rt_size", 30, 0, 3208, 0 },
    { "rt_name", 30, 0, 2332232, 0 },
    { "rt_walk", 30, 3, 8304, 0 },
    { "rt_find", 30, 0, 1, 0 },
    { "rt_find", 30, 1, -1, 0 },
    { "rt_kind", 31, 0, 14, 0 },
    { "rt_size", 31, 0, 808, 0 },
    { "rt_name", 31, 0, 10226722, 0 },
    { "rt_walk", 31, 3, 9, 0 },
    { "rt_find", 31, 0, 1, 0 },
    { "rt_find", 31, 1, -1, 0 },
    { "rt_kind", 32, 0, 9, 0 },
    { "rt_size", 32, 0, 1608, 0 },
    { "rt_name", 32, 0, 7186757, 0 },
    { "rt_walk", 32, 3, 44, 0 },
    { "rt_find", 32, 0, 1, 0 },
    { "rt_find", 32, 1, -1, 0 },
    { "rt_kind", 33, 0, 9, 0 },
    { "rt_size", 33, 0, 2408, 0 },
    { "rt_name", 33, 0, 6197438, 0 },
    { "rt_walk", 33, 3, 613, 0 },
    { "rt_find", 33, 0, 1, 0 },
    { "rt_find", 33, 1, -1, 0 },
    { "rt_kind", 34, 0, 9, 0 },
    { "rt_size", 34, 0, 202, 0 },
    { "rt_name", 34, 0, 5073662, 0 },
    { "rt_walk", 34, 3, 6, 0 },
    { "rt_find", 34, 0, 1, 0 },
    { "rt_find", 34, 1, -1, 0 },
    { "rt_kind", 35, 0, 8, 0 },
    { "rt_size", 35, 0, 2408, 0 },
    { "rt_name", 35, 0, 7968363, 0 },
    { "rt_walk", 35, 3, 157, 0 },
    { "rt_find", 35, 0, 1, 0 },
    { "rt_find", 35, 1, -1, 0 },
    { "rt_kind", 36, 0, 21, 0 },
    { "rt_size", 36, 0, 4008, 0 },
    { "rt_name", 36, 0, 1020224, 0 },
    { "rt_walk", 36, 3, 1396, 0 },
    { "rt_find", 36, 0, 1, 0 },
    { "rt_find", 36, 1, -1, 0 },
    { "rt_field_count", 0, 0, 3, 0 },
    { "rt_field", 0, 0, 9884423, 0 },
    { "rt_field", 0, 1, 15648801, 0 },
    { "rt_field", 0, 2, 7664140, 0 },
    { "rt_field", 0, 3, 9884423, 0 },
    { "rt_field_count", 1, 0, 3, 0 },
    { "rt_field", 1, 0, 1852307, 0 },
    { "rt_field", 1, 1, 40455054, 0 },
    { "rt_field", 1, 2, 681138, 0 },
    { "rt_field", 1, 3, 1852307, 0 },
    { "rt_field_count", 2, 0, 4, 0 },
    { "rt_field", 2, 0, 8452162, 0 },
    { "rt_field", 2, 1, 34977918, 0 },
    { "rt_field", 2, 2, 11365519, 0 },
    { "rt_field", 2, 3, 36991506, 0 },
    { "rt_field_count", 3, 0, 3, 0 },
    { "rt_field", 3, 0, 673843, 0 },
    { "rt_field", 3, 1, 5877045, 0 },
    { "rt_field", 3, 2, 12982947, 0 },
    { "rt_field", 3, 3, 673843, 0 },
    { "rt_field_count", 4, 0, 3, 0 },
    { "rt_field", 4, 0, 10208413, 0 },
    { "rt_field", 4, 1, 2442443, 0 },
    { "rt_field", 4, 2, 39244229, 0 },
    { "rt_field", 4, 3, 10208413, 0 },
    { "rt_field_count", 5, 0, 3, 0 },
    { "rt_field", 5, 0, 14433024, 0 },
    { "rt_field", 5, 1, 4174400, 0 },
    { "rt_field", 5, 2, 8035539, 0 },
    { "rt_field", 5, 3, 14433024, 0 },
    { "rt_field_count", 6, 0, 2, 0 },
    { "rt_field", 6, 0, 30607299, 0 },
    { "rt_field", 6, 1, 4077527, 0 },
    { "rt_field", 6, 2, 30607299, 0 },
    { "rt_field", 6, 3, 4077527, 0 },
    { "rt_field_count", 7, 0, 2, 0 },
    { "rt_field", 7, 0, 16584037, 0 },
    { "rt_field", 7, 1, 35773815, 0 },
    { "rt_field", 7, 2, 16584037, 0 },
    { "rt_field", 7, 3, 35773815, 0 },
    { "rt_field_count", 8, 0, 4, 0 },
    { "rt_field", 8, 0, 12380627, 0 },
    { "rt_field", 8, 1, 2446150, 0 },
    { "rt_field", 8, 2, 2437419, 0 },
    { "rt_field", 8, 3, 50062079, 0 },
    { "rt_field_count", 9, 0, 3, 0 },
    { "rt_field", 9, 0, 30607949, 0 },
    { "rt_field", 9, 1, 4805388, 0 },
    { "rt_field", 9, 2, 6479679, 0 },
    { "rt_field", 9, 3, 30607949, 0 },
    { "rt_pick", 0, 0, 1, 0 },
    { "rt_pick", 13, 0, 2, 0 },
    { "rt_pick", 21, 0, 5, 0 },
    { "rt_pick", 23, 0, 2, 0 },
    { "rt_pick", 27, 0, 3, 0 },
    { "rt_pick", 32, 0, 5, 0 },
    { "rt_pick", 33, 0, 4, 0 },
    { "rt_generic", 0, 13, 0, 0 },
    { "rt_generic", 13, 0, 77, 0 },
    { "rt_generic", 13, 13, 7, 0 },
    { "rt_generic", 7, 26, 1, 0 },
    { "rt_generic", 23, 4, 10, 0 },
    { "rt_generic", 35, 36, 0, 0 },
    { "rt_maybe", 0, 0, 1995, 0 },
    { "rt_maybe", 13, 1, 16016, 0 },
    { "rt_maybe", 25, 1, 24024, 0 },
    { "rt_maybe", 19, 3, 2040, 0 },
    { "rt_maybe", 19, 4, 1995, 0 },
    { "rt_maybe", 5, 5, 2001, 0 },
    { "rt_maybe", 14, 7, 40040, 0 },
    { "rt_try", 1, 0, 1, 0 },
    { "rt_try", 1, 1, 4, 0 },
    { "rt_try", 1, 2, 40, 0 },
    { "rt_try", 13, 3, 16, 0 },
    { "rt_find_absent", 0, 0, 1, 0 },
    { "rt_find_absent", 7, 0, 1, 0 },
    { "rt_find_absent", 30, 0, 1, 0 },
    { "rt_any_elem", 7, 0, 1, 0 },
    { "rt_any_fields", 12, 0, 3, 0 },
    { "rt_any_fields", 13, 0, 3, 0 },
    { "rt_any_fields", 14, 0, 4, 0 },
    { "rt_any_fields", 15, 0, 3, 0 },
    { "rt_any_fields", 16, 0, 3, 0 },
    { "rt_any_fields", 17, 0, 3, 0 },
    { "rt_any_fields", 18, 0, 2, 0 },
    { "rt_any_fields", 19, 0, 2, 0 },
    { "rt_any_fields", 20, 0, 2, 0 },
    { "rt_any_elem", 21, 0, 16, 0 },
    { "rt_any_elem", 22, 0, 1, 0 },
    { "rt_any_elem", 23, 0, 8, 0 },
    { "rt_any_elem", 24, 0, 8, 0 },
    { "rt_any_elem", 25, 0, 16, 0 },
    { "rt_any_elem", 26, 0, 16, 0 },
    { "rt_any_elem", 27, 0, 8, 0 },
    { "rt_any_elem", 28, 0, 6, 0 },
    { "rt_any_elem", 29, 0, 4, 0 },
    { "rt_any_fields", 30, 0, 4, 0 },
    { "rt_any_elem", 30, 0, 40, 0 },
    { "rt_any_elem", 32, 0, 8, 0 },
    { "rt_any_elem", 33, 0, 16, 0 },
    { "rt_any_elem", 34, 0, 0, 0 },
    { "rt_any_elem", 35, 0, 16, 0 },
    { "rt_any_fields", 36, 0, 3, 0 },
    { "rt_any_elem", 36, 0, 16, 0 },
    { "rt_any_fields", 0, 0, 0, TRAP_FIELDS },
    { "rt_any_elem", 0, 0, 0, TRAP_ELEM },
    { "rt_any_fields", 1, 0, 0, TRAP_FIELDS },
    { "rt_any_elem", 1, 0, 0, TRAP_ELEM },
    { "rt_any_fields", 2, 0, 0, TRAP_FIELDS },
    { "rt_any_elem", 2, 0, 0, TRAP_ELEM },
    { "rt_any_fields", 3, 0, 0, TRAP_FIELDS },
    { "rt_any_elem", 3, 0, 0, TRAP_ELEM },
    { "rt_any_fields", 4, 0, 0, TRAP_FIELDS },
    { "rt_any_elem", 4, 0, 0, TRAP_ELEM },
    { "rt_any_fields", 5, 0, 0, TRAP_FIELDS },
    { "rt_any_elem", 5, 0, 0, TRAP_ELEM },
    { "rt_any_fields", 6, 0, 0, TRAP_FIELDS },
    { "rt_any_elem", 6, 0, 0, TRAP_ELEM },
    { "rt_any_fields", 7, 0, 0, TRAP_FIELDS },
    { "rt_any_fields", 8, 0, 0, TRAP_FIELDS },
    { "rt_any_fields", 9, 0, 0, TRAP_FIELDS },
    { "rt_any_elem", 9, 0, 0, TRAP_ELEM },
    { "rt_any_fields", 10, 0, 2, 0 },
    { "rt_any_elem", 10, 0, 0, TRAP_ELEM },
    { "rt_any_fields", 11, 0, 2, 0 },
    { "rt_any_elem", 11, 0, 0, TRAP_ELEM },
    { "rt_any_elem", 12, 0, 0, TRAP_ELEM },
    { "rt_any_elem", 13, 0, 0, TRAP_ELEM },
    { "rt_any_elem", 14, 0, 0, TRAP_ELEM },
    { "rt_any_elem", 15, 0, 0, TRAP_ELEM },
    { "rt_any_elem", 16, 0, 0, TRAP_ELEM },
    { "rt_any_elem", 17, 0, 0, TRAP_ELEM },
    { "rt_any_elem", 18, 0, 0, TRAP_ELEM },
    { "rt_any_elem", 19, 0, 0, TRAP_ELEM },
    { "rt_any_elem", 20, 0, 0, TRAP_ELEM },
    { "rt_any_fields", 21, 0, 0, TRAP_FIELDS },
    { "rt_any_fields", 22, 0, 0, TRAP_FIELDS },
    { "rt_any_fields", 23, 0, 0, TRAP_FIELDS },
    { "rt_any_fields", 24, 0, 0, TRAP_FIELDS },
    { "rt_any_fields", 25, 0, 0, TRAP_FIELDS },
    { "rt_any_fields", 26, 0, 0, TRAP_FIELDS },
    { "rt_any_fields", 27, 0, 0, TRAP_FIELDS },
    { "rt_any_fields", 28, 0, 0, TRAP_FIELDS },
    { "rt_any_fields", 29, 0, 0, TRAP_FIELDS },
    { "rt_any_fields", 31, 0, 0, TRAP_FIELDS },
    { "rt_any_elem", 31, 0, 0, TRAP_ELEM },
    { "rt_any_fields", 32, 0, 2, 0 },
    { "rt_any_fields", 33, 0, 2, 0 },
    { "rt_any_fields", 34, 0, 2, 0 },
    { "rt_any_fields", 35, 0, 0, TRAP_FIELDS },
    { "rt_unknown", 0, 0, 0, TRAP_TYPE },
    { "rt_unknown", 13, 2, 0, TRAP_TYPE },
    { "rt_unknown_size", 0, 0, 0, TRAP_SIZE },
    { "rt_unknown_size", 13, 2, 0, TRAP_SIZE },
    { "rt_unknown", 0, 1, 2, 0 },
    { "rt_unknown", 13, 1, 12, 0 },
    { "rt_unknown_size", 0, 1, 8, 0 },
    { "rt_unknown_size", 13, 1, 16, 0 },
};

TEST_CASE(run_time_types)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, RUN_TIME_TYPES));
    for (size_t k = 0; k < sizeof RUN_TIME_TYPE_CASES / sizeof RUN_TIME_TYPE_CASES[0]; k++) {
        CallCase t = RUN_TIME_TYPE_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, RUN_TIME_TYPE_FUNCTIONS, sizeof RUN_TIME_TYPE_FUNCTIONS / sizeof RUN_TIME_TYPE_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const ANY_VALUE_FUNCTIONS[] = {
    "av_word", "av_large", "av_list", "av_edit", "av_global", "av_set", "av_pointer", "av_field", "av_member", "av_item", "av_count", "av_number",
    "av_nested",
};

static const CallCase ANY_VALUE_CASES[] = {
    { "av_word", 0, 0, 6789, 0 },
    { "av_large", 0, 0, 1337789820, 0 },
    { "av_word", 0, 5, 6794, 0 },
    { "av_large", 0, 5, 2698764692, 0 },
    { "av_word", 0, 18, 6807, 0 },
    { "av_large", 0, 18, 3574528974, 0 },
    { "av_word", 0, 1022, 7811, 0 },
    { "av_large", 0, 1022, 2468964410, 0 },
    { "av_word", 1, 0, 6789, 0 },
    { "av_large", 1, 0, 1894534403, 0 },
    { "av_word", 1, 5, 6794, 0 },
    { "av_large", 1, 5, 840128219, 0 },
    { "av_word", 1, 18, 6807, 0 },
    { "av_large", 1, 18, 4131273557, 0 },
    { "av_word", 1, 1022, 7043, 0 },
    { "av_large", 1, 1022, 3025708993, 0 },
    { "av_word", 2, 0, 6794, 0 },
    { "av_large", 2, 0, 3745288896, 0 },
    { "av_word", 2, 5, 6794, 0 },
    { "av_large", 2, 5, 2647765770, 0 },
    { "av_word", 2, 18, 6794, 0 },
    { "av_large", 2, 18, 3072127844, 0 },
    { "av_word", 2, 1022, 6794, 0 },
    { "av_large", 2, 1022, 1433216060, 0 },
    { "av_word", 3, 0, 6780, 0 },
    { "av_large", 3, 0, 7037, 0 },
    { "av_word", 3, 5, 6780, 0 },
    { "av_large", 3, 5, 754459149, 0 },
    { "av_word", 3, 18, 6780, 0 },
    { "av_large", 3, 18, 7037, 0 },
    { "av_word", 3, 1022, 6780, 0 },
    { "av_large", 3, 1022, 514580697, 0 },
    { "av_word", 4, 0, 6759, 0 },
    { "av_large", 4, 0, 947124546, 0 },
    { "av_word", 4, 5, 6758, 0 },
    { "av_large", 4, 5, 1504487519, 0 },
    { "av_word", 4, 18, 6758, 0 },
    { "av_large", 4, 18, 2851653534, 0 },
    { "av_word", 4, 1022, 6758, 0 },
    { "av_large", 4, 1022, 1444869062, 0 },
    { "av_word", 5, 0, 6976, 0 },
    { "av_large", 5, 0, 1581427512, 0 },
    { "av_word", 5, 5, 216292, 0 },
    { "av_large", 5, 5, 1404143149, 0 },
    { "av_word", 5, 18, 6976, 0 },
    { "av_large", 5, 18, 3855525478, 0 },
    { "av_word", 5, 1022, 6976, 0 },
    { "av_large", 5, 1022, 2890454522, 0 },
    { "av_word", 6, 0, 3295080124, 0 },
    { "av_large", 6, 0, 218822110, 0 },
    { "av_word", 6, 5, 3295080124, 0 },
    { "av_large", 6, 5, 2474910669, 0 },
    { "av_word", 6, 18, 1287503470, 0 },
    { "av_large", 6, 18, 3239661664, 0 },
    { "av_word", 6, 1022, 1287503470, 0 },
    { "av_large", 6, 1022, 2134097100, 0 },
    { "av_word", 7, 0, 7027428, 0 },
    { "av_large", 7, 0, 1337789820, 0 },
    { "av_word", 7, 5, 7027428, 0 },
    { "av_large", 7, 5, 2698764692, 0 },
    { "av_word", 7, 18, 7027428, 0 },
    { "av_large", 7, 18, 3574528974, 0 },
    { "av_word", 7, 1022, 7027428, 0 },
    { "av_large", 7, 1022, 2468964410, 0 },
    { "av_word", 8, 0, 2152948392, 0 },
    { "av_large", 8, 0, 152322462, 0 },
    { "av_word", 8, 5, 2152948392, 0 },
    { "av_large", 8, 5, 2890912171, 0 },
    { "av_word", 8, 18, 2152948392, 0 },
    { "av_large", 8, 18, 910046668, 0 },
    { "av_word", 8, 1022, 2152948392, 0 },
    { "av_large", 8, 1022, 1178983264, 0 },
    { "av_word", 9, 0, 6820, 0 },
    { "av_large", 9, 0, 3440009187, 0 },
    { "av_word", 9, 5, 6840, 0 },
    { "av_large", 9, 5, 4058947787, 0 },
    { "av_word", 9, 18, 6892, 0 },
    { "av_large", 9, 18, 1718548561, 0 },
    { "av_word", 9, 1022, 10908, 0 },
    { "av_large", 9, 1022, 3948815461, 0 },
    { "av_word", 10, 0, 224184074, 0 },
    { "av_large", 10, 0, 825314411, 0 },
    { "av_word", 10, 5, 3596058547, 0 },
    { "av_large", 10, 5, 1791098626, 0 },
    { "av_word", 10, 18, 3239287710, 0 },
    { "av_large", 10, 18, 2996286780, 0 },
    { "av_word", 10, 1022, 4150040470, 0 },
    { "av_large", 10, 1022, 1733435560, 0 },
    { "av_word", 11, 0, 16783505, 0 },
    { "av_large", 11, 0, 649552284, 0 },
    { "av_word", 11, 5, 16783510, 0 },
    { "av_large", 11, 5, 649552289, 0 },
    { "av_word", 11, 18, 16783523, 0 },
    { "av_large", 11, 18, 649552302, 0 },
    { "av_word", 11, 1022, 7311, 0 },
    { "av_large", 11, 1022, 649552410, 0 },
    { "av_word", 12, 0, 6789, 0 },
    { "av_large", 12, 0, 2548188772, 0 },
    { "av_word", 12, 5, 7174, 0 },
    { "av_large", 12, 5, 2548193582, 0 },
    { "av_word", 12, 18, 8175, 0 },
    { "av_large", 12, 18, 2548206088, 0 },
    { "av_word", 12, 1022, 19947, 0 },
    { "av_large", 12, 1022, 2549171936, 0 },
    { "av_word", 13, 0, 16784004, 0 },
    { "av_large", 13, 0, 2449846513, 0 },
    { "av_word", 13, 5, 16784004, 0 },
    { "av_large", 13, 5, 2449846513, 0 },
    { "av_word", 13, 18, 16784004, 0 },
    { "av_large", 13, 18, 2449846513, 0 },
    { "av_word", 13, 1022, 16784004, 0 },
    { "av_large", 13, 1022, 7027428, 0 },
    { "av_word", 14, 0, 2449846513, 0 },
    { "av_large", 14, 0, 6976, 0 },
    { "av_word", 14, 5, 3106288717, 0 },
    { "av_large", 14, 5, 871148026, 0 },
    { "av_word", 14, 18, 2449846513, 0 },
    { "av_large", 14, 18, 6976, 0 },
    { "av_word", 14, 1022, 2449846513, 0 },
    { "av_large", 14, 1022, 6976, 0 },
    { "av_word", 15, 0, 16783005, 0 },
    { "av_large", 15, 0, 3244363668, 0 },
    { "av_word", 15, 5, 16783010, 0 },
    { "av_large", 15, 5, 3244363668, 0 },
    { "av_word", 15, 18, 16783023, 0 },
    { "av_large", 15, 18, 3244363668, 0 },
    { "av_word", 15, 1022, 6811, 0 },
    { "av_large", 15, 1022, 3244363668, 0 },
    { "av_list", 0, 0, 0, 0 },
    { "av_list", 0, 3, 0, 0 },
    { "av_list", 0, 9, 0, 0 },
    { "av_list", 1, 0, 1023, 0 },
    { "av_list", 1, 3, 1026, 0 },
    { "av_list", 1, 9, 1032, 0 },
    { "av_list", 2, 0, 2744996996, 0 },
    { "av_list", 2, 3, 1992008730, 0 },
    { "av_list", 2, 9, 217567969, 0 },
    { "av_list", 3, 0, 4147209075, 0 },
    { "av_list", 3, 3, 3732071465, 0 },
    { "av_list", 3, 9, 672630383, 0 },
    { "av_list", 4, 0, 20820671, 0 },
    { "av_list", 4, 3, 23612760, 0 },
    { "av_list", 4, 9, 21312036, 0 },
    { "av_list", 5, 0, 2246818286, 0 },
    { "av_list", 5, 3, 3530398426, 0 },
    { "av_list", 5, 9, 1004450406, 0 },
    { "av_list", 6, 0, 1410511589, 0 },
    { "av_list", 6, 3, 1776851906, 0 },
    { "av_list", 6, 9, 2560086716, 0 },
    { "av_list", 7, 0, 1364214943, 0 },
    { "av_list", 7, 3, 2824768440, 0 },
    { "av_list", 7, 9, 524345476, 0 },
    { "av_edit", 0, 0, 3298340677, 0 },
    { "av_edit", 0, 1, 2288907525, 0 },
    { "av_edit", 0, 2, 683081646, 0 },
    { "av_edit", 0, 126, 3867052361, 0 },
    { "av_edit", 5, 0, 770390040, 0 },
    { "av_edit", 5, 1, 3467309442, 0 },
    { "av_edit", 5, 2, 1696514881, 0 },
    { "av_edit", 5, 126, 2409243164, 0 },
    { "av_edit", 300, 0, 2606616173, 0 },
    { "av_edit", 300, 1, 3289320965, 0 },
    { "av_edit", 300, 2, 2808751062, 0 },
    { "av_edit", 300, 126, 4245469297, 0 },
    { "av_global", 0, 0, 2038742903, 0 },
    { "av_global", 0, 8, 3105032839, 0 },
    { "av_global", 1, 0, 1867067530, 0 },
    { "av_global", 1, 8, 4293018522, 0 },
    { "av_set", 0, 0, -6937, 0 },
    { "av_set", 0, 1, -6936, 0 },
    { "av_set", 0, 7, -6930, 0 },
    { "av_set", 1, 0, -6937, 0 },
    { "av_set", 1, 1, -6837, 0 },
    { "av_set", 1, 2, -6737, 0 },
    { "av_set", 1, 7, -6237, 0 },
    { "av_set", 1, 8, -6137, 0 },
    { "av_set", 1, -1, -7037, 0 },
    { "av_set", 1, 127, 5763, 0 },
    { "av_set", 1, -128, -19737, 0 },
    { "av_set", 2, 0, 63, 0 },
    { "av_set", 2, 1, 1063, 0 },
    { "av_set", 2, 2, 2063, 0 },
    { "av_set", 2, 7, 7063, 0 },
    { "av_set", 2, 8, 8063, 0 },
    { "av_set", 2, -1, -937, 0 },
    { "av_set", 2, 127, 127063, 0 },
    { "av_set", 2, 128, 128063, 0 },
    { "av_set", 2, -128, -127937, 0 },
    { "av_set", 2, -129, -128937, 0 },
    { "av_set", 2, 255, 255063, 0 },
    { "av_set", 2, -256, -255937, 0 },
    { "av_set", 3, 0, -6937, 0 },
    { "av_set", 3, 1, -6936, 0 },
    { "av_set", 3, 2, -6935, 0 },
    { "av_set", 3, 7, -6930, 0 },
    { "av_set", 3, 8, -6929, 0 },
    { "av_set", 3, 127, -6810, 0 },
    { "av_set", 3, 128, -6809, 0 },
    { "av_set", 3, 255, -6682, 0 },
    { "av_set", 3, 256, -6681, 0 },
    { "av_set", 3, 4294967295, 4294960358, 0 },
    { "av_pointer", 1, 44, 44, 0 },
    { "av_field", 0, 0, 0, 0 },
    { "av_member", 0, 0, 217, 0 },
    { "av_member", 1, 1, 6790, 0 },
    { "av_member", 2, 2, 3017972158, 0 },
    { "av_member", 3, 3, 2251165914, 0 },
    { "av_item", 0, 0, 34, 0 },
    { "av_item", 0, 1, 35, 0 },
    { "av_item", 0, 2, 36, 0 },
    { "av_item", 1, 0, 25, 0 },
    { "av_item", 1, 1, 26, 0 },
    { "av_count", 0, 6, 3, 0 },
    { "av_number", 1, 77, 77, 0 },
    { "av_number", 2, 77, 7, 0 },
    { "av_number", 4, 77, 77, 0 },
    { "av_nested", 0, 0, 210462, 0 },
    { "av_nested", 0, 3, 210555, 0 },
    { "av_nested", 0, 1000, 241462, 0 },
    { "av_nested", 1, 0, 1420795521, 0 },
    { "av_nested", 1, 3, 1551085748, 0 },
    { "av_nested", 1, 1000, 335124585, 0 },
    { "av_nested", 2, 0, 3765001066, 0 },
    { "av_nested", 2, 3, 3735955306, 0 },
    { "av_nested", 2, 1000, 3735969504, 0 },
    { "av_nested", 3, 0, 4204132352, 0 },
    { "av_nested", 3, 3, 918229802, 0 },
    { "av_nested", 3, 1000, 613104408, 0 },
    { "av_set", 0, 2, 0, TRAP_SET_NUMBER },
    { "av_set", 0, 8, 0, TRAP_SET_NUMBER },
    { "av_set", 0, -1, 0, TRAP_SET_NUMBER },
    { "av_set", 0, 127, 0, TRAP_SET_NUMBER },
    { "av_set", 0, 128, 0, TRAP_SET_NUMBER },
    { "av_set", 0, -128, 0, TRAP_SET_NUMBER },
    { "av_set", 0, -129, 0, TRAP_SET_NUMBER },
    { "av_set", 0, 255, 0, TRAP_SET_NUMBER },
    { "av_set", 0, 256, 0, TRAP_SET_NUMBER },
    { "av_set", 0, -256, 0, TRAP_SET_NUMBER },
    { "av_set", 0, -257, 0, TRAP_SET_NUMBER },
    { "av_set", 0, 4294967295, 0, TRAP_SET_NUMBER },
    { "av_set", 0, 4294967296, 0, TRAP_SET_NUMBER },
    { "av_set", 0, 4611686018427387904, 0, TRAP_SET_NUMBER },
    { "av_set", 0, -4611686018427387904, 0, TRAP_SET_NUMBER },
    { "av_set", 1, 128, 0, TRAP_SET_NUMBER },
    { "av_set", 1, -129, 0, TRAP_SET_NUMBER },
    { "av_set", 1, 255, 0, TRAP_SET_NUMBER },
    { "av_set", 1, 256, 0, TRAP_SET_NUMBER },
    { "av_set", 1, -256, 0, TRAP_SET_NUMBER },
    { "av_set", 1, -257, 0, TRAP_SET_NUMBER },
    { "av_set", 1, 4294967295, 0, TRAP_SET_NUMBER },
    { "av_set", 1, 4294967296, 0, TRAP_SET_NUMBER },
    { "av_set", 1, 4611686018427387904, 0, TRAP_SET_NUMBER },
    { "av_set", 1, -4611686018427387904, 0, TRAP_SET_NUMBER },
    { "av_set", 2, 256, 0, TRAP_SET_NUMBER },
    { "av_set", 2, -257, 0, TRAP_SET_NUMBER },
    { "av_set", 2, 4294967295, 0, TRAP_SET_NUMBER },
    { "av_set", 2, 4294967296, 0, TRAP_SET_NUMBER },
    { "av_set", 2, 4611686018427387904, 0, TRAP_SET_NUMBER },
    { "av_set", 2, -4611686018427387904, 0, TRAP_SET_NUMBER },
    { "av_set", 3, -1, 0, TRAP_SET_NUMBER },
    { "av_set", 3, -128, 0, TRAP_SET_NUMBER },
    { "av_set", 3, -129, 0, TRAP_SET_NUMBER },
    { "av_set", 3, -256, 0, TRAP_SET_NUMBER },
    { "av_set", 3, -257, 0, TRAP_SET_NUMBER },
    { "av_set", 3, 4294967296, 0, TRAP_SET_NUMBER },
    { "av_set", 3, 4611686018427387904, 0, TRAP_SET_NUMBER },
    { "av_set", 3, -4611686018427387904, 0, TRAP_SET_NUMBER },
    { "av_pointer", 0, 44, 0, TRAP_POINTER },
    { "av_pointer", 2, 44, 0, TRAP_POINTER },
    { "av_pointer", 3, 44, 0, TRAP_POINTER },
    { "av_pointer", 4, 44, 0, TRAP_POINTER },
    { "av_field", 0, 1, 0, TRAP_FIELD },
    { "av_field", 1, 0, 0, TRAP_FIELD },
    { "av_field", 1, 1, 0, TRAP_FIELD },
    { "av_field", 2, 0, 0, TRAP_FIELD },
    { "av_field", 2, 1, 0, TRAP_FIELD },
    { "av_field", 3, 0, 0, TRAP_FIELD },
    { "av_field", 3, 1, 0, TRAP_FIELD },
    { "av_field", 4, 0, 0, TRAP_FIELD },
    { "av_field", 4, 1, 0, TRAP_FIELD },
    { "av_member", 0, 1, 0, TRAP_FIELD },
    { "av_member", 0, 2, 0, TRAP_FIELD },
    { "av_member", 0, 3, 0, TRAP_FIELD },
    { "av_member", 1, 0, 0, TRAP_FIELD },
    { "av_member", 1, 2, 0, TRAP_FIELD },
    { "av_member", 1, 3, 0, TRAP_FIELD },
    { "av_member", 2, 0, 0, TRAP_FIELD },
    { "av_member", 2, 1, 0, TRAP_FIELD },
    { "av_member", 2, 3, 0, TRAP_FIELD },
    { "av_member", 3, 0, 0, TRAP_FIELD },
    { "av_member", 3, 1, 0, TRAP_FIELD },
    { "av_member", 3, 2, 0, TRAP_FIELD },
    { "av_item", 0, 3, 0, TRAP_ITEM },
    { "av_item", 0, -1, 0, TRAP_ITEM },
    { "av_item", 0, 1152921504606846976, 0, TRAP_ITEM },
    { "av_item", 1, 2, 0, TRAP_ITEM },
    { "av_item", 1, 3, 0, TRAP_ITEM },
    { "av_item", 1, -1, 0, TRAP_ITEM },
    { "av_item", 1, 1152921504606846976, 0, TRAP_ITEM },
    { "av_count", 1, 6, 0, TRAP_COUNT },
    { "av_count", 3, 6, 0, TRAP_COUNT },
    { "av_number", 0, 77, 0, TRAP_NUMBER },
    { "av_number", 3, 77, 0, TRAP_NUMBER },
};

TEST_CASE(any_values)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, ANY_VALUES));
    for (size_t k = 0; k < sizeof ANY_VALUE_CASES / sizeof ANY_VALUE_CASES[0]; k++) {
        CallCase t = ANY_VALUE_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, ANY_VALUE_FUNCTIONS, sizeof ANY_VALUE_FUNCTIONS / sizeof ANY_VALUE_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const PASSED_LIST_FUNCTIONS[] = {
    "pl_slice", "pl_wrap", "pl_call", "pl_large", "pl_write", "pl_generic", "pl_choose", "pl_branch", "pl_anys", "pl_method", "pl_recursive",
    "pl_checked", "pl_order", "pl_list", "pl_range",
};

static const CallCase PASSED_LIST_CASES[] = {
    { "pl_slice", 0, 0, 29791, 0 },
    { "pl_slice", 1, 2, 1890114, 0 },
    { "pl_slice", 4, 8, 90975, 0 },
    { "pl_slice", -8, -6, 1584097, 0 },
    { "pl_slice", 4611686018427387907, 4, 125191, 0 },
    { "pl_slice", INT64_MIN, 6, 1887697, 0 },
    { "pl_wrap", 0, 0, 30563, 0 },
    { "pl_wrap", 1, 2, 63431, 0 },
    { "pl_wrap", 4, 8, 161507, 0 },
    { "pl_wrap", -8, -6, 7520041, 0 },
    { "pl_wrap", 4611686018427387907, 4, 126861, 0 },
    { "pl_wrap", INT64_MIN, 6, 35045, 0 },
    { "pl_call", 0, 0, 88719490, 0 },
    { "pl_call", 1, 2, 88681573, 0 },
    { "pl_call", 4, 8, 88655886, 0 },
    { "pl_call", -8, -6, 88725892, 0 },
    { "pl_call", 4611686018427387907, 4, 88726531, 0 },
    { "pl_call", INT64_MIN, 6, 88725232, 0 },
    { "pl_large", 0, 0, 1595555778, 0 },
    { "pl_large", 1, 2, 922225088, 0 },
    { "pl_large", 4, 8, 1261059266, 0 },
    { "pl_large", -8, -6, 2064310053, 0 },
    { "pl_large", 4611686018427387907, 4, 977199973, 0 },
    { "pl_large", INT64_MIN, 6, 1597429541, 0 },
    { "pl_write", 0, 0, 10, 0 },
    { "pl_write", 1, 2, 2056, 0 },
    { "pl_write", 4, 8, 8194, 0 },
    { "pl_write", -8, -6, 4294951558, 0 },
    { "pl_write", 4611686018427387907, 4, 6024, 0 },
    { "pl_write", INT64_MIN, 6, 382, 0 },
    { "pl_generic", 0, 0, 2920, 0 },
    { "pl_generic", 1, 2, 5865, 0 },
    { "pl_generic", 4, 8, 14702, 0 },
    { "pl_generic", -8, -6, 50970, 0 },
    { "pl_generic", 4611686018427387907, 4, 9830, 0 },
    { "pl_generic", INT64_MIN, 6, 8686, 0 },
    { "pl_choose", 0, 0, 947656702, 0 },
    { "pl_choose", 1, 2, 947656702, 0 },
    { "pl_choose", 4, 8, 947656702, 0 },
    { "pl_choose", -8, -6, 947656702, 0 },
    { "pl_choose", 4611686018427387907, 4, 947656702, 0 },
    { "pl_choose", INT64_MIN, 6, 947656702, 0 },
    { "pl_branch", 0, 0, 30057, 0 },
    { "pl_branch", 1, 2, 992, 0 },
    { "pl_branch", 4, 8, 1027, 0 },
    { "pl_branch", -8, -6, 705, 0 },
    { "pl_branch", 4611686018427387907, 4, 33820, 0 },
    { "pl_branch", INT64_MIN, 6, 965, 0 },
    { "pl_anys", 0, 0, 2105453607, 0 },
    { "pl_anys", 1, 2, 1296138726, 0 },
    { "pl_anys", 4, 8, 3163161283, 0 },
    { "pl_anys", -8, -6, 246152717, 0 },
    { "pl_anys", 4611686018427387907, 4, 486855494, 0 },
    { "pl_anys", INT64_MIN, 6, 3972381057, 0 },
    { "pl_method", 0, 0, 1622046214, 0 },
    { "pl_method", 1, 2, 2917688515, 0 },
    { "pl_method", 4, 8, 2509648122, 0 },
    { "pl_method", -8, -6, 2424908810, 0 },
    { "pl_method", 4611686018427387907, 4, 2416379457, 0 },
    { "pl_method", INT64_MIN, 6, 2309892602, 0 },
    { "pl_recursive", 0, 0, 1, 0 },
    { "pl_recursive", 1, 2, 2947, 0 },
    { "pl_recursive", 4, 8, 1, 0 },
    { "pl_recursive", -8, -6, 2660, 0 },
    { "pl_recursive", 4611686018427387907, 4, 98242, 0 },
    { "pl_recursive", INT64_MIN, 6, 193384, 0 },
    { "pl_checked", 0, 0, 961, 0 },
    { "pl_checked", 1, 2, 64, 0 },
    { "pl_checked", 4, 8, 1097, 0 },
    { "pl_checked", -8, -6, -719, 0 },
    { "pl_checked", 4611686018427387907, 4, 66, 0 },
    { "pl_checked", INT64_MIN, 6, -9223372036854774847, 0 },
    { "pl_order", 0, 0, 28615, 0 },
    { "pl_order", 1, 2, 58342, 0 },
    { "pl_order", 4, 8, 163395, 0 },
    { "pl_order", -8, -6, -2078035515, 0 },
    { "pl_order", 4611686018427387907, 4, 129582, 0 },
    { "pl_order", INT64_MIN, 6, 28609, 0 },
    { "pl_list", 0, 0, 1, 0 },
    { "pl_list", 1, 2, 1023, 0 },
    { "pl_list", 4, 8, 1, 0 },
    { "pl_list", -8, -6, 451, 0 },
    { "pl_list", 4611686018427387907, 4, 1106173, 0 },
    { "pl_list", INT64_MIN, 6, 889475911, 0 },
    { "pl_range", 0, 0, 29955, 0 },
    { "pl_range", 1, 2, 40, 0 },
    { "pl_range", 4, 8, 0, TRAP_BOUNDS },
    { "pl_range", -8, -6, 0, TRAP_BOUNDS },
    { "pl_range", 4611686018427387907, 4, 0, TRAP_BOUNDS },
    { "pl_range", INT64_MIN, 6, 0, TRAP_BOUNDS },
};

TEST_CASE(passed_lists)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, PASSED_LISTS));
    for (size_t k = 0; k < sizeof PASSED_LIST_CASES / sizeof PASSED_LIST_CASES[0]; k++) {
        CallCase t = PASSED_LIST_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, PASSED_LIST_FUNCTIONS, sizeof PASSED_LIST_FUNCTIONS / sizeof PASSED_LIST_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const ERROR_NAME_FUNCTIONS[] = {
    "en_written", "en_inferred", "en_rest", "en_stored", "en_fields", "en_numbers", "en_generic", "en_early_too", "en_part",
};

static const CallCase ERROR_NAME_CASES[] = {
    { "en_written", 0, 0, 2812259909, 0 },
    { "en_written", 1, 2, 3801854742, 0 },
    { "en_written", 2, 1, 4237863, 0 },
    { "en_written", 3, 5, 3, 0 },
    { "en_written", 4, 8, 2812259909, 0 },
    { "en_written", 5, 6, 3801854742, 0 },
    { "en_written", 6, 7, 4237863, 0 },
    { "en_written", 7, 3, 3, 0 },
    { "en_written", -8, -6, 2812259909, 0 },
    { "en_written", 4611686018427387907, 4, 3, 0 },
    { "en_written", INT64_MIN, 6, 2812259909, 0 },
    { "en_inferred", 0, 0, 2812259909, 0 },
    { "en_inferred", 1, 2, 4237863, 0 },
    { "en_inferred", 2, 1, 3801854742, 0 },
    { "en_inferred", 3, 5, 3824950445, 0 },
    { "en_inferred", 4, 8, 2812259909, 0 },
    { "en_inferred", 5, 6, 2828357551, 0 },
    { "en_inferred", 6, 7, 7, 0 },
    { "en_inferred", 7, 3, 3, 0 },
    { "en_inferred", -8, -6, 4237863, 0 },
    { "en_inferred", 4611686018427387907, 4, 4, 0 },
    { "en_inferred", INT64_MIN, 6, 2828357551, 0 },
    { "en_rest", 0, 0, 2812259913, 0 },
    { "en_rest", 1, 2, 4237867, 0 },
    { "en_rest", 2, 1, -5, 0 },
    { "en_rest", 3, 5, 3824950449, 0 },
    { "en_rest", 4, 8, 2812259913, 0 },
    { "en_rest", 5, 6, 2828357555, 0 },
    { "en_rest", 6, 7, 7, 0 },
    { "en_rest", 7, 3, 3, 0 },
    { "en_rest", -8, -6, 4237867, 0 },
    { "en_rest", 4611686018427387907, 4, 4, 0 },
    { "en_rest", INT64_MIN, 6, 2828357555, 0 },
    { "en_stored", 0, 0, 2954953388, 0 },
    { "en_stored", 1, 2, 1236458979, 0 },
    { "en_stored", 2, 1, 2562826961, 0 },
    { "en_stored", 3, 5, 1785363515, 0 },
    { "en_stored", 4, 8, 202591936, 0 },
    { "en_stored", 5, 6, 2025192551, 0 },
    { "en_stored", 6, 7, 1977661165, 0 },
    { "en_stored", 7, 3, 3807062110, 0 },
    { "en_stored", -8, -6, 2779864348, 0 },
    { "en_stored", 4611686018427387907, 4, 1368152071, 0 },
    { "en_stored", INT64_MIN, 6, 403757624, 0 },
    { "en_fields", 0, 0, 995555506, 0 },
    { "en_fields", 1, 2, 2772105830, 0 },
    { "en_fields", 2, 1, 3523488588, 0 },
    { "en_fields", 3, 5, 995555506, 0 },
    { "en_fields", 4, 8, 3885699342, 0 },
    { "en_fields", 5, 6, 1816791742, 0 },
    { "en_fields", 6, 7, 2772105830, 0 },
    { "en_fields", 7, 3, 3885699342, 0 },
    { "en_fields", -8, -6, 995555506, 0 },
    { "en_fields", 4611686018427387907, 4, 995555506, 0 },
    { "en_fields", INT64_MIN, 6, 995555506, 0 },
    { "en_numbers", 0, 0, 9, 0 },
    { "en_numbers", 1, 2, 9, 0 },
    { "en_numbers", 2, 1, 9, 0 },
    { "en_numbers", 3, 5, 9, 0 },
    { "en_numbers", 4, 8, 9, 0 },
    { "en_numbers", 5, 6, 9, 0 },
    { "en_numbers", 6, 7, 9, 0 },
    { "en_numbers", 7, 3, 9, 0 },
    { "en_numbers", -8, -6, 9, 0 },
    { "en_numbers", 4611686018427387907, 4, 9, 0 },
    { "en_numbers", INT64_MIN, 6, 9, 0 },
    { "en_generic", 0, 0, 995555501, 0 },
    { "en_generic", 1, 2, 248103616, 0 },
    { "en_generic", 2, 1, 995555501, 0 },
    { "en_generic", 3, 5, 248103616, 0 },
    { "en_generic", 4, 8, 995555501, 0 },
    { "en_generic", 5, 6, 248103616, 0 },
    { "en_generic", 6, 7, 995555501, 0 },
    { "en_generic", 7, 3, 3, 0 },
    { "en_generic", -8, -6, 995555501, 0 },
    { "en_generic", 4611686018427387907, 4, 4, 0 },
    { "en_generic", INT64_MIN, 6, 995555501, 0 },
    { "en_early_too", 0, 0, 2812259909, 0 },
    { "en_early_too", 1, 2, 4237863, 0 },
    { "en_early_too", 2, 1, 3801854742, 0 },
    { "en_early_too", 3, 5, 3824950445, 0 },
    { "en_early_too", 4, 8, 2812259909, 0 },
    { "en_early_too", 5, 6, 2828357551, 0 },
    { "en_early_too", 6, 7, 7, 0 },
    { "en_early_too", 7, 3, 3, 0 },
    { "en_early_too", -8, -6, 4237863, 0 },
    { "en_early_too", 4611686018427387907, 4, 4, 0 },
    { "en_early_too", INT64_MIN, 6, 2828357551, 0 },
    { "en_part", 0, 0, 0, TRAP_FIELD },
    { "en_part", 1, 2, 0, TRAP_FIELD },
    { "en_part", 2, 1, 0, TRAP_FIELD },
    { "en_part", 3, 5, 3, 0 },
    { "en_part", 4, 8, 0, TRAP_FIELD },
    { "en_part", 5, 6, 0, TRAP_FIELD },
    { "en_part", 6, 7, 0, TRAP_FIELD },
    { "en_part", 7, 3, 3, 0 },
    { "en_part", -8, -6, 0, TRAP_FIELD },
    { "en_part", 4611686018427387907, 4, 3, 0 },
    { "en_part", INT64_MIN, 6, 0, TRAP_FIELD },
};

TEST_CASE(error_names)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, ERROR_NAMES));
    for (size_t k = 0; k < sizeof ERROR_NAME_CASES / sizeof ERROR_NAME_CASES[0]; k++) {
        CallCase t = ERROR_NAME_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, ERROR_NAME_FUNCTIONS, sizeof ERROR_NAME_FUNCTIONS / sizeof ERROR_NAME_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const STRING_ORDER_FUNCTIONS[] = { "so1", "so2", "so3", "so4", "so5", "so6", "so7" };

static const CallCase STRING_ORDER_CASES[] = {
    { "so1", 1, 2, 145626, 0 },
    { "so1", 6, 4, 182490, 0 },
    { "so1", 3, 3, 108762, 0 },
    { "so1", -5, 12, 183066, 0 },
    { "so1", 500, 77, 146202, 0 },
    { "so1", 1099511627776, -1, 145050, 0 },
    { "so1", 9, 26, 146202, 0 },
    { "so1", 14, 1, 182490, 0 },
    { "so2", 1, 2, 1225926930, 0 },
    { "so2", 6, 4, 185729298, 0 },
    { "so2", 3, 3, 420616466, 0 },
    { "so2", -5, 12, 151914763, 0 },
    { "so2", 500, 77, 17959183, 0 },
    { "so2", 1099511627776, -1, 2299595026, 0 },
    { "so2", 9, 26, 155322658, 0 },
    { "so2", 14, 1, 152193298, 0 },
    { "so3", 1, 2, 251205117, 0 },
    { "so3", 6, 4, 87310592, 0 },
    { "so3", 3, 3, 101288120, 0 },
    { "so3", -5, 12, 43194168, 0 },
    { "so3", 500, 77, 37217275, 0 },
    { "so3", 1099511627776, -1, 284382898, 0 },
    { "so3", 9, 26, 100433016, 0 },
    { "so3", 14, 1, 84000305, 0 },
    { "so4", 1, 2, 3240, 0 },
    { "so4", 6, 4, 3261, 0 },
    { "so4", 3, 3, 2927, 0 },
    { "so4", -5, 12, 3176, 0 },
    { "so4", 500, 77, 3240, 0 },
    { "so4", 1099511627776, -1, 3560, 0 },
    { "so4", 9, 26, 3240, 0 },
    { "so4", 14, 1, 3240, 0 },
    { "so5", 1, 2, 151, 0 },
    { "so5", 6, 4, 162, 0 },
    { "so5", 3, 3, 207, 0 },
    { "so5", -5, 12, 39, 0 },
    { "so5", 500, 77, 151, 0 },
    { "so5", 1099511627776, -1, 151, 0 },
    { "so5", 9, 26, 146, 0 },
    { "so5", 14, 1, 167, 0 },
    { "so6", 1, 2, 13304, 0 },
    { "so6", 6, 4, 11984, 0 },
    { "so6", 3, 3, 224, 0 },
    { "so6", -5, 12, 23384, 0 },
    { "so6", 500, 77, 1304, 0 },
    { "so6", 1099511627776, -1, 1304, 0 },
    { "so6", 9, 26, 1304, 0 },
    { "so6", 14, 1, 11984, 0 },
    { "so7", 1, 2, 1, 0 },
    { "so7", 6, 4, 6, 0 },
    { "so7", 3, 3, 303, 0 },
    { "so7", -5, 12, 11, 0 },
    { "so7", 500, 77, 4, 0 },
    { "so7", 1099511627776, -1, 0, 0 },
    { "so7", 9, 26, 9, 0 },
    { "so7", 14, 1, 2, 0 },
};

TEST_CASE(string_orders)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, STRING_ORDERS));
    for (size_t k = 0; k < sizeof STRING_ORDER_CASES / sizeof STRING_ORDER_CASES[0]; k++) {
        CallCase t = STRING_ORDER_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, STRING_ORDER_FUNCTIONS, sizeof STRING_ORDER_FUNCTIONS / sizeof STRING_ORDER_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const LOCAL_CONSTANT_FUNCTIONS[] = { "lc1", "lc2", "lc3", "lc4", "lc5", "lc6", "lc7", "lc8" };

static const CallCase LOCAL_CONSTANT_CASES[] = {
    { "lc1", 0, 0, 53, 0 },
    { "lc1", 5, 1, 89, 0 },
    { "lc1", 77, 3, 533, 0 },
    { "lc1", 12, -6, 1625, 0 },
    { "lc1", 3, 9, 125, 0 },
    { "lc1", -4, 5, 1595, 0 },
    { "lc1", 1000000, 2, 449, 0 },
    { "lc2", 0, 0, 2249, 0 },
    { "lc2", 5, 1, 2254, 0 },
    { "lc2", 77, 3, 2286, 0 },
    { "lc2", 12, -6, 2265, 0 },
    { "lc2", 3, 9, 2262, 0 },
    { "lc2", -4, 5, 2277, 0 },
    { "lc2", 1000000, 2, 2265, 0 },
    { "lc3", 0, 0, 20, 0 },
    { "lc3", 5, 1, 170, 0 },
    { "lc3", 77, 3, 200, 0 },
    { "lc3", 12, -6, 158, 0 },
    { "lc3", 3, 9, 116, 0 },
    { "lc3", -4, 5, 203, 0 },
    { "lc3", 1000000, 2, 50, 0 },
    { "lc4", 0, 0, 20, 0 },
    { "lc4", 5, 1, 62, 0 },
    { "lc4", 77, 3, 194, 0 },
    { "lc4", 12, -6, 2152, 0 },
    { "lc4", 3, 9, 62, 0 },
    { "lc4", -4, 5, 1134, 0 },
    { "lc4", 1000000, 2, 600, 0 },
    { "lc5", 0, 0, 3201, 0 },
    { "lc5", 5, 1, 30104, 0 },
    { "lc5", 77, 3, 30204, 0 },
    { "lc5", 12, -6, 30203, 0 },
    { "lc5", 3, 9, 3102, 0 },
    { "lc5", -4, 5, 3103, 0 },
    { "lc5", 1000000, 2, 30201, 0 },
    { "lc6", 0, 0, 163, 0 },
    { "lc6", 5, 1, 194, 0 },
    { "lc6", 77, 3, 212, 0 },
    { "lc6", 12, -6, 185, 0 },
    { "lc6", 3, 9, 192, 0 },
    { "lc6", -4, 5, 249, 0 },
    { "lc6", 1000000, 2, 194, 0 },
    { "lc7", 0, 0, 40014, 0 },
    { "lc7", 5, 1, 78019, 0 },
    { "lc7", 77, 3, 78091, 0 },
    { "lc7", 12, -6, 40026, 0 },
    { "lc7", 3, 9, 46017, 0 },
    { "lc7", -4, 5, 47034, 0 },
    { "lc7", 1000000, 2, 42590, 0 },
    { "lc8", 0, 0, 0, 0 },
    { "lc8", 5, 1, 689, 0 },
    { "lc8", 77, 3, 677, 0 },
    { "lc8", 12, -6, 652, 0 },
    { "lc8", 3, 9, 633, 0 },
    { "lc8", -4, 5, 64, 0 },
    { "lc8", 1000000, 2, 0, 0 },
};

TEST_CASE(local_constants)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, LOCAL_CONSTANTS));
    for (size_t k = 0; k < sizeof LOCAL_CONSTANT_CASES / sizeof LOCAL_CONSTANT_CASES[0]; k++) {
        CallCase t = LOCAL_CONSTANT_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, LOCAL_CONSTANT_FUNCTIONS, sizeof LOCAL_CONSTANT_FUNCTIONS / sizeof LOCAL_CONSTANT_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const EQUAL_ARRAY_FUNCTIONS[] = { "ae1", "ae2", "ae3", "ae4", "ae5", "ae6", "ae7", "ae8", "ae9", "ae10" };

static const CallCase EQUAL_ARRAY_CASES[] = {
    { "ae1", 0, 0, 13, 0 },
    { "ae1", 1, 1, 9, 0 },
    { "ae1", 1, 0, 2, 0 },
    { "ae1", 2, 3, 2, 0 },
    { "ae1", 7, 7, 9, 0 },
    { "ae1", 8, 15, 6, 0 },
    { "ae1", 12, 4, 13, 0 },
    { "ae1", -1, -1, 9, 0 },
    { "ae1", -3, 5, 9, 0 },
    { "ae2", 0, 0, 13, 0 },
    { "ae2", 1, 1, 13, 0 },
    { "ae2", 1, 0, 6, 0 },
    { "ae2", 2, 3, 6, 0 },
    { "ae2", 7, 7, 13, 0 },
    { "ae2", 8, 15, 6, 0 },
    { "ae2", 12, 4, 10, 0 },
    { "ae2", -1, -1, 13, 0 },
    { "ae2", -3, 5, 10, 0 },
    { "ae3", 0, 0, 13, 0 },
    { "ae3", 1, 1, 13, 0 },
    { "ae3", 1, 0, 6, 0 },
    { "ae3", 2, 3, 6, 0 },
    { "ae3", 7, 7, 13, 0 },
    { "ae3", 8, 15, 2, 0 },
    { "ae3", 12, 4, 2, 0 },
    { "ae3", -1, -1, 13, 0 },
    { "ae3", -3, 5, 2, 0 },
    { "ae4", 0, 0, 13, 0 },
    { "ae4", 1, 1, 13, 0 },
    { "ae4", 1, 0, 10, 0 },
    { "ae4", 2, 3, 10, 0 },
    { "ae4", 7, 7, 14, 0 },
    { "ae4", 8, 15, 10, 0 },
    { "ae4", 12, 4, 14, 0 },
    { "ae4", -1, -1, 14, 0 },
    { "ae4", -3, 5, 14, 0 },
    { "ae5", 0, 0, 13, 0 },
    { "ae5", 1, 1, 5, 0 },
    { "ae5", 1, 0, 6, 0 },
    { "ae5", 2, 3, 14, 0 },
    { "ae5", 7, 7, 5, 0 },
    { "ae5", 8, 15, 2, 0 },
    { "ae5", 12, 4, 13, 0 },
    { "ae5", -1, -1, 5, 0 },
    { "ae5", -3, 5, 5, 0 },
    { "ae6", 0, 0, 7, 0 },
    { "ae6", 1, 1, 7, 0 },
    { "ae6", 1, 0, 4, 0 },
    { "ae6", 2, 3, 4, 0 },
    { "ae6", 7, 7, 7, 0 },
    { "ae6", 8, 15, 8, 0 },
    { "ae6", 12, 4, 7, 0 },
    { "ae6", -1, -1, 7, 0 },
    { "ae6", -3, 5, 7, 0 },
    { "ae7", 0, 0, 13, 0 },
    { "ae7", 1, 1, 13, 0 },
    { "ae7", 1, 0, 1, 0 },
    { "ae7", 2, 3, 1, 0 },
    { "ae7", 7, 7, 13, 0 },
    { "ae7", 8, 15, 1, 0 },
    { "ae7", 12, 4, 13, 0 },
    { "ae7", -1, -1, 13, 0 },
    { "ae7", -3, 5, 13, 0 },
    { "ae8", 0, 0, 13, 0 },
    { "ae8", 1, 1, 13, 0 },
    { "ae8", 1, 0, 2, 0 },
    { "ae8", 2, 3, 2, 0 },
    { "ae8", 7, 7, 13, 0 },
    { "ae8", 8, 15, 2, 0 },
    { "ae8", 12, 4, 13, 0 },
    { "ae8", -1, -1, 13, 0 },
    { "ae8", -3, 5, 13, 0 },
    { "ae9", 0, 0, 5, 0 },
    { "ae9", 1, 1, 5, 0 },
    { "ae9", 1, 0, 6, 0 },
    { "ae9", 2, 3, 14, 0 },
    { "ae9", 7, 7, 13, 0 },
    { "ae9", 8, 15, 2, 0 },
    { "ae9", 12, 4, 5, 0 },
    { "ae9", -1, -1, 9, 0 },
    { "ae9", -3, 5, 5, 0 },
    { "ae10", 0, 0, 9, 0 },
    { "ae10", 1, 1, 9, 0 },
    { "ae10", 1, 0, 2, 0 },
    { "ae10", 2, 3, 2, 0 },
    { "ae10", 7, 7, 9, 0 },
    { "ae10", 8, 15, 2, 0 },
    { "ae10", 12, 4, 9, 0 },
    { "ae10", -1, -1, 9, 0 },
    { "ae10", -3, 5, 9, 0 },
};

TEST_CASE(equal_arrays)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, EQUAL_ARRAYS));
    for (size_t k = 0; k < sizeof EQUAL_ARRAY_CASES / sizeof EQUAL_ARRAY_CASES[0]; k++) {
        CallCase t = EQUAL_ARRAY_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, EQUAL_ARRAY_FUNCTIONS, sizeof EQUAL_ARRAY_FUNCTIONS / sizeof EQUAL_ARRAY_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const WHOLE_BITCAST_FUNCTIONS[] = { "wb_of_struct", "wb_to_struct", "wb_bytes", "wb_header", "wb_gap", "wb_packed", "wb_flags", "wb_union", "wb_floats", "wb_wide", "wb_block", "wb_order", "wb_places", "wb_maybe", "wb_generic", "wb_literal", "wb_constants" };

static const CallCase WHOLE_BITCAST_CASES[] = {
    { "wb_of_struct", 0, 0, 0, 0 },
    { "wb_of_struct", 1, 2, 8589934593, 0 },
    { "wb_of_struct", -1, -2, -4294967297, 0 },
    { "wb_of_struct", 72623859790382856, 1230066625199609624, 1519427316215056136, 0 },
    { "wb_of_struct", -8070450532247928833, 4575657222473777152, 4575657225703391231, 0 },
    { "wb_to_struct", 0, 0, 0, 0 },
    { "wb_to_struct", 1, 2, 3, 0 },
    { "wb_to_struct", -1, -2, 21474836474, 0 },
    { "wb_to_struct", 72623859790382856, 1230066625199609624, 488777516, 0 },
    { "wb_to_struct", -8070450532247928833, 4575657222473777152, 12608077820, 0 },
    { "wb_bytes", 0, 0, 0, 0 },
    { "wb_bytes", 1, 2, 0, 0 },
    { "wb_bytes", -1, -2, 255, 0 },
    { "wb_bytes", 72623859790382856, 1230066625199609624, 8, 0 },
    { "wb_bytes", -8070450532247928833, 4575657222473777152, 255, 0 },
    { "wb_header", 0, 0, 0, 0 },
    { "wb_header", 1, 2, 2, 0 },
    { "wb_header", -1, -2, 393464, 0 },
    { "wb_header", 72623859790382856, 1230066625199609624, 8235, 0 },
    { "wb_header", -8070450532247928833, 4575657222473777152, 241914, 0 },
    { "wb_gap", 0, 0, 0, 0 },
    { "wb_gap", 1, 2, 4, 0 },
    { "wb_gap", -1, -2, 8589935608, 0 },
    { "wb_gap", 72623859790382856, 1230066625199609624, 707538544, 0 },
    { "wb_gap", -8070450532247928833, 4575657222473777152, 2130706687, 0 },
    { "wb_packed", 0, 0, 0, 0 },
    { "wb_packed", 1, 2, 4194305, 0 },
    { "wb_packed", -1, -2, 4292870174, 0 },
    { "wb_packed", 72623859790382856, 1230066625199609624, 50726664, 0 },
    { "wb_packed", -8070450532247928833, 4575657222473777152, 4162846750, 0 },
    { "wb_flags", 0, 0, 0, 0 },
    { "wb_flags", 1, 2, 131329, 0 },
    { "wb_flags", -1, -2, 4294836224, 0 },
    { "wb_flags", 72623859790382856, 1230066625199609624, 387449089, 0 },
    { "wb_flags", -8070450532247928833, 4575657222473777152, 256, 0 },
    { "wb_union", 0, 0, 0, 0 },
    { "wb_union", 1, 2, 1048576000, 0 },
    { "wb_union", -1, -2, 1149235455, 0 },
    { "wb_union", 72623859790382856, 1230066625199609624, 1138819094, 0 },
    { "wb_union", -8070450532247928833, 4575657222473777152, 1149235328, 0 },
    { "wb_floats", 0, 0, 0, 0 },
    { "wb_floats", 1, 2, 4001, 0 },
    { "wb_floats", -1, -2, 2045023, 0 },
    { "wb_floats", 72623859790382856, 1230066625199609624, 1584776, 0 },
    { "wb_floats", -8070450532247928833, 4575657222473777152, 1023, 0 },
    { "wb_wide", 0, 0, 1, 0 },
    { "wb_wide", 1, 2, 4, 0 },
    { "wb_wide", -1, -2, 4295032829, 0 },
    { "wb_wide", 72623859790382856, 1230066625199609624, 370684213, 0 },
    { "wb_wide", -8070450532247928833, 4575657222473777152, 1065353216, 0 },
    { "wb_block", 0, 0, 0, 0 },
    { "wb_block", 1, 2, 2466462, 0 },
    { "wb_block", -1, -2, 14376802, 0 },
    { "wb_block", 72623859790382856, 1230066625199609624, 12095840, 0 },
    { "wb_block", -8070450532247928833, 4575657222473777152, 16777214, 0 },
    { "wb_order", 0, 0, 1, 0 },
    { "wb_order", 1, 2, 1, 0 },
    { "wb_order", -1, -2, 67108861, 0 },
    { "wb_order", 72623859790382856, 1230066625199609624, 5527645, 0 },
    { "wb_order", -8070450532247928833, 4575657222473777152, 16646145, 0 },
    { "wb_places", 0, 0, 2, 0 },
    { "wb_places", 1, 2, 10, 0 },
    { "wb_places", -1, -2, 1073741822, 0 },
    { "wb_places", 72623859790382856, 1230066625199609624, 88442310, 0 },
    { "wb_places", -8070450532247928833, 4575657222473777152, 266338306, 0 },
    { "wb_maybe", 0, 0, 8589934593, 0 },
    { "wb_maybe", 1, 2, 8589934593, 0 },
    { "wb_maybe", -1, -2, -1, 0 },
    { "wb_maybe", 72623859790382856, 1230066625199609624, 8589934593, 0 },
    { "wb_maybe", -8070450532247928833, 4575657222473777152, 8589934593, 0 },
    { "wb_generic", 0, 0, 0, 0 },
    { "wb_generic", 1, 2, 2654435769, 0 },
    { "wb_generic", -1, -2, 1640531526, 0 },
    { "wb_generic", 72623859790382856, 1230066625199609624, 3652026310, 0 },
    { "wb_generic", -8070450532247928833, 4575657222473777152, 835225158, 0 },
    { "wb_literal", 0, 0, 0, 0 },
    { "wb_literal", 1, 2, 4294967298, 0 },
    { "wb_literal", -1, -2, -2, 0 },
    { "wb_literal", 72623859790382856, 1230066625199609624, 361984551344805656, 0 },
    { "wb_literal", -8070450532247928833, 4575657222473777152, -3229614080, 0 },
    { "wb_constants", 1, 2, 127, 0 },
    { "wb_constants", -1, -2, 203, 0 },
};

TEST_CASE(whole_bitcasts)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, WHOLE_BITCASTS));
    for (size_t k = 0; k < sizeof WHOLE_BITCAST_CASES / sizeof WHOLE_BITCAST_CASES[0]; k++) {
        CallCase t = WHOLE_BITCAST_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, WHOLE_BITCAST_FUNCTIONS, sizeof WHOLE_BITCAST_FUNCTIONS / sizeof WHOLE_BITCAST_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const UNDEFINED_MARK_FUNCTIONS[] = { "um_int", "um_loop", "um_numbers", "um_floats", "um_pairs", "um_addressed", "um_struct", "um_copied", "um_small", "um_kept", "um_again", "um_rooms", "um_locals", "um_heap", "um_arena" };

static const CallCase UNDEFINED_MARK_CASES[] = {
    { "um_int", 3, 2, 3, 0 },
    { "um_int", 2, 3, 9114861777597660798, 0 },
    { "um_loop", 1, 7, 8897841259083430785, 0 },
    { "um_numbers", 0, 5, 126, 0 },
    { "um_numbers", 1, 5, 32382, 0 },
    { "um_numbers", 2, 5, 2, 0 },
    { "um_numbers", 3, 5, 30, 0 },
    { "um_numbers", 4, 5, 1, 0 },
    { "um_numbers", 5, 5, 126, 0 },
    { "um_numbers", 6, 5, 32382, 0 },
    { "um_numbers", 7, 5, 5, 0 },
    { "um_floats", 0, 0, 2122219134, 0 },
    { "um_floats", 1, 0, 9114861777597660798, 0 },
    { "um_floats", 2, 3, 2122219134, 0 },
    { "um_pairs", 0, 5, 9114861777597660798, 0 },
    { "um_pairs", 1, 5, 9114861777597660798, 0 },
    { "um_pairs", 2, 5, 9114861777597660798, 0 },
    { "um_pairs", 3, 5, 9114861777597660798, 0 },
    { "um_pairs", 4, 5, 9114861777597660798, 0 },
    { "um_pairs", 5, 5, 9114861777597660798, 0 },
    { "um_pairs", 6, 5, 9114861777597660798, 0 },
    { "um_pairs", 7, 5, 5, 0 },
    { "um_addressed", 3, 5, 0, 0 },
    { "um_addressed", 0, 5, 5, 0 },
    { "um_addressed", 1, 5, 9114861777597660797, 0 },
    { "um_addressed", 2, 5, -9114861777597660793, 0 },
    { "um_struct", 7, 1, 8897841261205650038, 0 },
    { "um_struct", 0, 1, 9114861778675597056, 0 },
    { "um_copied", 0, 7, 9114861777597660805, 0 },
    { "um_copied", 1, 7, -217020518514230013, 0 },
    { "um_small", 1, 1, -217020516392010880, 0 },
    { "um_small", 1, 2, 9114861779719879940, 0 },
    { "um_kept", 4, 2, 4244438544, 0 },
    { "um_kept", 4, 3, 4244438669, 0 },
    { "um_again", 4, 1, 2122219264, 0 },
    { "um_rooms", 0, 0, 0, 0 },
    { "um_locals", 5, 0, 630, 0 },
    { "um_heap", 0, 0, 32382, 0 },
    { "um_heap", 31, 31, 32382, 0 },
    { "um_heap", 5, 3, -1, 0 },
    { "um_arena", 1, 63, 8065, 0 },
    { "um_arena", 0, 4, 630, 0 },
};

TEST_CASE(undefined_marks)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, UNDEFINED_MARKS));
    for (size_t k = 0; k < sizeof UNDEFINED_MARK_CASES / sizeof UNDEFINED_MARK_CASES[0]; k++) {
        CallCase t = UNDEFINED_MARK_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, UNDEFINED_MARK_FUNCTIONS, sizeof UNDEFINED_MARK_FUNCTIONS / sizeof UNDEFINED_MARK_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static u32
count_table_jumps(Program *p, const char *name)
{
#if defined(__aarch64__)
    return count_words(p, name, 0xD61F0200u, 0);
#else
    return count_pairs(p, name, 0xFF, 0xE3);
#endif
}

TEST_CASE(jumps_between_arms)
{
    const char *text = "enum Op: u8 { add, sub, twice, stop }\n"
                       "fn known(first: Op) -> int {\n"
                       "    n := 0\n"
                       "    next: switch first {\n"
                       "        .add => { n += 1; continue next .twice }\n"
                       "        .sub => { n -= 1; continue next .add }\n"
                       "        .twice => { n *= 2; continue next .stop }\n"
                       "        .stop => {}\n"
                       "    }\n"
                       "    return n\n"
                       "}\n"
                       "fn read(ops: []Op) -> int {\n"
                       "    n := 0\n"
                       "    next: switch ops[0] {\n"
                       "        .add => { n += 1; continue next ops[n] }\n"
                       "        .sub => { n -= 1; continue next ops[n] }\n"
                       "        .twice => { n *= 2; continue next ops[n] }\n"
                       "        .stop => {}\n"
                       "    }\n"
                       "    return n\n"
                       "}\n"
                       "fn looped(ops: []Op) -> int {\n"
                       "    n := 0\n"
                       "    op := ops[0]\n"
                       "    while true {\n"
                       "        switch op {\n"
                       "            .add => n += 1\n"
                       "            .sub => n -= 1\n"
                       "            .twice => n *= 2\n"
                       "            .stop => break\n"
                       "        }\n"
                       "        op = ops[n]\n"
                       "    }\n"
                       "    return n\n"
                       "}\n";
    Program p;
    REQUIRE(build(&p, text));
    REQUIRE(count_table_jumps(&p, "known") == 1);
    REQUIRE(count_table_jumps(&p, "read") == 4);
    REQUIRE(count_table_jumps(&p, "looped") == 1);
    release_program(&p);
    return true;
}

static const char *const REPEATED_ARM_FUNCTIONS[] = { "steps", "sparse", "narrow", "highest", "gated", "nested", "acted", "inlined", "deferred", "toggled", "lexed", "computed", "crowded", "rounds" };

static const CallCase REPEATED_ARM_CASES[] = {
    { "steps", 0, 0, 9, 0 },
    { "steps", 1, 2, 677029, 0 },
    { "steps", 2, 7, 301035, 0 },
    { "steps", 3, 5, 5037, 0 },
    { "steps", 4, 1, 4038, 0 },
    { "steps", 5, 9, 40, 0 },
    { "steps", 6, 3, 21033, 0 },
    { "steps", 7, 12, 113034, 0 },
    { "steps", 299993, 1, 321, 0 },
    { "steps", 300003, 2, 317034, 0 },
    { "steps", -1, 6, 303032, 0 },
    { "steps", INT64_MIN, 3, 21036, 0 },
    { "steps", 9223372036854775807, 1, 593, 0 },
    { "steps", 255, 1000, -142, 0 },
    { "steps", 13, -2, 40, 0 },
    { "sparse", 0, 0, -1011, 0 },
    { "sparse", 1, 2, 20100, 0 },
    { "sparse", 2, 7, 20100, 0 },
    { "sparse", 3, 5, 20100, 0 },
    { "sparse", 4, 1, 20100, 0 },
    { "sparse", 5, 9, 20100, 0 },
    { "sparse", 6, 3, 20100, 0 },
    { "sparse", 7, 12, 20100, 0 },
    { "sparse", 299993, 1, 1100, 0 },
    { "sparse", 300003, 2, -110, 0 },
    { "sparse", -1, 6, 20100, 0 },
    { "sparse", INT64_MIN, 3, -1001, 0 },
    { "sparse", 9223372036854775807, 1, 20100, 0 },
    { "sparse", 255, 1000, 20100, 0 },
    { "sparse", 13, -2, 20100, 0 },
    { "narrow", 0, 0, -92, 0 },
    { "narrow", 1, 2, -94, 0 },
    { "narrow", 2, 7, -96, 0 },
    { "narrow", 3, 5, -94, 0 },
    { "narrow", 4, 1, -98, 0 },
    { "narrow", 5, 9, -98, 0 },
    { "narrow", 6, 3, -92, 0 },
    { "narrow", 7, 12, -96, 0 },
    { "narrow", 299993, 1, -94, 0 },
    { "narrow", 300003, 2, -98, 0 },
    { "narrow", -1, 6, -94, 0 },
    { "narrow", INT64_MIN, 3, -92, 0 },
    { "narrow", 9223372036854775807, 1, -92, 0 },
    { "narrow", 255, 1000, -96, 0 },
    { "narrow", 13, -2, -98, 0 },
    { "highest", 0, 0, 5621, 0 },
    { "highest", 1, 2, 5709, 0 },
    { "highest", 2, 7, 6501, 0 },
    { "highest", 3, 5, 5709, 0 },
    { "highest", 4, 1, 6501, 0 },
    { "highest", 5, 9, 6501, 0 },
    { "highest", 6, 3, 6501, 0 },
    { "highest", 7, 12, 8173, 0 },
    { "highest", 299993, 1, 8877, 0 },
    { "highest", 300003, 2, 6543, 0 },
    { "highest", -1, 6, -406, 0 },
    { "highest", INT64_MIN, 3, 5885, 0 },
    { "highest", 9223372036854775807, 1, 6927, 0 },
    { "highest", 255, 1000, -406, 0 },
    { "highest", 13, -2, 5709, 0 },
    { "gated", 0, 0, -3141, 0 },
    { "gated", 1, 2, 1113, 0 },
    { "gated", 2, 7, 1135, 0 },
    { "gated", 3, 5, 2131, 0 },
    { "gated", 4, 1, 1123, 0 },
    { "gated", 5, 9, 2123, 0 },
    { "gated", 6, 3, 1127, 0 },
    { "gated", 7, 12, 1115, 0 },
    { "gated", 299993, 1, 2123, 0 },
    { "gated", 300003, 2, 1113, 0 },
    { "gated", -1, 6, 1117, 0 },
    { "gated", INT64_MIN, 3, 1127, 0 },
    { "gated", 9223372036854775807, 1, 2123, 0 },
    { "gated", 255, 1000, 1111, 0 },
    { "gated", 13, -2, 1117, 0 },
    { "nested", 0, 0, 2035, 0 },
    { "nested", 1, 2, 1111, 0 },
    { "nested", 2, 7, 3239, 0 },
    { "nested", 3, 5, 7, 0 },
    { "nested", 4, 1, 2034, 0 },
    { "nested", 5, 9, 1111, 0 },
    { "nested", 6, 3, 3239, 0 },
    { "nested", 7, 12, 7, 0 },
    { "nested", 299993, 1, 1111, 0 },
    { "nested", 300003, 2, 7, 0 },
    { "nested", -1, 6, 7, 0 },
    { "nested", INT64_MIN, 3, 2032, 0 },
    { "nested", 9223372036854775807, 1, 7, 0 },
    { "nested", 255, 1000, 7, 0 },
    { "nested", 13, -2, 1111, 0 },
    { "acted", 0, 0, 100003, 0 },
    { "acted", 1, 2, 99003, 0 },
    { "acted", 2, 7, 23509, 0 },
    { "acted", 3, 5, 44509, 0 },
    { "acted", 4, 1, 88509, 0 },
    { "acted", 5, 9, 509, 0 },
    { "acted", 6, 3, 67509, 0 },
    { "acted", 7, 12, 99011, 0 },
    { "acted", 299993, 1, 99003, 0 },
    { "acted", 300003, 2, 77509, 0 },
    { "acted", -1, 6, 99011, 0 },
    { "acted", INT64_MIN, 3, 97003, 0 },
    { "acted", 9223372036854775807, 1, 99011, 0 },
    { "acted", 255, 1000, 99011, 0 },
    { "acted", 13, -2, -54491, 0 },
    { "inlined", 0, 0, 10010, 0 },
    { "inlined", 1, 2, 12003, 0 },
    { "inlined", 2, 7, 10007, 0 },
    { "inlined", 3, 5, 7011, 0 },
    { "inlined", 4, 1, 13005, 0 },
    { "inlined", 5, 9, 21009, 0 },
    { "inlined", 6, 3, 10007, 0 },
    { "inlined", 7, 12, 14009, 0 },
    { "inlined", 299993, 1, 9033, 0 },
    { "inlined", 300003, 2, 7010, 0 },
    { "inlined", -1, 6, 7034, 0 },
    { "inlined", INT64_MIN, 3, 6007, 0 },
    { "inlined", 9223372036854775807, 1, 7034, 0 },
    { "inlined", 255, 1000, 41033, 0 },
    { "inlined", 13, -2, 72025, 0 },
    { "deferred", 0, 0, 2184, 0 },
    { "deferred", 1, 2, -1010, 0 },
    { "deferred", 2, 7, 2184, 0 },
    { "deferred", 3, 5, -1010, 0 },
    { "deferred", 4, 1, 2184, 0 },
    { "deferred", 5, 9, -1010, 0 },
    { "deferred", 6, 3, 2184, 0 },
    { "deferred", 7, 12, -1010, 0 },
    { "deferred", 299993, 1, -1010, 0 },
    { "deferred", 300003, 2, -1010, 0 },
    { "deferred", -1, 6, -1010, 0 },
    { "deferred", INT64_MIN, 3, 2184, 0 },
    { "deferred", 9223372036854775807, 1, -1010, 0 },
    { "deferred", 255, 1000, -1010, 0 },
    { "deferred", 13, -2, -1010, 0 },
    { "toggled", 0, 0, 11, 0 },
    { "toggled", 1, 2, 11, 0 },
    { "toggled", 2, 7, 11, 0 },
    { "toggled", 3, 5, 11, 0 },
    { "toggled", 4, 1, 12, 0 },
    { "toggled", 5, 9, 11, 0 },
    { "toggled", 6, 3, 12, 0 },
    { "toggled", 7, 12, 11, 0 },
    { "toggled", 299993, 1, 13, 0 },
    { "toggled", 300003, 2, 13, 0 },
    { "toggled", -1, 6, 11, 0 },
    { "toggled", INT64_MIN, 3, 11, 0 },
    { "toggled", 9223372036854775807, 1, 13, 0 },
    { "toggled", 255, 1000, 11, 0 },
    { "toggled", 13, -2, 13, 0 },
    { "lexed", 0, 0, -28, 0 },
    { "lexed", 1, 2, -28, 0 },
    { "lexed", 2, 7, -28, 0 },
    { "lexed", 3, 5, -28, 0 },
    { "lexed", 4, 1, -28, 0 },
    { "lexed", 5, 9, -28, 0 },
    { "lexed", 6, 3, -28, 0 },
    { "lexed", 7, 12, -28, 0 },
    { "lexed", 299993, 1, -28, 0 },
    { "lexed", 300003, 2, -28, 0 },
    { "lexed", -1, 6, -28, 0 },
    { "lexed", INT64_MIN, 3, -28, 0 },
    { "lexed", 9223372036854775807, 1, -28, 0 },
    { "lexed", 255, 1000, -28, 0 },
    { "lexed", 13, -2, -28, 0 },
    { "computed", 0, 0, 1100401, 0 },
    { "computed", 1, 2, 1100401, 0 },
    { "computed", 2, 7, 1100401, 0 },
    { "computed", 3, 5, 1100401, 0 },
    { "computed", 4, 1, 1100401, 0 },
    { "computed", 5, 9, 1100401, 0 },
    { "computed", 6, 3, 1100401, 0 },
    { "computed", 7, 12, 1100401, 0 },
    { "computed", 299993, 1, 1100401, 0 },
    { "computed", 300003, 2, 1100401, 0 },
    { "computed", -1, 6, 1100401, 0 },
    { "computed", INT64_MIN, 3, 1100401, 0 },
    { "computed", 9223372036854775807, 1, 1100401, 0 },
    { "computed", 255, 1000, 1100401, 0 },
    { "computed", 13, -2, 1100401, 0 },
    { "crowded", 0, 0, 133, 0 },
    { "crowded", 1, 2, 34778, 0 },
    { "crowded", 2, 7, 543176, 0 },
    { "crowded", 3, 5, 722910, 0 },
    { "crowded", 4, 1, 648886, 0 },
    { "crowded", 5, 9, 180054, 0 },
    { "crowded", 6, 3, 46947629, 0 },
    { "crowded", 7, 12, 223313, 0 },
    { "crowded", 299993, 1, 310700, 0 },
    { "crowded", 300003, 2, 494092, 0 },
    { "crowded", -1, 6, 11729672, 0 },
    { "crowded", INT64_MIN, 3, 5948, 0 },
    { "crowded", 9223372036854775807, 1, 2295255, 0 },
    { "crowded", 255, 1000, 2136956, 0 },
    { "crowded", 13, -2, 403808, 0 },
    { "rounds", 0, 0, 51463, 0 },
    { "rounds", 1, 2, 41453, 0 },
    { "rounds", 2, 7, 52462, 0 },
    { "rounds", 3, 5, 52564, 0 },
    { "rounds", 4, 1, 51564, 0 },
    { "rounds", 5, 9, 41352, 0 },
    { "rounds", 6, 3, 52462, 0 },
    { "rounds", 7, 12, 52463, 0 },
    { "rounds", 299993, 1, 41352, 0 },
    { "rounds", 300003, 2, 52463, 0 },
    { "rounds", -1, 6, 52463, 0 },
    { "rounds", INT64_MIN, 3, 51564, 0 },
    { "rounds", 9223372036854775807, 1, 52564, 0 },
    { "rounds", 255, 1000, 52463, 0 },
    { "rounds", 13, -2, 41453, 0 },
};

TEST_CASE(repeated_arms)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, REPEATED_ARMS));
    for (size_t k = 0; k < sizeof REPEATED_ARM_CASES / sizeof REPEATED_ARM_CASES[0]; k++) {
        CallCase t = REPEATED_ARM_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, REPEATED_ARM_FUNCTIONS, sizeof REPEATED_ARM_FUNCTIONS / sizeof REPEATED_ARM_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const JUMPING_CALL_FUNCTIONS[] = { "chained", "parity", "turned", "stacked", "kept", "found", "failed", "emptied", "widened", "branched", "dived", "inlined", "valued", "paired", "generic", "pending" };

static const CallCase JUMPING_CALL_CASES[] = {
    { "chained", 0, 0, 38, 0 },
    { "chained", 1, 2, 75, 0 },
    { "chained", 2, 7, 1675, 0 },
    { "chained", 3, 5, 973, 0 },
    { "chained", 4, 1, 211, 0 },
    { "chained", 5, 9, 437, 0 },
    { "chained", 6, 3, 355, 0 },
    { "chained", 7, 12, 947, 0 },
    { "chained", 299993, 1, 1499962, 0 },
    { "chained", 300003, 2, 4500076, 0 },
    { "chained", -1, 6, -68, 0 },
    { "chained", INT64_MIN, 3, -9223372036854774989, 0 },
    { "chained", 9223372036854775807, 1, 9223372036854774037, 0 },
    { "chained", 255, 1000, 582159, 0 },
    { "chained", 13, -2, 1115, 0 },
    { "parity", 0, 0, 21, 0 },
    { "parity", 1, 2, 22, 0 },
    { "parity", 2, 7, 11, 0 },
    { "parity", 3, 5, 12, 0 },
    { "parity", 4, 1, 11, 0 },
    { "parity", 5, 9, 12, 0 },
    { "parity", 6, 3, 11, 0 },
    { "parity", 7, 12, 22, 0 },
    { "parity", 299993, 1, 12, 0 },
    { "parity", 300003, 2, 22, 0 },
    { "parity", -1, 6, 22, 0 },
    { "parity", INT64_MIN, 3, 11, 0 },
    { "parity", 9223372036854775807, 1, 12, 0 },
    { "parity", 255, 1000, 22, 0 },
    { "parity", 13, -2, 22, 0 },
    { "turned", 0, 0, 102, 0 },
    { "turned", 1, 2, 22, 0 },
    { "turned", 2, 7, 81, 0 },
    { "turned", 3, 5, 43, 0 },
    { "turned", 4, 1, 122, 0 },
    { "turned", 5, 9, 58, 0 },
    { "turned", 6, 3, 65, 0 },
    { "turned", 7, 12, 13, 0 },
    { "turned", 299993, 1, 2994454, 0 },
    { "turned", 300003, 2, 2398393, 0 },
    { "turned", -1, 6, -107, 0 },
    { "turned", INT64_MIN, 3, 122, 0 },
    { "turned", 9223372036854775807, 1, -99, 0 },
    { "turned", 255, 1000, 3009, 0 },
    { "turned", 13, -2, -68, 0 },
    { "stacked", 0, 0, 68162, 0 },
    { "stacked", 1, 2, 67987, 0 },
    { "stacked", 2, 7, 2257, 0 },
    { "stacked", 3, 5, 67836, 0 },
    { "stacked", 4, 1, 68059, 0 },
    { "stacked", 5, 9, 2201, 0 },
    { "stacked", 6, 3, 67929, 0 },
    { "stacked", 7, 12, 2060, 0 },
    { "stacked", 299993, 1, 3967916, 0 },
    { "stacked", 300003, 2, 3368009, 0 },
    { "stacked", -1, 6, 2316, 0 },
    { "stacked", INT64_MIN, 3, -9223372036854707921, 0 },
    { "stacked", 9223372036854775807, 1, -9223372036854707814, 0 },
    { "stacked", 255, 1000, 6498, 0 },
    { "stacked", 13, -2, 1963, 0 },
    { "kept", 0, 0, 22, 0 },
    { "kept", 1, 2, 29, 0 },
    { "kept", 2, 7, 12, 0 },
    { "kept", 3, 5, 49, 0 },
    { "kept", 4, 1, 37, 0 },
    { "kept", 5, 9, 54, 0 },
    { "kept", 6, 3, 36, 0 },
    { "kept", 7, 12, 26, 0 },
    { "kept", 299993, 1, 299870, 0 },
    { "kept", 300003, 2, 299980, 0 },
    { "kept", -1, 6, 224, 0 },
    { "kept", INT64_MIN, 3, -9223372036854775781, 0 },
    { "kept", 9223372036854775807, 1, -9223372036854775571, 0 },
    { "kept", 255, 1000, 1478, 0 },
    { "kept", 13, -2, 65, 0 },
    { "found", 0, 0, -701, 0 },
    { "found", 1, 2, 101, 0 },
    { "found", 2, 7, 6000102, 0 },
    { "found", 3, 5, 303, 0 },
    { "found", 4, 1, 104, 0 },
    { "found", 5, 9, 505, 0 },
    { "found", 6, 3, 18000306, 0 },
    { "found", 7, 12, 24000699, 0 },
    { "found", 299993, 1, -691, 0 },
    { "found", 300003, 2, -697, 0 },
    { "found", -1, 6, 1999299, 0 },
    { "found", INT64_MIN, 3, 17999299, 0 },
    { "found", 9223372036854775807, 1, -701, 0 },
    { "found", 255, 1000, 25499, 0 },
    { "found", 13, -2, 25001299, 0 },
    { "failed", 0, 0, 317, 0 },
    { "failed", 1, 2, 18, 0 },
    { "failed", 2, 7, 105, 0 },
    { "failed", 3, 5, 162, 0 },
    { "failed", 4, 1, 119, 0 },
    { "failed", 5, 9, 886, 0 },
    { "failed", 6, 3, 1435, 0 },
    { "failed", 7, 12, 3678, 0 },
    { "failed", 299993, 1, 60958396, 0 },
    { "failed", 300003, 2, 276, 0 },
    { "failed", -1, 6, 2711944450, 0 },
    { "failed", INT64_MIN, 3, -9223372036854775505, 0 },
    { "failed", 9223372036854775807, 1, 9223372034788534216, 0 },
    { "failed", 255, 1000, 131077267402, 0 },
    { "failed", 13, -2, 26284, 0 },
    { "emptied", 0, 0, 0, 0 },
    { "emptied", 1, 2, 180, 0 },
    { "emptied", 2, 7, 1440430, 0 },
    { "emptied", 3, 5, 65430, 0 },
    { "emptied", 4, 1, 105, 0 },
    { "emptied", 5, 9, 70190430, 0 },
    { "emptied", 6, 3, 4180, 0 },
    { "emptied", 7, 12, 12130737305, 0 },
    { "emptied", 299993, 1, 7499830, 0 },
    { "emptied", 300003, 2, 37500430, 0 },
    { "emptied", -1, 6, 34180, 0 },
    { "emptied", INT64_MIN, 3, -9223372036854775378, 0 },
    { "emptied", 9223372036854775807, 1, 9223372036854775788, 0 },
    { "emptied", 255, 1000, -7389350839215658401, 0 },
    { "emptied", 13, -2, 7125756932017328214, 0 },
    { "widened", 0, 0, 9, 0 },
    { "widened", 1, 2, 7, 0 },
    { "widened", 2, 7, 49, 0 },
    { "widened", 3, 5, 129, 0 },
    { "widened", 4, 1, 508, 0 },
    { "widened", 5, 9, 1788, 0 },
    { "widened", 6, 3, 6351, 0 },
    { "widened", 7, 12, 22438, 0 },
    { "widened", 299993, 1, 254191031098099594, 0 },
    { "widened", 300003, 2, 8100126, 0 },
    { "widened", -1, 6, 8801845897046260, 0 },
    { "widened", INT64_MIN, 3, 4294967283, 0 },
    { "widened", 9223372036854775807, 1, 8801847601012218, 0 },
    { "widened", 255, 1000, 166926235345737686, 0 },
    { "widened", 13, -2, 30690733, 0 },
    { "branched", 0, 0, 0, 0 },
    { "branched", 1, 2, 17, 0 },
    { "branched", 2, 7, 49, 0 },
    { "branched", 3, 5, 3, 0 },
    { "branched", 4, 1, 73, 0 },
    { "branched", 5, 9, 1225, 0 },
    { "branched", 6, 3, 1873, 0 },
    { "branched", 7, 12, 6694, 0 },
    { "branched", 299993, 1, 1683015235149169, 0 },
    { "branched", 300003, 2, 67163528602644193, 0 },
    { "branched", -1, 6, -4022348796763774295, 0 },
    { "branched", INT64_MIN, 3, 3, 0 },
    { "branched", 9223372036854775807, 1, 4822027155132683320, 0 },
    { "branched", 255, 1000, -8190611525798884119, 0 },
    { "branched", 13, -2, 1364617, 0 },
    { "dived", 0, 0, 1, 0 },
    { "dived", 1, 2, 12, 0 },
    { "dived", 2, 7, 4375, 0 },
    { "dived", 3, 5, 605, 0 },
    { "dived", 4, 1, 3, 0 },
    { "dived", 5, 9, 68893, 0 },
    { "dived", 6, 3, 111, 0 },
    { "dived", 7, 12, 2391486, 0 },
    { "dived", 299993, 1, 5, 0 },
    { "dived", 300003, 2, 1498230, 0 },
    { "dived", -1, 6, -366, 0 },
    { "dived", INT64_MIN, 3, 27, 0 },
    { "dived", 9223372036854775807, 1, -3, 0 },
    { "dived", 255, 1000, 842798, 0 },
    { "dived", 13, -2, 1544183490709864, 0 },
    { "inlined", 0, 0, 33, 0 },
    { "inlined", 1, 2, 196135, 0 },
    { "inlined", 2, 7, 11975, 0 },
    { "inlined", 3, 5, 1281027, 0 },
    { "inlined", 4, 1, 29, 0 },
    { "inlined", 5, 9, 14836394, 0 },
    { "inlined", 6, 3, 1070649, 0 },
    { "inlined", 7, 12, 74051, 0 },
    { "inlined", 299993, 1, 2269656, 0 },
    { "inlined", 300003, 2, 62561362272, 0 },
    { "inlined", -1, 6, -160, 0 },
    { "inlined", INT64_MIN, 3, -9223372036854120376, 0 },
    { "inlined", 9223372036854775807, 1, 9223372036854775613, 0 },
    { "inlined", 255, 1000, 11045, 0 },
    { "inlined", 13, -2, -87325, 0 },
    { "valued", 0, 0, 0, 0 },
    { "valued", 1, 2, 5767, 0 },
    { "valued", 2, 7, 147, 0 },
    { "valued", 3, 5, 315, 0 },
    { "valued", 4, 1, 29824, 0 },
    { "valued", 5, 9, 17129858, 0 },
    { "valued", 6, 3, 63, 0 },
    { "valued", 7, 12, 756, 0 },
    { "valued", 299993, 1, 60544, 0 },
    { "valued", 300003, 2, 126, 0 },
    { "valued", -1, 6, 378, 0 },
    { "valued", INT64_MIN, 3, 89406, 0 },
    { "valued", 9223372036854775807, 1, 63, 0 },
    { "valued", 255, 1000, 63000, 0 },
    { "valued", 13, -2, -121085, 0 },
    { "paired", 0, 0, 5, 0 },
    { "paired", 1, 2, 327699, 0 },
    { "paired", 2, 7, 535772, 0 },
    { "paired", 3, 5, 394491, 0 },
    { "paired", 4, 1, -196620, 0 },
    { "paired", 5, 9, 378680, 0 },
    { "paired", 6, 3, 393420, 0 },
    { "paired", 7, 12, -7300177, 0 },
    { "paired", 299993, 1, 1883010, 0 },
    { "paired", 300003, 2, 3093254, 0 },
    { "paired", -1, 6, 1311978, 0 },
    { "paired", INT64_MIN, 3, -9223372036854579161, 0 },
    { "paired", 9223372036854775807, 1, 9223372036853465071, 0 },
    { "paired", 255, 1000, -910467, 0 },
    { "paired", 13, -2, 5713478916019723, 0 },
    { "generic", 0, 0, 121, 0 },
    { "generic", 1, 2, 358, 0 },
    { "generic", 2, 7, 583, 0 },
    { "generic", 3, 5, 916, 0 },
    { "generic", 4, 1, 1073, 0 },
    { "generic", 5, 9, 3292, 0 },
    { "generic", 6, 3, 3955, 0 },
    { "generic", 7, 12, 27992, 0 },
    { "generic", 299993, 1, -1270932924404, 0 },
    { "generic", 300003, 2, -20402, 0 },
    { "generic", -1, 6, -4014877075834622, 0 },
    { "generic", INT64_MIN, 3, 119, 0 },
    { "generic", 9223372036854775807, 1, -926510094429128, 0 },
    { "generic", 255, 1000, -617982232982085724, 0 },
    { "generic", 13, -2, -2388398, 0 },
    { "pending", 0, 0, 45, 0 },
    { "pending", 1, 2, 10, 0 },
    { "pending", 2, 7, 76, 0 },
    { "pending", 3, 5, 36, 0 },
    { "pending", 4, 1, 93, 0 },
    { "pending", 5, 9, 26, 0 },
    { "pending", 6, 3, 28, 0 },
    { "pending", 7, 12, 188, 0 },
    { "pending", 299993, 1, 1199953, 0 },
    { "pending", 300003, 2, 2099988, 0 },
    { "pending", -1, 6, -124, 0 },
    { "pending", INT64_MIN, 3, -9223372036854775713, 0 },
    { "pending", 9223372036854775807, 1, 60, 0 },
    { "pending", 255, 1000, 9660, 0 },
    { "pending", 13, -2, 37, 0 },
};

TEST_CASE(jumping_calls)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, JUMPING_CALLS));
    for (size_t k = 0; k < sizeof JUMPING_CALL_CASES / sizeof JUMPING_CALL_CASES[0]; k++) {
        CallCase t = JUMPING_CALL_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, JUMPING_CALL_FUNCTIONS, sizeof JUMPING_CALL_FUNCTIONS / sizeof JUMPING_CALL_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static u32
count_frames(Program *p, const char *name)
{
#if defined(__aarch64__)
    return count_words(p, name, WORD_PUSH_FRAME, 0) + count_words(p, name, WORD_PUSH_CONTEXT_FRAME, 0);
#else
    return count_pairs(p, name, 0x55, 0x48);
#endif
}

TEST_CASE(long_chains)
{
    const char *text = "struct Ins { op: u8, n: i32 }\n"
                       "const HANDLERS: [2]fn(ip: [*]Ins, left: int, sum: int) -> int = .[op_add, op_back]\n"
                       "fn op_add(ip: [*]Ins, left: int, sum: int) -> int {\n"
                       "    @tail return HANDLERS[ip[1].op](ip + 1, left, sum +% int(ip[0].n))\n"
                       "}\n"
                       "fn op_back(ip: [*]Ins, left: int, sum: int) -> int {\n"
                       "    if left == 0 {\n"
                       "        return sum\n"
                       "    }\n"
                       "    @tail return HANDLERS[0](ip - 1, left - 1, sum)\n"
                       "}\n"
                       "fn handled(a: int, b: int) -> int {\n"
                       "    code := Ins.[.{ 0, 3 }, .{ 1, 0 }]\n"
                       "    return op_add(code[0..].ptr, a, b)\n"
                       "}\n"
                       "fn spread(left: int, a: int, b: int, c: int, d: int, e: int, f: int, g: int, x: f64, text: string) -> int {\n"
                       "    if left == 0 {\n"
                       "        return a +% 2 *% b +% 3 *% c +% 5 *% d +% 7 *% e +% 11 *% f +% 13 *% g +% int(x) +% text.len\n"
                       "    }\n"
                       "    half := half_of(left)\n"
                       "    @tail return spread(left - 1, b, c, d, e, f, g, a +% half, x + 1.0, text)\n"
                       "}\n"
                       "@noinline fn half_of(n: int) -> int => n / 2\n"
                       "fn stacked(a: int, b: int) -> int => spread(a, b, 1, 2, 3, 4, 5, 6, 0.5, \"text\")\n";
    Program p;
    REQUIRE(build(&p, text));
    REQUIRE(count_frames(&p, "op_add") == 0);
    REQUIRE(count_frames(&p, "op_back") == 0);
    REQUIRE(count_frames(&p, "handled") == 1);
    REQUIRE(((I2 *)fn(&p, "handled"))(CONTEXT, 5000000, 1) == 15000004);
    REQUIRE(((I2 *)fn(&p, "stacked"))(CONTEXT, 3000000, 1) == 13500010071533);
    release_program(&p);
    return true;
}

TEST_CASE(light_handlers)
{
    const char *text = "struct Ins { op: u8, a: u8, b: u8, n: i32 }\n"
                       "const HANDLERS: [3]fn(ip: [*]Ins, r: [*]int) -> int = .[op_mix, op_swap, op_done]\n"
                       "fn op_mix(ip: [*]Ins, r: [*]int) -> int {\n"
                       "    i := ip[0]\n"
                       "    x := r[i.a]\n"
                       "    y := r[i.b] +% int(i.n)\n"
                       "    r[i.a] = x *% y +% x\n"
                       "    r[i.b] = y ^ x\n"
                       "    @tail return HANDLERS[ip[1].op](ip + 1, r)\n"
                       "}\n"
                       "fn op_swap(ip: [*]Ins, r: [*]int) -> int {\n"
                       "    i := ip[0]\n"
                       "    x := r[i.a]\n"
                       "    r[i.a] = r[i.b]\n"
                       "    r[i.b] = x\n"
                       "    @tail return HANDLERS[ip[1].op](ip + 1, r)\n"
                       "}\n"
                       "fn op_done(ip: [*]Ins, r: [*]int) -> int => r[0] ^ r[1]\n"
                       "fn handled(a: int, b: int) -> int {\n"
                       "    code := Ins.[.{ 0, 0, 1, 3 }, .{ 1, 1, 0, 0 }, .{ 0, 1, 0, -4 }, .{ 2, 0, 0, 0 }]\n"
                       "    r := int.[a, b]\n"
                       "    return op_mix(code[0..].ptr, r[0..].ptr)\n"
                       "}\n";
    Program p;
    REQUIRE(build(&p, text));
    REQUIRE(count_frames(&p, "op_mix") == 0);
    REQUIRE(count_frames(&p, "op_swap") == 0);
    REQUIRE(((I2 *)fn(&p, "handled"))(CONTEXT, -7, 100) == 73098);
    release_program(&p);
    return true;
}

static const char *const JUMPING_ARGUMENT_FUNCTIONS[] = { "marched", "stepped", "hopped", "sunk", "sparsely" };

static const CallCase JUMPING_ARGUMENT_CASES[] = {
    { "marched", 0, 0, 20, 0 },
    { "marched", 1, 2, 75, 0 },
    { "marched", -1, 1, 29, 0 },
    { "marched", 5, 13, 14246709, 0 },
    { "marched", -7, 30, 45867463, 0 },
    { "marched", 1000, -1000, -197655, 0 },
    { "marched", 12345678901, 987, 8219809, 0 },
    { "marched", 4611686018427387904, 3, 245, 0 },
    { "marched", INT64_MIN, 9223372036854775807, -9223372036734281767, 0 },
    { "marched", 31, 63, 155814425, 0 },
    { "marched", 14, 15, 129324137, 0 },
    { "marched", 77, -12, 651, 0 },
    { "stepped", 0, 0, -12, 0 },
    { "stepped", 1, 2, -52, 0 },
    { "stepped", -1, 1, -1, 0 },
    { "stepped", 5, 13, -63, 0 },
    { "stepped", -7, 30, -210, 0 },
    { "stepped", 1000, -1000, -5054, 0 },
    { "stepped", 12345678901, 987, -81065149955, 0 },
    { "stepped", 4611686018427387904, 3, 4611686018427387950, 0 },
    { "stepped", INT64_MIN, 9223372036854775807, 54, 0 },
    { "stepped", 31, 63, 287, 0 },
    { "stepped", 14, 15, 85, 0 },
    { "stepped", 77, -12, 695, 0 },
    { "hopped", 0, 0, 0, 0 },
    { "hopped", 1, 2, 7, 0 },
    { "hopped", -1, 1, 17626601, 0 },
    { "hopped", 5, 13, -2050, 0 },
    { "hopped", -7, 30, 342774, 0 },
    { "hopped", 1000, -1000, 2017883, 0 },
    { "hopped", 12345678901, 987, -133528, 0 },
    { "hopped", 4611686018427387904, 3, 3, 0 },
    { "hopped", INT64_MIN, 9223372036854775807, 9223372036854775807, 0 },
    { "hopped", 31, 63, 158532071, 0 },
    { "hopped", 14, 15, -9690010, 0 },
    { "hopped", 77, -12, -932567, 0 },
    { "sunk", 0, 0, 12709749, 0 },
    { "sunk", 1, 2, 169485266839, 0 },
    { "sunk", -1, 1, 9171731955081, 0 },
    { "sunk", 5, 13, -7807903372483368136, 0 },
    { "sunk", -7, 30, -6449163540897034297, 0 },
    { "sunk", 1000, -1000, 8046354993273472347, 0 },
    { "sunk", 12345678901, 987, -2924316791830685473, 0 },
    { "sunk", 4611686018427387904, 3, -4611686018427384210, 0 },
    { "sunk", INT64_MIN, 9223372036854775807, 6491169655382257539, 0 },
    { "sunk", 31, 63, -928519273039220303, 0 },
    { "sunk", 14, 15, -5669185909953712691, 0 },
    { "sunk", 77, -12, 6018233243852087963, 0 },
    { "sparsely", 0, 0, 19, 0 },
    { "sparsely", 1, 2, -30, 0 },
    { "sparsely", -1, 1, -21, 0 },
    { "sparsely", 5, 13, 39, 0 },
    { "sparsely", -7, 30, 358, 0 },
    { "sparsely", 1000, -1000, -938, 0 },
    { "sparsely", 12345678901, 987, 37037038672, 0 },
    { "sparsely", 4611686018427387904, 3, 4611686018427387877, 0 },
    { "sparsely", INT64_MIN, 9223372036854775807, -9223372036854775797, 0 },
    { "sparsely", 31, 63, 394, 0 },
    { "sparsely", 14, 15, 181, 0 },
    { "sparsely", 77, -12, 42, 0 },
};

TEST_CASE(jumping_arguments)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, JUMPING_ARGUMENTS));
    for (size_t k = 0; k < sizeof JUMPING_ARGUMENT_CASES / sizeof JUMPING_ARGUMENT_CASES[0]; k++) {
        CallCase t = JUMPING_ARGUMENT_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, JUMPING_ARGUMENT_FUNCTIONS, sizeof JUMPING_ARGUMENT_FUNCTIONS / sizeof JUMPING_ARGUMENT_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const BRIEF_LOCAL_FUNCTIONS[] = { "copied", "partly", "packed_up", "late", "looped", "nested", "twice", "divided", "swapped", "pointed", "lent", "small", "floating", "calling", "unread", "full", "paired", "across", "ignored", "copies" };

static const CallCase BRIEF_LOCAL_CASES[] = {
    { "copied", 0, 0, -15399501, 0 },
    { "copied", 1, 2, -45498498, 0 },
    { "copied", 2, 7, -93445954, 0 },
    { "copied", -5, 3, 57751757, 0 },
    { "copied", 4, 1, -94149004, 0 },
    { "copied", 1234567, 89, -22469664297215, 0 },
    { "copied", -1, 6, -32896720, 0 },
    { "copied", INT64_MIN, 3, -33247992, 0 },
    { "copied", 9223372036854775807, 1, -3149255, 0 },
    { "copied", 255, 1000, -10605667756, 0 },
    { "copied", 13, -2, -240101022, 0 },
    { "partly", 0, 0, 6, 0 },
    { "partly", 1, 2, 130, 0 },
    { "partly", 2, 7, 368, 0 },
    { "partly", -5, 3, -90, 0 },
    { "partly", 4, 1, 80, 0 },
    { "partly", 1234567, 89, 74078530, 0 },
    { "partly", -1, 6, 30, 0 },
    { "partly", INT64_MIN, 3, 156, 0 },
    { "partly", 9223372036854775807, 1, 50, 0 },
    { "partly", 255, 1000, 20360, 0 },
    { "partly", 13, -2, 830, 0 },
    { "packed_up", 0, 0, 26503559, 0 },
    { "packed_up", 1, 2, 25972999, 0 },
    { "packed_up", 2, 7, 3585543, 0 },
    { "packed_up", -5, 3, 10897543, 0 },
    { "packed_up", 4, 1, 26719239, 0 },
    { "packed_up", 1234567, 89, 15255943, 0 },
    { "packed_up", -1, 6, 3400711, 0 },
    { "packed_up", INT64_MIN, 3, 3154695, 0 },
    { "packed_up", 9223372036854775807, 1, 26564999, 0 },
    { "packed_up", 255, 1000, 24257799, 0 },
    { "packed_up", 13, -2, 26720007, 0 },
    { "late", 0, 0, 0, 0 },
    { "late", 1, 2, 5317, 0 },
    { "late", 2, 7, -10753, 0 },
    { "late", -5, 3, -43348, 0 },
    { "late", 4, 1, 19223, 0 },
    { "late", 1234567, 89, 12706959494, 0 },
    { "late", -1, 6, -63089, 0 },
    { "late", INT64_MIN, 3, -9223372036854770999, 0 },
    { "late", 9223372036854775807, 1, -9223372036854766682, 0 },
    { "late", 255, 1000, -321775, 0 },
    { "late", 13, -2, 44949, 0 },
    { "looped", 0, 0, 967341174937, 0 },
    { "looped", 1, 2, 581090618889, 0 },
    { "looped", 2, 7, 37251666738450, 0 },
    { "looped", -5, 3, 17376467129244, 0 },
    { "looped", 4, 1, 1904067711900, 0 },
    { "looped", 1234567, 89, 2708444604576767314, 0 },
    { "looped", -1, 6, 10309087564537, 0 },
    { "looped", INT64_MIN, 3, 14820663944338, 0 },
    { "looped", 9223372036854775807, 1, 2182390544346, 0 },
    { "looped", 255, 1000, 1869052768939, 0 },
    { "looped", 13, -2, 20246715944293, 0 },
    { "nested", 0, 0, 7, 0 },
    { "nested", 1, 2, 5, 0 },
    { "nested", 2, 7, -835, 0 },
    { "nested", -5, 3, -185, 0 },
    { "nested", 4, 1, -149, 0 },
    { "nested", 1234567, 89, -7103425356359648377, 0 },
    { "nested", -1, 6, 3, 0 },
    { "nested", INT64_MIN, 3, 9, 0 },
    { "nested", 9223372036854775807, 1, 9223372036854775807, 0 },
    { "nested", 255, 1000, -51324968917233, 0 },
    { "nested", 13, -2, -21015, 0 },
    { "twice", 0, 0, 487, 0 },
    { "twice", 1, 2, 280, 0 },
    { "twice", 2, 7, 76, 0 },
    { "twice", -5, 3, 1345, 0 },
    { "twice", 4, 1, 52, 0 },
    { "twice", 1234567, 89, 12901148410738123, 0 },
    { "twice", -1, 6, 226, 0 },
    { "twice", INT64_MIN, 3, 600, 0 },
    { "twice", 9223372036854775807, 1, -29, 0 },
    { "twice", 255, 1000, 66964667860, 0 },
    { "twice", 13, -2, 8912, 0 },
    { "divided", 0, 0, 265, 0 },
    { "divided", 1, 2, 685, 0 },
    { "divided", 2, 7, 1164, 0 },
    { "divided", -5, 3, 1065126881761, 0 },
    { "divided", 4, 1, 3670, 0 },
    { "divided", 1234567, 89, 876776703, 0 },
    { "divided", -1, 6, 532625588988, 0 },
    { "divided", INT64_MIN, 3, 657, 0 },
    { "divided", 9223372036854775807, 1, 4362862140719099, 0 },
    { "divided", 255, 1000, 62126, 0 },
    { "divided", 13, -2, 26161, 0 },
    { "swapped", 0, 0, -104, 0 },
    { "swapped", 1, 2, -158, 0 },
    { "swapped", 2, 7, -42, 0 },
    { "swapped", -5, 3, -182, 0 },
    { "swapped", 4, 1, -86, 0 },
    { "swapped", 1234567, 89, -26553986, 0 },
    { "swapped", -1, 6, -78, 0 },
    { "swapped", INT64_MIN, 3, -158, 0 },
    { "swapped", 9223372036854775807, 1, -2, 0 },
    { "swapped", 255, 1000, -22366, 0 },
    { "swapped", 13, -2, -326, 0 },
    { "pointed", 0, 0, 195024125, 0 },
    { "pointed", 1, 2, 9549434322, 0 },
    { "pointed", 2, 7, 35505120848, 0 },
    { "pointed", -5, 3, -388901367, 0 },
    { "pointed", 4, 1, 11060254082, 0 },
    { "pointed", 1234567, 89, 56533560018137159, 0 },
    { "pointed", -1, 6, -11256475209, 0 },
    { "pointed", INT64_MIN, 3, -9223372022986781236, 0 },
    { "pointed", 9223372036854775807, 1, 9223372033567944471, 0 },
    { "pointed", 255, 1000, 4567258226514, 0 },
    { "pointed", 13, -2, -24375490046, 0 },
    { "lent", 0, 0, 115, 0 },
    { "lent", 1, 2, 642, 0 },
    { "lent", 2, 7, 1686, 0 },
    { "lent", -5, 3, -1031, 0 },
    { "lent", 4, 1, 1018, 0 },
    { "lent", 1234567, 89, 256163275, 0 },
    { "lent", -1, 6, 668, 0 },
    { "lent", INT64_MIN, 3, -9223372036854774860, 0 },
    { "lent", 9223372036854775807, 1, -9223372036854775765, 0 },
    { "lent", 255, 1000, 263838, 0 },
    { "lent", 13, -2, 2002, 0 },
    { "small", 0, 0, -481, 0 },
    { "small", 1, 2, 6328, 0 },
    { "small", 2, 7, 2791, 0 },
    { "small", -5, 3, 1586, 0 },
    { "small", 4, 1, -718, 0 },
    { "small", 1234567, 89, 64147393, 0 },
    { "small", -1, 6, 9410, 0 },
    { "small", INT64_MIN, 3, 5628, 0 },
    { "small", 9223372036854775807, 1, 8438, 0 },
    { "small", 255, 1000, 62205, 0 },
    { "small", 13, -2, 93952333261, 0 },
    { "floating", 0, 0, -926, 0 },
    { "floating", 1, 2, 73, 0 },
    { "floating", 2, 7, 1168, 0 },
    { "floating", -5, 3, -807544, 0 },
    { "floating", 4, 1, 6077, 0 },
    { "floating", 1234567, 89, 1512166, 0 },
    { "floating", -1, 6, -711703, 0 },
    { "floating", INT64_MIN, 3, -2633, 0 },
    { "floating", 9223372036854775807, 1, -839257, 0 },
    { "floating", 255, 1000, 9519432, 0 },
    { "floating", 13, -2, 768099, 0 },
    { "calling", 0, 0, 1706192801, 0 },
    { "calling", 1, 2, 1059, 0 },
    { "calling", 2, 7, 2052, 0 },
    { "calling", -5, 3, -4899, 0 },
    { "calling", 4, 1, 53335096, 0 },
    { "calling", 1234567, 89, 1231135682, 0 },
    { "calling", -1, 6, -927, 0 },
    { "calling", INT64_MIN, 3, 66, 0 },
    { "calling", 9223372036854775807, 1, 53330131, 0 },
    { "calling", 255, 1000, 48403412073, 0 },
    { "calling", 13, -2, 52735068408, 0 },
    { "unread", 0, 0, 7, 0 },
    { "unread", 1, 2, 2, 0 },
    { "unread", 2, 7, 108, 0 },
    { "unread", -5, 3, 59, 0 },
    { "unread", 4, 1, 100, 0 },
    { "unread", 1234567, 89, 25926389, 0 },
    { "unread", -1, 6, 0, 0 },
    { "unread", INT64_MIN, 3, -9223372036854775802, 0 },
    { "unread", 9223372036854775807, 1, -9223372036854775803, 0 },
    { "unread", 255, 1000, 256, 0 },
    { "unread", 13, -2, 54, 0 },
    { "full", 0, 0, 62874160, 0 },
    { "full", 1, 2, 17778681074, 0 },
    { "full", 2, 7, 444453093, 0 },
    { "full", -5, 3, -4945288703657899424, 0 },
    { "full", 4, 1, -76681644124267343, 0 },
    { "full", 1234567, 89, 5293689061553491131, 0 },
    { "full", -1, 6, -88172074334642587, 0 },
    { "full", INT64_MIN, 3, 218597973507, 0 },
    { "full", 9223372036854775807, 1, 14336379, 0 },
    { "full", 255, 1000, 3836925154998160989, 0 },
    { "full", 13, -2, 275407286470841054, 0 },
    { "paired", 0, 0, 332, 0 },
    { "paired", 1, 2, 283, 0 },
    { "paired", 2, 7, 292, 0 },
    { "paired", -5, 3, 231, 0 },
    { "paired", 4, 1, 321, 0 },
    { "paired", 1234567, 89, 3861, 0 },
    { "paired", -1, 6, 241, 0 },
    { "paired", INT64_MIN, 3, -9223372036854775407, 0 },
    { "paired", 9223372036854775807, 1, 237, 0 },
    { "paired", 255, 1000, 8839, 0 },
    { "paired", 13, -2, 383, 0 },
    { "across", 0, 0, 3617, 0 },
    { "across", 1, 2, 16237, 0 },
    { "across", 2, 7, 50000, 0 },
    { "across", -5, 3, 6623, 0 },
    { "across", 4, 1, 31874, 0 },
    { "across", 1234567, 89, 10651909429474947, 0 },
    { "across", -1, 6, -11969, 0 },
    { "across", INT64_MIN, 3, -9223372036854760510, 0 },
    { "across", 9223372036854775807, 1, 9223372036854773515, 0 },
    { "across", 255, 1000, 22938188075, 0 },
    { "across", 13, -2, -130111, 0 },
    { "ignored", 0, 0, 0, 0 },
    { "ignored", 1, 2, 65, 0 },
    { "ignored", 2, 7, 255, 0 },
    { "ignored", -5, 3, -14, 0 },
    { "ignored", 4, 1, 179, 0 },
    { "ignored", 1234567, 89, 45039908, 0 },
    { "ignored", -1, 6, -25, 0 },
    { "ignored", INT64_MIN, 3, -9223372036854775691, 0 },
    { "ignored", 9223372036854775807, 1, 9223372036854775796, 0 },
    { "ignored", 255, 1000, 37697, 0 },
    { "ignored", 13, -2, -215, 0 },
    { "copies", 0, 0, 9910425, 0 },
    { "copies", 1, 2, 31713200, 0 },
    { "copies", 2, 7, 71981890, 0 },
    { "copies", -5, 3, 47950547, 0 },
    { "copies", 4, 1, 30152942, 0 },
    { "copies", 1234567, 89, 1533414835633, 0 },
    { "copies", -1, 6, 87186762, 0 },
    { "copies", INT64_MIN, 3, -9223372036818859224, 0 },
    { "copies", 9223372036854775807, 1, -9223372036824828511, 0 },
    { "copies", 255, 1000, 7113425652, 0 },
    { "copies", 13, -2, -31896040, 0 },
};

TEST_CASE(brief_locals)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, BRIEF_LOCALS));
    for (size_t k = 0; k < sizeof BRIEF_LOCAL_CASES / sizeof BRIEF_LOCAL_CASES[0]; k++) {
        CallCase t = BRIEF_LOCAL_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, BRIEF_LOCAL_FUNCTIONS, sizeof BRIEF_LOCAL_FUNCTIONS / sizeof BRIEF_LOCAL_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const GENERATED_BODIE_FUNCTIONS[] = { "gb_rounds", "gb_branches", "gb_results", "gb_copies" };

static const CallCase GENERATED_BODIE_CASES[] = {
    { "gb_rounds", 0, 0, 4284, 0 },
    { "gb_rounds", 1, 1, 4230, 0 },
    { "gb_rounds", 2, 3, 570, 0 },
    { "gb_rounds", 3, 2, 570, 0 },
    { "gb_rounds", 4, 4, 4204, 0 },
    { "gb_branches", 0, 0, 64, 0 },
    { "gb_branches", 1, 1, 99, 0 },
    { "gb_branches", 2, 3, 166, 0 },
    { "gb_branches", 3, 2, 137, 0 },
    { "gb_branches", 4, 4, 76, 0 },
    { "gb_results", 0, 0, 500000, 0 },
    { "gb_results", 1, 1, 510102, 0 },
    { "gb_results", 2, 3, 520204, 0 },
    { "gb_results", 3, 2, 530300, 0 },
    { "gb_results", 4, 4, 40400, 0 },
    { "gb_copies", 0, 0, 1211, 0 },
    { "gb_copies", 1, 1, 4031, 0 },
    { "gb_copies", 2, 3, 7231, 0 },
    { "gb_copies", 3, 2, 7231, 0 },
    { "gb_copies", 4, 4, 1211, 0 },
};

TEST_CASE(generated_bodies)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, GENERATED_BODIES));
    for (size_t k = 0; k < sizeof GENERATED_BODIE_CASES / sizeof GENERATED_BODIE_CASES[0]; k++) {
        CallCase t = GENERATED_BODIE_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, GENERATED_BODIE_FUNCTIONS, sizeof GENERATED_BODIE_FUNCTIONS / sizeof GENERATED_BODIE_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const FOLLOWED_CHECK_FUNCTIONS[] = { "followed_chase", "followed_strike", "followed_lowest", "followed_spot", "followed_defaults" };

static const CallCase FOLLOWED_CHECK_CASES[] = {
    { "followed_chase", 0, 0, 7, 0 },
    { "followed_chase", 0, 2, 9, 0 },
    { "followed_chase", 0, 3, 10, 0 },
    { "followed_chase", 0, -5, 2, 0 },
    { "followed_chase", 1, 2, 12, 0 },
    { "followed_chase", 1, 3, 13, 0 },
    { "followed_chase", 1, -5, 5, 0 },
    { "followed_chase", 2, 0, 14, 0 },
    { "followed_strike", 0, 0, -1, 0 },
    { "followed_strike", 1, 0, 1, 0 },
    { "followed_strike", 2, 0, 2, 0 },
    { "followed_strike", 3, 0, 3, 0 },
    { "followed_strike", 5, 0, 5, 0 },
    { "followed_strike", 6, 0, 6, 0 },
    { "followed_strike", 7, 0, 7, 0 },
    { "followed_lowest", 0, 0, 0, 0 },
    { "followed_lowest", 0, -5, -5, 0 },
    { "followed_lowest", 1, 2, 1, 0 },
    { "followed_lowest", 1, -5, -6, 0 },
    { "followed_lowest", 2, -5, -7, 0 },
    { "followed_lowest", 3, -5, -8, 0 },
    { "followed_lowest", 5, 2, 2, 0 },
    { "followed_lowest", 5, 3, 3, 0 },
    { "followed_spot", 0, 0, 4, 0 },
    { "followed_spot", 0, 2, 16, 0 },
    { "followed_spot", 0, 3, 13, 0 },
    { "followed_spot", 0, -5, -19, 0 },
    { "followed_spot", 1, 2, 5, 0 },
    { "followed_spot", 1, 3, 31, 0 },
    { "followed_spot", 1, -5, -17, 0 },
    { "followed_spot", 2, 0, 22, 0 },
    { "followed_defaults", 0, 0, 6, 0 },
    { "followed_defaults", 0, 2, 48, 0 },
    { "followed_defaults", 0, 3, 69, 0 },
    { "followed_defaults", 0, -5, -99, 0 },
    { "followed_defaults", 1, 2, 176, 0 },
    { "followed_defaults", 1, 3, 261, 0 },
    { "followed_defaults", 1, -5, -419, 0 },
    { "followed_defaults", 2, 0, 134, 0 },
};

TEST_CASE(followed_checks)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, FOLLOWED_CHECKS));
    for (size_t k = 0; k < sizeof FOLLOWED_CHECK_CASES / sizeof FOLLOWED_CHECK_CASES[0]; k++) {
        CallCase t = FOLLOWED_CHECK_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, FOLLOWED_CHECK_FUNCTIONS, sizeof FOLLOWED_CHECK_FUNCTIONS / sizeof FOLLOWED_CHECK_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const COMMA_PROGRAM_FUNCTIONS[] = { "indexes", "columns", "corner", "tiles", "far", "turns" };

static const CallCase COMMA_PROGRAM_CASES[] = {
    { "indexes", 0, 0, 90068, 0 },
    { "indexes", 1, 1, 22848, 0 },
    { "indexes", -5, 8, 89642, 0 },
    { "indexes", 3, -7, 56454, 0 },
    { "columns", 0, 4, 48, 0 },
    { "columns", 1, 9, 41, 0 },
    { "columns", 3, -2, 30, 0 },
    { "corner", 0, 0, 1961989357, 0 },
    { "corner", 1, 1, 645701549, 0 },
    { "corner", 1, 0, 645759869, 0 },
    { "tiles", 0, 0, 203, 0 },
    { "tiles", 1, 0, 903, 0 },
    { "tiles", 1, 1, 93, 0 },
    { "tiles", 0, 1, 23, 0 },
    { "far", 0, 0, 1, 0 },
    { "far", 1, 2, 6, 0 },
    { "far", 0, 2, 3, 0 },
    { "far", 2, 0, 0, TRAP_BOUNDS },
    { "far", 0, 3, 0, TRAP_BOUNDS },
    { "far", -1, 0, 0, TRAP_BOUNDS },
    { "far", 1, -1, 0, TRAP_BOUNDS },
    { "turns", 2, 4, 37, 0 },
    { "turns", -1, 10, 52, 0 },
};

TEST_CASE(runs_commas)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, COMMA_PROGRAM));
    for (size_t k = 0; k < sizeof COMMA_PROGRAM_CASES / sizeof COMMA_PROGRAM_CASES[0]; k++) {
        CallCase t = COMMA_PROGRAM_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, COMMA_PROGRAM_FUNCTIONS, sizeof COMMA_PROGRAM_FUNCTIONS / sizeof COMMA_PROGRAM_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const CONVERTED_PROGRAM_FUNCTIONS[] = { "renamed", "apart", "nested", "elements", "constants", "listed", "packed", "own", "checked", "overlapped", "taken" };

static const CallCase CONVERTED_PROGRAM_CASES[] = {
    { "renamed", 3, 4, 77, 0 },
    { "renamed", 4, 3, 77, 0 },
    { "renamed", -7, 2, -43, 0 },
    { "renamed", 2, -5, -23, 0 },
    { "renamed", INT64_MAX, 1, 6, 0 },
    { "apart", 3, 4, 317, 0 },
    { "apart", 4, 3, 417, 0 },
    { "apart", -7, 2, -685, 0 },
    { "apart", 2, -5, 209, 0 },
    { "apart", INT64_MAX, 1, -86, 0 },
    { "nested", 3, 4, 169, 0 },
    { "nested", 4, 3, 146, 0 },
    { "nested", -7, 2, -233, 0 },
    { "nested", 2, -5, 134, 0 },
    { "nested", INT64_MAX, 1, 6, 0 },
    { "elements", 3, 4, 0, TRAP_BOUNDS },
    { "elements", 4, 3, 0, TRAP_BOUNDS },
    { "elements", -7, 2, 78, 0 },
    { "elements", 2, -5, 0, TRAP_BOUNDS },
    { "elements", INT64_MAX, 1, 0, TRAP_BOUNDS },
    { "elements", 0, 0, 8, 0 },
    { "elements", 5, 3, 0, TRAP_BOUNDS },
    { "elements", 2, 7, 0, TRAP_BOUNDS },
    { "constants", 3, 4, 126092511, 0 },
    { "constants", 4, 3, 126073507, 0 },
    { "constants", -7, 2, 126092514, 0 },
    { "constants", 2, -5, 126073507, 0 },
    { "constants", INT64_MAX, 1, 126092509, 0 },
    { "listed", 3, 4, 24, 0 },
    { "listed", 4, 3, 55, 0 },
    { "listed", -7, 2, 24, 0 },
    { "listed", 2, -5, 55, 0 },
    { "listed", INT64_MAX, 1, 55, 0 },
    { "packed", 3, 4, 30403, 0 },
    { "packed", 4, 3, 40309, 0 },
    { "packed", -7, 2, 250203, 0 },
    { "packed", 2, -5, 25909, 0 },
    { "packed", INT64_MAX, 1, 310103, 0 },
    { "own", 3, 4, 47, 0 },
    { "own", 4, 3, 37, 0 },
    { "own", -7, 2, 27, 0 },
    { "own", 2, -5, -45, 0 },
    { "own", INT64_MAX, 1, -9223372036854775796, 0 },
    { "checked", 3, 4, 33, 0 },
    { "checked", 4, 3, 3, 0 },
    { "checked", -7, 2, -67, 0 },
    { "checked", 2, -5, -5, 0 },
    { "checked", INT64_MAX, 1, -7, 0 },
    { "overlapped", 3, 4, 73, 0 },
    { "overlapped", 4, 3, 74, 0 },
    { "overlapped", -7, 2, -47, 0 },
    { "overlapped", 2, -5, -26, 0 },
    { "overlapped", INT64_MAX, 1, 3, 0 },
    { "taken", 3, 4, 365, 0 },
    { "taken", 4, 3, 470, 0 },
    { "taken", -7, 2, -745, 0 },
    { "taken", 2, -5, 210, 0 },
    { "taken", INT64_MAX, 1, -90, 0 },
};

TEST_CASE(runs_converted)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, CONVERTED_PROGRAM));
    for (size_t k = 0; k < sizeof CONVERTED_PROGRAM_CASES / sizeof CONVERTED_PROGRAM_CASES[0]; k++) {
        CallCase t = CONVERTED_PROGRAM_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, CONVERTED_PROGRAM_FUNCTIONS, sizeof CONVERTED_PROGRAM_FUNCTIONS / sizeof CONVERTED_PROGRAM_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const VOID_VALUE_FUNCTIONS[] = { "set_counts", "passed_empty", "passed_between", "called_without_result", "attempted", "replied", "kept_without_memory", "marked_columns", "jumped", "built" };

static const CallCase VOID_VALUE_CASES[] = {
    { "set_counts", 0, 0, 1001, 0 },
    { "set_counts", 1, 2, 4170, 0 },
    { "set_counts", 2, 6, 4085, 0 },
    { "set_counts", -6, 15, 8255, 0 },
    { "set_counts", INT64_MAX, INT64_MIN, 1128, 0 },
    { "passed_empty", 0, 0, 55412, 0 },
    { "passed_empty", 1, 2, 108136, 0 },
    { "passed_empty", 2, 6, 199936, 0 },
    { "passed_empty", -6, 15, 266594, 0 },
    { "passed_empty", INT64_MAX, INT64_MIN, 41764, 0 },
    { "passed_between", 0, 0, 10001, 0 },
    { "passed_between", 1, 2, 90011, 0 },
    { "passed_between", 2, 6, 210029, 0 },
    { "passed_between", -6, 15, 10310561, 0 },
    { "passed_between", INT64_MAX, INT64_MIN, 10210511, 0 },
    { "called_without_result", 0, 0, 2009611, 0 },
    { "called_without_result", 1, 2, 2826343, 0 },
    { "called_without_result", 2, 6, 3824571, 0 },
    { "called_without_result", -6, 15, -440585, 0 },
    { "called_without_result", INT64_MAX, INT64_MIN, 1374375, 0 },
    { "attempted", 0, 0, 0, 0 },
    { "attempted", 1, 2, -1, 0 },
    { "attempted", 2, 6, 3, 0 },
    { "attempted", -6, 15, -2, 0 },
    { "attempted", INT64_MAX, INT64_MIN, -1, 0 },
    { "replied", 0, 0, -1001000, 0 },
    { "replied", 1, 2, 5002008, 0 },
    { "replied", 2, 6, 5008032, 0 },
    { "replied", -6, 15, 5009036, 0 },
    { "replied", INT64_MAX, INT64_MIN, -9223372036849776809, 0 },
    { "kept_without_memory", 5, 0, 937, 0 },
    { "kept_without_memory", 8, 2, 724, 0 },
    { "kept_without_memory", 21, 15, 2808, 0 },
    { "kept_without_memory", 31, -4, 4371, 0 },
    { "kept_without_memory", 0, 0, 0, TRAP_BOUNDS },
    { "kept_without_memory", 1, 2, 0, TRAP_BOUNDS },
    { "kept_without_memory", 3, 6, 0, TRAP_BOUNDS },
    { "marked_columns", 0, 0, 486, 0 },
    { "marked_columns", 1, 2, 509, 0 },
    { "marked_columns", 2, 6, 542, 0 },
    { "marked_columns", -6, 15, 483, 0 },
    { "marked_columns", INT64_MAX, INT64_MIN, 473, 0 },
    { "jumped", 0, 0, 0, 0 },
    { "jumped", 1, 2, 23, 0 },
    { "jumped", 2, 6, 3524, 0 },
    { "jumped", -6, 15, -2747436721190725608, 0 },
    { "jumped", INT64_MAX, INT64_MIN, 4098586502471555199, 0 },
    { "built", 0, 0, 407, 0 },
    { "built", 2, -9, 317, 0 },
    { "built", 4, INT64_MIN, 407, 0 },
    { "built", 3, 1, 0, TRAP_BOUNDS },
};

TEST_CASE(void_values)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, VOID_VALUES));
    for (size_t k = 0; k < sizeof VOID_VALUE_CASES / sizeof VOID_VALUE_CASES[0]; k++) {
        CallCase t = VOID_VALUE_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, VOID_VALUE_FUNCTIONS, sizeof VOID_VALUE_FUNCTIONS / sizeof VOID_VALUE_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const EMPTY_ARM_FUNCTIONS[] = { "arms_without_values", "arms_that_fail", "arms_tried", "arms_kept", "arms_of_literals", "arms_in_copies", "arms_known" };

static const CallCase EMPTY_ARM_CASES[] = {
    { "arms_without_values", 0, 0, 0, 0 },
    { "arms_without_values", 1, 2, 32, 0 },
    { "arms_without_values", 5, 7, 5899, 0 },
    { "arms_without_values", 6, -3, 0, 0 },
    { "arms_without_values", 15, 14, 9, 0 },
    { "arms_without_values", INT64_MAX, INT64_MIN, -9223372036854775530, 0 },
    { "arms_that_fail", 0, 0, 0, 0 },
    { "arms_that_fail", 1, 2, 202, 0 },
    { "arms_that_fail", 5, 7, 1003, 0 },
    { "arms_that_fail", 6, -3, 43, 0 },
    { "arms_that_fail", 15, 14, 1054, 0 },
    { "arms_that_fail", INT64_MAX, INT64_MIN, 30905, 0 },
    { "arms_tried", 0, 0, 1200578600, 0 },
    { "arms_tried", 1, 2, 1288350757002, 0 },
    { "arms_tried", 5, 7, 39987540349700, 0 },
    { "arms_tried", 6, -3, 582415641600, 0 },
    { "arms_tried", 15, 14, 44553936000, 0 },
    { "arms_tried", INT64_MAX, INT64_MIN, -9223370655729119008, 0 },
    { "arms_kept", 0, 0, 1027120, 0 },
    { "arms_kept", 1, 2, 65222, 0 },
    { "arms_kept", 5, 7, 110, 0 },
    { "arms_kept", 6, -3, 6210, 0 },
    { "arms_kept", 15, 14, 14480220, 0 },
    { "arms_kept", INT64_MAX, INT64_MIN, -28880, 0 },
    { "arms_of_literals", 0, 0, 64, 0 },
    { "arms_of_literals", 1, 2, 1986, 0 },
    { "arms_of_literals", 5, 7, 993, 0 },
    { "arms_of_literals", 6, -3, 30816, 0 },
    { "arms_of_literals", 15, 14, 45199, 0 },
    { "arms_of_literals", INT64_MAX, INT64_MIN, -9223372036854745953, 0 },
    { "arms_in_copies", 0, 0, 55, 0 },
    { "arms_in_copies", 1, 2, 55, 0 },
    { "arms_in_copies", 5, 7, 50290, 0 },
    { "arms_in_copies", 6, -3, 1915, 0 },
    { "arms_in_copies", 15, 14, 148630, 0 },
    { "arms_in_copies", INT64_MAX, INT64_MIN, -255, 0 },
    { "arms_known", 0, 0, 90, 0 },
    { "arms_known", 1, 2, 192, 0 },
    { "arms_known", 5, 7, 684, 0 },
    { "arms_known", 6, -3, 365, 0 },
    { "arms_known", 15, 14, 1716, 0 },
    { "arms_known", INT64_MAX, INT64_MIN, -9223372036854775746, 0 },
};

TEST_CASE(empty_arms)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, EMPTY_ARMS));
    for (size_t k = 0; k < sizeof EMPTY_ARM_CASES / sizeof EMPTY_ARM_CASES[0]; k++) {
        CallCase t = EMPTY_ARM_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, EMPTY_ARM_FUNCTIONS, sizeof EMPTY_ARM_FUNCTIONS / sizeof EMPTY_ARM_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const LOGGED_ERROR_FUNCTIONS[] = { "logged", "logged_larger", "logged_in_loops" };

static const CallCase LOGGED_ERROR_CASES[] = {
    { "logged", 0, 0, 0, 0 },
    { "logged", 1, 2, 2083, 0 },
    { "logged", 5, 7, 65, 0 },
    { "logged", 6, -3, 3044, 0 },
    { "logged", 15, 14, 2083, 0 },
    { "logged", INT64_MAX, INT64_MIN, 2083, 0 },
    { "logged_larger", 0, 0, 1, 0 },
    { "logged_larger", 1, 2, 7968, 0 },
    { "logged_larger", 5, 7, 7977, 0 },
    { "logged_larger", 6, -3, 227, 0 },
    { "logged_larger", 15, 14, 208069996, 0 },
    { "logged_larger", INT64_MAX, INT64_MIN, 218189, 0 },
    { "logged_in_loops", 0, 0, 358837, 0 },
    { "logged_in_loops", 1, 2, 368699495701, 0 },
    { "logged_in_loops", 5, 7, 11511308210656, 0 },
    { "logged_in_loops", 6, -3, 11881665338019695, 0 },
    { "logged_in_loops", 15, 14, 342113691030447925, 0 },
    { "logged_in_loops", INT64_MAX, INT64_MIN, 396172410003, 0 },
};

TEST_CASE(logged_errors)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, LOGGED_ERRORS));
    for (size_t k = 0; k < sizeof LOGGED_ERROR_CASES / sizeof LOGGED_ERROR_CASES[0]; k++) {
        CallCase t = LOGGED_ERROR_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, LOGGED_ERROR_FUNCTIONS, sizeof LOGGED_ERROR_FUNCTIONS / sizeof LOGGED_ERROR_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const NEVER_RETURN_FUNCTIONS[] = { "ends_beside_nil", "ends_in_handlers", "ends_in_arms", "ends_late", "ends_after_checks", "ends_in_copies", "ends_known" };

static const CallCase NEVER_RETURN_CASES[] = {
    { "ends_beside_nil", 0, 0, 3, 0 },
    { "ends_beside_nil", 1, 2, 16, 0 },
    { "ends_beside_nil", 3, 3, 0, TRAP_ASSERT },
    { "ends_beside_nil", 5, 7, 63, 0 },
    { "ends_beside_nil", 2, 6, 31, 0 },
    { "ends_beside_nil", 6, 1, 0, TRAP_ASSERT },
    { "ends_beside_nil", 2, 1, 26, 0 },
    { "ends_beside_nil", 13, 9, 155, 0 },
    { "ends_beside_nil", 4, 8, 55, 0 },
    { "ends_beside_nil", -3, 4, -26, 0 },
    { "ends_beside_nil", 101, 0, 1114, 0 },
    { "ends_beside_nil", INT64_MAX, INT64_MIN, 0, TRAP_ASSERT },
    { "ends_in_handlers", 0, 0, 5, 0 },
    { "ends_in_handlers", 1, 2, 15, 0 },
    { "ends_in_handlers", 3, 3, 17, 0 },
    { "ends_in_handlers", 5, 7, 0, TRAP_ASSERT },
    { "ends_in_handlers", 2, 6, 29, 0 },
    { "ends_in_handlers", 6, 1, 0, TRAP_ASSERT },
    { "ends_in_handlers", 2, 1, 13, 0 },
    { "ends_in_handlers", 13, 9, 0, TRAP_ASSERT },
    { "ends_in_handlers", 4, 8, 45, 0 },
    { "ends_in_handlers", -3, 4, 0, TRAP_ASSERT },
    { "ends_in_handlers", 101, 0, 0, TRAP_ASSERT },
    { "ends_in_handlers", INT64_MAX, INT64_MIN, 0, TRAP_ASSERT },
    { "ends_in_arms", 0, 0, 5, 0 },
    { "ends_in_arms", 1, 2, 0, TRAP_ASSERT },
    { "ends_in_arms", 3, 3, 0, TRAP_ASSERT },
    { "ends_in_arms", 5, 7, 0, TRAP_ASSERT },
    { "ends_in_arms", 2, 6, 0, TRAP_ASSERT },
    { "ends_in_arms", 6, 1, 0, TRAP_ASSERT },
    { "ends_in_arms", 2, 1, 0, TRAP_ASSERT },
    { "ends_in_arms", 13, 9, 0, TRAP_ASSERT },
    { "ends_in_arms", 4, 8, 33, 0 },
    { "ends_in_arms", -3, 4, 0, TRAP_ASSERT },
    { "ends_in_arms", 101, 0, 0, TRAP_ASSERT },
    { "ends_in_arms", INT64_MAX, INT64_MIN, 0, TRAP_ASSERT },
    { "ends_in_arms", 4, 2, 32, 0 },
    { "ends_in_arms", 7, 4, 33, 0 },
    { "ends_late", 0, 0, 2, 0 },
    { "ends_late", 1, 2, 2, 0 },
    { "ends_late", 3, 3, 0, TRAP_ASSERT },
    { "ends_late", 5, 7, 7, 0 },
    { "ends_late", 2, 6, 7, 0 },
    { "ends_late", 6, 1, 0, TRAP_ASSERT },
    { "ends_late", 2, 1, 0, TRAP_ASSERT },
    { "ends_late", 13, 9, 9, 0 },
    { "ends_late", 4, 8, 6, 0 },
    { "ends_late", -3, 4, 4, 0 },
    { "ends_late", 101, 0, 0, 0 },
    { "ends_late", INT64_MAX, INT64_MIN, 0, TRAP_ASSERT },
    { "ends_after_checks", 0, 0, 0, 0 },
    { "ends_after_checks", 1, 2, 5, 0 },
    { "ends_after_checks", 3, 3, 0, TRAP_ASSERT },
    { "ends_after_checks", 5, 7, 0, TRAP_ASSERT },
    { "ends_after_checks", 2, 6, 0, TRAP_ASSERT },
    { "ends_after_checks", 6, 1, 13, 0 },
    { "ends_after_checks", 2, 1, 5, 0 },
    { "ends_after_checks", 13, 9, 9, 0 },
    { "ends_after_checks", 4, 8, 44, 0 },
    { "ends_after_checks", -3, 4, 4, 0 },
    { "ends_after_checks", 101, 0, 0, 0 },
    { "ends_after_checks", INT64_MAX, INT64_MIN, 0, TRAP_ASSERT },
    { "ends_in_copies", 0, 0, 0, 0 },
    { "ends_in_copies", 1, 2, 6, 0 },
    { "ends_in_copies", 3, 3, 0, TRAP_ASSERT },
    { "ends_in_copies", 5, 7, 0, TRAP_ASSERT },
    { "ends_in_copies", 2, 6, 0, TRAP_ASSERT },
    { "ends_in_copies", 6, 1, 0, TRAP_ASSERT },
    { "ends_in_copies", 2, 1, 0, TRAP_ASSERT },
    { "ends_in_copies", 13, 9, 0, TRAP_ASSERT },
    { "ends_in_copies", 4, 8, 24, 0 },
    { "ends_in_copies", -3, 4, -8, 0 },
    { "ends_in_copies", 101, 0, 404, 0 },
    { "ends_in_copies", INT64_MAX, INT64_MIN, 0, TRAP_ASSERT },
    { "ends_known", 0, 0, 0, TRAP_ASSERT },
    { "ends_known", 1, 2, 0, TRAP_ASSERT },
    { "ends_known", 3, 3, 0, TRAP_ASSERT },
    { "ends_known", 5, 7, 109, 0 },
    { "ends_known", 2, 6, 50, 0 },
    { "ends_known", 6, 1, 119, 0 },
    { "ends_known", 2, 1, 43, 0 },
    { "ends_known", 13, 9, 252, 0 },
    { "ends_known", 4, 8, 0, TRAP_ASSERT },
    { "ends_known", -3, 4, -49, 0 },
    { "ends_known", 101, 0, 0, TRAP_ASSERT },
    { "ends_known", INT64_MAX, INT64_MIN, 0, TRAP_ASSERT },
};

TEST_CASE(never_returns)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, NEVER_RETURNS));
    for (size_t k = 0; k < sizeof NEVER_RETURN_CASES / sizeof NEVER_RETURN_CASES[0]; k++) {
        CallCase t = NEVER_RETURN_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, NEVER_RETURN_FUNCTIONS, sizeof NEVER_RETURN_FUNCTIONS / sizeof NEVER_RETURN_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const TEXT_ARM_FUNCTIONS[] = {
    "texts_ranked",
    "texts_cut",
    "texts_written",
    "texts_walked",
    "texts_nested",
    "texts_held",
    "texts_given",
    "texts_known",
    "texts_statement",
    "texts_many",
    "texts_alike",
    "texts_computed",
    "texts_placed",
    "enum_ranges",
};

static const CallCase TEXT_ARM_CASES[] = {
    { "texts_ranked", 0, 0, 3698271552055475460, 0 },
    { "texts_ranked", 1, 2, 3277779781807158531, 0 },
    { "texts_ranked", 3, 3, 2436796241310525173, 0 },
    { "texts_ranked", 5, 7, 1595812700813891215, 0 },
    { "texts_ranked", 2, 6, 2857288011558842102, 0 },
    { "texts_ranked", 6, 1, 1175320930565574586, 0 },
    { "texts_ranked", 8, 11, 334337390068940728, 0 },
    { "texts_ranked", 13, 9, -1768121461172642817, 0 },
    { "texts_ranked", 4, 8, 2016304471062208544, 0 },
    { "texts_ranked", 23, 24, -5973039163655810407, 0 },
    { "texts_ranked", 40, 30, 5325344815832355316, 0 },
    { "texts_ranked", 127, 31, 5636048951647892925, 0 },
    { "texts_ranked", -3, 4, 4959746862800426147, 0 },
    { "texts_ranked", 101, 0, -1877909095605421037, 0 },
    { "texts_ranked", INT64_MAX, INT64_MIN, -5104608714550983519, 0 },
    { "texts_cut", 0, 0, 1, 0 },
    { "texts_cut", 1, 2, 20, 0 },
    { "texts_cut", 3, 3, 30, 0 },
    { "texts_cut", 5, 7, 70, 0 },
    { "texts_cut", 2, 6, 60, 0 },
    { "texts_cut", 6, 1, 10, 0 },
    { "texts_cut", 8, 11, 110, 0 },
    { "texts_cut", 13, 9, 90, 0 },
    { "texts_cut", 4, 8, 7, 0 },
    { "texts_cut", 23, 24, 80, 0 },
    { "texts_cut", 40, 30, 140, 0 },
    { "texts_cut", 127, 31, 70, 0 },
    { "texts_cut", -3, 4, 40, 0 },
    { "texts_cut", 101, 0, 1, 0 },
    { "texts_cut", INT64_MAX, INT64_MIN, 1, 0 },
    { "texts_written", 0, 0, 1000, 0 },
    { "texts_written", 1, 2, 1002, 0 },
    { "texts_written", 3, 3, 5003, 0 },
    { "texts_written", 5, 7, 5007, 0 },
    { "texts_written", 2, 6, 1006, 0 },
    { "texts_written", 6, 1, 5001, 0 },
    { "texts_written", 8, 11, 5011, 0 },
    { "texts_written", 13, 9, 5009, 0 },
    { "texts_written", 4, 8, 5008, 0 },
    { "texts_written", 23, 24, 5024, 0 },
    { "texts_written", 40, 30, 5030, 0 },
    { "texts_written", 127, 31, 4031, 0 },
    { "texts_written", -3, 4, 5004, 0 },
    { "texts_written", 101, 0, 5000, 0 },
    { "texts_written", INT64_MAX, INT64_MIN, INT64_MIN, 0 },
    { "texts_walked", 0, 0, 285, 0 },
    { "texts_walked", 1, 2, 6589, 0 },
    { "texts_walked", 3, 3, 14689, 0 },
    { "texts_walked", 5, 7, 22788, 0 },
    { "texts_walked", 2, 6, 1185, 0 },
    { "texts_walked", 6, 1, 2986, 0 },
    { "texts_walked", 8, 11, 3886, 0 },
    { "texts_walked", 13, 9, 55188, 0 },
    { "texts_walked", 4, 8, 832792, 0 },
    { "texts_walked", 23, 24, 95688, 0 },
    { "texts_walked", 40, 30, 18286, 0 },
    { "texts_walked", 127, 31, 516888, 0 },
    { "texts_walked", -3, 4, -9612, 0 },
    { "texts_walked", 101, 0, 18520071, 0 },
    { "texts_walked", INT64_MAX, INT64_MIN, -1513, 0 },
    { "texts_nested", 0, 0, 32, 0 },
    { "texts_nested", 1, 2, 16, 0 },
    { "texts_nested", 3, 3, 32, 0 },
    { "texts_nested", 5, 7, 32, 0 },
    { "texts_nested", 2, 6, 32, 0 },
    { "texts_nested", 6, 1, 16, 0 },
    { "texts_nested", 8, 11, 16, 0 },
    { "texts_nested", 13, 9, -100, 0 },
    { "texts_nested", 4, 8, 32, 0 },
    { "texts_nested", 23, 24, 20, 0 },
    { "texts_nested", 40, 30, 32, 0 },
    { "texts_nested", 127, 31, 32, 0 },
    { "texts_nested", -3, 4, 32, 0 },
    { "texts_nested", 101, 0, 32, 0 },
    { "texts_nested", INT64_MAX, INT64_MIN, 32, 0 },
    { "texts_held", 0, 0, 1206, 0 },
    { "texts_held", 1, 2, 205, 0 },
    { "texts_held", 3, 3, 307, 0 },
    { "texts_held", 5, 7, 305, 0 },
    { "texts_held", 2, 6, 2104, 0 },
    { "texts_held", 6, 1, 2104, 0 },
    { "texts_held", 8, 11, 3206, 0 },
    { "texts_held", 13, 9, 205, 0 },
    { "texts_held", 4, 8, 1206, 0 },
    { "texts_held", 23, 24, 107, 0 },
    { "texts_held", 40, 30, 2206, 0 },
    { "texts_held", 127, 31, 307, 0 },
    { "texts_held", -3, 4, 105, 0 },
    { "texts_held", 101, 0, 105, 0 },
    { "texts_held", INT64_MAX, INT64_MIN, 107, 0 },
    { "texts_given", 0, 0, 45, 0 },
    { "texts_given", 1, 2, 31, 0 },
    { "texts_given", 3, 3, 25, 0 },
    { "texts_given", 5, 7, 25, 0 },
    { "texts_given", 2, 6, 31, 0 },
    { "texts_given", 6, 1, 21, 0 },
    { "texts_given", 8, 11, 106, 0 },
    { "texts_given", 13, 9, 33, 0 },
    { "texts_given", 4, 8, 25, 0 },
    { "texts_given", 23, 24, 41, 0 },
    { "texts_given", 40, 30, 61, 0 },
    { "texts_given", 127, 31, 25, 0 },
    { "texts_given", -3, 4, 31, 0 },
    { "texts_given", 101, 0, 35, 0 },
    { "texts_given", INT64_MAX, INT64_MIN, 33, 0 },
    { "texts_known", 0, 0, 4323, 0 },
    { "texts_known", 1, 2, 4330, 0 },
    { "texts_known", 3, 3, 4335, 0 },
    { "texts_known", 5, 7, 4349, 0 },
    { "texts_known", 2, 6, 4343, 0 },
    { "texts_known", 6, 1, 4332, 0 },
    { "texts_known", 8, 11, 4364, 0 },
    { "texts_known", 13, 9, 4363, 0 },
    { "texts_known", 4, 8, 4351, 0 },
    { "texts_known", 23, 24, 4418, 0 },
    { "texts_known", 40, 30, 4453, 0 },
    { "texts_known", 127, 31, 4543, 0 },
    { "texts_known", -3, 4, 4332, 0 },
    { "texts_known", 101, 0, 4424, 0 },
    { "texts_known", INT64_MAX, INT64_MIN, 4322, 0 },
    { "texts_statement", 0, 0, 1, 0 },
    { "texts_statement", 1, 2, 8, 0 },
    { "texts_statement", 3, 3, 4, 0 },
    { "texts_statement", 5, 7, 16, 0 },
    { "texts_statement", 2, 6, 3, 0 },
    { "texts_statement", 6, 1, 13, 0 },
    { "texts_statement", 8, 11, 14, 0 },
    { "texts_statement", 13, 9, 14, 0 },
    { "texts_statement", 4, 8, 5, 0 },
    { "texts_statement", 23, 24, 24, 0 },
    { "texts_statement", 40, 30, 41, 0 },
    { "texts_statement", 127, 31, 128, 0 },
    { "texts_statement", -3, 4, -2, 0 },
    { "texts_statement", 101, 0, 102, 0 },
    { "texts_statement", INT64_MAX, INT64_MIN, INT64_MIN, 0 },
    { "texts_many", 0, 0, 2479884504645351678, 0 },
    { "texts_many", 1, 2, 8348471349049657663, 0 },
    { "texts_many", 3, 3, 1849146849272876433, 0 },
    { "texts_many", 5, 7, -4860423535628063213, 0 },
    { "texts_many", 2, 6, 7927979578801340832, 0 },
    { "texts_many", 6, 1, 7717733693677182420, 0 },
    { "texts_many", 8, 11, 587671538527925942, 0 },
    { "texts_many", 13, 9, -6121898846373013701, 0 },
    { "texts_many", 4, 8, 7507487808553024002, 0 },
    { "texts_many", 23, 24, 3723061876318172533, 0 },
    { "texts_many", 40, 30, 7068698099232577542, 0 },
    { "texts_many", 127, 31, 953269491559853901, 0 },
    { "texts_many", -3, 4, 8768963119297974491, 0 },
    { "texts_many", 101, 0, -5527757069144797693, 0 },
    { "texts_many", INT64_MAX, INT64_MIN, -454408917556801315, 0 },
    { "texts_alike", 0, 0, 1, 0 },
    { "texts_alike", 1, 2, 1, 0 },
    { "texts_alike", 3, 3, 3, 0 },
    { "texts_alike", 5, 7, 5, 0 },
    { "texts_alike", 2, 6, 7, 0 },
    { "texts_alike", 6, 1, 8, 0 },
    { "texts_alike", 8, 11, 14, 0 },
    { "texts_alike", 13, 9, 13, 0 },
    { "texts_alike", 4, 8, 4, 0 },
    { "texts_alike", 23, 24, 23, 0 },
    { "texts_alike", 40, 30, 40, 0 },
    { "texts_alike", 127, 31, 127, 0 },
    { "texts_alike", -3, 4, 0, 0 },
    { "texts_alike", 101, 0, 102, 0 },
    { "texts_alike", INT64_MAX, INT64_MIN, INT64_MIN, 0 },
    { "texts_computed", 0, 0, 14688, 0 },
    { "texts_computed", 1, 2, 14692, 0 },
    { "texts_computed", 3, 3, 14697, 0 },
    { "texts_computed", 5, 7, 14688, 0 },
    { "texts_computed", 2, 6, 14688, 0 },
    { "texts_computed", 6, 1, 14692, 0 },
    { "texts_computed", 8, 11, 14743, 0 },
    { "texts_computed", 13, 9, 14751, 0 },
    { "texts_computed", 4, 8, 14712, 0 },
    { "texts_computed", 23, 24, 15000, 0 },
    { "texts_computed", 40, 30, 14688, 0 },
    { "texts_computed", 127, 31, 14781, 0 },
    { "texts_computed", -3, 4, 14688, 0 },
    { "texts_computed", 101, 0, 14688, 0 },
    { "texts_computed", INT64_MAX, INT64_MIN, -9223372036854761120, 0 },
    { "texts_placed", 0, 0, 7, 0 },
    { "texts_placed", 1, 2, 1023, 0 },
    { "texts_placed", 3, 3, 2046, 0 },
    { "texts_placed", 5, 7, 3078, 0 },
    { "texts_placed", 2, 6, 3044, 0 },
    { "texts_placed", 6, 1, 1077, 0 },
    { "texts_placed", 8, 11, 4121, 0 },
    { "texts_placed", 13, 9, 4171, 0 },
    { "texts_placed", 4, 8, 3071, 0 },
    { "texts_placed", 23, 24, 10320, 0 },
    { "texts_placed", 40, 30, 15522, 0 },
    { "texts_placed", 127, 31, 16480, 0 },
    { "texts_placed", -3, 4, 1984, 0 },
    { "texts_placed", 101, 0, 1118, 0 },
    { "texts_placed", INT64_MAX, INT64_MIN, 4611686018427387900, 0 },
    { "enum_ranges", 0, 0, 1570, 0 },
    { "enum_ranges", 1, 2, 1597, 0 },
    { "enum_ranges", 3, 3, 1584, 0 },
    { "enum_ranges", 5, 7, 1602, 0 },
    { "enum_ranges", 2, 6, 1598, 0 },
    { "enum_ranges", 6, 1, 1902, 0 },
    { "enum_ranges", 8, 11, 1580, 0 },
    { "enum_ranges", 13, 9, 1604, 0 },
    { "enum_ranges", 4, 8, 1570, 0 },
    { "enum_ranges", 23, 24, 1874, 0 },
    { "enum_ranges", 40, 30, 1600, 0 },
    { "enum_ranges", 127, 31, 1904, 0 },
    { "enum_ranges", -3, 4, 1589, 0 },
    { "enum_ranges", 101, 0, 1565, 0 },
    { "enum_ranges", INT64_MAX, INT64_MIN, 1874, 0 },
};

TEST_CASE(text_arms)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, TEXT_ARMS));
    for (size_t k = 0; k < sizeof TEXT_ARM_CASES / sizeof TEXT_ARM_CASES[0]; k++) {
        CallCase t = TEXT_ARM_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, TEXT_ARM_FUNCTIONS, sizeof TEXT_ARM_FUNCTIONS / sizeof TEXT_ARM_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const NAMED_CHECK_FUNCTIONS[] = { "named_locals", "named_fields", "named_rounds", "named_members", "named_globals", "named_lists", "checked_around", "checked_beside" };

static const CallCase NAMED_CHECK_CASES[] = {
    { "named_locals", 0, 0, 204, 0 },
    { "named_locals", 1, 0, 15, 0 },
    { "named_locals", 1, 1, 40, 0 },
    { "named_locals", 2, 4, 204, 0 },
    { "named_locals", 3, 3, 225, 0 },
    { "named_locals", 3, 8, 204, 0 },
    { "named_locals", 5, 7, 406, 0 },
    { "named_locals", 6, 2, 204, 0 },
    { "named_locals", 7, -1, 185, 0 },
    { "named_locals", -1, 5, 245, 0 },
    { "named_locals", 9223372036854775807, 9223372036854775807, 185, 0 },
    { "named_locals", -9223372036854775807, 6, 177, 0 },
    { "named_fields", 0, 0, 64, 0 },
    { "named_fields", 1, 0, 65, 0 },
    { "named_fields", 1, 1, 65, 0 },
    { "named_fields", 2, 4, 57, 0 },
    { "named_fields", 3, 3, 40, 0 },
    { "named_fields", 3, 8, 100, 0 },
    { "named_fields", 5, 7, 69, 0 },
    { "named_fields", 6, 2, 31, 0 },
    { "named_fields", 7, -1, 17, 0 },
    { "named_fields", -1, 5, 63, 0 },
    { "named_fields", 9223372036854775807, 9223372036854775807, 9, 0 },
    { "named_fields", -9223372036854775807, 6, -9223372036854775743, 0 },
    { "named_rounds", 0, 0, 1, 0 },
    { "named_rounds", 1, 0, 126, 0 },
    { "named_rounds", 1, 1, 166, 0 },
    { "named_rounds", 2, 4, 893, 0 },
    { "named_rounds", 3, 3, 2351, 0 },
    { "named_rounds", 3, 8, 4171, 0 },
    { "named_rounds", 5, 7, 34424, 0 },
    { "named_rounds", 6, 2, 54109, 0 },
    { "named_rounds", 7, -1, 73793, 0 },
    { "named_rounds", -1, 5, 250937, 0 },
    { "named_rounds", 9223372036854775807, 9223372036854775807, 73793, 0 },
    { "named_rounds", -9223372036854775807, 6, 366, 0 },
    { "named_members", 0, 0, 13, 0 },
    { "named_members", 1, 0, 13, 0 },
    { "named_members", 1, 1, 22, 0 },
    { "named_members", 2, 4, 13, 0 },
    { "named_members", 3, 3, 39, 0 },
    { "named_members", 3, 8, 87, 0 },
    { "named_members", 5, 7, 89, 0 },
    { "named_members", 6, 2, 13, 0 },
    { "named_members", 7, -1, -5, 0 },
    { "named_members", -1, 5, 59, 0 },
    { "named_members", 9223372036854775807, 9223372036854775807, 9223372036854775795, 0 },
    { "named_members", -9223372036854775807, 6, -9223372036854775735, 0 },
    { "named_globals", 0, 0, 2, 0 },
    { "named_globals", 1, 0, 4, 0 },
    { "named_globals", 1, 1, 8, 0 },
    { "named_globals", 2, 4, 2, 0 },
    { "named_globals", 3, 3, 16, 0 },
    { "named_globals", 3, 8, 36, 0 },
    { "named_globals", 5, 7, 32, 0 },
    { "named_globals", 6, 2, 2, 0 },
    { "named_globals", 7, -1, 0, 0 },
    { "named_globals", -1, 5, 24, 0 },
    { "named_globals", 9223372036854775807, 9223372036854775807, 0, 0 },
    { "named_globals", -9223372036854775807, 6, 28, 0 },
    { "named_lists", 0, 0, 35, 0 },
    { "named_lists", 1, 0, 11, 0 },
    { "named_lists", 1, 1, 9, 0 },
    { "named_lists", 2, 4, 35, 0 },
    { "named_lists", 3, 3, 21, 0 },
    { "named_lists", 3, 8, 41, 0 },
    { "named_lists", 5, 7, 39, 0 },
    { "named_lists", 6, 2, 35, 0 },
    { "named_lists", 7, -1, 21, 0 },
    { "named_lists", -1, 5, 15, 0 },
    { "named_lists", 9223372036854775807, 9223372036854775807, -3, 0 },
    { "named_lists", -9223372036854775807, 6, -9223372036854775779, 0 },
    { "checked_around", 0, 0, 1, 0 },
    { "checked_around", 1, 0, 17, 0 },
    { "checked_around", 1, 1, 314, 0 },
    { "checked_around", 2, 4, 1, 0 },
    { "checked_around", 3, 3, 575, 0 },
    { "checked_around", 3, 8, 1520, 0 },
    { "checked_around", 5, 7, 2096, 0 },
    { "checked_around", 6, 2, 1, 0 },
    { "checked_around", 7, -1, -181, 0 },
    { "checked_around", -1, 5, 953, 0 },
    { "checked_around", 9223372036854775807, 9223372036854775807, 9223372036854775627, 0 },
    { "checked_around", -9223372036854775807, 6, 1799, 0 },
    { "checked_beside", 0, 0, 4, 0 },
    { "checked_beside", 1, 0, 7, 0 },
    { "checked_beside", 1, 1, 19, 0 },
    { "checked_beside", 2, 4, 4, 0 },
    { "checked_beside", 3, 3, 13, 0 },
    { "checked_beside", 3, 8, 28, 0 },
    { "checked_beside", 5, 7, 25, 0 },
    { "checked_beside", 6, 2, 4, 0 },
    { "checked_beside", 7, -1, 1, 0 },
    { "checked_beside", -1, 5, 19, 0 },
    { "checked_beside", 9223372036854775807, 9223372036854775807, -9223372036854775807, 0 },
    { "checked_beside", -9223372036854775807, 6, 79, 0 },
};

TEST_CASE(named_checks)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, NAMED_CHECKS));
    for (size_t k = 0; k < sizeof NAMED_CHECK_CASES / sizeof NAMED_CHECK_CASES[0]; k++) {
        CallCase t = NAMED_CHECK_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, NAMED_CHECK_FUNCTIONS, sizeof NAMED_CHECK_FUNCTIONS / sizeof NAMED_CHECK_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const DEFERRED_READ_FUNCTIONS[] = { "dc_plain", "dc_number", "dc_pair", "dc_list", "dc_field", "dc_union", "dc_overload", "dc_loop", "dc_walk", "dc_placed", "dc_failed", "dc_exits", "dc_followed" };

static const CallCase DEFERRED_READ_CASES[] = {
    { "dc_plain", 1, 3, 3972, 0 }, { "dc_plain", 0, 3, 2050, 0 }, { "dc_plain", 1, 2, 3940, 0 },
    { "dc_plain", 1, 4, 3908, 0 }, { "dc_number", 1, 3, 102, 0 }, { "dc_number", 0, 3, 0, 0 },
    { "dc_number", 1, 2, 68, 0 }, { "dc_number", 1, 4, 12, 0 }, { "dc_pair", 1, 3, 89, 0 },
    { "dc_pair", 1, 2, 57, 0 }, { "dc_pair", 1, 4, 121, 0 }, { "dc_pair", 1, 1, 0, 0 },
    { "dc_list", 1, 3, 62628, 0 }, { "dc_list", 1, 2, 115502756, 0 }, { "dc_list", 1, 4, 63590, 0 },
    { "dc_list", -1, 3, 0, 0 }, { "dc_field", 1, 3, 37, 0 }, { "dc_field", 1, 2, 101, 0 },
    { "dc_field", -1, 3, 0, 0 }, { "dc_field", 0, 2, 69, 0 }, { "dc_union", 1, 3, 132, 0 },
    { "dc_union", 0, 3, 0, 0 }, { "dc_union", 1, 2, 99, 0 }, { "dc_union", 1, 4, 165, 0 },
    { "dc_overload", 1, 3, 2961312, 0 }, { "dc_overload", 0, 3, 2960320, 0 },
    { "dc_overload", 2, 3, 2962304, 0 }, { "dc_overload", -1, 3, 99, 0 }, { "dc_loop", 1, 3, 1115786, 0 },
    { "dc_loop", 0, 3, 88780113037, 0 }, { "dc_loop", 2, 3, 3, 0 }, { "dc_loop", 1, 1, 35993, 0 },
    { "dc_walk", 1, 3, 2096, 0 }, { "dc_walk", 0, 3, 31887, 0 }, { "dc_walk", 1, 2, 3057, 0 },
    { "dc_walk", 1, 4, 2065, 0 }, { "dc_placed", 1, 3, 121400, 0 }, { "dc_placed", 1, 2, 91608, 0 },
    { "dc_placed", 1, 4, 0, 0 }, { "dc_placed", 1, 1, 61816, 0 }, { "dc_failed", 1, 3, 748, 0 },
    { "dc_failed", 1, 2, 716, 0 }, { "dc_failed", 1, 4, 21699, 0 }, { "dc_failed", -1, 3, 1099511627775, 0 },
    { "dc_exits", 1, 3, 460027029556, 0 }, { "dc_exits", 0, 3, 729694860077, 0 },
    { "dc_exits", 1, 2, 85775815753, 0 }, { "dc_exits", 2, 3, 291538014957, 0 },
    { "dc_followed", 1, 3, 1879131, 0 }, { "dc_followed", 0, 3, 955610, 0 },
    { "dc_followed", 1, 2, 1888741, 0 }, { "dc_followed", 1, 4, 58244664, 0 },
};

TEST_CASE(deferred_reads)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, DEFERRED_READS));
    for (size_t k = 0; k < sizeof DEFERRED_READ_CASES / sizeof DEFERRED_READ_CASES[0]; k++) {
        CallCase t = DEFERRED_READ_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, DEFERRED_READ_FUNCTIONS, sizeof DEFERRED_READ_FUNCTIONS / sizeof DEFERRED_READ_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const CHECKED_ARGUMENT_FUNCTIONS[] = { "lt_overload", "lt_smallest", "lt_kinds", "lt_slices", "lt_seen", "lt_ended", "lt_nested" };

static const CallCase CHECKED_ARGUMENT_CASES[] = {
    { "lt_overload", 1, 0, 0, 0 }, { "lt_overload", 1, 1, 30, 0 }, { "lt_overload", 1, 2, 3120, 0 },
    { "lt_overload", 1, 3, 312120, 0 }, { "lt_overload", 2, 0, 0, 0 }, { "lt_overload", 2, 1, 30, 0 },
    { "lt_overload", 2, 2, 3060, 0 }, { "lt_overload", 2, 3, 306120, 0 }, { "lt_overload", 3, 0, 0, 0 },
    { "lt_overload", 3, 1, 30, 0 }, { "lt_overload", 3, 2, 3060, 0 }, { "lt_overload", 3, 3, 306090, 0 },
    { "lt_smallest", 1, 0, 3, 0 }, { "lt_smallest", 1, 1, 7, 0 }, { "lt_smallest", 1, 2, 7, 0 },
    { "lt_smallest", 1, 3, 7, 0 }, { "lt_smallest", 2, 0, -1, 0 }, { "lt_smallest", 2, 1, -1, 0 },
    { "lt_smallest", 2, 2, -1, 0 }, { "lt_smallest", 2, 3, -1, 0 }, { "lt_smallest", 3, 0, 7, 0 },
    { "lt_smallest", 3, 1, 7, 0 }, { "lt_smallest", 3, 2, 7, 0 }, { "lt_smallest", 3, 3, 7, 0 },
    { "lt_kinds", 1, 0, 0, 0 }, { "lt_kinds", 1, 1, 1332, 0 }, { "lt_kinds", 1, 2, 13332, 0 },
    { "lt_kinds", 1, 3, 13332, 0 }, { "lt_kinds", 2, 0, 0, 0 }, { "lt_kinds", 2, 1, 1332, 0 },
    { "lt_kinds", 2, 2, 13332, 0 }, { "lt_kinds", 2, 3, 13332, 0 }, { "lt_kinds", 3, 0, 0, 0 },
    { "lt_kinds", 3, 1, 1332, 0 }, { "lt_kinds", 3, 2, 13332, 0 }, { "lt_kinds", 3, 3, 13332, 0 },
    { "lt_slices", 1, 0, 48, 0 }, { "lt_slices", 1, 1, 46, 0 }, { "lt_slices", 1, 2, 48, 0 },
    { "lt_slices", 1, 3, 46, 0 }, { "lt_slices", 2, 0, 2445, 0 }, { "lt_slices", 2, 1, 2344, 0 },
    { "lt_slices", 2, 2, 2445, 0 }, { "lt_slices", 2, 3, 2344, 0 }, { "lt_slices", 3, 0, 122270, 0 },
    { "lt_slices", 3, 1, 117239, 0 }, { "lt_slices", 3, 2, 122270, 0 }, { "lt_slices", 3, 3, 117239, 0 },
    { "lt_seen", 1, 0, 1, 0 }, { "lt_seen", 1, 1, 15, 0 }, { "lt_seen", 1, 2, 155, 0 },
    { "lt_seen", 1, 3, 1555, 0 }, { "lt_seen", 2, 0, 1, 0 }, { "lt_seen", 2, 1, 15, 0 },
    { "lt_seen", 2, 2, 155, 0 }, { "lt_seen", 2, 3, 1555, 0 }, { "lt_seen", 3, 0, 1, 0 },
    { "lt_seen", 3, 1, 15, 0 }, { "lt_seen", 3, 2, 155, 0 }, { "lt_seen", 3, 3, 1555, 0 },
    { "lt_ended", 1, 0, -11, 0 }, { "lt_ended", 1, 1, -11, 0 }, { "lt_ended", 1, 2, -11, 0 },
    { "lt_ended", 1, 3, -11, 0 }, { "lt_ended", 2, 0, -1121, 0 }, { "lt_ended", 2, 1, -1121, 0 },
    { "lt_ended", 2, 2, -1121, 0 }, { "lt_ended", 2, 3, -1121, 0 }, { "lt_ended", 3, 0, -112131, 0 },
    { "lt_ended", 3, 1, -112131, 0 }, { "lt_ended", 3, 2, -112131, 0 }, { "lt_ended", 3, 3, -112131, 0 },
    { "lt_nested", 1, 0, 19, 0 }, { "lt_nested", 1, 1, 19, 0 }, { "lt_nested", 1, 2, 19, 0 },
    { "lt_nested", 1, 3, 19, 0 }, { "lt_nested", 2, 0, 209, 0 }, { "lt_nested", 2, 1, 219, 0 },
    { "lt_nested", 2, 2, 239, 0 }, { "lt_nested", 2, 3, 239, 0 }, { "lt_nested", 3, 0, 2109, 0 },
    { "lt_nested", 3, 1, 2229, 0 }, { "lt_nested", 3, 2, 2339, 0 }, { "lt_nested", 3, 3, 2439, 0 },
};

TEST_CASE(checked_arguments)
{
    catch_traps();
    Program p;
    REQUIRE(build(&p, CHECKED_ARGUMENTS));
    for (size_t k = 0; k < sizeof CHECKED_ARGUMENT_CASES / sizeof CHECKED_ARGUMENT_CASES[0]; k++) {
        CallCase t = CHECKED_ARGUMENT_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, CHECKED_ARGUMENT_FUNCTIONS, sizeof CHECKED_ARGUMENT_FUNCTIONS / sizeof CHECKED_ARGUMENT_FUNCTIONS[0]));
    release_program(&p);
    return true;
}

static const char *const WIDE_ERROR_FUNCTIONS[] = { "ew_test", "ew_steps" };

static const CallCase WIDE_ERROR_CASES[] = {
    { "ew_test", 5, 2, 11006, 0 },  { "ew_test", -1, 7, 20100, 0 }, { "ew_test", 12, 4, 11012, 0 },
    { "ew_test", 7, 0, 11000, 0 },  { "ew_test", 0, -2, 20200, 0 }, { "ew_steps", 5, 2, 3, 0 },
    { "ew_steps", -1, 7, 0, 0 },    { "ew_steps", 1, 9, 53, 0 },    { "ew_steps", 0, 10, 50, 0 },
};

TEST_CASE(wide_error_codes)
{
    char *text = wide_errors_program();
    Program p;
    REQUIRE(build(&p, text));
    for (size_t k = 0; k < sizeof WIDE_ERROR_CASES / sizeof WIDE_ERROR_CASES[0]; k++) {
        CallCase t = WIDE_ERROR_CASES[k];
        int64_t got = 0;
        int trap = call_i2((I2 *)fn(&p, t.name), t.a, t.b, &got);
        if (trap != t.trap || (!trap && got != t.want)) {
            fprintf(stderr, "jit test: %s(%lld, %lld) gave %lld (trap %d)\n", t.name, (long long)t.a, (long long)t.b, (long long)got, trap);
            REQUIRE(false);
        }
    }
    REQUIRE(agree_on_grid(&p, WIDE_ERROR_FUNCTIONS, sizeof WIDE_ERROR_FUNCTIONS / sizeof WIDE_ERROR_FUNCTIONS[0]));
    release_program(&p);
    free(text);
    return true;
}

TEST_CASE(top_level_code)
{
    Program p;
    REQUIRE(check_text(&p, TOP_LEVEL, false, true));
    REQUIRE(jit_compile(&p.n, &p.c, CONVENTION_HOST, 0));
    REQUIRE(p.c.ir.callbacks.ptr[0] == p.c.entry);
    MAIN *entry = (MAIN *)native_export(&p.n, 0);
    I0 *count = (I0 *)fn(&p, "count");

    char a0[] = "chibi", a1[] = "run", a2[] = "x";
    char *argv[] = { a0, a1, a2, NULL };
    REQUIRE(entry(3, argv) == 9032);
    REQUIRE(count(CONTEXT) == 2);
    REQUIRE(entry(1, argv) == -1);
    REQUIRE(count(CONTEXT) == 0);
    REQUIRE(entry(2, argv + 1) == 4021);
    REQUIRE(count(CONTEXT) == 1);
    REQUIRE(entry(0, argv) == 0);
    REQUIRE(count(CONTEXT) == 0);
    release_program(&p);
    return true;
}

#if defined(__x86_64__)
static u32
features_by_intrinsics(void)
{
    u32 a, b, c, d;
    u32 features = 0;
    if (__get_cpuid_count(7, 0, &a, &b, &c, &d)) {
        features |= (b >> 3 & 1) * CPU_BMI1 | (b >> 8 & 1) * CPU_BMI2;
    }
    if (__get_cpuid(0x80000001, &a, &b, &c, &d)) {
        features |= (c >> 5 & 1) * CPU_LZCNT;
    }
    if (__get_cpuid(1, &a, &b, &c, &d) && (c >> 27 & 1) && (c >> 28 & 1)) {
        u32 lo, hi;
        __asm__("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
        features |= (lo & 6) == 6 ? CPU_AVX : 0;
    }
    return features;
}

TEST_CASE(features_of_the_cpu)
{
    REQUIRE(cpu_features() == features_by_intrinsics());
    return true;
}
#endif

TEST_SUITE(jit_tests)
{
    catch_traps();
    RUN_TEST_CASE(splits_every_local);
    RUN_TEST_CASE(slot_weights);
    RUN_TEST_CASE(notes_taken_functions);
    RUN_TEST_CASE(hidden_context);
    RUN_TEST_CASE(calls_into_c);
    RUN_TEST_CASE(optional_c_calls);
    RUN_TEST_CASE(stack_arguments);
    RUN_TEST_CASE(variadic_calls);
    RUN_TEST_CASE(callbacks);
    RUN_TEST_CASE(large_callback);
    RUN_TEST_CASE(thread_callback);
    RUN_TEST_CASE(callback_stack_limit);
    RUN_TEST_CASE(huge_arguments);
    RUN_TEST_CASE(exports);
    RUN_TEST_CASE(kept_context);
    RUN_TEST_CASE(many_pointers);
    RUN_TEST_CASE(top_level_code);
    RUN_TEST_CASE(bit_counts);
    RUN_TEST_CASE(overflow_tests);
    RUN_TEST_CASE(mul_high_tests);
    RUN_TEST_CASE(bitcasts);
    RUN_TEST_CASE(optionals);
    RUN_TEST_CASE(strings);
    RUN_TEST_CASE(value_ifs);
    RUN_TEST_CASE(string_tables);
    RUN_TEST_CASE(struct_ifs);
    RUN_TEST_CASE(optional_fns);
    RUN_TEST_CASE(rest_args);
    RUN_TEST_CASE(inline_marks);
    RUN_TEST_CASE(asserts);
    RUN_TEST_CASE(targets);
    RUN_TEST_CASE(release_fast);
    RUN_TEST_CASE(vectors);
    RUN_TEST_CASE(int128);
    RUN_TEST_CASE(string_views);
    RUN_TEST_CASE(tuples);
    RUN_TEST_CASE(named_results);
    RUN_TEST_CASE(defers);
    RUN_TEST_CASE(value_optionals);
    RUN_TEST_CASE(stored_optionals);
    RUN_TEST_CASE(optional_branches);
    RUN_TEST_CASE(error_unions);
    RUN_TEST_CASE(large_failures);
    RUN_TEST_CASE(wide_optionals);
    RUN_TEST_CASE(addressed_optionals);
    RUN_TEST_CASE(stored_failures);
    RUN_TEST_CASE(tagged_unions);
    RUN_TEST_CASE(named_arguments);
    RUN_TEST_CASE(unnamed_structs);
    RUN_TEST_CASE(run_time_types);
    RUN_TEST_CASE(any_values);
    RUN_TEST_CASE(passed_lists);
    RUN_TEST_CASE(error_names);
    RUN_TEST_CASE(string_orders);
    RUN_TEST_CASE(checked_arguments);
    RUN_TEST_CASE(deferred_reads);
    RUN_TEST_CASE(named_checks);
    RUN_TEST_CASE(never_returns);
    RUN_TEST_CASE(text_arms);
    RUN_TEST_CASE(logged_errors);
    RUN_TEST_CASE(empty_arms);
    RUN_TEST_CASE(void_values);
    RUN_TEST_CASE(runs_converted);
    RUN_TEST_CASE(runs_commas);
    RUN_TEST_CASE(followed_checks);
    RUN_TEST_CASE(generated_bodies);
    RUN_TEST_CASE(brief_locals);
    RUN_TEST_CASE(jumping_arguments);
    RUN_TEST_CASE(jumping_calls);
    RUN_TEST_CASE(long_chains);
    RUN_TEST_CASE(light_handlers);
    RUN_TEST_CASE(repeated_arms);
    RUN_TEST_CASE(jumps_between_arms);
    RUN_TEST_CASE(undefined_marks);
    RUN_TEST_CASE(whole_bitcasts);
    RUN_TEST_CASE(equal_arrays);
    RUN_TEST_CASE(local_constants);
    RUN_TEST_CASE(wide_error_codes);
    RUN_TEST_CASE(narrow_parameters);
    RUN_TEST_CASE(constant_division);
    RUN_TEST_CASE(differential);
    RUN_TEST_CASE(store_while_loaded);
    RUN_TEST_CASE(pointers);
    RUN_TEST_CASE(arrays);
    RUN_TEST_CASE(structs);
    RUN_TEST_CASE(slices);
    RUN_TEST_CASE(stored_slices);
    RUN_TEST_CASE(passed_structs);
    RUN_TEST_CASE(passed_arrays);
    RUN_TEST_CASE(left_to_right);
    RUN_TEST_CASE(large_structs);
    RUN_TEST_CASE(structs_by_address);
    RUN_TEST_CASE(constant_conditions);
    RUN_TEST_CASE(constant_tables);
    RUN_TEST_CASE(aligns_arrays);
    RUN_TEST_CASE(globals);
    RUN_TEST_CASE(empty_globals);
    RUN_TEST_CASE(deep_logic);
    RUN_TEST_CASE(small_integers);
    RUN_TEST_CASE(wide_integers);
    RUN_TEST_CASE(control_flow);
    RUN_TEST_CASE(switches);
    RUN_TEST_CASE(enum_tables);
    RUN_TEST_CASE(extreme_constants);
    RUN_TEST_CASE(pointer_differences);
    RUN_TEST_CASE(bool_numbers);
    RUN_TEST_CASE(membership);
    RUN_TEST_CASE(untyped_arms);
    RUN_TEST_CASE(array_defaults);
    RUN_TEST_CASE(struct_optionals);
    RUN_TEST_CASE(odd_widths);
    RUN_TEST_CASE(packed_structs);
    RUN_TEST_CASE(open_index);
    RUN_TEST_CASE(string_defaults);
    RUN_TEST_CASE(compile_time_calls);
    RUN_TEST_CASE(method_calls);
    RUN_TEST_CASE(unnamed_members);
    RUN_TEST_CASE(checked_optionals);
    RUN_TEST_CASE(early_exits);
    RUN_TEST_CASE(checked_places);
    RUN_TEST_CASE(called_places);
    RUN_TEST_CASE(lane_operators);
    RUN_TEST_CASE(math_functions);
    RUN_TEST_CASE(packed_lanes);
    RUN_TEST_CASE(loop_reads);
    RUN_TEST_CASE(number_fields);
    RUN_TEST_CASE(many_loop_writes);
    RUN_TEST_CASE(many_loop_reads);
    RUN_TEST_CASE(function_values);
    RUN_TEST_CASE(function_literals);
    RUN_TEST_CASE(captured_locals);
    RUN_TEST_CASE(element_loops);
    RUN_TEST_CASE(moved_arguments);
    RUN_TEST_CASE(sorted_items);
    RUN_TEST_CASE(folded_addresses);
    RUN_TEST_CASE(overlapping_copies);
    RUN_TEST_CASE(split_locals);
    RUN_TEST_CASE(variable_addresses);
    RUN_TEST_CASE(arenas);
    RUN_TEST_CASE(own_allocators);
    RUN_TEST_CASE(constant_addresses);
    RUN_TEST_CASE(context_changes);
    RUN_TEST_CASE(loop_vectors);
#if defined(__x86_64__)
    RUN_TEST_CASE(features_of_the_cpu);
#endif
}

#else

TEST_SUITE(jit_tests) {}

#endif
