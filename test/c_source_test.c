#define _DEFAULT_SOURCE

#include "c/c_source.h"
#include "c/random.h"
#include "../vendor/pico_unit/pico_unit.h"
#include "backend_programs.h"
#include "ir_reference.h"
#include "vectors.h"

#include <assert.h>
#include <dlfcn.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct
{
    Arena arena;
    Lexer lx;
    ParsedFile files[2];
    Checker c;
} Translated;

static const char *const UNSUPPORTED[][2] = {
    { "extern fn tally(..) -> int\n"
      "fn f(a: int) -> int {\n"
      "    return tally(a, 2)\n"
      "}\n",
      "C11 can't declare an `extern fn` that takes only `..`" },
};

static bool
check_files_for(Translated *p, bool as_written, const char *const *texts, const char *const *paths, u32 n, const u32 *target, bool release_fast)
{
    *p = (Translated){ 0 };
    size_t total = 0;
    for (u32 i = 0; i < n; i++) {
        total += strlen(texts[i]);
    }
    arena_init(&p->arena);
    lexer_init(&p->lx, &p->arena, total);

    for (u32 i = 0; i < n; i++) {
        size_t len = strlen(texts[i]);
        char *src = arena_alloc(&p->arena, len + LEXER_SOURCE_PADDING);
        memset(src, 0, len + LEXER_SOURCE_PADDING);
        memcpy(src, texts[i], len);

        Tokens tokens = lexer_alloc_tokens(&p->arena, len);
        int ntokens = lexer_tokenize(&p->lx, src, tokens);
        Nodes nodes = parser_alloc_nodes(&p->arena, ntokens);
        Parser parser;
        int count = parser_parse(&parser, tokens, ntokens, nodes);
        if (count < 0) {
            fprintf(stderr, "c_source test: the program does not parse\n%s", texts[i]);
            return false;
        }
        p->files[i] = (ParsedFile){ paths[i], src,        tokens,
                                    nodes,    (u32)count, (u32)parser.top_count,
                                    false,    !parser.dollar_params, parser.growable, parser.names, false, false, parser.imports, 0, 0, 0, NULL, 0, 0 };
    }

    check_init(&p->c, &p->lx.names, p->files, n);
    p->c.release_fast = release_fast;
    p->c.makes_c = true;
    if (target) {
        memcpy(p->c.target, target, sizeof p->c.target);
    }
    if (as_written) {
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
check_files(Translated *p, const char *const *texts, const char *const *paths, u32 n, const u32 *target, bool release_fast)
{
    return check_files_for(p, false, texts, paths, n, target, release_fast);
}

static bool
check_source(Translated *p, const char *text)
{
    return check_files(p, &text, (const char *const[]){ "a" }, 1, NULL, false);
}

static void
release(Translated *p)
{
    check_free(&p->c);
    arena_free(&p->arena);
}

TEST_CASE(reports_unsupported)
{
    FILE *out = fopen("/dev/null", "w");
    assert(out);

    bool ok = true;
    for (u32 k = 0; ok && k < sizeof UNSUPPORTED / sizeof UNSUPPORTED[0]; k++) {
        Translated p;
        ok = check_source(&p, UNSUPPORTED[k][0]);
        const char *error = ok ? c_source_package(out, &p.c, "u_", true) : NULL;
        release(&p);
        if (ok && (!error || strcmp(error, UNSUPPORTED[k][1]) != 0)) {
            fprintf(stderr, "c_source test: expected \"%s\", got \"%s\"\n%s", UNSUPPORTED[k][1], error ? error : "no error", UNSUPPORTED[k][0]);
            ok = false;
        }
    }
    fclose(out);
    REQUIRE(ok);
    return true;
}

TEST_CASE(emits_doubling_structs)
{
    enum
    {
        LEVELS = 64,
    };
    char text[LEVELS * 48 + 128];
    int n = 0;
    for (int k = 0; k < LEVELS; k++) {
        n += snprintf(text + n, sizeof text - (size_t)n, "struct S%d { a: S%d, b: S%d }\n", k, k + 1, k + 1);
    }
    snprintf(text + n, sizeof text - (size_t)n, "struct S%d {}\nfn f() -> int {\n    x: S0\n    y := x\n    return 1\n}\n", LEVELS);

    FILE *out = fopen("/dev/null", "w");
    assert(out);
    Translated p;
    bool ok = check_source(&p, text) && c_source_package(out, &p.c, "d_", true) == NULL;
    release(&p);
    fclose(out);
    REQUIRE(ok);
    return true;
}

TEST_CASE(indents_long_chains)
{
    enum
    {
        LINKS = 300,
        MOST_SPACES = 64,
    };
    char text[LINKS * 64 + 128];
    int n = snprintf(text, sizeof text, "fn pick(n: int) -> int {\n    if n == 0 {\n        return 7\n");
    for (int k = 1; k < LINKS; k++) {
        n += snprintf(text + n, sizeof text - (size_t)n, "    } else if n == %d {\n        return %d\n", k, k + 7);
    }
    snprintf(text + n, sizeof text - (size_t)n, "    }\n    return 0\n}\n");

    char *c_text = NULL;
    size_t len = 0;
    FILE *out = open_memstream(&c_text, &len);
    assert(out);
    Translated p;
    bool ok = check_source(&p, text) && c_source_package(out, &p.c, "l_", true) == NULL;
    release(&p);
    fclose(out);

    char spaces[MOST_SPACES + 2];
    memset(spaces, ' ', MOST_SPACES + 1);
    spaces[MOST_SPACES + 1] = 0;
    ok = ok && strstr(c_text, spaces + 1) && !strstr(c_text, spaces);
    free(c_text);
    REQUIRE(ok);
    return true;
}

TEST_CASE(writes_inline_marks)
{
    char *text = NULL;
    size_t len = 0;
    FILE *out = open_memstream(&text, &len);
    assert(out);
    Translated p;
    bool ok = check_source(&p, INLINE_MARKS) && c_source_package(out, &p.c, "m_", true) == NULL;
    release(&p);
    fclose(out);

    static const char *const want[] = {
        "\nCHIBI_FN __attribute__((always_inline)) int64_t m_inl_twice(void *ctx, int64_t x);\n",
        "\nCHIBI_FN __attribute__((noinline)) int64_t m_inl_step(void *ctx, int64_t a, int64_t b);\n",
        "\nCHIBI_FN __attribute__((always_inline)) int64_t m_inl_mix(void *ctx, int64_t a, int64_t b)\n{",
        "\nCHIBI_FN __attribute__((noinline)) int64_t m_inl_calls(void *ctx, int64_t a, int64_t b)\n{",
        "\nCHIBI_FN CHIBI_COLD int64_t m_inl_rare(void *ctx, int64_t a, int64_t b);\n",
        "\nCHIBI_FN CHIBI_COLD int64_t m_inl_rare(void *ctx, int64_t a, int64_t b)\n{",
        "\nCHIBI_FN int64_t m_inl_guard(void *ctx, int64_t a, int64_t b)\n{",
        "\nCHIBI_FN int64_t m_inl_fact(void *ctx, int64_t n);\n",
        "\nCHIBI_FN uint8_t m_inl_even(void *ctx, int64_t n);\n",
        "\nCHIBI_FN __attribute__((always_inline)) uint8_t m_inl_odd(void *ctx, int64_t n);\n",
        "\n__attribute__((noinline)) int64_t chibi_m_adapter_inl_told(int64_t s0) CHIBI_SYMBOL(\"inl_told\");\n",
    };
    for (size_t k = 0; ok && k < sizeof want / sizeof want[0]; k++) {
        if (!strstr(text, want[k])) {
            fprintf(stderr, "c_source test: missing %s", want[k]);
            ok = false;
        }
    }
    free(text);
    REQUIRE(ok);
    return true;
}

static const char REACHED[] =
    "const ROWS := string.[\"alpha_row\", \"beta_row\"]\n"
    "\n"
    "fn count_rows() -> int {\n"
    "    n := 0\n"
    "    for r in ROWS {\n"
    "        n += r.len\n"
    "    }\n"
    "    return n\n"
    "}\n"
    "\n"
    "const ROW_BYTES := count_rows()\n"
    "\n"
    "fn helper(a: int) -> int {\n"
    "    return a * ROW_BYTES\n"
    "}\n"
    "\n"
    "fn unused(a: int) -> int {\n"
    "    return a + 1\n"
    "}\n"
    "\n"
    "fn listed(a: int) -> int {\n"
    "    return a + 2\n"
    "}\n"
    "\n"
    "@cold fn rare(a: int) -> int {\n"
    "    return a + 3\n"
    "}\n"
    "\n"
    "@cold fn backed(a: int) -> int {\n"
    "    return a + 4\n"
    "}\n"
    "\n"
    "fn left(a: int) -> int {\n"
    "    return a + 7\n"
    "}\n"
    "\n"
    "fn hooked(a: int) -> int {\n"
    "    return a + 5\n"
    "}\n"
    "\n"
    "fn given(a: int, b: ?int) -> int {\n"
    "    return a + (b ?? 6)\n"
    "}\n"
    "\n"
    "const STEPS := fn(int) -> int.[listed, rare]\n"
    "const BACK := (extern fn(int) -> int).[backed]\n"
    "const LEFT := (extern fn(int) -> int).[left]\n"
    "const SPARE := fn(int) -> int.[unused]\n"
    "context { unread: int }\n"
    "fn spare(a: int) -> int {\n"
    "    return a + context.unread\n"
    "}\n"
    "hook: fn(int) -> int = hooked\n"
    "\n"
    "struct Link { name: string, next: ?*Link }\n"
    "const CHAIN: Link = .{ \"chain_start\", &CHAIN_END }\n"
    "const CHAIN_END: Link = .{ \"chain_end\", nil }\n"
    "const LOOSE: Link = .{ \"loose_link\", &CHAIN_END }\n"
    "\n"
    "fn named(l: *Link) -> int {\n"
    "    return l.name.len\n"
    "}\n"
    "\n"
    "fn calls(f: fn(int, ?int) -> int, a: int) -> int {\n"
    "    return f(a, nil) + hook(a) + STEPS[a](a) + BACK[a](a)\n"
    "}\n"
    "\n"
    "export fn reached(a: int) -> int {\n"
    "    s := \"kept_text\"\n"
    "    return helper(a) + s.len + calls(given, a) + named(&CHAIN)\n"
    "}\n";

TEST_CASE(writes_only_reached)
{
    char *text = NULL;
    size_t len = 0;
    FILE *out = open_memstream(&text, &len);
    assert(out);
    Translated p;
    bool ok = check_source(&p, REACHED) && c_source_package(out, &p.c, "w_", false) == NULL;
    release(&p);
    fclose(out);

    static const char *const want[] = {
        "w_reached(void *ctx",
        "w_helper(void *ctx",
        "kept_text",
        "chain_start",
        "chain_end",
        "\nCHIBI_FN int64_t w_listed(void *ctx, int64_t a)\n{",
        "\nCHIBI_FN CHIBI_COLD_TAKEN int64_t w_rare(void *ctx, int64_t a)\n{",
        "\nCHIBI_FN CHIBI_COLD int64_t w_backed(void *ctx, int64_t a)\n{",
        "\nCHIBI_FN int64_t w_hooked(void *ctx, int64_t a)\n{",
        "\n    (const uint8_t *)w_listed,\n    (const uint8_t *)w_rare,\n    (const uint8_t *)chibi_w_adapter_backed,\n",
        "\n    (const uint8_t *)w_hooked,\n",
        "\nstatic int64_t chibi_w_adapter_backed(int64_t s0) { return w_backed(0, s0); }",
        "((int64_t (*)(void *, int64_t s0, int64_t s1, uint8_t))f)(ctx, a, 0, 0u)",
    };
    static const char *const unwanted[] = { "w_count_rows", "w_unused", "w_spare", "_left", "chibi_w_start", "alpha_row", "beta_row", "loose_link" };
    for (size_t k = 0; ok && k < sizeof want / sizeof want[0]; k++) {
        if (!strstr(text, want[k])) {
            fprintf(stderr, "c_source test: missing %s\n", want[k]);
            ok = false;
        }
    }
    for (size_t k = 0; ok && k < sizeof unwanted / sizeof unwanted[0]; k++) {
        if (strstr(text, unwanted[k])) {
            fprintf(stderr, "c_source test: wrote %s, which run time never reaches\n", unwanted[k]);
            ok = false;
        }
    }
    free(text);
    REQUIRE(ok);
    return true;
}

static const char SHAPES[] =
    "struct Foe { x: f32, y: f32, z: f32, w: f32, hp: i32, id: i32 }\n"
    "struct Wide { a: [20]int }\n"
    "\n"
    "extern fn notify(n: int) -> int\n"
    "hits := 0\n"
    "\n"
    "@cold fn rare(a: int) -> int {\n"
    "    return a + 3\n"
    "}\n"
    "\n"
    "fn reads(f: Foe) -> bool {\n"
    "    return f.x < f.y\n"
    "}\n"
    "\n"
    "fn asks(f: Foe) -> bool {\n"
    "    return reads(f)\n"
    "}\n"
    "\n"
    "fn measures(f: Foe) -> f32 {\n"
    "    return sin(f.x)\n"
    "}\n"
    "\n"
    "fn keeps(f: Foe) -> int {\n"
    "    g := f\n"
    "    xs: [4]int\n"
    "    xs[int(f.id) & 3] = 1\n"
    "    return int(g.hp) + xs[1]\n"
    "}\n"
    "\n"
    "fn sums(w: Wide) -> int {\n"
    "    total := 0\n"
    "    for x in w.a {\n"
    "        total += x\n"
    "    }\n"
    "    return total\n"
    "}\n"
    "\n"
    "fn counts(f: Foe) -> int {\n"
    "    hits += 1\n"
    "    return int(f.hp)\n"
    "}\n"
    "\n"
    "fn relays(f: Foe) -> int {\n"
    "    return counts(f)\n"
    "}\n"
    "\n"
    "fn stores(f: Foe, to: *Foe) -> int {\n"
    "    to.hp = 0\n"
    "    return int(f.hp)\n"
    "}\n"
    "\n"
    "fn repeats(f: Foe, n: int) -> int {\n"
    "    if n > 0 {\n"
    "        return repeats(f, n - 1)\n"
    "    }\n"
    "    return int(f.hp)\n"
    "}\n"
    "\n"
    "fn notifies(f: Foe) -> int {\n"
    "    return notify(int(f.hp))\n"
    "}\n"
    "\n"
    "fn hands(f: Foe, to: fn(int) -> int) -> int {\n"
    "    return to(int(f.hp))\n"
    "}\n"
    "\n"
    "fn grinds(f: Foe) -> f32 {\n"
    "    a := f.x * f.y + f.z * f.w + f.x * f.z + f.y * f.w\n"
    "    b := f.x + f.y * f.z + f.w * f.x + f.y + f.z * f.w\n"
    "    return a * b + f.x\n"
    "}\n"
    "\n"
    "context { foe: Foe }\n"
    "\n"
    "fn lent_own() -> int {\n"
    "    return counts(context.foe)\n"
    "}\n"
    "\n"
    "fn lent_changed(n: int) -> int {\n"
    "    context.foe.hp = i32(n)\n"
    "    return counts(context.foe)\n"
    "}\n"
    "\n"
    "fn lent_reads(fs: []Foe) -> bool {\n"
    "    return reads(fs[0])\n"
    "}\n"
    "\n"
    "fn lent_asks(fs: []Foe) -> bool {\n"
    "    return asks(fs[0])\n"
    "}\n"
    "\n"
    "fn lent_measures(fs: []Foe) -> f32 {\n"
    "    return measures(fs[0])\n"
    "}\n"
    "\n"
    "fn lent_keeps(fs: []Foe) -> int {\n"
    "    return keeps(fs[0])\n"
    "}\n"
    "\n"
    "fn lent_sums(ws: []Wide) -> int {\n"
    "    return sums(ws[0])\n"
    "}\n"
    "\n"
    "fn copied_counts(fs: []Foe) -> int {\n"
    "    return counts(fs[0])\n"
    "}\n"
    "\n"
    "fn copied_relays(fs: []Foe) -> int {\n"
    "    return relays(fs[0])\n"
    "}\n"
    "\n"
    "fn copied_stores(fs: []Foe) -> int {\n"
    "    return stores(fs[0], &fs[0])\n"
    "}\n"
    "\n"
    "fn copied_repeats(fs: []Foe) -> int {\n"
    "    return repeats(fs[0], 3)\n"
    "}\n"
    "\n"
    "fn copied_notifies(fs: []Foe) -> int {\n"
    "    return notifies(fs[0])\n"
    "}\n"
    "\n"
    "fn copied_hands(fs: []Foe) -> int {\n"
    "    return hands(fs[0], rare)\n"
    "}\n"
    "\n"
    "fn copied_grinds(fs: []Foe) -> f32 {\n"
    "    return grinds(fs[0])\n"
    "}\n"
    "\n"
    "fn copied_value(fs: []Foe, f: fn(Foe) -> bool) -> bool {\n"
    "    return f(fs[0])\n"
    "}\n"
    "\n"
    "fn falls(a: int) -> int {\n"
    "    if a < 0 {\n"
    "        return rare(a)\n"
    "    }\n"
    "    return a\n"
    "}\n"
    "\n"
    "fn rises(a: int) -> int {\n"
    "    if a < 0 {\n"
    "        return a\n"
    "    } else {\n"
    "        return rare(a)\n"
    "    }\n"
    "}\n"
    "\n"
    "fn splits(a: int) -> int {\n"
    "    if a < 0 {\n"
    "        return rare(a)\n"
    "    } else {\n"
    "        return rare(1)\n"
    "    }\n"
    "}\n"
    "\n"
    "fn nests(a: int, b: int) -> int {\n"
    "    if a < 0 {\n"
    "        if b < 0 {\n"
    "            return rare(a)\n"
    "        }\n"
    "    }\n"
    "    return b\n"
    "}\n"
    "\n"
    "fn loops(a: int) -> int {\n"
    "    n := 0\n"
    "    if a > 0 {\n"
    "        for i in 0..a {\n"
    "            n +%= rare(i)\n"
    "        }\n"
    "    }\n"
    "    return n\n"
    "}\n"
    "\n"
    "fn picks(a: int, b: int, c: bool) -> int {\n"
    "    return a + (b - a) * int(c)\n"
    "}\n"
    "\n"
    "fn picks_bytes(a: u8, c: bool) -> u8 {\n"
    "    return u8(c) *% a\n"
    "}\n"
    "\n"
    "fn scales(a: int, c: u8) -> int {\n"
    "    return a *% int(c)\n"
    "}\n";

static const char *const SHAPE_TEXTS[][3] = {
    { "lent_reads", "{ CHIBI_LEND_SMALL(struct s_Foe, a1, ", "CHIBI_COPY" },
    { "lent_asks", "{ CHIBI_LEND_SMALL(struct s_Foe, a1, ", "CHIBI_COPY" },
    { "lent_measures", "{ CHIBI_LEND_SMALL(struct s_Foe, a1, ", "CHIBI_COPY" },
    { "lent_keeps", "{ CHIBI_LEND_SMALL(struct s_Foe, a1, ", "CHIBI_COPY" },
    { "lent_sums", "{ CHIBI_LEND(struct s_Wide, a1, ", "CHIBI_COPY" },
    { "copied_counts", "{ CHIBI_COPY(struct s_Foe, a1, ", "CHIBI_LEND" },
    { "copied_relays", "{ CHIBI_COPY(struct s_Foe, a1, ", "CHIBI_LEND" },
    { "copied_stores", "{ CHIBI_COPY(struct s_Foe, a1, ", "CHIBI_LEND" },
    { "copied_repeats", "{ CHIBI_COPY(struct s_Foe, a1, ", "CHIBI_LEND" },
    { "copied_notifies", "{ CHIBI_COPY(struct s_Foe, a1, ", "CHIBI_LEND" },
    { "copied_hands", "{ CHIBI_COPY(struct s_Foe, a1, ", "CHIBI_LEND" },
    { "copied_grinds", "{ CHIBI_COPY(struct s_Foe, a1, ", "CHIBI_LEND" },
    { "copied_value", "{ CHIBI_COPY(struct s_Foe, a1, ", "CHIBI_LEND" },
    { "lent_own", "{ CHIBI_LEND_SMALL(struct s_Foe, a1, ", "CHIBI_COPY" },
    { "lent_changed", "{ CHIBI_LEND_SMALL(struct s_Foe, a1, ", "CHIBI_COPY" },
    { "falls", "v1 = a < 0; if (CHIBI_EXPECT(v1, 0)) {", ", 1)) {" },
    { "rises", "v1 = a < 0; if (CHIBI_EXPECT(v1, 1)) {", ", 0)) {" },
    { "splits", "v1 = a < 0; if (v1) {", "CHIBI_EXPECT" },
    { "nests", "v1 = a < 0; if (v1) {\n        v4 = b < 0; if (CHIBI_EXPECT(v4, 0)) {", ", 1)) {" },
    { "loops", "s_rare(ctx, ", "CHIBI_EXPECT" },
    { "picks", " = (int64_t)CHIBI_TIMES_BOOL((uint64_t)v", "__builtin_mul_overflow" },
    { "picks_bytes", " = (uint8_t)CHIBI_TIMES_BOOL((uint32_t)a, (uint32_t)v", "* (uint32_t)" },
    { "scales", "* (uint64_t)v", "CHIBI_TIMES_BOOL" },
};

static bool
holds_shape(const char *text, const char *const shape[3])
{
    char name[64];
    snprintf(name, sizeof name, " s_%s(void *ctx", shape[0]);
    const char *at = strstr(text, name);
    at = at ? strstr(at + 1, name) : NULL;
    const char *end = at ? strstr(at, "\n}\n") : NULL;
    if (!end) {
        fprintf(stderr, "c_source test: %s isn't written\n", shape[0]);
        return false;
    }

    char *body = strndup(at, (size_t)(end - at));
    assert(body);
    bool ok = strstr(body, shape[1]) && !strstr(body, shape[2]);
    if (!ok) {
        fprintf(stderr, "c_source test: expected %s without %s in\n%s\n", shape[1], shape[2], body);
    }
    free(body);
    return ok;
}

TEST_CASE(lends_and_marks)
{
    char *text = NULL;
    size_t len = 0;
    FILE *out = open_memstream(&text, &len);
    assert(out);
    Translated p;
    bool ok = check_source(&p, SHAPES) && c_source_package(out, &p.c, "s_", true) == NULL;
    release(&p);
    fclose(out);

    for (size_t k = 0; ok && k < sizeof SHAPE_TEXTS / sizeof SHAPE_TEXTS[0]; k++) {
        ok = holds_shape(text, SHAPE_TEXTS[k]);
    }
    free(text);
    REQUIRE(ok);
    return true;
}

static const u32 LINUX_X86_64[NTARGETS] = { NAME_LINUX, NAME_X86_64 };

static const char OS_GUARD[] =
    "\n#ifndef __linux__\n"
    "#error \"chibi wrote this C for target_os linux\"\n"
    "#endif\n";

static const char ARCH_GUARD[] =
    "\n#ifndef __x86_64__\n"
    "#error \"chibi wrote this C for target_arch x86_64\"\n"
    "#endif\n";

static const char TARGET_TG_ARCH_C[] =
    "CHIBI_FN int64_t t_tg_arch(void *ctx, int64_t a, int64_t b)\n"
    "{\n"
    "    int64_t v3;\n"
    "    int64_t v8;\n"
    "#line 4\n"
    "\n"
    "\n"
    "\n"
    "    if (__builtin_sub_overflow(a, b, &v8)) chibi_trap(1, __FILE__, __LINE__); return v8; chibi_trap(5, __FILE__, __LINE__);\n"
    "}\n";

static const char TARGET_TG_OS_C[] =
    "CHIBI_FN int64_t t_tg_os(void *ctx, int64_t a, int64_t b)\n"
    "{\n"
    "    int64_t x;\n"
    "    uint8_t v6;\n"
    "    int64_t v9;\n"
    "    int64_t v11;\n"
    "    int64_t v19;\n"
    "    int64_t v21;\n"
    "    int64_t v25;\n"
    "    int64_t v27;\n"
    "#line 11\n"
    "    x = a;\n"
    "    {\n"
    "\n"
    "\n"
    "\n"
    "        {\n"
    "\n"
    "\n"
    "            if (__builtin_mul_overflow(x, 3, &v25)) chibi_trap(1, __FILE__, __LINE__); if (__builtin_add_overflow(v25, b, &v27)) chibi_trap(1, __FILE__, __LINE__); x = v27;\n"
    "\n"
    "        } } return x; chibi_trap(5, __FILE__, __LINE__);\n"
    "}\n";

static char *
target_source(const char *text, const u32 *target)
{
    char *got = NULL;
    size_t len = 0;
    FILE *out = open_memstream(&got, &len);
    assert(out);
    Translated p;
    bool ok = check_files(&p, &text, (const char *const[]){ "a" }, 1, target, false) &&
              c_source_package(out, &p.c, "t_", true) == NULL;
    release(&p);
    fclose(out);
    if (!ok) {
        free(got);
        return NULL;
    }
    return got;
}

static u32
count_text(const char *text, const char *part)
{
    u32 n = 0;
    for (const char *at = strstr(text, part); at; at = strstr(at + 1, part)) {
        n++;
    }
    return n;
}

TEST_CASE(writes_assumptions)
{
    char *text = NULL;
    size_t len = 0;
    FILE *out = open_memstream(&text, &len);
    assert(out);
    const char *source = RELEASE_FAST_GRID;
    Translated p;
    bool ok = check_files(&p, &source, (const char *const[]){ "a" }, 1, NULL, true) &&
              c_source_package(out, &p.c, "r_", true) == NULL;
    release(&p);
    fclose(out);

    char trap[32];
    snprintf(trap, sizeof trap, "chibi_trap(%d, ", TRAP_ASSERT);
    ok = ok && count_text(text, ") __builtin_unreachable();\n") == 5 && count_text(text, trap) == 0;
    free(text);
    REQUIRE(ok);
    return true;
}

TEST_CASE(writes_enum_constants)
{
    char *text = NULL;
    size_t len = 0;
    FILE *out = open_memstream(&text, &len);
    assert(out);
    Translated p;
    bool ok = check_source(&p, "enum EcKind: u8 { a, b, c, d }\n"
                               "fn ec_in(k: EcKind) -> bool {\n"
                               "    return k in EcKind.b..=EcKind.c\n"
                               "}\n"
                               "fn ec_lit(i: int) -> EcKind {\n"
                               "    k := EcKind.[.d, .b, .c, .a]\n"
                               "    return k[i]\n"
                               "}\n") &&
              c_source_package(out, &p.c, "e_", true) == NULL;
    release(&p);
    fclose(out);

    ok = ok && count_text(text, "&(uint8_t){ k }") == 0 && count_text(text, "&(uint8_t){ 3u }") == 0 &&
         count_text(text, "__builtin_memmove(") == 1;
    free(text);
    REQUIRE(ok);
    return true;
}

static const struct { const char *source, *data; } ZERO_PADDING[] = {
    { "struct Squares { items: []int }\n"
      "fn squares(n: int) -> Squares {\n"
      "    all: [..]int = .[]\n"
      "    for i in 0..n { all.push(i * i) }\n"
      "    return Squares.{ .items = all[0..n] }\n"
      "}\n"
      "const NAME := \"abc\"\n"
      "const TABLE := squares(4)\n"
      "fn read(t: *Squares, i: int) -> int { return t.items[i] }\n"
      "export fn f(i: int) -> int { return read(&TABLE, i) + int(NAME[i]) }\n",
      "\"\\004\\000\\000\\000\\000\\000\\000\\000"
      "\\000\\000\\000\\000\\000\\000\\000\\000"
      "\\000\\000\\000\\000\\000\\000\\000\\000\\001" },
    { "export fn f(i: int) -> int {\n"
      "    print(\"a{{{{{{{{b\")\n"
      "    s := \"end\"\n"
      "    return int(s[i])\n"
      "}\n",
      "a{{{{b\\000end\\000" },
    { "export fn f(i: int) -> int {\n"
      "    print(\"{}{}{}a\", i, i, i)\n"
      "    s := \"end\"\n"
      "    return int(s[i])\n"
      "}\n",
      "\"a\\000end\\000" },
};

TEST_CASE(writes_zero_padding)
{
    for (size_t k = 0; k < sizeof ZERO_PADDING / sizeof ZERO_PADDING[0]; k++) {
        char *text = NULL;
        size_t len = 0;
        FILE *out = open_memstream(&text, &len);
        assert(out);
        Translated p;
        bool ok = check_source(&p, ZERO_PADDING[k].source) && c_source_package(out, &p.c, "z_", false) == NULL;
        release(&p);
        fclose(out);

        ok = ok && count_text(text, ZERO_PADDING[k].data) == 1;
        free(text);
        REQUIRE(ok);
    }
    return true;
}

static u32
count_in_c(const char *source, bool release_fast, const char *sought)
{
    char *text = NULL;
    size_t len = 0;
    FILE *out = open_memstream(&text, &len);
    assert(out);
    Translated p;
    bool ok = check_files(&p, &source, (const char *const[]){ "a" }, 1, NULL, release_fast) &&
              c_source_package(out, &p.c, "b_", true) == NULL;
    release(&p);
    fclose(out);

    u32 n = ok ? count_text(text, sought) : 1000;
    free(text);
    return n;
}

static u32
bounds_checks(const char *source, bool release_fast)
{
    static const int KINDS[] = { TRAP_BOUNDS, TRAP_ORDER, TRAP_END, TRAP_NEGATIVE_END };
    u32 n = 0;
    for (size_t k = 0; k < sizeof KINDS / sizeof KINDS[0]; k++) {
        char trap[32];
        snprintf(trap, sizeof trap, "chibi_trap(%d, ", KINDS[k]);
        n += count_in_c(source, release_fast, trap);
    }
    return n;
}

static u32
traps(const char *source, bool release_fast)
{
    char *text = NULL;
    size_t len = 0;
    FILE *out = open_memstream(&text, &len);
    assert(out);
    Translated p;
    bool ok = check_files(&p, &source, (const char *const[]){ "a" }, 1, NULL, release_fast) &&
              c_source_package(out, &p.c, "t_", true) == NULL;
    release(&p);
    fclose(out);

    u32 n = ok ? 0 : 1000;
    for (int kind = TRAP_OVERFLOW; ok && kind < NTRAPS; kind++) {
        char trap[32];
        snprintf(trap, sizeof trap, "chibi_trap(%d, ", kind);
        n += count_text(text, trap);
    }
    free(text);
    return n;
}

TEST_CASE(drops_checks_in_release_fast)
{
    const char *source = "enum Suit: u8 { clubs, hearts, spades }\n"
                         "export fn pick(s: Suit) -> int {\n"
                         "    switch s {\n"
                         "        .clubs => return 1\n"
                         "        .hearts => return 2\n"
                         "        .spades => return 3\n"
                         "    }\n"
                         "}\n"
                         "export fn divide(a: int, b: int) -> int {\n"
                         "    return a / b + a % b\n"
                         "}\n"
                         "export fn small(a: i8, b: i8) -> i8 {\n"
                         "    return a / b\n"
                         "}\n"
                         "export fn unwrap(p: ?*int) -> int {\n"
                         "    return p!!.*\n"
                         "}\n"
                         "export fn to_int(x: f64) -> i32 {\n"
                         "    return i32(x)\n"
                         "}\n"
                         "export fn shift(a: u32, b: u32) -> u32 {\n"
                         "    return a << b\n"
                         "}\n"
                         "export fn add(a: int, b: int) -> int {\n"
                         "    return a + b\n"
                         "}\n"
                         "export fn narrow(a: int) -> u8 {\n"
                         "    return u8(a)\n"
                         "}\n"
                         "export fn member(a: u8) -> int {\n"
                         "    return pick(Suit(a))\n"
                         "}\n"
                         "export fn checked(a: int) -> int {\n"
                         "    assert(a > 0)\n"
                         "    return a\n"
                         "}\n"
                         "export fn at(p: [*]int, n: int, i: int) -> int {\n"
                         "    return p[0..n][i]\n"
                         "}\n"
                         "export fn take(a: *Allocator, xs: *[..]int) -> *int {\n"
                         "    xs.push(1)\n"
                         "    return a.new(int)\n"
                         "}\n";
    REQUIRE(traps(source, false) > 10);
    REQUIRE(traps(source, true) == 0);
    return true;
}

TEST_CASE(marks_undefined_memory_with_checks)
{
    const char *source = "struct Foe { hp: int, next: [9]int = undefined, name: [3]u8 = undefined }\n"
                         "export fn hp(a: int) -> int {\n"
                         "    foe := Foe.{ .hp = a }\n"
                         "    return foe.hp\n"
                         "}\n"
                         "export fn room(a: int) -> u8 {\n"
                         "    bytes: [32]u8 = undefined\n"
                         "    return bytes[a]\n"
                         "}\n";
    REQUIRE(count_in_c(source, false, ", 126u, ") == 3);
    REQUIRE(count_in_c(source, true, ", 126u, ") == 0);

    const char *number = "export fn count(a: int) -> int {\n"
                         "    n: int = undefined\n"
                         "    return n\n"
                         "}\n";
    REQUIRE(count_in_c(number, false, "9114861777597660798") == 1);
    REQUIRE(count_in_c(number, true, "9114861777597660798") == 0);
    return true;
}

TEST_CASE(jumping_returns)
{
    const char *source = "struct Pair { a: int, b: u8 }\n"
                         "struct Big { a: [4]int }\n"
                         "const HANDLERS: [1]fn(n: int, p: Pair, b: Big) -> int = .[step]\n"
                         "fn step(n: int, p: Pair, b: Big) -> int {\n"
                         "    if n == 0 {\n"
                         "        return p.a\n"
                         "    }\n"
                         "    if n > 9 {\n"
                         "        @tail return HANDLERS[0](n - 1, p, b)\n"
                         "    }\n"
                         "    @tail return last(n, p, b)\n"
                         "}\n"
                         "@inline fn last(n: int, p: Pair, b: Big) -> int {\n"
                         "    return n + plain(b)\n"
                         "}\n"
                         "fn plain(b: Big) -> int {\n"
                         "    return b.a[1]\n"
                         "}\n"
                         "export fn run(n: int) -> int {\n"
                         "    return step(n, .{ 1, 2 }, .{ .[1, 2, 3, 4] })\n"
                         "}\n";
    for (int release_fast = 0; release_fast < 2; release_fast++) {
        REQUIRE(count_in_c(source, release_fast, "CHIBI_TAIL return ") == 2);
        REQUIRE(count_in_c(source, release_fast, "CHIBI_UNKNOWN(f_);") == 1);
        REQUIRE(count_in_c(source, release_fast, "CHIBI_PLAIN_RETURN; return ") == 2);
        REQUIRE(count_in_c(source, release_fast, "CHIBI_FN CHIBI_JUMPS ") == 2);
        REQUIRE(count_in_c(source, release_fast, "CHIBI_LEND(struct b_Big, ") == 2);
    }

    const char *apart = "struct Three { a: u8, b: u8, c: u8 }\n"
                        "export fn step(a: int, b: int, c: int, d: int, t: Three) -> int {\n"
                        "    if a == 0 {\n"
                        "        return t.a\n"
                        "    }\n"
                        "    @tail return step(a - 1, b, c, d, .{ t.b, t.c, t.a })\n"
                        "}\n"
                        "export fn few(a: int, t: Three) -> int {\n"
                        "    if a == 0 {\n"
                        "        return t.a\n"
                        "    }\n"
                        "    @tail return few(a - 1, .{ t.b, t.c, t.a })\n"
                        "}\n";
    REQUIRE(count_in_c(apart, false, "CHIBI_APART(a") == 1);
    return true;
}

TEST_CASE(jumps_from_arm_to_arm)
{
    const char *known = "enum Op: u8 { add, sub, twice, stop }\n"
                        "export fn run(first: Op) -> int {\n"
                        "    n := 0\n"
                        "    next: switch first {\n"
                        "        .add => { n += 1; continue next .twice }\n"
                        "        .sub => { n -= 1; continue next .add }\n"
                        "        .twice => { n *= 2; continue next .stop }\n"
                        "        .stop => {}\n"
                        "    }\n"
                        "    return n\n"
                        "}\n";
    for (int release_fast = 0; release_fast < 2; release_fast++) {
        REQUIRE(count_in_c(known, release_fast, "switch (") == 1);
    }

    for (int cases = 64; cases < 66; cases++) {
        char source[1024];
        int length = snprintf(source, sizeof source,
                              "export fn run(ops: [*]u8) -> int {\n"
                              "    n := 0\n"
                              "    next: switch ops[0] {\n"
                              "        1 => { n += 1; continue next ops[n] }\n"
                              "        3 => { n -= 1; continue next ops[n] }\n"
                              "        5 => { n *= 2; continue next ops[n] }\n"
                              "        7");
        for (int value = 9; value < 2 * cases; value += 2) {
            length += snprintf(source + length, sizeof source - (size_t)length, ", %d", value);
        }
        snprintf(source + length, sizeof source - (size_t)length,
                 " => { n += 3; continue next ops[n] }\n"
                 "        _ => {}\n"
                 "    }\n"
                 "    return n\n"
                 "}\n");
        for (int release_fast = 0; release_fast < 2; release_fast++) {
            REQUIRE(count_in_c(source, release_fast, "switch (") == (cases == 64 ? 5 : 1));
        }
    }
    return true;
}

TEST_CASE(drops_bounds_in_release_fast)
{
    const char *source = "enum Suit: u8 { clubs, hearts }\n"
                         "const ranks: [Suit]int = .[3, 7]\n"
                         "const plain: [2]int = .[5, 9]\n"
                         "export fn rank(s: Suit) -> int {\n"
                         "    return ranks[s]\n"
                         "}\n"
                         "export fn pick(i: int) -> int {\n"
                         "    return plain[i]\n"
                         "}\n"
                         "fn at(xs: []int, i: int) -> int {\n"
                         "    return xs[i]\n"
                         "}\n"
                         "fn part(xs: []int, i: int, j: int) -> int {\n"
                         "    return xs[i..=j].len\n"
                         "}\n"
                         "export fn both(p: [*]int, n: int, i: int) -> int {\n"
                         "    return at(p[0..n], i) + part(p[0..n], i, n - 1)\n"
                         "}\n";
    REQUIRE(bounds_checks(source, false) == 7);
    REQUIRE(bounds_checks(source, true) == 0);
    return true;
}

static const char INT128_FORMS[] = "import \"std/bits\"\n"
                                   "\n"
                                   "fn to_wide(v: [2]u64) -> u128 {\n"
                                   "    return bitcast(u128, v)\n"
                                   "}\n"
                                   "\n"
                                   "fn to_lanes(x: u128) -> [2]u64 {\n"
                                   "    return bitcast([2]u64, x)\n"
                                   "}\n"
                                   "\n"
                                   "fn signed_lanes(x: i128) -> [2]i64 {\n"
                                   "    return bitcast([2]i64, x)\n"
                                   "}\n"
                                   "\n"
                                   "fn product(a: i128, b: i128) -> i128 {\n"
                                   "    return a * b\n"
                                   "}\n"
                                   "\n"
                                   "fn product_overflows(a: i128, b: i128) -> bool {\n"
                                   "    _, o := bits.mul_overflow(a, b)\n"
                                   "    return o\n"
                                   "}\n"
                                   "\n"
                                   "fn unsigned_product(a: u128, b: u128) -> u128 {\n"
                                   "    return a * b\n"
                                   "}\n";

TEST_CASE(writes_128_bit_forms)
{
    char *text = NULL;
    size_t len = 0;
    FILE *out = open_memstream(&text, &len);
    assert(out);
    Translated p;
    bool ok = check_source(&p, INT128_FORMS) && c_source_package(out, &p.c, "b_", true) == NULL;
    release(&p);
    fclose(out);

    ok = ok && count_text(text, " = (chibi_u128)v1;") == 1 && count_text(text, " = (chibi_u64x2)x;") == 1 &&
         count_text(text, " = (chibi_i64x2)x;") == 1 && count_text(text, "__builtin_memcpy") == 5;
    ok = ok && count_text(text, "__builtin_mul_overflow(x_, y_, &product_)") == 2 &&
         count_text(text, "__builtin_mul_overflow(a, b") == 1;
    free(text);
    REQUIRE(ok);
    return true;
}

TEST_CASE(writes_target_guards)
{
    char *all = target_source(TARGETS, LINUX_X86_64);
    char *arch = target_source("fn f() -> bool {\n    return target_arch == .arm64\n}\n", LINUX_X86_64);
    char *none = target_source("fn f() -> int {\n    return 1\n}\n", LINUX_X86_64);
    REQUIRE(all && arch && none);

    bool ok = count_text(all, OS_GUARD) == 1 && count_text(all, ARCH_GUARD) == 1 &&
              count_text(all, "#error") == 2 && count_text(all, TARGET_TG_ARCH_C) == 1 &&
              count_text(all, TARGET_TG_OS_C) == 1 && count_text(all, "c_tg_missing(") == 1;
    ok = ok && count_text(arch, ARCH_GUARD) == 1 && count_text(arch, "#error") == 1;
    ok = ok && count_text(none, "#error") == 0;
    if (!ok) {
        fprintf(stderr, "c_source test: target guards\n%s\n%s\n%s", all, arch, none);
    }
    free(all);
    free(arch);
    free(none);
    REQUIRE(ok);
    return true;
}

static const char LAYOUT_WALK[] =
    "struct B { x: u8, y: u32 }\n"
    "struct C { z: u16 }\n"
    "struct D { w: u64, next: ?*D }\n"
    "struct E { v: i8, back: ?*A }\n"
    "struct F { u: u32 }\n"
    "struct G { t: u8 }\n"
    "struct H { s: u64, r: u8 }\n"
    "struct Q { p: i16 }\n"
    "struct R { o: u16, n: u64 }\n"
    "struct S { m: u8 }\n"
    "struct Unseen { q: u32 }\n"
    "struct A {\n"
    "    b: B,\n"
    "    cs: [3]C,\n"
    "    d: ?*D,\n"
    "    e: [*]E,\n"
    "    f: extern fn(g: *G) -> F,\n"
    "    s: []S,\n"
    "}\n"
    "\n"
    "extern fn take(h: *H) -> int\n"
    "extern shared: R\n"
    "\n"
    "fn back(q: *Q) -> int {\n"
    "    return int(q.p)\n"
    "}\n"
    "\n"
    "fn local(u: *Unseen) -> int {\n"
    "    return int(u.q)\n"
    "}\n"
    "\n"
    "fn get_back() -> extern fn(q: *Q) -> int {\n"
    "    return back\n"
    "}\n"
    "\n"
    "export fn give(a: *A) -> int {\n"
    "    return int(a.b.x)\n"
    "}\n";

static const char LAYOUT_WALK_C[] =
    "#include <stddef.h>\n"
    "\n"
    "_Static_assert(sizeof(B) == 8 && _Alignof(B) == 4, \"B\");\n"
    "_Static_assert(offsetof(B, x) == 0, \"B.x\");\n"
    "_Static_assert(offsetof(B, y) == 4, \"B.y\");\n"
    "\n"
    "_Static_assert(sizeof(C) == 2 && _Alignof(C) == 2, \"C\");\n"
    "_Static_assert(offsetof(C, z) == 0, \"C.z\");\n"
    "\n"
    "_Static_assert(sizeof(D) == 16 && _Alignof(D) == 8, \"D\");\n"
    "_Static_assert(offsetof(D, w) == 0, \"D.w\");\n"
    "_Static_assert(offsetof(D, next) == 8, \"D.next\");\n"
    "\n"
    "_Static_assert(sizeof(E) == 16 && _Alignof(E) == 8, \"E\");\n"
    "_Static_assert(offsetof(E, v) == 0, \"E.v\");\n"
    "_Static_assert(offsetof(E, back) == 8, \"E.back\");\n"
    "\n"
    "_Static_assert(sizeof(F) == 4 && _Alignof(F) == 4, \"F\");\n"
    "_Static_assert(offsetof(F, u) == 0, \"F.u\");\n"
    "\n"
    "_Static_assert(sizeof(G) == 1 && _Alignof(G) == 1, \"G\");\n"
    "_Static_assert(offsetof(G, t) == 0, \"G.t\");\n"
    "\n"
    "_Static_assert(sizeof(H) == 16 && _Alignof(H) == 8, \"H\");\n"
    "_Static_assert(offsetof(H, s) == 0, \"H.s\");\n"
    "_Static_assert(offsetof(H, r) == 8, \"H.r\");\n"
    "\n"
    "_Static_assert(sizeof(Q) == 2 && _Alignof(Q) == 2, \"Q\");\n"
    "_Static_assert(offsetof(Q, p) == 0, \"Q.p\");\n"
    "\n"
    "_Static_assert(sizeof(R) == 16 && _Alignof(R) == 8, \"R\");\n"
    "_Static_assert(offsetof(R, o) == 0, \"R.o\");\n"
    "_Static_assert(offsetof(R, n) == 8, \"R.n\");\n"
    "\n"
    "_Static_assert(sizeof(S) == 1 && _Alignof(S) == 1, \"S\");\n"
    "_Static_assert(offsetof(S, m) == 0, \"S.m\");\n"
    "\n"
    "_Static_assert(sizeof(A) == 56 && _Alignof(A) == 8, \"A\");\n"
    "_Static_assert(offsetof(A, b) == 0, \"A.b\");\n"
    "_Static_assert(offsetof(A, cs) == 8, \"A.cs\");\n"
    "_Static_assert(offsetof(A, d) == 16, \"A.d\");\n"
    "_Static_assert(offsetof(A, e) == 24, \"A.e\");\n"
    "_Static_assert(offsetof(A, f) == 32, \"A.f\");\n"
    "_Static_assert(offsetof(A, s) == 40, \"A.s\");\n";

static const char LAYOUT_TUPLE[] =
    "struct S { x: int, y: i16 }\n"
    "struct Holder { t: (u8, S), n: int, next: ?*(Holder, int) }\n"
    "extern fn take(h: *Holder) -> int\n";

static const char LAYOUT_TUPLE_C[] =
    "#include <stddef.h>\n"
    "\n"
    "_Static_assert(sizeof(S) == 16 && _Alignof(S) == 8, \"S\");\n"
    "_Static_assert(offsetof(S, x) == 0, \"S.x\");\n"
    "_Static_assert(offsetof(S, y) == 8, \"S.y\");\n"
    "\n"
    "_Static_assert(sizeof(Holder) == 40 && _Alignof(Holder) == 8, \"Holder\");\n"
    "_Static_assert(offsetof(Holder, t) == 0, \"Holder.t\");\n"
    "_Static_assert(offsetof(Holder, n) == 24, \"Holder.n\");\n"
    "_Static_assert(offsetof(Holder, next) == 32, \"Holder.next\");\n";

static const char LAYOUT_UNION[] =
    "enum Kind: u8 { wait, hit, walk }\n"
    "struct Hit { damage: int, crit: bool }\n"
    "union Action: Kind { wait, hit: Hit, walk: i16 }\n"
    "union Size: u32 { none, wide: u8, all }\n"
    "struct Foe { next: Action, size: Size, then: ?Action }\n"
    "extern fn take(f: *Foe) -> int\n";

static const char LAYOUT_UNION_C[] =
    "#include <stddef.h>\n"
    "\n"
    "_Static_assert(sizeof(Hit) == 16 && _Alignof(Hit) == 8, \"Hit\");\n"
    "_Static_assert(offsetof(Hit, damage) == 0, \"Hit.damage\");\n"
    "_Static_assert(offsetof(Hit, crit) == 8, \"Hit.crit\");\n"
    "\n"
    "_Static_assert(sizeof(Action) == 24 && _Alignof(Action) == 8, \"Action\");\n"
    "_Static_assert(offsetof(Action, tag) == 0, \"Action.tag\");\n"
    "_Static_assert(offsetof(Action, hit) == 8, \"Action.hit\");\n"
    "_Static_assert(offsetof(Action, walk) == 8, \"Action.walk\");\n"
    "\n"
    "_Static_assert(sizeof(Size) == 8 && _Alignof(Size) == 4, \"Size\");\n"
    "_Static_assert(offsetof(Size, tag) == 0, \"Size.tag\");\n"
    "_Static_assert(offsetof(Size, wide) == 4, \"Size.wide\");\n"
    "\n"
    "_Static_assert(sizeof(Foe) == 64 && _Alignof(Foe) == 8, \"Foe\");\n"
    "_Static_assert(offsetof(Foe, next) == 0, \"Foe.next\");\n"
    "_Static_assert(offsetof(Foe, size) == 24, \"Foe.size\");\n"
    "_Static_assert(offsetof(Foe, then) == 32, \"Foe.then\");\n";

static char *
layouts_of(const char *text)
{
    char *got = NULL;
    size_t len = 0;
    FILE *out = open_memstream(&got, &len);
    assert(out);
    Translated p;
    bool ok = check_source(&p, text);
    if (ok) {
        c_source_layouts(out, &p.c);
    }
    release(&p);
    fclose(out);
    if (!ok) {
        free(got);
        return NULL;
    }
    return got;
}

TEST_CASE(writes_layouts)
{
    char *got = layouts_of(LAYOUT_WALK);
    bool ok = got && strcmp(got, LAYOUT_WALK_C) == 0;
    if (!ok) {
        fprintf(stderr, "c_source test: layouts\n%s", got ? got : "the program failed to check\n");
    }
    free(got);

    got = layouts_of(LAYOUT_TUPLE);
    bool tuples = got && strcmp(got, LAYOUT_TUPLE_C) == 0;
    if (!tuples) {
        fprintf(stderr, "c_source test: layouts with tuples\n%s", got ? got : "the program failed to check\n");
    }
    free(got);

    got = layouts_of(LAYOUT_UNION);
    bool unions = got && strcmp(got, LAYOUT_UNION_C) == 0;
    if (!unions) {
        fprintf(stderr, "c_source test: layouts with tagged unions\n%s", got ? got : "the program failed to check\n");
    }
    free(got);
    REQUIRE(ok && tuples && unions);
    return true;
}

#ifdef CHIBI_TEST_CC

#if defined(__APPLE__) && defined(__aarch64__)
#define TARGET " -arch arm64"
#define LINK " -undefined dynamic_lookup"
#elif defined(__APPLE__)
#define TARGET " -arch x86_64"
#define LINK " -undefined dynamic_lookup"
#else
#define TARGET ""
#define LINK ""
#endif

#define FLAGS                                                                  \
    "-std=c11 -O2 -fPIC -Wall -Wextra -Werror -Wno-unused-parameter "          \
    "-Wno-unused-variable -Wno-unused-but-set-variable -Wno-type-limits "      \
    "-Wno-tautological-compare -fno-lax-vector-conversions "                   \
    "-fsanitize=undefined "                                                    \
    "-fno-sanitize-recover=all -DCHIBI_FN="

enum
{
    MAX_JOBS = 8,
    GRID_FUNCTIONS = 1428,
};

static const char *
test_cc(void)
{
    const char *cc = getenv("CHIBI_TEST_CC");
    return cc ? cc : CHIBI_TEST_CC;
}

typedef struct
{
    char dir[32];
    u32 jobs;
    FILE *outs[MAX_JOBS];
    void *library;
} Build;

typedef int64_t I2(void *, int64_t, int64_t);
typedef int64_t E4(void *, int64_t, int64_t, int64_t, double);

static bool
check_as_reference(Translated *p, const char *text)
{
    return check_files_for(p, true, &text, (const char *const[]){ "a" }, 1, NULL, false);
}

static const char *const C_PROGRAMS[] = {
    "struct Deep { lines: [2]Line, n: u8 = 3 }\n"
    "struct Line { a: Point, b: Point }\n"
    "struct Point { x: int, y: int = 7 }\n"
    "\n"
    "fn order(a: int, b: int) -> int {\n"
    "    d: Deep\n"
    "    d.lines[1].b.x = a\n"
    "    d.n = u8(b & 255)\n"
    "    e := d\n"
    "    return e.lines[1].b.x + e.lines[0].a.y * 10 + int(e.n) * 100\n"
    "}\n",
    "fn addresses(a: int, b: int) -> int {\n"
    "    x := uintptr(a)\n"
    "    y := uintptr(b & 15)\n"
    "    if x < y {\n"
    "        return int(y - x)\n"
    "    }\n"
    "    return int(x * y + (x >> 2) - y)\n"
    "}\n",
    "const QUESTIONS := u8.[63, 63, 61, 63, 63, 47, 63, 63, 40]\n"
    "\n"
    "fn questions(a: int, b: int) -> int {\n"
    "    return int(QUESTIONS[a & 7]) * 1000 + int(QUESTIONS[(b & 7) + 1])\n"
    "}\n",
    "fn empty(a: int, b: int) -> int {\n"
    "    s: []int\n"
    "    t := s[0..0]\n"
    "    u := s[b - b..]\n"
    "    if s.ptr == t.ptr {\n"
    "        return a + t.len + u.len\n"
    "    }\n"
    "    return b\n"
    "}\n",
    "fn nm_pair(n: int) -> [2]int {\n"
    "    return int.[n, n + 1]\n"
    "}\n"
    "\n"
    "fn nm_wide(a: int, b: int) -> int {\n"
    "    x := i128(a)\n"
    "    y := i128(b)\n"
    "    p := x * y\n"
    "    negative := p < 0\n"
    "    over := u8(b & 7)\n"
    "    if negative {\n"
    "        return int(p % 1000) + int(over)\n"
    "    }\n"
    "    return int(p % 1000) - int(over)\n"
    "}\n"
    "\n"
    "fn nm_locals(a: int, b: int) -> int {\n"
    "    ctx := a & 4095\n"
    "    s0 := b\n"
    "    v1 := ctx + 1\n"
    "    a1 := s0 & 255\n"
    "    case := v1 - a1\n"
    "    linux := 2\n"
    "    size_t := 3\n"
    "    INT64_MAX := 5\n"
    "    x_ := 7\n"
    "    chibi_k := 11\n"
    "    r := nm_pair(case & 1023)\n"
    "    d := f64(a1) / 4.0\n"
    "    lo := a & 15\n"
    "    hi := lo + (b & 15)\n"
    "    s := u8.[1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32]\n"
    "    t := s[lo..hi]\n"
    "    total := 0\n"
    "    for i in 0..3 {\n"
    "        total += i\n"
    "    }\n"
    "    for i in 0..4 {\n"
    "        total += i * linux\n"
    "    }\n"
    "    for i in 0..5 {\n"
    "        total += i * size_t\n"
    "    }\n"
    "    return case + r[1] + int(d) + t.len + total + INT64_MAX * x_ + chibi_k\n"
    "}\n",
};

#ifdef __APPLE__
#define STDERR_NAME "__stderrp"
#else
#define STDERR_NAME "stderr"
#endif

static const char INTEROP[] =
    "struct P { x: int, y: int }\n"
    "struct W { a: int, b: int, c: int }\n"
    "struct Hook { f: extern fn(x: int) -> int, n: int }\n"
    "struct Mb { a: ?i32, b: ?u8 }\n"
    "struct Mw { a: ?i32, b: ?u8, c: ?f32 }\n"
    "struct Mf { a: ?f32 }\n"
    "struct Md { a: ?f64 }\n"
    "struct Sz { a: int, b: int }\n"
    "\n"
    "const table := W.{ 7, 8, 9 }\n"
    "const K: int = -7\n"
    "\n"
    "extern fn labs(x: i64) -> i64\n"
    "extern fn memset(p: *[8]u8, c: i32, n: u64) -> *[8]u8\n"
    "extern fn bzero(p: *Sz, n: u64)\n"
    "extern fn strlen(s: [*]u8) -> u64\n"
    "extern fn atoi(s: cstring) -> i32\n"
    "extern fn snprintf(buf: [*]u8, n: u64, fmt: [*]u8, ..) -> i32\n"
    "extern fn qsort(base: *[8]int, n: u64, size: u64, cmp: extern fn(a: *int, b: *int) -> i32)\n"
    "extern fn chibi_cs_mixed(a: i8, b: f64, c: u16, d: f32, e: i32, f: bool) -> f64\n"
    "extern fn chibi_cs_eight(a: int, b: int, c: int, d: int, e: int, f: int, g: int, h: int) -> int\n"
    "extern fn chibi_cs_u8() -> u8\n"
    "extern fn chibi_cs_i8() -> i8\n"
    "extern fn chibi_cs_u16() -> u16\n"
    "extern fn chibi_cs_i16() -> i16\n"
    "extern fn chibi_cs_u32() -> u32\n"
    "extern fn chibi_cs_i32() -> i32\n"
    "extern fn chibi_cs_bool(x: int) -> bool\n"
    "extern \"chibi_cs_f32\" fn shift(x: f32) -> f32\n"
    "extern \"chibi_cs_twice\" fn shift(x: int) -> int\n"
    "extern fn chibi_cs_point(p: P, k: int) -> P\n"
    "extern fn chibi_cs_scribble(w: W) -> int\n"
    "extern fn chibi_cs_wide(k: int) -> W\n"
    "extern fn chibi_cs_maybes(m: Mb, w: Mw, k: int) -> Mw\n"
    "extern fn chibi_cs_halves(f: Mf, d: Md, k: int) -> Md\n"
    "extern fn chibi_cs_half(d: Md, k: int) -> Mf\n"
    "pub extern fn chibi_cs_tick()\n"
    "extern fn chibi_cs_va(n: int, ..) -> f64\n"
    "extern fn chibi_cs_vpoint(p: P, n: int, ..) -> int\n"
    "extern fn chibi_cs_twice(x: int) -> int\n"
    "extern fn chibi_cs_each(f: extern fn(x: int) -> int, n: int) -> int\n"
    "extern fn chibi_cs_same(a: extern fn(x: int) -> int, b: extern fn(x: int) -> int) -> bool\n"
    "extern fn chibi_cs_call_seven(f: extern fn(a: int, b: i8, c: u16, d: i32, e: u32, f: bool, g: *int) -> int, x: int) -> int\n"
    "extern fn chibi_cs_call_wide(f: extern fn(w: W, k: int) -> W, k: int) -> int\n"
    "extern fn chibi_cs_call_void(f: extern fn(p: *int), p: *int)\n"
    "extern fn chibi_cs_unused(x: int) -> int\n"
    "extern fn chibi_cs_swap_hook(h: ?extern fn(x: int) -> int) -> ?extern fn(x: int) -> int\n"
    "extern fn chibi_cs_fire_hook(x: int) -> int\n"
    "\n"
    "extern \"chibi_cs_ticks\" nticks: int\n"
    "extern \"chibi_cs_ticks\" same_ticks: int\n"
    "extern \"chibi_cs_*\" {\n"
    "    origin: P\n"
    "    codes: [3]u8\n"
    "    maybe: ?i32\n"
    "}\n"
    "extern " STDERR_NAME ": ?*u8\n"
    "\n"
    "fn after_c(x: int) -> int {\n"
    "    return labs(x) + labs(x - 10)\n"
    "}\n"
    "\n"
    "fn mixed(x: int) -> f64 {\n"
    "    return chibi_cs_mixed(i8(x) - 5, f64(x) * 0.5, u16(x) + 300, f32(x) + 1.5, i32(x) * -7, x > 3)\n"
    "}\n"
    "\n"
    "fn eight(x: int) -> int {\n"
    "    return chibi_cs_eight(x + 1, x * 2, x - 3, 4, x + 5, 6, x * 7, x + 8)\n"
    "}\n"
    "\n"
    "fn narrow(x: int) -> int {\n"
    "    s := int(chibi_cs_u8() / 3) + int(chibi_cs_i8() / 3) * 10 + int(chibi_cs_u16() / 7)\n"
    "    s += int(chibi_cs_i16() / 3) + int(chibi_cs_u32() / 5) + int(chibi_cs_i32() / 2)\n"
    "    if chibi_cs_bool(x) {\n"
    "        return -s\n"
    "    }\n"
    "    return s\n"
    "}\n"
    "\n"
    "fn floats(x: int) -> f64 {\n"
    "    return f64(shift(f32(x) + 0.25))\n"
    "}\n"
    "\n"
    "fn point(x: int) -> int {\n"
    "    p := chibi_cs_point(P.{ x, x + 1 }, 3)\n"
    "    return p.x * 100 + p.y\n"
    "}\n"
    "\n"
    "fn scribble(x: int) -> int {\n"
    "    w := W.{ x, 2, 3 }\n"
    "    s := chibi_cs_scribble(w)\n"
    "    return s * 1000 + w.a + w.b + w.c\n"
    "}\n"
    "\n"
    "fn from_table(x: int) -> int {\n"
    "    return chibi_cs_scribble(table) * 10000 + chibi_cs_scribble(table) + x\n"
    "}\n"
    "\n"
    "fn wide(x: int) -> int {\n"
    "    w := chibi_cs_wide(x)\n"
    "    return w.a + w.b * 10 + w.c * 100\n"
    "}\n"
    "\n"
    "fn ticks(n: int) -> int {\n"
    "    for i in 0..n {\n"
    "        chibi_cs_tick()\n"
    "    }\n"
    "    return n\n"
    "}\n"
    "\n"
    "fn soa_zero(x: int) -> int {\n"
    "    rows: @soa [3]Sz\n"
    "    for i in 0..3 {\n"
    "        rows[i].a = x + i\n"
    "        rows[i].b = 2 * x\n"
    "    }\n"
    "    bzero(&rows[1], sizeof(Sz))\n"
    "    return rows[0].a * 10000 + rows[1].a * 100 + rows[1].b + rows[2].b\n"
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
    "fn format(buf: [*]u8, fmt: [*]u8, x: int) -> i32 {\n"
    "    return snprintf(buf, 128, fmt, x, i8(x) - 3, u16(x) + 7, f32(x) * 0.5, f64(x) / 4.0, x > 2, 123456789012, 7, -1, K, 18446744073709551615, 2.5)\n"
    "}\n"
    "\n"
    "fn literal_format(buf: [*]u8, x: int) -> i32 {\n"
    "    return snprintf(buf, 128, \"%s=%ld|%s|\", \"x\", x, \"\\u00e9\\t\")\n"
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
    "    nticks += shift(x) - x\n"
    "    return nticks\n"
    "}\n"
    "\n"
    "fn move_origin(x: int) -> int {\n"
    "    origin.x += x\n"
    "    p := &origin\n"
    "    p.y = p.x * 2\n"
    "    return origin.y + int(codes[2])\n"
    "}\n"
    "\n"
    "fn swap_maybe(x: int) -> int {\n"
    "    v := int(maybe ?\? -1)\n"
    "    if x % 3 != 0 {\n"
    "        maybe = i32(x)\n"
    "    } else {\n"
    "        maybe = nil\n"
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
    "    r := chibi_cs_maybes(m, w, x)\n"
    "    return int(r.a ?\? -1) * 10000 + int(r.b ?\? 7) * 100 + int((r.c ?\? 9.0) * 2.0)\n"
    "}\n"
    "\n"
    "fn halves(x: int) -> int {\n"
    "    f: Mf\n"
    "    if x % 2 == 0 {\n"
    "        f.a = f32(x) * 0.5\n"
    "    }\n"
    "    d := Md.{ if x > 3 then f64(x) * 0.25 else nil }\n"
    "    r := chibi_cs_halves(f, d, x)\n"
    "    h := chibi_cs_half(r, x)\n"
    "    h2 := chibi_cs_half(r, x + 3)\n"
    "    t := int((r.a ?\? -1.0) * 4.0) * 1000 + int((h.a ?\? -2.0) * 4.0)\n"
    "    return t + (if h.a != h2.a then 1000000000 else 0)\n"
    "}\n"
    "\n"
    "fn error_stream() -> ?*u8 {\n"
    "    return " STDERR_NAME "\n"
    "}\n"
    "\n"
    "fn pairs(x: int) -> f64 {\n"
    "    return chibi_cs_va(5, x, 0.5, K, f32(x), x * 4, 1.25, int(-9), 2.0, x + 6, 0.75)\n"
    "}\n"
    "\n"
    "fn vpoint(x: int) -> int {\n"
    "    return chibi_cs_vpoint(P.{ x, x + 1 }, 3, x * 2, x + 5, K)\n"
    "}\n"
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
    "    return x * 3 + 1\n"
    "}\n"
    "\n"
    "fn each(n: int) -> int {\n"
    "    return chibi_cs_each(tap, n) * 1000 + chibi_cs_each(chibi_cs_twice, n)\n"
    "}\n"
    "\n"
    "fn hooked(n: int) -> int {\n"
    "    f: extern fn(x: int) -> int = tap\n"
    "    h := Hook.{ .f = f, .n = n + 1 }\n"
    "    return chibi_cs_each(h.f, h.n)\n"
    "}\n"
    "\n"
    "fn get_tap() -> extern fn(x: int) -> int {\n"
    "    return tap\n"
    "}\n"
    "\n"
    "fn get_twice() -> extern fn(x: int) -> int {\n"
    "    return chibi_cs_twice\n"
    "}\n"
    "\n"
    "fn hooks(n: int) -> int {\n"
    "    old := chibi_cs_swap_hook(tap)\n"
    "    a := chibi_cs_fire_hook(n)\n"
    "    mine := chibi_cs_swap_hook(old)\n"
    "    b := chibi_cs_fire_hook(n)\n"
    "    c := 0\n"
    "    if mine != nil {\n"
    "        c = chibi_cs_each(mine, 2)\n"
    "        if mine == get_tap() {\n"
    "            c += 50\n"
    "        }\n"
    "    }\n"
    "    _ = chibi_cs_swap_hook(bitcast(?extern fn(x: int) -> int, int(1)))\n"
    "    back := chibi_cs_swap_hook(old)\n"
    "    return a * 1000000 + b * 10000 + c * 100 + bitcast(int, back)\n"
    "}\n"
    "\n"
    "fn same(x: int) -> int {\n"
    "    s := x\n"
    "    if chibi_cs_same(tap, tap) {\n"
    "        s += 1\n"
    "    }\n"
    "    if chibi_cs_same(tap, chibi_cs_twice) {\n"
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
    "fn seven(a: int, b: i8, c: u16, d: i32, e: u32, f: bool, g: *int) -> int {\n"
    "    s := a + int(b) * 10 + int(c) * 1000 + int(d) * 100000 + int(e) * 10000000 + g.*\n"
    "    if f {\n"
    "        s = -s\n"
    "    }\n"
    "    return s\n"
    "}\n"
    "\n"
    "fn call_seven(x: int) -> int {\n"
    "    return chibi_cs_call_seven(seven, x)\n"
    "}\n"
    "\n"
    "fn widen(w: W, k: int) -> W {\n"
    "    return W.{ w.a + k, w.b * k, w.c - k }\n"
    "}\n"
    "\n"
    "fn call_wide(x: int) -> int {\n"
    "    return chibi_cs_call_wide(widen, x)\n"
    "}\n"
    "\n"
    "fn bump(p: *int) {\n"
    "    p.* += 1\n"
    "}\n"
    "\n"
    "fn call_void(x: int) -> int {\n"
    "    n := x\n"
    "    chibi_cs_call_void(bump, &n)\n"
    "    return n\n"
    "}\n"
    "\n"
    "export \"cs_add3\" fn change(a: int, b: i32, c: u8) -> int {\n"
    "    return a + int(b) * 10 + int(c) * 1000\n"
    "}\n"
    "\n"
    "export \"cs_half\" fn change(x: f64) -> f64 {\n"
    "    return x * 0.5\n"
    "}\n"
    "\n"
    "export \"cs_*\" fn swap(p: P) -> P {\n"
    "    return P.{ p.y, p.x }\n"
    "}\n"
    "\n"
    "export fn cs_tick() {\n"
    "    chibi_cs_tick()\n"
    "}\n"
    "\n"
    "export fn cs_step(x: int) -> int {\n"
    "    return 2 * x + 1\n"
    "}\n"
    "\n"
    "fn uses(n: int) -> int {\n"
    "    return chibi_cs_each(cs_step, n) * 1000 + cs_step(n)\n"
    "}\n"
    "\n"
    "fn get_step() -> extern fn(x: int) -> int {\n"
    "    return cs_step\n"
    "}\n"
    "\n"
    "export \"cs_hits\" hits: i32 = 3\n"
    "export cs_row: [4]i32 = .[ 10, 20, 30, 40 ]\n"
    "export cs_places: [3]?*i32 = .[ nil, &hits, &cs_row[1] ]\n"
    "export cs_zeros: [600]u8\n"
    "export cs_hook: extern fn(x: int) -> int = cs_step\n"
    "export \"cs_*\" corner := P.{ 7, -7 }\n"
    "\n"
    "fn two_names(x: int) -> int {\n"
    "    old := nticks\n"
    "    nticks = x\n"
    "    same_ticks += nticks + 1\n"
    "    sum := nticks\n"
    "    nticks = old\n"
    "    return sum * 1000 + same_ticks - old\n"
    "}\n"
    "\n"
    "fn vary(x: int) -> int {\n"
    "    hits += 1\n"
    "    cs_row[x % 4] += i32(x)\n"
    "    cs_zeros[599] = u8(x)\n"
    "    cs_places[0] = &cs_row[x % 4]\n"
    "    corner.x += 1\n"
    "    return int(hits) * 1000 + cs_hook(x)\n"
    "}\n"
    "\n"
    "struct Hooks { abs: extern fn(x: i64) -> i64, point: extern fn(p: P, k: int) -> P }\n"
    "\n"
    "fn through(f: extern fn(x: i64) -> i64, x: int) -> int {\n"
    "    return f(f(x) - 10)\n"
    "}\n"
    "\n"
    "fn value_eight(x: int) -> int {\n"
    "    f: extern fn(a: int, b: int, c: int, d: int, e: int, f: int, g: int, h: int) -> int = chibi_cs_eight\n"
    "    return f(x + 1, x * 2, x - 3, 4, x + 5, 6, x * 7, x + 8)\n"
    "}\n"
    "\n"
    "fn value_mixed(x: int) -> f64 {\n"
    "    f: extern fn(a: i8, b: f64, c: u16, d: f32, e: i32, f: bool) -> f64 = chibi_cs_mixed\n"
    "    return f(i8(x) - 5, f64(x) * 0.5, u16(x) + 300, f32(x) + 1.5, i32(x) * -7, x > 3)\n"
    "}\n"
    "\n"
    "fn value_structs(x: int) -> int {\n"
    "    hooks := Hooks.{ .abs = labs, .point = chibi_cs_point }\n"
    "    p := hooks.point(P.{ x, x + 1 }, 3)\n"
    "    w: extern fn(k: int) -> W = chibi_cs_wide\n"
    "    v := w(x)\n"
    "    return (p.x * 100 + p.y) * 1000000 + v.a + v.b * 10 + v.c * 100\n"
    "}\n"
    "\n"
    "fn value_scribble(x: int) -> int {\n"
    "    f: extern fn(w: W) -> int = chibi_cs_scribble\n"
    "    w := W.{ x, 2, 3 }\n"
    "    s := f(w)\n"
    "    return s * 1000 + w.a + w.b + w.c\n"
    "}\n"
    "\n"
    "export fn cs_heavy(a: int, w: W, u: W) -> W {\n"
    "    return W.{ a + w.a * 10 + u.c * 100, w.b + u.b * 10, w.c + u.a * 10 }\n"
    "}\n"
    "\n"
    "fn value_heavy(x: int) -> int {\n"
    "    f: extern fn(a: int, w: W, u: W) -> W = cs_heavy\n"
    "    w := W.{ x, 2, 3 }\n"
    "    w = f(1, w, W.{ 4, 5, 6 })\n"
    "    w = cs_heavy(1, w, w)\n"
    "    return w.a + w.b * 10000 + w.c * 100000000\n"
    "}\n"
    "\n"
    "fn value_loop(n: int) -> int {\n"
    "    f: extern fn(x: i64) -> i64 = labs\n"
    "    tick: extern fn() = chibi_cs_tick\n"
    "    s := 0\n"
    "    for i in 0..n {\n"
    "        s += f(i - 5) + through(f, i)\n"
    "        tick()\n"
    "    }\n"
    "    return s\n"
    "}\n"
    "\n"
    "fn value_pairs(x: int) -> f64 {\n"
    "    f: extern fn(n: int, ..) -> f64 = chibi_cs_va\n"
    "    return f(5, x, 0.5, K, f32(x), x * 4, 1.25, int(-9), 2.0, x + 6, 0.75)\n"
    "}\n"
    "\n"
    "export fn main(argc: i32, argv: [*][*]u8) -> i32 {\n"
    "    n := 0\n"
    "    for i in 0..int(argc) {\n"
    "        n += int(strlen(argv[i]))\n"
    "    }\n"
    "    return argc + i32(n) * 100\n"
    "}\n";

struct i0_P
{
    int64_t x;
    int64_t y;
};

struct i0_W
{
    int64_t a;
    int64_t b;
    int64_t c;
};

typedef int64_t I0(void *);
typedef int64_t I1(void *, int64_t);
typedef double D1(void *, int64_t);
typedef int32_t FORMAT(void *, uint8_t *, uint8_t *, int64_t);
typedef int32_t LITERAL_FORMAT(void *, uint8_t *, int64_t);
typedef void SORT(void *, uint8_t *, uint8_t);
typedef uint8_t *GET(void *);
typedef int64_t ADD3(int64_t, int32_t, uint8_t);
typedef double HALF(double);
typedef struct i0_P SWAP(struct i0_P);
typedef struct i0_W HEAVY(int64_t, struct i0_W, struct i0_W);
typedef void TICK(void);
typedef int64_t STEP(int64_t);
typedef int32_t MAIN(int32_t, uint8_t *);

static _Alignas(16) uint8_t CONTEXT[1024];
static jmp_buf trap_jump;
static volatile int trap_kind;

int64_t chibi_cs_ticks;
struct i0_P chibi_cs_origin = { 1, 2 };
uint8_t chibi_cs_codes[3] = { 5, 6, 7 };
struct
{
    int32_t value;
    bool present;
} chibi_cs_maybe = { 9, true };

static const char *volatile trap_file;
static volatile int trap_line;

NORETURN void
chibi_trap(int kind, const char *file, int line, ...)
{
    trap_file = file;
    trap_line = line;
    trap_kind = kind;
    longjmp(trap_jump, 1);
}

double
chibi_cs_mixed(int8_t a, double b, uint16_t c, float d, int32_t e, bool f)
{
    return a + b * 2 + c * 3 + d * 4 + e * 5 + (f ? 1000 : 0);
}

int64_t
chibi_cs_eight(int64_t a, int64_t b, int64_t c, int64_t d, int64_t e, int64_t f, int64_t g, int64_t h)
{
    return a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + 8 * h;
}

static uint64_t
narrow_result(uint64_t junk, uint32_t extended)
{
#ifdef __APPLE__
    return (junk & 0xFFFFFFFF00000000u) | extended;
#else
    (void)extended;
    return junk;
#endif
}

uint64_t
chibi_cs_u8(void)
{
    return narrow_result(0xDEADBEEFCAFE0105u, 0x05);
}

uint64_t
chibi_cs_i8(void)
{
    return narrow_result(0x123456789ABCDE80u, (uint32_t)-128);
}

uint64_t
chibi_cs_u16(void)
{
    return narrow_result(0xFFFFFFFFFFFF8001u, 0x8001);
}

uint64_t
chibi_cs_i16(void)
{
    return narrow_result(0x0000000100008000u, (uint32_t)-32768);
}

uint64_t
chibi_cs_u32(void)
{
    return 0xFFFFFFFF80000007u;
}

uint64_t
chibi_cs_i32(void)
{
    return 0x00000001FFFFFFF9u;
}

uint64_t
chibi_cs_bool(int64_t x)
{
    return narrow_result(0xFFFFFFFFFFFFFF00u | (uint64_t)(x & 1), (uint32_t)(x & 1));
}

float
chibi_cs_f32(float x)
{
    return x * 2.0f;
}

struct i0_P
chibi_cs_point(struct i0_P p, int64_t k)
{
    return (struct i0_P){ p.x + k, p.y * k };
}

int64_t
chibi_cs_scribble(struct i0_W w)
{
    int64_t s = w.a + w.b * 10 + w.c * 100;

    volatile struct i0_W *v = &w;
    v->a = 900;
    v->b = 800;
    v->c = 700;
    return s;
}

struct i0_W
chibi_cs_wide(int64_t k)
{
    return (struct i0_W){ k, k + 1, k + 2 };
}

struct i0_Mb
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
};

struct i0_Mw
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
};

struct i0_Mw
chibi_cs_maybes(struct i0_Mb m, struct i0_Mw w, int64_t k)
{
    struct i0_Mw r = w;
    r.a.present = m.b.present;
    r.a.value = m.b.present ? m.b.value + (int32_t)k : 0;
    if (m.a.present) {
        r.b.value = (uint8_t)(m.a.value * 2);
        r.b.present = true;
    }
    r.c.value = w.c.present ? w.c.value * 2.0f : 0.0f;
    return r;
}

struct i0_Mf
{
    struct
    {
        float value;
        bool present;
    } a;
};

struct i0_Md
{
    struct
    {
        double value;
        bool present;
    } a;
};

struct i0_Md
chibi_cs_halves(struct i0_Mf f, struct i0_Md d, int64_t k)
{
    struct i0_Md r = { { 0.0, false } };
    if (f.a.present || d.a.present) {
        r.a.value = (f.a.present ? (double)f.a.value : 0.0) + (d.a.present ? d.a.value * 2.0 : 0.0) + (double)k;
        r.a.present = true;
    }
    return r;
}

struct i0_Mf
chibi_cs_half(struct i0_Md d, int64_t k)
{
    struct i0_Mf r = { { (float)k * 0.75f, false } };
    if (d.a.present && k % 3 != 0) {
        r.a.value = (float)(d.a.value * 0.5);
        r.a.present = true;
    }
    return r;
}

void
chibi_cs_tick(void)
{
    chibi_cs_ticks++;
}

double
chibi_cs_va(int64_t n, ...)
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
chibi_cs_vpoint(struct i0_P p, int64_t n, ...)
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
chibi_cs_twice(int64_t x)
{
    return 2 * x;
}

int64_t
chibi_cs_each(int64_t (*f)(int64_t), int64_t n)
{
    int64_t s = 0;
    for (int64_t i = 0; i < n; i++) {
        s = s * 3 + f(i);
    }
    return s;
}

bool
chibi_cs_same(int64_t (*a)(int64_t), int64_t (*b)(int64_t))
{
    return a == b;
}

static STEP *cs_hook;

STEP *
chibi_cs_swap_hook(STEP *h)
{
    STEP *old = cs_hook;
    cs_hook = h;
    return old;
}

int64_t
chibi_cs_fire_hook(int64_t x)
{
    return cs_hook ? cs_hook(x) : -1;
}

int64_t
chibi_cs_call_seven(int64_t (*f)(int64_t, int8_t, uint16_t, int32_t, uint32_t, uint8_t, uint8_t *), int64_t x)
{
    int64_t g = x * 11;
    return f(x, (int8_t)(x - 50), (uint16_t)(x * 1000), (int32_t)(x * -100000), (uint32_t)x * 200000000u, (uint8_t)(x & 1), (uint8_t *)&g);
}

int64_t
chibi_cs_call_wide(struct i0_W (*f)(struct i0_W, int64_t), int64_t k)
{
    struct i0_W w = f((struct i0_W){ k, k + 1, k + 2 }, 7);
    return w.a + w.b * 10 + w.c * 100;
}

void
chibi_cs_call_void(void (*f)(uint8_t *), uint8_t *p)
{
    f(p);
    f(p);
}

static const char *
grid_program(u32 k)
{
    return k < NBACKEND_PROGRAMS ? BACKEND_PROGRAMS[k] : C_PROGRAMS[k - NBACKEND_PROGRAMS];
}

static bool
open_build(Build *b, u32 files)
{
    *b = (Build){ .dir = "/tmp/chibi-c-XXXXXX" };
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    b->jobs = files ? files : cpus < 1 ? 1 : cpus > MAX_JOBS ? MAX_JOBS : (u32)cpus;
    if (!mkdtemp(b->dir)) {
        return false;
    }
    for (u32 j = 0; j < b->jobs; j++) {
        char path[64];
        snprintf(path, sizeof path, "%s/p%u.c", b->dir, j);
        b->outs[j] = fopen(path, "w");
        assert(b->outs[j]);
        c_source_prelude(b->outs[j]);
    }
    return true;
}

static const char *
integer_name(u32 type)
{
    static const char *const integers[] = {
        [TYPE_ID_BOOL] = "uint8_t", [TYPE_ID_I8] = "int8_t", [TYPE_ID_I16] = "int16_t",
        [TYPE_ID_I32] = "int32_t", [TYPE_ID_I64] = "int64_t", [TYPE_ID_U8] = "uint8_t",
        [TYPE_ID_U16] = "uint16_t", [TYPE_ID_U32] = "uint32_t", [TYPE_ID_U64] = "uint64_t",
    };
    return type < sizeof integers / sizeof integers[0] ? integers[type] : NULL;
}

static void
put_start(FILE *out, const Checker *c, const char *prefix)
{
    if (c->context) {
        fprintf(out, "\nconst uint8_t *start_%s(void)\n{\n", prefix);
        fprintf(out, "    return (const uint8_t *)&chibi_%sdata + %u;\n}\n", prefix, c->decls.value[c->context + 1]);
    }
}

static void
put_wrappers(FILE *out, const Translated *p, const char *prefix)
{
    const Checker *c = &p->c;
    for (u32 f = 0; f < c->ir.funcs.len; f++) {
        const IrFunc *fn = &c->ir.funcs.ptr[f];
        const IrSlot *slots = c->ir.code.slots.ptr + fn->first_slot;
        bool plain = fn->nparams <= 4 && integer_name((u32)c->types.arg1[c->decls.type[fn->decl]]);
        for (u32 s = 0; s < fn->nparams; s++) {
            plain &= integer_name(slots[s].type) != NULL;
        }
        if (!plain) {
            continue;
        }

        Name n = names_get(&p->lx.names, c->decls.name[fn->decl]);
        fprintf(out, "\nint64_t w%s%.*s(void *ctx, int64_t a0, int64_t a1, int64_t a2, int64_t a3)\n", prefix, (int)n.len, n.text);
        fprintf(out, "{\n    return (int64_t)%s%.*s(ctx", prefix, (int)n.len, n.text);
        for (u32 s = 0; s < fn->nparams; s++) {
            fprintf(out, ", (%s)a%u", integer_name(slots[s].type), s);
        }
        fputs(");\n}\n", out);
    }
}

static bool
add_package(Build *b, u32 k, const char *text, char tag, bool wrap)
{
    Translated p;
    bool ok = check_source(&p, text);
    if (ok) {
        char prefix[32];
        snprintf(prefix, sizeof prefix, "%c%u_", tag, k);
        const char *error = c_source_package(b->outs[k % b->jobs], &p.c, prefix, true);
        if (error) {
            fprintf(stderr, "c_source test: %s\n%s", error, text);
            ok = false;
        } else {
            put_start(b->outs[k % b->jobs], &p.c, prefix);
            if (wrap) {
                put_wrappers(b->outs[k % b->jobs], &p, prefix);
            }
        }
    }
    release(&p);
    return ok;
}

static bool
finish_build(Build *b, const char *flags)
{
    for (u32 j = 0; j < b->jobs; j++) {
        fclose(b->outs[j]);
    }

    char command[4096];
    int n = snprintf(command, sizeof command, "cd %s && printf '%%s\\n'", b->dir);
    for (u32 j = 0; j < b->jobs; j++) {
        n += snprintf(command + n, sizeof command - (size_t)n, " p%u", j);
    }
    snprintf(command + n, sizeof command - (size_t)n, " | xargs -P %u -I{} %s" TARGET " " FLAGS "%s -c -o {}.o {}.c && %s" TARGET " -shared" LINK " -fsanitize=undefined -o programs.so p*.o", b->jobs, test_cc(), flags, test_cc());
    if (system(command) != 0) {
        fprintf(stderr, "c_source test: `%s` failed\n", command);
        return false;
    }

    char path[64];
    snprintf(path, sizeof path, "%s/programs.so", b->dir);
    b->library = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!b->library) {
        fprintf(stderr, "c_source test: %s\n", dlerror());
    }
    return b->library != NULL;
}

static void
close_build(Build *b, bool ok)
{
    if (b->library) {
        dlclose(b->library);
    }
    if (!ok) {
        fprintf(stderr, "c_source test: the generated C is in %s\n", b->dir);
        return;
    }

    char path[64];
    for (u32 j = 0; j < b->jobs; j++) {
        snprintf(path, sizeof path, "%s/p%u.c", b->dir, j);
        unlink(path);
        snprintf(path, sizeof path, "%s/p%u.o", b->dir, j);
        unlink(path);
    }
    snprintf(path, sizeof path, "%s/programs.so", b->dir);
    unlink(path);
    rmdir(b->dir);
}

static void *
lookup(const Build *b, const Translated *p, u32 decl, char tag, u32 k)
{
    Name n = names_get(&p->lx.names, p->c.decls.name[decl]);
    char name[64];
    if (memchr(n.text, '(', n.len) || memchr(n.text, '.', n.len)) {
        snprintf(name, sizeof name, "chibi_%c%u_fn_%u", tag, k, decl);
    } else {
        snprintf(name, sizeof name, "%c%u_%.*s", tag, k, (int)n.len, n.text);
    }
    void *f = dlsym(b->library, name);
    assert(f);
    return f;
}

static int
call_i2(I2 *f, int64_t a, int64_t b, int64_t *result)
{
    trap_kind = 0;
    if (setjmp(trap_jump) == 0) {
        *result = f(CONTEXT, a, b);
        return 0;
    }
    return trap_kind;
}

static int
call_e4(E4 *f, const int64_t *args, double d, int64_t *result)
{
    trap_kind = 0;
    if (setjmp(trap_jump) == 0) {
        *result = f(CONTEXT, args[0], args[1], args[2], d);
        return 0;
    }
    return trap_kind;
}

static bool
takes_two_ints(const Checker *c, const IrFunc *fn)
{
    const IrSlot *slots = c->ir.code.slots.ptr + fn->first_slot;
    u32 ret = (u32)c->types.arg1[c->decls.type[fn->decl]];
    return fn->nparams == 2 && slots[0].type == TYPE_ID_I64 && slots[1].type == TYPE_ID_I64 &&
           ret == TYPE_ID_I64;
}

typedef const uint8_t *START(void);

static void
fill_context(const Build *b, const Translated *p, u32 k)
{
    const Checker *c = &p->c;
    if (c->context) {
        char name[64];
        snprintf(name, sizeof name, "start_g%u_", k);
        START *start = (START *)dlsym(b->library, name);
        assert(start);

        size_t size = check_type_size(c, c->decls.type[c->context + 1]);
        assert(size <= sizeof CONTEXT);
        memcpy(CONTEXT, start(), size);
    }
}

static bool
agree_on_grid(const Build *b, Translated *p, u32 k, u32 *tested)
{
    fill_context(b, p, k);
    IrReference ref;
    ir_reference_init(&ref, &p->c);
    bool ok = true;
    for (u32 f = 0; ok && f < p->c.ir.funcs.len; f++) {
        const IrFunc *fn = &p->c.ir.funcs.ptr[f];
        if (!takes_two_ints(&p->c, fn)) {
            continue;
        }
        I2 *compiled = (I2 *)lookup(b, p, fn->decl, 'g', k);
        *tested += 1;
        for (int64_t a = -3; ok && a <= 14; a++) {
            for (int64_t x = -3; ok && x <= 12; x++) {
                int64_t y = a < 14 ? a : INT64_MIN;
                u64 slots[2] = { (u64)y, (u64)x };
                u64 want = 0;
                int64_t got = 0;
                int want_trap = ir_reference_run(&ref, fn->decl, slots, &want);
                int got_trap = call_i2(compiled, y, x, &got);
                ok = want_trap == got_trap && (want_trap || (int64_t)want == got);
                if (!ok) {
                    Name n = names_get(&p->lx.names, p->c.decls.name[fn->decl]);
                    fprintf(
                        stderr,
                        "c_source test: program %u, %.*s(%lld, %lld): reference %lld (trap %d), C %lld (trap %d)\n",
                        k,
                        (int)n.len,
                        n.text,
                        (long long)y,
                        (long long)x,
                        (long long)want,
                        want_trap,
                        (long long)got,
                        got_trap
                    );
                }
            }
        }
    }
    ir_reference_free(&ref);
    return ok;
}

static u32
decl_named(Translated *p, const char *name)
{
    u32 before = p->lx.names.count;
    u32 id = names_intern(&p->lx.names, name, (u32)strlen(name));
    u32 decl = id <= before ? p->c.named.decl[id] : 0;
    assert(decl);
    return decl;
}

static bool
agree_on_random(const Build *b, Translated *p, u32 k, u64 seed, u64 *rng, const char *text)
{
    IrReference ref;
    ir_reference_init(&ref, &p->c);
    bool ok = true;
    for (u32 e = 0; ok && e < PROGRAM_ENTRIES; e++) {
        char name[8];
        snprintf(name, sizeof name, "e%u", e);
        u32 decl = decl_named(p, name);
        E4 *compiled = (E4 *)lookup(b, p, decl, 'p', k);
        for (int run = 0; ok && run < 6; run++) {
            int64_t args[3] = { random_argument(rng), random_argument(rng), random_argument(rng) };
            double d = random_float_argument(rng);
            u64 slots[4] = { (u64)args[0], (u64)args[1], (u64)args[2], 0 };
            memcpy(&slots[3], &d, sizeof d);
            u64 want = 0;
            int64_t got = 0;
            int want_trap = ir_reference_run(&ref, decl, slots, &want);
            int got_trap = call_e4(compiled, args, d, &got);
            ok = want_trap == got_trap && (want_trap || (int64_t)want == got);
            if (!ok) {
                fprintf(
                    stderr,
                    "c_source test: seed %llu, %s(%lld, %lld, %lld, %g): reference %lld (trap %d), C %lld (trap %d)\n%s",
                    (unsigned long long)seed,
                    name,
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
            }
        }
    }
    ir_reference_free(&ref);
    return ok;
}

TEST_CASE(agrees_with_reference)
{
    const char *env = getenv("CHIBI_DIFFERENTIAL");
    const char *seed_text = getenv("CHIBI_DIFFERENTIAL_SEED");
    u32 programs = env ? (u32)atoi(env) : 60;
    u64 rng = seed_text ? strtoull(seed_text, NULL, 10) : 0x5EED;
    Build b;
    REQUIRE(open_build(&b, 0));

    u64 *seeds = malloc((programs + 1) * sizeof *seeds);
    u32 grid = NBACKEND_PROGRAMS + (u32)(sizeof C_PROGRAMS / sizeof C_PROGRAMS[0]);
    bool ok = true;
    for (u32 k = 0; ok && k < grid; k++) {
        ok = add_package(&b, k, grid_program(k), 'g', false);
    }
    for (u32 k = 0; ok && k < programs; k++) {
        seeds[k] = rng;
        char *text = random_typed_program(&rng);
        ok = add_package(&b, k, text, 'p', false);
        free(text);
    }
    ok = ok && finish_build(&b, "");

    u32 tested = 0;
    for (u32 k = 0; ok && k < grid; k++) {
        Translated p;
        ok = check_as_reference(&p, grid_program(k)) && agree_on_grid(&b, &p, k, &tested);
        release(&p);
    }
    if (ok && tested != GRID_FUNCTIONS) {
        fprintf(stderr, "c_source test: %u functions take two ints, expected %u\n", tested, (u32)GRID_FUNCTIONS);
        ok = false;
    }

    u64 args = rng;
    for (u32 k = 0; ok && k < programs; k++) {
        u64 r = seeds[k];
        char *text = random_typed_program(&r);
        Translated p;
        ok = check_as_reference(&p, text) && agree_on_random(&b, &p, k, seeds[k], &args, text);
        release(&p);
        free(text);
    }
    free(seeds);
    close_build(&b, ok);
    REQUIRE(ok);
    return true;
}

static void *
symbol(const Build *b, const char *name)
{
    void *f = dlsym(b->library, name);
    if (!f) {
        fprintf(stderr, "c_source test: %s is not in the library\n", name);
        abort();
    }
    return f;
}

static bool
gives(const char *name, int64_t x, int64_t got, int64_t want)
{
    if (got != want) {
        fprintf(stderr, "c_source test: %s(%lld) gave %lld, expected %lld\n", name, (long long)x, (long long)got, (long long)want);
    }
    return got == want;
}

static bool
gives_f64(const char *name, int64_t x, double got, double want)
{
    if (got != want) {
        fprintf(stderr, "c_source test: %s(%lld) gave %a, expected %a\n", name, (long long)x, got, want);
    }
    return got == want;
}

static bool
calls_c(const Build *b, int64_t x)
{
    int64_t narrow = 1 - 420 + 4681 - 10922 + 429496731 - 3;
    int64_t point = ((3 * x + 2) * 10 + 2 * x) * 10 + x + 5;

    bool ok = gives("after_c", x, ((I1 *)symbol(b, "i0_after_c"))(CONTEXT, x), x + llabs(x - 10));
    ok &= gives_f64("mixed", x, ((D1 *)symbol(b, "i0_mixed"))(CONTEXT, x), -26.0 * (double)x + 901 + (x > 3 ? 1000 : 0));
    ok &= gives("eight", x, ((I1 *)symbol(b, "i0_eight"))(CONTEXT, x), 70 * x + 133);
    ok &= gives("narrow", x, ((I1 *)symbol(b, "i0_narrow"))(CONTEXT, x), x & 1 ? -narrow : narrow);
    ok &= gives_f64("floats", x, ((D1 *)symbol(b, "i0_floats"))(CONTEXT, x), (double)(((float)x + 0.25f) * 2.0f));
    ok &= gives("point", x, ((I1 *)symbol(b, "i0_point"))(CONTEXT, x), 103 * x + 303);
    ok &= gives("scribble", x, ((I1 *)symbol(b, "i0_scribble"))(CONTEXT, x), 1001 * x + 320005);
    ok &= gives("from_table", x, ((I1 *)symbol(b, "i0_from_table"))(CONTEXT, x), 9870987 + x);
    ok &= gives("wide", x, ((I1 *)symbol(b, "i0_wide"))(CONTEXT, x), 111 * x + 210);
    ok &= gives("fill", x, ((I1 *)symbol(b, "i0_fill"))(CONTEXT, x), 8 * x);
    ok &= gives("soa_zero", x, ((I1 *)symbol(b, "i0_soa_zero"))(CONTEXT, x), 10002 * x);
    ok &= gives("vpoint", x, ((I1 *)symbol(b, "i0_vpoint"))(CONTEXT, x), point * 10 - 7);
    ok &= gives("literal_length", x, ((I1 *)symbol(b, "i0_literal_length"))(CONTEXT, x), 500 + x);
    ok &= gives("c_strings", x, ((I1 *)symbol(b, "i0_c_strings"))(CONTEXT, x), 274096 + x);
    ok &= gives("value_eight", x, ((I1 *)symbol(b, "i0_value_eight"))(CONTEXT, x), 70 * x + 133);
    ok &= gives_f64("value_mixed", x, ((D1 *)symbol(b, "i0_value_mixed"))(CONTEXT, x), -26.0 * (double)x + 901 + (x > 3 ? 1000 : 0));
    ok &= gives("value_structs", x, ((I1 *)symbol(b, "i0_value_structs"))(CONTEXT, x), (103 * x + 303) * 1000000 + 111 * x + 210);
    ok &= gives("value_scribble", x, ((I1 *)symbol(b, "i0_value_scribble"))(CONTEXT, x), 1001 * x + 320005);
    int64_t heavy = 1 + 10 * (10 * x + 601) + 100 * 43 + 5720000 + (int64_t)(43 + 10 * (10 * x + 601)) * 100000000;
    ok &= gives("value_heavy", x, ((I1 *)symbol(b, "i0_value_heavy"))(CONTEXT, x), heavy);
    int64_t through_sum = 0;
    for (int64_t i = 0; i < x; i++) {
        through_sum += llabs(i - 5) + llabs(i - 10);
    }
    int64_t ticked = chibi_cs_ticks;
    ok &= gives("value_loop", x, ((I1 *)symbol(b, "i0_value_loop"))(CONTEXT, x), through_sum);
    ok &= gives("chibi_cs_ticks", x, chibi_cs_ticks, ticked + x);

    int64_t ticks = chibi_cs_ticks;
    ok &= gives("ticks", x, ((I1 *)symbol(b, "i0_ticks"))(CONTEXT, x), x);
    ok &= gives("chibi_cs_ticks", x, chibi_cs_ticks, ticks + x);

    ticks = chibi_cs_ticks;
    ok &= gives("add_ticks", x, ((I1 *)symbol(b, "i0_add_ticks"))(CONTEXT, x), ticks + x);
    ok &= gives("chibi_cs_ticks", x, chibi_cs_ticks, ticks + x);

    int64_t origin = chibi_cs_origin.x + x;
    ok &= gives("move_origin", x, ((I1 *)symbol(b, "i0_move_origin"))(CONTEXT, x), 2 * origin + 7);
    ok &= gives("chibi_cs_origin", x, chibi_cs_origin.x * 1000 + chibi_cs_origin.y, origin * 1002);

    int64_t maybe = chibi_cs_maybe.present ? chibi_cs_maybe.value : -1;
    ok &= gives("swap_maybe", x, ((I1 *)symbol(b, "i0_swap_maybe"))(CONTEXT, x), maybe);
    maybe = chibi_cs_maybe.present ? chibi_cs_maybe.value : -1;
    ok &= gives("chibi_cs_maybe", x, maybe, x % 3 != 0 ? x : -1);

    int64_t ra = x % 3 != 0 ? (x & 127) + x : -1;
    int64_t rb = x % 2 == 0 ? (uint8_t)(x * 2) : 3;
    int64_t rc = x > 2 ? 4 * x : 18;
    ok &= gives("maybes", x, ((I1 *)symbol(b, "i0_maybes"))(CONTEXT, x), ra * 10000 + rb * 100 + rc);

    bool present = x % 2 == 0 || x > 3;
    double sum = (x % 2 == 0 ? (double)x * 0.5 : 0.0) + (x > 3 ? (double)x * 0.5 : 0.0) + (double)x;
    int64_t whole = present ? (int64_t)(sum * 4.0) : -4;
    int64_t half = present && x % 3 != 0 ? (int64_t)((float)(sum * 0.5) * 4.0f) : -8;
    ok &= gives("halves", x, ((I1 *)symbol(b, "i0_halves"))(CONTEXT, x), whole * 1000 + half);
    return ok;
}

static bool
formats(const Build *b, int64_t x)
{
    char fmt[64] = "%ld %d %d %.2f %.3f %d %ld %d %d %ld %lu %.1f";
    char buf[128] = { 0 }, want[128];
    int n = snprintf(want, sizeof want, fmt, (long)x, (int)(int8_t)(x - 3), (int)(uint16_t)(x + 7), (double)((float)x * 0.5f), (double)x / 4.0, (int)(x > 2), 123456789012L, 7, -1, -7L, 18446744073709551615UL, 2.5);
    if (((FORMAT *)symbol(b, "i0_format"))(CONTEXT, (uint8_t *)buf, (uint8_t *)fmt, x) != n || strcmp(buf, want) != 0) {
        fprintf(stderr, "c_source test: format(%lld) gave \"%s\", expected \"%s\"\n", (long long)x, buf, want);
        return false;
    }

    char line[128] = { 0 }, want_line[128];
    int m = snprintf(want_line, sizeof want_line, "%s=%ld|%s|", "x", (long)x, "\303\251\t");
    if (((LITERAL_FORMAT *)symbol(b, "i0_literal_format"))(CONTEXT, (uint8_t *)line, x) != m || strcmp(line, want_line) != 0) {
        fprintf(stderr, "c_source test: literal_format(%lld) gave \"%s\", expected \"%s\"\n", (long long)x, line, want_line);
        return false;
    }

    int64_t k[5] = { x, -7, x * 4, -9, x + 6 };
    double d[5] = { 0.5, (double)(float)x, 1.25, 2.0, 0.75 };
    double s = 0;
    for (int i = 0; i < 5; i++) {
        s = s * 2.0 + (double)k[i] + d[i];
    }
    return gives_f64("pairs", x, ((D1 *)symbol(b, "i0_pairs"))(CONTEXT, x), s) &&
           gives_f64("value_pairs", x, ((D1 *)symbol(b, "i0_value_pairs"))(CONTEXT, x), s);
}

static bool
sorts(const Build *b, int64_t x)
{
    int64_t a[8] = { 5, -3, 9, 0, x, -7, 3, x - 4 };
    SORT *sort = (SORT *)symbol(b, "i0_sort");

    sort(CONTEXT, (uint8_t *)a, 1);
    bool ok = true;
    for (int i = 1; i < 8; i++) {
        ok &= a[i - 1] <= a[i];
    }

    sort(CONTEXT, (uint8_t *)a, 0);
    for (int i = 1; i < 8; i++) {
        ok &= a[i - 1] >= a[i];
    }

    if (!ok) {
        fprintf(stderr, "c_source test: sort(%lld) left the numbers out of order\n", (long long)x);
    }
    return ok;
}

static int64_t
fold_each(int64_t n, int64_t times, int64_t plus)
{
    int64_t s = 0;
    for (int64_t i = 0; i < n; i++) {
        s = s * 3 + i * times + plus;
    }
    return s;
}

static int64_t
seven_of(int64_t x)
{
    int64_t s = x + (int8_t)(x - 50) * 10 + (uint16_t)(x * 1000) * 1000 +
                (int64_t)(int32_t)(x * -100000) * 100000 +
                (int64_t)((uint32_t)x * 200000000u) * 10000000 + x * 11;
    return x & 1 ? -s : s;
}

static bool
calls_back(const Build *b, int64_t x)
{
    bool ok = gives("each", x, ((I1 *)symbol(b, "i0_each"))(CONTEXT, x), fold_each(x, 3, 1) * 1000 + fold_each(x, 2, 0));
    ok &= gives("hooked", x, ((I1 *)symbol(b, "i0_hooked"))(CONTEXT, x), fold_each(x + 1, 3, 1));
    ok &= gives("same", x, ((I1 *)symbol(b, "i0_same"))(CONTEXT, x), x + 1101);
    ok &= gives("hooks", x, ((I1 *)symbol(b, "i0_hooks"))(CONTEXT, x % 7), (3 * (x % 7) + 1) * 1000000 - 10000 + 5701);
    ok &= gives("call_seven", x, ((I1 *)symbol(b, "i0_call_seven"))(CONTEXT, x), seven_of(x));
    ok &= gives("call_wide", x, ((I1 *)symbol(b, "i0_call_wide"))(CONTEXT, x), 171 * x - 423);
    ok &= gives("call_void", x, ((I1 *)symbol(b, "i0_call_void"))(CONTEXT, x), x + 2);
    return ok;
}

static bool
exports(const Build *b, int64_t x)
{
    int32_t m = (int32_t)(x * -1000);
    uint8_t c = (uint8_t)(x * 13);

    bool ok = gives("cs_add3", x, ((ADD3 *)symbol(b, "cs_add3"))(x, m, c), x + m * 10LL + c * 1000LL);
    ok &= gives_f64("cs_half", x, ((HALF *)symbol(b, "cs_half"))((double)x), (double)x * 0.5);
    ok &= gives("cs_step", x, ((STEP *)symbol(b, "cs_step"))(x), 2 * x + 1);
    ok &= gives("uses", x, ((I1 *)symbol(b, "i0_uses"))(CONTEXT, x % 6), fold_each(x % 6, 2, 1) * 1000 + 2 * (x % 6) + 1);

    struct i0_P p = ((SWAP *)symbol(b, "cs_swap"))((struct i0_P){ x, x + 5 });
    ok &= gives("cs_swap", x, p.x * 1000 + p.y, (x + 5) * 1000 + x);

    struct i0_W w = ((HEAVY *)symbol(b, "cs_heavy"))(x, (struct i0_W){ 1, 2, 3 }, (struct i0_W){ 4, 5, x + 6 });
    ok &= gives("cs_heavy", x, w.a * 10000 + w.b * 100 + w.c, (x + 10 + 100 * (x + 6)) * 10000 + 5243);

    int64_t ticks = chibi_cs_ticks;
    ((TICK *)symbol(b, "cs_tick"))();
    ok &= gives("cs_tick", x, chibi_cs_ticks, ticks + 1);
    return ok;
}

static bool
shares_variables(const Build *b, int64_t x)
{
    int32_t *hits = symbol(b, "cs_hits");
    int32_t *row = symbol(b, "cs_row");
    int32_t **places = symbol(b, "cs_places");
    uint8_t *zeros = symbol(b, "cs_zeros");
    STEP **hook = symbol(b, "cs_hook");
    struct i0_P *corner = symbol(b, "cs_corner");

    bool first = *hits == 3 && row[0] == 10 && row[3] == 40 && places[0] == NULL && places[1] == hits && places[2] == row + 1;
    first &= zeros[0] == 0 && zeros[599] == 0 && *hook == (STEP *)symbol(b, "cs_step") && corner->x == 7 && corner->y == -7;
    if (x == 0 && !first) {
        fprintf(stderr, "c_source test: the exported variables don't start with their values\n");
        return false;
    }

    *hits = (int32_t)x;
    row[x % 4] = 100;
    *hook = x % 2 != 0 ? chibi_cs_twice : (STEP *)symbol(b, "cs_step");

    bool ok = gives("vary", x, ((I1 *)symbol(b, "i0_vary"))(CONTEXT, x), (x + 1) * 1000 + (*hook)(x));
    ok &= gives("two_names", x, ((I1 *)symbol(b, "i0_two_names"))(CONTEXT, x), (2 * x + 1) * 1000);
    ok &= gives("cs_hits", x, *hits, x + 1);
    ok &= gives("cs_places", x, *places[0], 100 + x);
    ok &= gives("cs_row", x, row[x % 4], 100 + x);
    ok &= gives("cs_zeros", x, zeros[599], x);
    ok &= gives("cs_corner", x, corner->x * 100 - corner->y, (8 + x) * 100 + 7);
    return ok;
}

TEST_CASE(passes_arrays)
{
    Build b;
    REQUIRE(open_build(&b, 1));
    bool ok = add_package(&b, 0, ARRAY_ARGS, 'g', false) && finish_build(&b, "");

    u32 tested = 0;
    if (ok) {
        Translated p;
        ok = check_as_reference(&p, ARRAY_ARGS) && agree_on_grid(&b, &p, 0, &tested);
        release(&p);
    }
    if (ok && tested != 15) {
        fprintf(stderr, "c_source test: %u array functions take two ints, expected 15\n", tested);
        ok = false;
    }
    close_build(&b, ok);
    REQUIRE(ok);
    return true;
}

TEST_CASE(handles_wide_error_codes)
{
    char *text = wide_errors_program();
    Build b;
    REQUIRE(open_build(&b, 1));
    bool ok = add_package(&b, 0, text, 'g', false) && finish_build(&b, "");

    u32 tested = 0;
    if (ok) {
        Translated p;
        ok = check_as_reference(&p, text) && agree_on_grid(&b, &p, 0, &tested);
        release(&p);
    }
    if (ok && tested != 2) {
        fprintf(stderr, "c_source test: %u wide error functions take two ints, expected 2\n", tested);
        ok = false;
    }
    close_build(&b, ok);
    free(text);
    REQUIRE(ok);
    return true;
}

TEST_CASE(works_with_c)
{
    Build b;
    REQUIRE(open_build(&b, 0));
    bool ok = add_package(&b, 0, INTEROP, 'i', false) && finish_build(&b, "");
    for (int64_t x = 0; ok && x < 20; x++) {
        ok = calls_c(&b, x);
        ok &= formats(&b, x);
        ok &= sorts(&b, x);
        ok &= calls_back(&b, x);
        ok &= exports(&b, x);
        ok &= shares_variables(&b, x);
    }

    if (ok) {
        char *args[] = { "a", "bb", "ccc", NULL };
        GET *tap = (GET *)symbol(&b, "i0_get_tap");
        bool same = ((GET *)symbol(&b, "i0_get_step"))(CONTEXT) == (uint8_t *)symbol(&b, "cs_step");
        same &= ((GET *)symbol(&b, "i0_get_twice"))(CONTEXT) == (uint8_t *)chibi_cs_twice;
        same &= ((GET *)symbol(&b, "i0_error_stream"))(CONTEXT) == (uint8_t *)stderr;
        same &= tap(CONTEXT) == tap(CONTEXT) && tap(CONTEXT) != (uint8_t *)symbol(&b, "i0_tap");
        if (!same) {
            fprintf(stderr, "c_source test: callbacks or `stderr` don't have the expected addresses\n");
        }
        ok = gives("main", 3, ((MAIN *)symbol(&b, "main"))(3, (uint8_t *)args), 603) && same;
    }
    close_build(&b, ok);
    REQUIRE(ok);
    return true;
}

typedef int64_t I4(void *, int64_t, int64_t, int64_t, int64_t);

static const char VECTOR_MASK[] =
    "import \"std/simd\"\n"
    "\n"
    "fn mask(a: u8, k: int) -> int {\n"
    "    v: [16]u8 = a\n"
    "    w := u8.[0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15]\n"
    "    return int(simd.top_bits(simd.gt(w +% v, 15))) + k\n"
    "}\n";

static const VectorRun VECTOR_MASK_RESULTS[] = {
    { "mask", { 9, 1 }, 65409, 0 },
    { "mask", { 250, 0 }, 63, 0 },
    { "mask", { 0, 5 }, 5, 0 },
};

static const char VECTOR_PICK[] =
    "import \"std/simd\"\n"
    "\n"
    "fn pick(a: u8, k: int) -> int {\n"
    "    v: [16]u8 = a\n"
    "    w := u8.[10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25]\n"
    "    r := simd.lookup(w, v)\n"
    "    return int(r[k])\n"
    "}\n";

static const VectorRun VECTOR_PICK_RESULTS[] = {
    { "pick", { 3, 0 }, 13, 0 },
    { "pick", { 15, 7 }, 25, 0 },
    { "pick", { 16, 2 }, 0, 0 },
    { "pick", { 200, 1 }, 0, 0 },
};

static int
call_i4(I4 *f, const int64_t *args, int64_t *result)
{
    trap_kind = 0;
    if (setjmp(trap_jump) == 0) {
        *result = f(CONTEXT, args[0], args[1], args[2], args[3]);
        return 0;
    }
    return trap_kind;
}

static bool
runs_agree(const Build *b, u32 k, const VectorRun *runs, size_t n, const char *flags)
{
    bool ok = true;
    for (size_t i = 0; ok && i < n; i++) {
        const VectorRun *r = &runs[i];
        char name[64];
        snprintf(name, sizeof name, "wv%u_%s", k, r->name);
        int64_t args[4] = { r->args[0], r->args[1], r->args[2], 0 };
        int64_t got = 0;
        int trap = call_i4((I4 *)symbol(b, name), args, &got);
        ok = trap == r->trap && (trap || got == r->want);
        if (!ok) {
            fprintf(
                stderr,
                "c_source test: with \"%s\", %s(%lld, %lld, %lld) gave %lld (trap %d), want %lld (trap %d)\n",
                flags,
                r->name,
                (long long)r->args[0],
                (long long)r->args[1],
                (long long)r->args[2],
                (long long)got,
                trap,
                (long long)r->want,
                r->trap
            );
        }
    }
    return ok;
}

static bool
grid_agrees(const Build *b, u32 k, const GridFunction *g, const char *flags)
{
    char name[64];
    snprintf(name, sizeof name, "wv%u_%s", k, g->name);
    I4 *f = (I4 *)symbol(b, name);
    u64 mask = g->bits == 64 ? ~0ull : (1ull << g->bits) - 1;
    int64_t step = g->lanes * g->bits / 128;
    for (int64_t a = 0; a < 16; a++) {
        for (int64_t x = a % step; x < 16; x += step) {
            for (int64_t op = 0; op < 20; op++) {
                int64_t args[4] = { a, x, op, (a * 3 + x + op) & (g->lanes - 1) };
                int64_t got = 0;
                int trap = call_i4(f, args, &got);
                u64 want = g->oracle(a, x, op, args[3]);
                if (trap || (((u64)got ^ want) & mask)) {
                    fprintf(
                        stderr,
                        "c_source test: with \"%s\", %s(%lld, %lld, %lld, %lld) gave %llu (trap %d), want %llu\n",
                        flags,
                        g->name,
                        (long long)a,
                        (long long)x,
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

TEST_CASE(runs_vectors)
{
#if defined(__x86_64__)
    static const char *const variants[] = { "", " -mssse3", " -DCHIBI_SIMD_GENERIC" };
#else
    static const char *const variants[] = { "", " -DCHIBI_SIMD_GENERIC" };
#endif
    bool ok = true;
    for (u32 v = 0; ok && v < sizeof variants / sizeof variants[0]; v++) {
        Build b;
        REQUIRE(open_build(&b, 3));
        ok = add_package(&b, 0, VECTOR_RUNS, 'v', true) && add_package(&b, 1, VECTOR_GRID, 'v', true) &&
             add_package(&b, 2, VECTOR_BODY, 'v', true) && add_package(&b, 3, VECTOR_MASK, 'v', true) &&
             add_package(&b, 4, VECTOR_MASK, 'v', true) && add_package(&b, 5, VECTOR_PICK, 'v', true) &&
             add_package(&b, 6, VECTOR_WIDE_RUNS, 'v', true) && add_package(&b, 7, VECTOR_WIDE_GRID, 'v', true) &&
             finish_build(&b, variants[v]);
        ok = ok && runs_agree(&b, 0, VECTOR_RESULTS, NVECTOR_RESULTS, variants[v]);
        ok = ok && runs_agree(&b, 2, VECTOR_BODY_RESULTS, NVECTOR_BODY_RESULTS, variants[v]);
        for (u32 k = 3; ok && k < 5; k++) {
            ok = runs_agree(&b, k, VECTOR_MASK_RESULTS, sizeof VECTOR_MASK_RESULTS / sizeof VECTOR_MASK_RESULTS[0], variants[v]);
        }
        ok = ok && runs_agree(&b, 5, VECTOR_PICK_RESULTS, sizeof VECTOR_PICK_RESULTS / sizeof VECTOR_PICK_RESULTS[0], variants[v]);
        ok = ok && runs_agree(&b, 6, VECTOR_WIDE_RESULTS, NVECTOR_WIDE_RESULTS, variants[v]);
        for (size_t f = 0; ok && f < NVECTOR_GRID_FUNCTIONS; f++) {
            ok = grid_agrees(&b, 1, &VECTOR_GRID_FUNCTIONS[f], variants[v]);
        }
        for (size_t f = 0; ok && f < NVECTOR_WIDE_GRID_FUNCTIONS; f++) {
            ok = grid_agrees(&b, 7, &VECTOR_WIDE_GRID_FUNCTIONS[f], variants[v]);
        }
        close_build(&b, ok);
    }
    REQUIRE(ok);
    return true;
}

static const char LINES_A[] =
    "fn plain(a: int, b: int) -> int {\n"
    "    x := a + 1\n"
    "    y := x * b\n"
    "\n"
    "    // Lines without code, more than\n"
    "    // the C keeps as empty lines.\n"
    "\n"
    "\n"
    "\n"
    "\n"
    "\n"
    "\n"
    "    return y + b\n"
    "}\n"
    "\n"
    "fn branches(a: int, b: int) -> int {\n"
    "    if a + b > 100 {\n"
    "        return 1\n"
    "    } else if a * b > 100 {\n"
    "        return 2\n"
    "    } else {\n"
    "        return a - b - 1000\n"
    "    }\n"
    "}\n"
    "\n"
    "fn loops(a: int, b: int) -> int {\n"
    "    i := 0\n"
    "    total := 0\n"
    "    while i * b < a {\n"
    "        total += i\n"
    "        i += 1\n"
    "    }\n"
    "    for k in 0..a {\n"
    "        total += k * b\n"
    "    }\n"
    "    return total / (b - 3)\n"
    "}\n"
    "\n"
    "fn arms(a: int, b: int) -> int {\n"
    "    switch a {\n"
    "        1 => return b * 2\n"
    "        2 => {\n"
    "            c := b + 1\n"
    "            return c * c\n"
    "        }\n"
    "        _ => {}\n"
    "    }\n"
    "    v := switch b {\n"
    "        5 => a * 1000\n"
    "        _ => a - b\n"
    "    }\n"
    "    return v - 10\n"
    "}\n"
    "\n"
    "fn spread(a: int, b: int) -> int {\n"
    "    return add(\n"
    "        a,\n"
    "        b * 2,\n"
    "    )\n"
    "}\n"
    "\n"
    "fn add(a: int, b: int) -> int {\n"
    "    return a + b\n"
    "}\n"
    "\n"
    "fn block(a: int, b: int) -> int {\n"
    "    v := blk: {\n"
    "        if a > 0 {\n"
    "            break blk a * b\n"
    "        }\n"
    "        break blk 0\n"
    "    }\n"
    "    return v + 1\n"
    "}\n"
    "\n"
    "fn twice(a: int, b: int) -> int => a * b\n"
    "\n"
    "fn scrutinee(a: int, b: int) -> int {\n"
    "    switch a + b {\n"
    "        0 => return 1\n"
    "        _ => return 2\n"
    "    }\n"
    "}\n"
    "\n"
    "fn effect(a: int, b: int) -> int {\n"
    "    consume(a * b)\n"
    "    return 0\n"
    "}\n"
    "\n"
    "fn consume(x: int) {}\n"
    "\n"
    "fn header(a: int, b: int) -> int {\n"
    "    total := 0\n"
    "    for k in 0..a + b {\n"
    "        total += k\n"
    "    }\n"
    "    return total\n"
    "}\n"
    "\n"
    "fn outer(a: int, b: int) -> int {\n"
    "    return inner(a) + b\n"
    "}\n"
    "\n"
    "fn inner(a: int) => a * 3\n"
    "\n"
    "fn lanes(a: int, b: int) -> int {\n"
    "    v: [2]i64 = a; return v[1] * b\n"
    "}\n"
    "\n"
    "fn flat(a: int, b: int) -> int {\n"
    "return later(a) * b\n"
    "}\n"
    "\n"
    "fn later(a: int) => a + 1\n"
    "\n"
    "fn flat2(a: int, b: int) -> int {\n"
    "return a * b\n"
    "}\n"
    "\n"
    "fn deferred(a: int, b: int) -> int {\n"
    "    t := a\n"
    "    defer t += b\n"
    "    if a > 0 {\n"
    "        return t * b\n"
    "    }\n"
    "    return t\n"
    "}\n"
    "\n"
    "fn after_defer(a: int, b: int) -> int {\n"
    "    t := a\n"
    "    defer t += b\n"
    "    t += a\n"
    "    return t\n"
    "}\n";

static const char LINES_B[] =
    "fn pick(a: int, b: int) -> int {\n"
    "    table: [3]int = .[10, 20, 30]\n"
    "    v: int = table[a]\n"
    "    return v * b\n"
    "}\n";

static const char *const LINE_TEXTS[] = { LINES_A, LINES_B };
static const char *const LINE_PATHS[] = {
    "lines/q\"s\\b?\?/\n\303\251.chibi",
    "b.chibi",
};

typedef struct
{
    const char *name;
    int64_t a;
    int64_t b;
    u32 file;
    int line;
    int kind;
} LineTrap;

static const LineTrap LINE_TRAPS[] = {
    { "plain", INT64_MAX, 1, 0, 2, TRAP_OVERFLOW },
    { "plain", 3, INT64_MAX, 0, 3, TRAP_OVERFLOW },
    { "plain", 0, INT64_MAX, 0, 13, TRAP_OVERFLOW },
    { "branches", INT64_MAX, 1, 0, 17, TRAP_OVERFLOW },
    { "branches", 2, INT64_MIN, 0, 19, TRAP_OVERFLOW },
    { "branches", INT64_MIN, 0, 0, 22, TRAP_OVERFLOW },
    { "loops", INT64_MAX, INT64_C(1) << 62, 0, 29, TRAP_OVERFLOW },
    { "loops", 3, INT64_MAX, 0, 34, TRAP_OVERFLOW },
    { "loops", 0, 3, 0, 36, TRAP_DIVIDE },
    { "arms", 1, INT64_MAX, 0, 41, TRAP_OVERFLOW },
    { "arms", 2, INT64_MAX, 0, 43, TRAP_OVERFLOW },
    { "arms", 2, INT64_C(1) << 32, 0, 44, TRAP_OVERFLOW },
    { "arms", INT64_MAX, 5, 0, 49, TRAP_OVERFLOW },
    { "arms", INT64_MIN, 1, 0, 50, TRAP_OVERFLOW },
    { "arms", INT64_MIN + 6, 1, 0, 52, TRAP_OVERFLOW },
    { "spread", 1, INT64_MAX, 0, 56, TRAP_OVERFLOW },
    { "spread", INT64_MAX, 1, 0, 63, TRAP_OVERFLOW },
    { "block", 2, INT64_MAX, 0, 69, TRAP_OVERFLOW },
    { "block", INT64_MAX, 1, 0, 73, TRAP_OVERFLOW },
    { "twice", INT64_MAX, 2, 0, 76, TRAP_OVERFLOW },
    { "scrutinee", INT64_MAX, 1, 0, 79, TRAP_OVERFLOW },
    { "effect", INT64_MAX, 2, 0, 86, TRAP_OVERFLOW },
    { "header", INT64_MAX, 1, 0, 94, TRAP_OVERFLOW },
    { "outer", INT64_MAX, 0, 0, 104, TRAP_OVERFLOW },
    { "outer", 1, INT64_MAX, 0, 101, TRAP_OVERFLOW },
    { "lanes", INT64_MAX, 2, 0, 107, TRAP_OVERFLOW },
    { "flat", 1, INT64_MAX, 0, 111, TRAP_OVERFLOW },
    { "flat", INT64_MAX, 1, 0, 114, TRAP_OVERFLOW },
    { "flat2", INT64_MAX, 2, 0, 117, TRAP_OVERFLOW },
    { "deferred", INT64_MAX, 1, 0, 122, TRAP_OVERFLOW },
    { "deferred", 2, INT64_MAX, 0, 124, TRAP_OVERFLOW },
    { "deferred", -1, INT64_MIN, 0, 122, TRAP_OVERFLOW },
    { "after_defer", INT64_MAX, 0, 0, 132, TRAP_OVERFLOW },
    { "after_defer", 1, INT64_MAX, 0, 131, TRAP_OVERFLOW },
    { "pick", 3, 1, 1, 3, TRAP_BOUNDS },
    { "pick", 1, INT64_MAX, 1, 4, TRAP_OVERFLOW },
};

TEST_CASE(maps_lines)
{
    Build b;
    REQUIRE(open_build(&b, 1));
    Translated p;
    bool ok = check_files(&p, LINE_TEXTS, LINE_PATHS, 2, NULL, false) &&
              c_source_package(b.outs[0], &p.c, "l0_", true) == NULL;
    release(&p);
    ok = finish_build(&b, "") && ok;

    for (size_t k = 0; ok && k < sizeof LINE_TRAPS / sizeof LINE_TRAPS[0]; k++) {
        const LineTrap *t = &LINE_TRAPS[k];
        char name[32];
        snprintf(name, sizeof name, "l0_%s", t->name);
        trap_file = "";
        trap_line = 0;
        int64_t result;
        int kind = call_i2((I2 *)symbol(&b, name), t->a, t->b, &result);
        ok = kind == t->kind && trap_line == t->line &&
             strcmp(trap_file, LINE_PATHS[t->file]) == 0;
        if (!ok) {
            fprintf(
                stderr,
                "c_source test: %s(%lld, %lld) gave trap %d at %s:%d, want %d at %s:%d\n",
                t->name,
                (long long)t->a,
                (long long)t->b,
                kind,
                trap_file,
                trap_line,
                t->kind,
                LINE_PATHS[t->file],
                t->line
            );
        }
    }
    close_build(&b, ok);
    REQUIRE(ok);
    return true;
}

TEST_CASE(refuses_other_targets)
{
    static const u32 windows[NTARGETS] = { NAME_WINDOWS, TARGET_ARCH_HOST };
    char *text = target_source(TARGETS, windows);
    REQUIRE(text);

    char dir[] = "/tmp/chibi-c-XXXXXX";
    REQUIRE(mkdtemp(dir));
    char source[64], log[64], command[256];
    snprintf(source, sizeof source, "%s/t.c", dir);
    snprintf(log, sizeof log, "%s/t.log", dir);
    snprintf(command, sizeof command, "%s" TARGET " -std=c11 -fsyntax-only '%s' 2> '%s'", test_cc(), source, log);

    FILE *out = fopen(source, "w");
    assert(out);
    c_source_prelude(out);
    fputs(text, out);
    fclose(out);
    free(text);
    bool refused = system(command) != 0;

    char said[4096] = "";
    FILE *in = fopen(log, "r");
    assert(in);
    size_t n = fread(said, 1, sizeof said - 1, in);
    said[n] = 0;
    fclose(in);
    unlink(source);
    unlink(log);
    rmdir(dir);

    bool ok = refused && strstr(said, "chibi wrote this C for target_os windows");
    if (!ok) {
        fprintf(stderr, "c_source test: C written for windows gave\n%s", said);
    }
    REQUIRE(ok);
    return true;
}

static const char LAYOUT_HEADER[] =
    "typedef struct { uint16_t z; } C;\n"
    "typedef struct D { uint64_t w; struct D *next; } D;\n"
    "typedef struct E { int8_t v; struct A *back; } E;\n"
    "typedef struct { uint32_t u; } F;\n"
    "typedef struct { uint8_t t; } G;\n"
    "typedef struct { uint64_t s; uint8_t r; } H;\n"
    "typedef struct { int16_t p; } Q;\n"
    "typedef struct { uint16_t o; uint64_t n; } R;\n"
    "typedef struct { uint8_t m; } S;\n"
    "typedef struct A { B b; C cs[3]; D *d; E *e; F (*f)(G *); struct { S *items; uint64_t count; } s; } A;\n";

TEST_CASE(layouts_catch_drift)
{
    static const struct
    {
        const char *b;
        bool refused;
    } cases[] = {
        { "typedef struct { uint8_t x; uint32_t y; } B;\n", false },
        { "typedef struct { uint8_t x; uint16_t y; } B;\n", true },
    };

    char dir[] = "/tmp/chibi-c-XXXXXX";
    REQUIRE(mkdtemp(dir));
    char header[64], source[64], log[64], command[320];
    snprintf(header, sizeof header, "%s/t.h", dir);
    snprintf(source, sizeof source, "%s/t.c", dir);
    snprintf(log, sizeof log, "%s/t.log", dir);
    snprintf(command, sizeof command, "%s" TARGET " -std=c11 -Wall -Wextra -Werror -fsyntax-only -include '%s' '%s' 2> '%s'", test_cc(), header, source, log);

    char *text = layouts_of(LAYOUT_WALK);
    bool ok = text != NULL;
    FILE *out = fopen(source, "w");
    assert(out);
    fputs(ok ? text : "", out);
    fclose(out);
    free(text);

    for (size_t k = 0; ok && k < sizeof cases / sizeof cases[0]; k++) {
        FILE *h = fopen(header, "w");
        assert(h);
        fputs("#include <stdint.h>\n\n", h);
        fputs(cases[k].b, h);
        fputs(LAYOUT_HEADER, h);
        fclose(h);
        bool refused = system(command) != 0;

        char said[4096] = "";
        FILE *in = fopen(log, "r");
        assert(in);
        size_t n = fread(said, 1, sizeof said - 1, in);
        said[n] = 0;
        fclose(in);

        ok = refused == cases[k].refused && (!refused || strstr(said, "B.y"));
        if (!ok) {
            fprintf(stderr, "c_source test: layouts against %s gave\n%s", cases[k].b, said);
        }
    }
    unlink(header);
    unlink(source);
    unlink(log);
    rmdir(dir);
    REQUIRE(ok);
    return true;
}

#endif

TEST_SUITE(c_source_tests)
{
    RUN_TEST_CASE(reports_unsupported);
    RUN_TEST_CASE(emits_doubling_structs);
    RUN_TEST_CASE(indents_long_chains);
    RUN_TEST_CASE(writes_inline_marks);
    RUN_TEST_CASE(writes_only_reached);
    RUN_TEST_CASE(lends_and_marks);
    RUN_TEST_CASE(writes_assumptions);
    RUN_TEST_CASE(writes_enum_constants);
    RUN_TEST_CASE(writes_zero_padding);
    RUN_TEST_CASE(marks_undefined_memory_with_checks);
    RUN_TEST_CASE(jumping_returns);
    RUN_TEST_CASE(jumps_from_arm_to_arm);
    RUN_TEST_CASE(drops_bounds_in_release_fast);
    RUN_TEST_CASE(drops_checks_in_release_fast);
    RUN_TEST_CASE(writes_128_bit_forms);
    RUN_TEST_CASE(writes_target_guards);
    RUN_TEST_CASE(writes_layouts);
#ifdef CHIBI_TEST_CC
    RUN_TEST_CASE(agrees_with_reference);
    RUN_TEST_CASE(passes_arrays);
    RUN_TEST_CASE(handles_wide_error_codes);
    RUN_TEST_CASE(works_with_c);
    RUN_TEST_CASE(runs_vectors);
    RUN_TEST_CASE(maps_lines);
    RUN_TEST_CASE(refuses_other_targets);
    RUN_TEST_CASE(layouts_catch_drift);
#endif
}
