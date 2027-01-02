#define _DEFAULT_SOURCE

#include "c/parser.h"
#include "c/random.h"
#include "../vendor/pico_unit/pico_unit.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct
{
    char *src;
    Tokens tokens;
    Nodes nodes;
    Parser parser;
    int ntokens;
    int count;
} Parse;

static Parse
parse(Arena *arena, const char *text)
{
    size_t len = strlen(text);
    Parse r = { .src = arena_alloc(arena, len + LEXER_SOURCE_PADDING) };
    memset(r.src, 0, len + LEXER_SOURCE_PADDING);
    memcpy(r.src, text, len);

    Lexer lx;
    lexer_init(&lx, arena, len);
    r.tokens = lexer_alloc_tokens(arena, len);
    r.ntokens = lexer_tokenize(&lx, r.src, r.tokens);
    assert(r.ntokens > 0);

    r.nodes = parser_alloc_nodes(arena, r.ntokens);
    r.count = parser_parse(&r.parser, r.tokens, r.ntokens, r.nodes);
    return r;
}

static bool
tokens_used_at_most_twice(const char *text, Parse r)
{
    int n = r.count >= 0 ? r.count : r.parser.count;
    u8 *uses = calloc((size_t)r.ntokens, 1);
    bool ok = true;
    for (int i = 0; i < n; i++) {
        ok = ok && ++uses[r.nodes.tokens[i]] <= 2;
    }
    free(uses);

    if (!ok) {
        fprintf(stderr, "parse \"%s\"\n  a token is used by more than 2 nodes\n", text);
    }
    return ok;
}

static bool
parses_to(const char *text, const char *want)
{
    Arena arena;
    arena_init(&arena);
    Parse r = parse(&arena, text);

    char *got = NULL;
    size_t got_len = 0;
    FILE *out = open_memstream(&got, &got_len);
    if (r.count >= 0) {
        parser_dump(out, &arena, r.src, r.tokens, r.nodes, r.count);
    } else {
        fprintf(out, "error at byte %u: %s\n", r.parser.error_pos, r.parser.error);
    }
    fclose(out);

    if (got_len > 0 && got[got_len - 1] == '\n') {
        got_len--;
    }

    size_t want_len = strlen(want);
    bool same = got_len == want_len && memcmp(got, want, want_len) == 0 &&
                tokens_used_at_most_twice(text, r);
    if (!same) {
        fprintf(stderr, "parse \"%s\"\n  got:  %.*s\n  want: %s\n", text, (int)got_len, got, want);
    }

    free(got);
    arena_free(&arena);
    return same;
}

static bool
explained_as(const char *text, const char *want)
{
    Arena arena;
    arena_init(&arena);
    Parse r = parse(&arena, text);

    char *got = NULL;
    size_t got_len = 0;
    FILE *out = open_memstream(&got, &got_len);
    if (r.count < 0) {
        parser_print_error(out, &r.parser, "a", r.src);
    }
    fclose(out);

    size_t want_len = strlen(want);
    bool same = got_len == want_len + 1 && memcmp(got, want, want_len) == 0;
    if (!same) {
        fprintf(stderr, "parse \"%s\"\n  got:  %.*s\n  want: %s\n", text, (int)got_len, got, want);
    }

    free(got);
    arena_free(&arena);
    return same;
}

static bool
fails_with(const char *text, const char *error, u32 pos)
{
    Arena arena;
    arena_init(&arena);
    Parse r = parse(&arena, text);

    bool same = r.count < 0 && strcmp(r.parser.error, error) == 0 &&
                r.parser.error_pos == pos && tokens_used_at_most_twice(text, r);
    if (!same) {
        fprintf(
            stderr,
            "parse \"%s\"\n  got:  %s at byte %u\n  want: %s at byte %u\n",
            text,
            r.count < 0 ? r.parser.error : "no error",
            r.parser.error_pos,
            error,
            pos
        );
    }

    arena_free(&arena);
    return same;
}

// clang-format off
static const struct
{
    const char *src;
    const char *want;
} TREES[] = {
    { "a", "a" },
    { "42", "42" },
    { "1.5", "1.5" },
    { "\"hi\"", "\"hi\"" },
    { "true", "true" },
    { "false", "false" },
    { "nil", "nil" },
    { "a + b", "(+ a b)" },
    { "a + b + c", "(+ (+ a b) c)" },
    { "a - b - c", "(- (- a b) c)" },
    { "a + b * c", "(+ a (* b c))" },
    { "a * b + c", "(+ (* a b) c)" },
    { "(a + b) * c", "(* (+ a b) c)" },
    { "a * (b + c)", "(* a (+ b c))" },
    { "((a))", "a" },
    { "-a", "(- a)" },
    { "- -a", "(- (- a))" },
    { "-a * b", "(* (- a) b)" },
    { "a - -b", "(- a (- b))" },
    { "!a and b", "(and (! a) b)" },
    { "~a & b", "(& (~ a) b)" },
    { "a % b / c", "(/ (% a b) c)" },
    { "a << b + c", "(<< a (+ b c))" },
    { "a & b == c", "(== (& a b) c)" },
    { "a | b ^ c", "(| a (^ b c))" },
    { "a >> b <= c", "(<= (>> a b) c)" },
    { "a & b << c", "(& a (<< b c))" },
    { "a << b & c", "(& (<< a b) c)" },
    { "a >> b * c", "(>> a (* b c))" },
    { "a * b << c", "(<< (* a b) c)" },
    { "a & b * c", "(& a (* b c))" },
    { "a + b & c", "(& (+ a b) c)" },
    { "1 << n - 1", "(<< 1 (- n 1))" },
    { "x + 7 & ~7", "(& (+ x 7) (~ 7))" },
    { "a | b + c", "(| a (+ b c))" },
    { "a ^ b & c", "(^ a (& b c))" },
    { "a | b ^ c & d", "(| a (^ b (& c d)))" },
    { "a & b | c ^ d", "(| (& a b) (^ c d))" },
    { "a | b & c << d", "(| a (& b (<< c d)))" },
    { "a == b and c != d", "(and (== a b) (!= c d))" },
    { "a or b and c", "(or a (and b c))" },
    { "k in .{.a, .b}", "(in k (in-list (. a) (. b)))" },
    { "b in '0'..='9'", "(in b (..= '0' '9'))" },
    { "x in lo..hi + 1", "(in x (.. lo (+ hi 1)))" },
    { "a in .{.x} and b in 1..=2", "(and (in a (in-list (. x))) (in b (..= 1 2)))" },
    { "!(k in .{})", "(! (in k (in-list)))" },
    { "a and b or c", "(or (and a b) c)" },
    { "a < b or c >= d and e", "(or (< a b) (and (>= c d) e))" },
    { "(a < b) == c", "(== (< a b) c)" },
    { "a < (b < c)", "(< a (< b c))" },
    { "a +\n  b", "(+ a b)" },
    { "f()", "(call f)" },
    { "f(a)", "(call f a)" },
    { "f(a, b)", "(call f a b)" },
    { "f(a, b,)", "(call f a b)" },
    { "f(\n  a,\n  b,\n)", "(call f a b)" },
    { "f(a + b, c * d)", "(call f (+ a b) (* c d))" },
    { "f(g(x))", "(call f (call g x))" },
    { "f(a)(b)", "(call (call f a) b)" },
    { "f()()", "(call (call f))" },
    { "(f)(x)", "(call f x)" },
    { "a[i]", "(index a i)" },
    { "a[i + 1]", "(index a (+ i 1))" },
    { "a[i][j]", "(index (index a i) j)" },
    { "a[f(i)]", "(index a (call f i))" },
    { "a.b", "(field a b)" },
    { "a.b.c", "(field (field a b) c)" },
    { "a.b(c)[d].e", "(field (index (call (field a b) c) d) e)" },
    { "(a + b).c", "(field (+ a b) c)" },
    { "\"s\".len", "(field \"s\" len)" },
    { "-a.b", "(- (field a b))" },
    { "-f(x)", "(- (call f x))" },
    { "!a[i]", "(! (index a i))" },
    { "a * f(b) + c", "(+ (* a (call f b)) c)" },
    { "&x", "(& x)" },
    { "&a.b", "(& (field a b))" },
    { "p.*", "(deref p)" },
    { "p.*.x", "(field (deref p) x)" },
    { "x.type", "(field x type)" },
    { "", "" },
    { "a\nb", "a\nb" },
    { "a; b", "a\nb" },
    { ";; a;; b;", "a\nb" },
    { "a\n- b", "(- a b)" },
    { "a\n* b", "(* a b)" },
    { "a\nand b", "(and a b)" },
    { "a or\nb", "(or a b)" },
    { "a\n.b", "(field a b)" },
    { "a\n!b", "a\n(! b)" },
    { "f\n(x)", "f\nx" },
    { "f(a\n(b))", "(call f (call a b))" },
    { "a[i\n[j]]", "(index a (index i j))" },
    { "x := 1", "(:= x 1)" },
    { "x: int", "(: x int)" },
    { "x: int = 1", "(: x int 1)" },
    { "x: int\n= 1", "(: x int 1)" },
    { "x: int\n(a)", "(: x int)\na" },
    { "x: Ring(f32)\n(a).b", "(: x (call Ring f32))\n(field a b)" },
    { "x: Ring\n(f32)", "(: x Ring)\nf32" },
    { "fn f(x: Ring\n(f32)) {}", "(fn f (: x (call Ring f32)) (block))" },
    { "x: a.Ring\n(b: { break b 1 })", "(: x (field a Ring))\n(label b (block (break b 1)))" },
    { "x: Few!Bad!Foe", "(: x (! Few (! Bad Foe)))" },
    { "x: Few!?Bad!Foe = y", "(: x (! Few (optional (! Bad Foe))) y)" },
    { "r := Few!Bad!Foe", "(:= r (! Few (! Bad Foe)))" },
    { "fn f() -> Few!Bad![]int {}", "(fn f (-> (! Few (! Bad (slice int)))) (block))" },
    { "x: int\ny := 2", "(: x int)\n(:= y 2)" },
    { "a = b", "(= a b)" },
    { "a.b[i] += 1", "(+= (index (field a b) i) 1)" },
    { "a <<= 2", "(<<= a 2)" },
    { "a >>= b & c", "(>>= a (& b c))" },
    { "p.* = q.*", "(= (deref p) (deref q))" },
    { "x = 1\n+ 2", "(= x (+ 1 2))" },
    { "{}", "(block)" },
    { "{ a; b }", "(block a b)" },
    { "{\n  a\n  { b }\n}", "(block a (block b))" },
    { "if a { b }", "(if a (block b))" },
    { "if (a) {}", "(if a (block))" },
    { "if a { b } else { c }", "(if a (block b) (block c))" },
    { "if a {\n} \nelse {\n}", "(if a (block) (block))" },
    { "if a {} else if b {} else {}", "(if a (block) b (block) (block))" },
    { "if a {} else if b {}", "(if a (block) b (block))" },
    { "if a and b or c {}", "(if (or (and a b) c) (block))" },
    { "while a < b { a += 1 }", "(while (< a b) (block (+= a 1)))" },
    { "while a { break; continue }", "(while a (block break continue))" },
    { "return", "return" },
    { "return a + b", "(return (+ a b))" },
    { "return\nx", "return\nx" },
    { "{ return }", "(block return)" },
    { "defer f()", "(defer (call f))" },
    { "defer { a; b }", "(defer (block a b))" },
    { "defer x = 1; y", "(defer (= x 1))\ny" },
    { "fn f() {}", "(fn f (block))" },
    { "fn add(a: int, b: int) -> int { return a + b }",
      "(fn add (: a int) (: b int) (-> int) (block (return (+ a b))))" },
    { "fn f(a, b) {}", "(fn f a b (block))" },
    { "fn f(\n  a,\n  b,\n) {}", "(fn f a b (block))" },
    { "fn f(a: int = 1, b := 2) {}", "(fn f (: a int 1) (:= b 2) (block))" },
    { "fn square(x: int) -> int => x * x", "(fn square (: x int) (-> int) (return (* x x)))" },
    { "fn max(a: $T, b: T) -> T where is_number(T) => a", "(fn max (: a ($ T)) (: b T) (-> T) (where (call is_number T)) (return a))" },
    { "fn make($T: type, n: int) -> int {}", "(fn make ($ (: T type)) (: n int) (-> int) (block))" },
    { "fn draw($DEBUG: bool = false, $MODE := Mode.slow, $X, n: int) {}",
      "(fn draw ($ (: DEBUG bool false)) ($ (:= MODE (field Mode slow))) ($ X) (: n int) (block))" },
    { "struct Ring($T: type, $N: int) { items: [N]T }", "(struct Ring (params ($ (: T type)) ($ (: N int))) (: items (array N T)))" },
    { "struct List($T: type = int, $N := 2 * K) {}",
      "(struct List (params ($ (: T type int)) ($ (:= N (* 2 K)))))" },
    { "x := struct { a: int }\ny := enum: u8 { a, b }", "(:= x (type (struct { (: a int))))\n(:= y (type (enum { (: u8) a b)))" },
    { "x: Ring(f32, 64) = .{}\ny := ?*Node(nil)", "(: x (call Ring f32 64) (literal))\n(:= y (call (optional (ptr (called Node))) nil))" },
    { "fn f()\n{\n}", "(fn f (block))" },
    { "fn f() { fn g() {} }", "(fn f (block (fn g (block))))" },
    { "f := fn(x) => x * 2", "(:= f (fn-literal x (return (* x 2))))" },
    { "g(fn(x: int) -> int { return x })", "(call g (fn-literal (: x int) (-> int) (block (return x))))" },
    { "g(fn() {\n  a\n  (b)\n})", "(call g (fn-literal (block a b)))" },
    { "g(fn() => a\n  (b))", "(call g (fn-literal (return (call a b))))" },
    { "const X := 10", "(const X 10)" },
    { "const X: int = 10", "(const X int 10)" },
    { "fn f() { const X := 10 }", "(fn f (block (local (const X 10))))" },
    { "fn f() { const X: int = 10; if a { const Y := X } }",
      "(fn f (block (local (const X int 10)) (if a (block (local (const Y X))))))" },
    { "if a { const X := 10 }", "(if a (block (local (const X 10))))" },
    { "f(.a = 1)", "(call f (arg a 1))" },
    { "f(x, .b = 2, .c = y + 1)", "(call f x (arg b 2) (arg c (+ y 1)))" },
    { "f(\n  .a = 1,\n  .b = 2,\n)", "(call f (arg a 1) (arg b 2))" },
    { "f(.a = fn(x) => x)", "(call f (arg a (fn-literal x (return x))))" },
    { "f(..xs)", "(call f (.. xs))" },
    { "f(1, ..a.b[1..])", "(call f 1 (.. (slice-from (field a b) 1)))" },
    { "f(.a = 1, ..x ?? y)", "(call f (arg a 1) (.. (?? x y)))" },
    { "f(..if c then a else b)", "(call f (.. (if c a b)))" },
    { "x := ..xs", "(:= x (.. xs))" },
    { "fn f() { return ..xs }", "(fn f (block (return (.. xs))))" },
    { "f(fn() => ..xs)", "(call f (fn-literal (return (.. xs))))" },
    { "P.{ ..xs }", "(literal P (.. xs))" },
    { "x: *int", "(: x (ptr int))" },
    { "x: []*Node", "(: x (slice (ptr Node)))" },
    { "x: [*]u8", "(: x (many u8))" },
    { "argv: [*][*]u8", "(: argv (many (many u8)))" },
    { "x: ?[*]*Node", "(: x (optional (many (ptr Node))))" },
    { "ps: @soa [4]Particle", "(: ps (@soa (array 4 Particle)))" },
    { "s: @soa []P", "(: s (@soa (slice P)))" },
    { "m: @soa [*]P", "(: m (@soa (many P)))" },
    { "p: @soa *P", "(: p (@soa (ptr P)))" },
    { "xs: [..]int", "(: xs (growable int))" },
    { "v: @soa [..]P", "(: v (@soa (growable P)))" },
    { "g: [..][]u8", "(: g (growable (slice u8)))" },
    { "x: [16]u8", "(: x (array 16 u8))" },
    { "m: [4, 4]f32", "(: m (array 4 (array 4 f32)))" },
    { "rows: [4][4]f32", "(: rows (array 4 (array 4 f32)))" },
    { "x: [N * 2]T", "(: x (array (* N 2) T))" },
    { "f: fn(int, x: *T) -> bool", "(: f (fn-type int (: x (ptr T)) (-> bool)))" },
    { "g: fn()", "(: g (fn-type))" },
    { "h: fn() -> fn(int) -> int", "(: h (fn-type (-> (fn-type int (-> int)))))" },
    { "c: extern fn(a: *u8, b: extern fn()) -> i32",
      "(: c (extern (fn-type (: a (ptr u8)) (: b (extern (fn-type))) (-> i32))))" },
    { "v: extern fn(fmt: [*]u8, ..) -> i32", "(: v (extern (fn-type (: fmt (many u8)) .. (-> i32))))" },
    { "w: ?extern fn(..)", "(: w (optional (extern (fn-type ..))))" },
    { "const Hook := extern fn(?*void, i32) -> void",
      "(const Hook (extern (fn-type (optional (ptr void)) i32 (-> void))))" },
    { "const V := fn(int, []u8, *T, ?bits.Word)",
      "(const V (fn-type int (slice u8) (ptr T) (optional (field bits Word))))" },
    { "const W := fn(a: int, b: *T) -> !int", "(const W (fn-type (: a int) (: b (ptr T)) (-> (! int))))" },
    { "x := T == fn(int) -> int and y", "(:= x (and (== T (fn-type int (-> int))) y))" },
    { "x := fn(int) -> int == T", "(:= x (== (fn-type int (-> int)) T))" },
    { "x := fn(a)", "(:= x (fn-type a))" },
    { "x := fn(int,) -> int", "(:= x (fn-type int (-> int)))" },
    { "$if T == fn(int) -> int { f() }", "($if (== T (fn-type int (-> int))) (then) (call f))" },
    { "$if T == extern fn(int) -> int { a() }", "($if (== T (extern (fn-type int (-> int)))) (then) (call a))" },
    { "if a == fn() {}", "(if (== a (fn-type)) (block))" },
    { "if x is fn() { a() }", "(if (is x (fn-type)) (block (call a)))" },
    { "while c and d == fn() -> int { a() }", "(while (and c (== d (fn-type (-> int)))) (block (call a)))" },
    { "while same(fn(x: int) -> int { return x }) {}",
      "(while (call same (fn-literal (: x int) (-> int) (block (return x)))) (block))" },
    { "if (fn() -> int { return 1 })() == 1 {}",
      "(if (== (call (fn-literal (-> int) (block (return 1)))) 1) (block))" },
    { "if a { f = fn(x) { b() } }", "(if a (block (= f (fn-literal x (block (call b))))))" },
    { "switch T { fn(int) => a(), fn(int) -> int, [2]fn() => b(), _ => c() }",
      "(switch T (case (fn-type int) (call a)) (case (fn-type int (-> int)) (array 2 (fn-type)) (call b)) (case _ (call c)))" },
    { "switch f(fn(x) => x) { 1 => fn(a) => a, _ => 2 }",
      "(switch (call f (fn-literal x (return x))) (case 1 (fn-literal a (return a))) (case _ 2))" },
    { "$switch T { fn(int) -> int => { a() }, fn(x) => b() }",
      "($switch T (then) (case) (fn-type int (-> int)) (then) (call a) (case) (fn-type x) (then) (call b))" },
    { "$for f in fn(int) -> int.[ a ] { b() }", "($for (array-literal (fn-type int (-> int)) a) f (call b))" },
    { "xs := (fn(int) -> int).[a, b]", "(:= xs (array-literal (fn-type int (-> int)) a b))" },
    { "f(fn(int), fn(x: int) -> int, fn(x) => x, fn(x) { return x })",
      "(call f (fn-type int) (fn-type (: x int) (-> int)) (fn-literal x (return x)) (fn-literal x (block (return x))))" },
    { "x := if c then fn(a) => a else fn(a) { return b }",
      "(:= x (if c (fn-literal a (return a)) (fn-literal a (block (return b)))))" },
    { "x := fn(a, b: fn(int), c: [f(fn(*T))]u8) => a",
      "(:= x (fn-literal a (: b (fn-type int)) (: c (array (call f (fn-type (ptr T))) u8)) (return a)))" },
    { "x := fn([(fn(y) => y)(3)]u8, z)", "(:= x (fn-type (array (call (fn-literal y (return y)) 3) u8) z))" },
    { "const C := fn(fn(int) -> int, []fn()) -> ?fn()",
      "(const C (fn-type (fn-type int (-> int)) (slice (fn-type)) (-> (optional (fn-type)))))" },
    { "fn f(p: *Node) -> []int {}", "(fn f (: p (ptr Node)) (-> (slice int)) (block))" },
    { "fn f(n: int, xs: ..[]u8) {}", "(fn f (: n int) (: xs (.. (slice u8))) (block))" },
    { "m[i, j] = 1.0", "(= (index (index m i) j) 1.0)" },
    { "m[i][j]", "(index (index m i) j)" },
    { "a[i, j, k, l]", "(index (index (index (index a i) j) k) l)" },
    { "p := Point.{ 1, 2 }", "(:= p (literal Point 1 2))" },
    { "p := Point.{ .x = 1, .y = 2 }", "(:= p (literal Point (arg x 1) (arg y 2)))" },
    { "p: Point = .{ 1, 2 }", "(: p Point (literal 1 2))" },
    { "f(.{})", "(call f (literal))" },
    { "x := geo.Point.{\n  1,\n  2,\n}", "(:= x (literal (field geo Point) 1 2))" },
    { "if p == Point.{} {}", "(if (== p (literal Point)) (block))" },
    { "c := Color.red", "(:= c (field Color red))" },
    { "set(.green)", "(call set (. green))" },
    { "f(.a)", "(call f (. a))" },
    { "if c == .blue {}", "(if (== c (. blue)) (block))" },
    { "struct Point { x: int, y: int = 0 }", "(struct Point (: x int) (: y int 0))" },
    { "struct P {\n  x: *P\n  y := 1\n}", "(struct P (: x (ptr P)) (:= y 1))" },
    { "struct E {}", "(struct E)" },
    { "struct Window\nstruct Sprite;", "(opaque Window)\n(opaque Sprite)" },
    { "struct P\n{\n  x: int\n}", "(struct P (: x int))" },
    { "struct I\n: u8 { x: u8 }", "(struct I (: u8) (: x u8))" },
    { "pub struct Window", "(pub (opaque Window))" },
    { "$if a { struct Window }", "($if a (then) (opaque Window))" },
    { "struct P {\n  a: int,\n  b: int,\n}", "(struct P (: a int) (: b int))" },
    { "enum Color: u8 {\n  red = 1\n  green\n  blue\n}", "(enum Color (: u8) (= red 1) green blue)" },
    { "struct Info: u8 { scale: u2, wide: bool = true, rest: u5 }", "(struct Info (: u8) (: scale u2) (: wide bool true) (: rest u5))" },
    { "enum E { a, b }", "(enum E a b)" },
    { "struct P { x: int; y: int; }", "(struct P (: x int) (: y int))" },
    { "struct P {\n  x: int;\n  y: int = 1;\n}", "(struct P (: x int) (: y int 1))" },
    { "enum E { a; b = 2; }", "(enum E a (= b 2))" },
    { "a := .[1, 2, 3]", "(:= a (array-literal 1 2 3))" },
    { "b := u8.[1, 2, 3]", "(:= b (array-literal u8 1 2 3))" },
    { "nodes := *Node.[x, y]", "(:= nodes (array-literal (ptr Node) x y))" },
    { "m := [2]f32.[.[1, 0], .[0, 1]]", "(:= m (array-literal (array 2 f32) (array-literal 1 0) (array-literal 0 1)))" },
    { "f(.[])", "(call f (array-literal))" },
    { "x := .[\n  1,\n  2,\n]", "(:= x (array-literal 1 2))" },
    { "s := []u8.{ data, len }", "(:= s (literal (slice u8) data len))" },
    { "struct Token { type: Kind, in: bool }", "(struct Token (: type Kind) (: in bool))" },
    { "enum Op { in, as }", "(enum Op in as)" },
    { "t.type = .in", "(= (field t type) (. in))" },
    { "f(.type = 1)", "(call f (arg type 1))" },
    { "for x in items {}", "(for items x (block))" },
    { "for x, i in items { f(x) }", "(for items x i (block (call f x)))" },
    { "for &x in items { f(x) }", "(for items (& x) (block (call f x)))" },
    { "for &x, i in items {}", "(for items (& x) i (block))" },
    { "for &_ in items {}", "(for items (& _) (block))" },
    { "for _, i in items {}", "(for items _ i (block))" },
    { "for i in 0..n {}", "(for (.. 0 n) i (block))" },
    { "for i in 1..=10 {}", "(for (..= 1 10) i (block))" },
    { "for i in a + 1..b * 2 {}", "(for (.. (+ a 1) (* b 2)) i (block))" },
    { "for x in xs { for y in ys { break } }", "(for xs x (block (for ys y (block break))))" },
    { "switch c { .red, .green => go(), _ => stop() }",
      "(switch c (case (. red) (. green) (call go)) (case _ (call stop)))" },
    { "switch n {\n  0..10 => { small() }\n  10 => ten()\n  _ => {}\n}",
      "(switch n (case (.. 0 10) (block (call small))) (case 10 (call ten)) (case _ (block)))" },
    { "switch x {}", "(switch x)" },
    { "switch x { 1 => return; 2 => break }", "(switch x (case 1 return) (case 2 break))" },
    { "switch a { 1 => switch b { 2 => c } }", "(switch a (case 1 (switch b (case 2 c))))" },
    { "switch x { 1 => y = 2, }", "(switch x (case 1 (= y 2)))" },
    { "_ = f()", "(= _ (call f))" },
    { "switch c {\n    .red => go()\n    .green => stop()\n}",
      "(switch c (case (. red) (call go)) (case (. green) (call stop)))" },
    { "switch n {\n  1 => go()\n  -1 => back()\n}", "(switch n (case 1 (call go)) (case (- 1) (call back)))" },
    { "switch x {\n  _ => {\n    a\n      .b()\n  }\n}", "(switch x (case _ (block (call (field a b)))))" },
    { "switch x {\n  1 => f(a,\n    b)\n}", "(switch x (case 1 (call f a b)))" },
    { "switch x { 1 => a }\nb\n  .c", "(switch x (case 1 a))\n(field b c)" },
    { "switch x { 1 => return, 2 => b }", "(switch x (case 1 return) (case 2 b))" },
    { "package geo\nstruct Point { x: int }", "(package geo)\n(struct Point (: x int))" },
    { "// header\npackage geo", "(package geo)" },
    { "import \"std/fmt\"", "(import \"std/fmt\")" },
    { "pub import \"a\"\npub const b := import \"a\"", "(pub (import \"a\"))\n(pub (const b (import \"a\")))" },
    { "const f := import \"std/fmt\"", "(const f (import \"std/fmt\"))" },
    { "const SDL := import \"SDL3/SDL.h\"", "(const SDL (import \"SDL3/SDL.h\"))" },
    { "const sdl := import(\"SDL3/SDL.h\", .prefix = \"SDL_\")", "(const sdl (import \"SDL3/SDL.h\"))" },
    { "const c := import(\"stdio.h\")", "(const c (import \"stdio.h\"))" },
    { "const c := import(\"stdio.h\", .name = rename)", "(const c (import \"stdio.h\"))" },
    { "const c := import(\"stdio.h\", .name = names.short)", "(const c (import \"stdio.h\"))" },
    { "const c := import(\"stdio.h\", .name = tools.names.short)", "(const c (import \"stdio.h\"))" },
    { "x := import \"std\".fmt.print", "(:= x (field (field (import \"std\") fmt) print))" },
    { "pub fn f() {}", "(pub (fn f (block)))" },
    { "pub struct P { x: int }", "(pub (struct P (: x int)))" },
    { "pub enum E { a }", "(pub (enum E a))" },
    { "pub const X := 1", "(pub (const X 1))" },
    { "pub x := 1", "(pub (:= x 1))" },
    { "pub x: int", "(pub (: x int))" },
    { "export fn f() {}", "(export (fn f (block)))" },
    { "pub export fn f() {}", "(pub (export (fn f (block))))" },
    { "@inline fn f() {}", "(@inline (fn f (block)))" },
    { "@noinline pub export fn f() {}", "(@noinline (pub (export (fn f (block)))))" },
    { "@inline\nfn f(x: int) -> int => x", "(@inline (fn f (: x int) (-> int) (return x)))" },
    { "@cold pub fn f() {}", "(@cold (pub (fn f (block))))" },
    { "@tail return f(x)", "(@tail return (call f x))" },
    { "if n == 0 { @tail return ops[i](m, n + 1) }",
      "(if (== n 0) (block (@tail return (call (index ops i) m (+ n 1)))))" },
    { "switch k { .add => @tail return m.add(1), _ => return 0 }",
      "(switch k (case (. add) (@tail return (call (field m add) 1))) (case _ (return 0)))" },
    { "inline := noinline", "(:= inline noinline)" },
    { "cold := inline", "(:= cold inline)" },
    { "extern fn f(x: int) -> int", "(extern (fn f (: x int) (-> int)))" },
    { "pub extern fn f()", "(pub (extern (fn f)))" },
    { "extern fn printf(fmt: *u8, ..) -> i32", "(extern (fn printf (: fmt (ptr u8)) .. (-> i32)))" },
    { "extern fn f(..)", "(extern (fn f ..))" },
    { "extern stderr: *u8", "(extern (: stderr (ptr u8)))" },
    { "pub extern table: [4]?*Node", "(pub (extern (: table (array 4 (optional (ptr Node))))))" },
    { "export \"go\" fn f() {}", "(symbol \"go\" (export (fn f (block))))" },
    { "@cold pub export \"go_*\" fn f() {}", "(@cold (pub (symbol \"go_*\" (export (fn f (block))))))" },
    { "export hits := 3", "(export (:= hits 3))" },
    { "export hits: i32", "(export (: hits i32))" },
    { "pub export \"optimus\" hits: [2]u32 = .[1, 2]", "(pub (symbol \"optimus\" (export (: hits (array 2 u32) (array-literal 1 2)))))" },
    { "extern \"SDL_Init\" fn init(flags: u32) -> bool", "(symbol \"SDL_Init\" (extern (fn init (: flags u32) (-> bool))))" },
    { "pub extern \"stdout\" out: *u8", "(pub (symbol \"stdout\" (extern (: out (ptr u8)))))" },
    { "extern \"SDL_*\" {\n    fn Init(flags: u32) -> bool\n    pub fn Quit(); hint: i32\n}",
      "(symbol \"SDL_*\" (extern-block (extern (fn Init (: flags u32) (-> bool))) (pub (extern (fn Quit))) (extern (: hint i32))))" },
    { "pub extern { fn abs(x: i32) -> i32 }", "(pub (extern-block (extern (fn abs (: x i32) (-> i32)))))" },
    { "extern {}", "(extern-block)" },
    { "context { depth: int, clip: Rect = .{} }", "(context (: depth int) (: clip Rect (literal)))" },
    { "context {\n    $if a { x: int }\n    struct { y: int }\n}", "(context ($if a (then) (: x int)) (struct (: y int)))" },
    { "context {}\ncontext.depth = 1", "(context)\n(= (field context depth) 1)" },
    { "context { ui.style = DARK, x = 1, depth: int }", "(context (= style DARK) (= x 1) (: depth int))" },
    { "context {\n    out = &x\n    $if a { mode = .fast, y: int }\n    $(\"f\", 1) = 2 + 3\n}",
      "(context (= out (& x)) ($if a (then) (= mode (. fast)) (: y int)) (= ($name \"f\" 1) (+ 2 3)))" },
    { "$switch a { 1 => context { x: int, y: int }, _ => b }", "($switch a (then) (case) 1 (then) (context (: x int) (: y int)) (case) _ (then) b)" },
    { "x := m($code { context {\n    x: int\n    y: int\n} })", "(:= x (call m ($code (context (: x int) (: y int)))))" },
    { "context = c", "(= context c)" },
    { "$if a { extern \"x_*\" { fn f() } }", "($if a (then) (symbol \"x_*\" (extern-block (extern (fn f)))))" },
    { "x: geo.Point", "(: x (field geo Point))" },
    { "p: *SDL.Window", "(: p (ptr (field SDL Window)))" },
    { "fn f(w: fmt.Writer) -> io.Error {}", "(fn f (: w (field fmt Writer)) (-> (field io Error)) (block))" },
    { "s := []geo.Point.{}", "(:= s (literal (slice (field geo Point))))" },
    { "x: a.type", "(: x (field a type))" },
    { "h = (h ^ b) *% 16777619", "(= h (*% (^ h b) 16777619))" },
    { "a +% b * c", "(+% a (* b c))" },
    { "a -% b -% c", "(-% (-% a b) c)" },
    { "a *% b +% c", "(+% (*% a b) c)" },
    { "-%x", "(-% x)" },
    { "a -% -%b", "(-% a (-% b))" },
    { "a\n+% b", "(+% a b)" },
    { "x +%= 1", "(+%= x 1)" },
    { "x -%= 1", "(-%= x 1)" },
    { "x *%= 2", "(*%= x 2)" },
    { "buf: [4096]u8 = undefined", "(: buf (array 4096 u8) undefined)" },
    { "buf: [4]u8 =\n  undefined", "(: buf (array 4 u8) undefined)" },
    { "struct F { s: [256]u8 = undefined }", "(struct F (: s (array 256 u8) undefined))" },
    { "a[1..4]", "(slice a 1 4)" },
    { "a[i..]", "(slice-from a i)" },
    { "a[..n]", "(slice-to a n)" },
    { "a[i + 1..n - 1]", "(slice a (+ i 1) (- n 1))" },
    { "a[1..][..2]", "(slice-to (slice-from a 1) 2)" },
    { "a[\n  1..\n  4\n]", "(slice a 1 4)" },
    { "a[1..3] = 0", "(= (slice a 1 3) 0)" },
    { "for x in a[1..] {}", "(for (slice-from a 1) x (block))" },
    { "a[1..=3]", "(slice-inclusive a 1 3)" },
    { "a[..=n]", "(slice-to-inclusive a n)" },
    { "a[i + 1..=n - 1]", "(slice-inclusive a (+ i 1) (- n 1))" },
    { "a[..=n][1..]", "(slice-from (slice-to-inclusive a n) 1)" },
    { "a[i:n]", "(slice-count a i n)" },
    { "a[i + 1:n * 2]", "(slice-count a (+ i 1) (* n 2))" },
    { "a[1:2][0:1]", "(slice-count (slice-count a 1 2) 0 1)" },
    { "p!!.next", "(field (unwrap p) next)" },
    { "f(a!!, b!![0])", "(call f (unwrap a) (index (unwrap b) 0))" },
    { "a!!!!", "(unwrap (unwrap a))" },
    { "x!! = 1", "(= (unwrap x) 1)" },
    { "(a\n!!)", "(unwrap a)" },
    { "a ?? b + 1 == c", "(== (?? a (+ b 1)) c)" },
    { "a ?? b ?? c", "(?? (?? a b) c)" },
    { "a ?? b or c", "(or (?? a b) c)" },
    { "a\n?? b", "(?? a b)" },
    { "x ?\?= load()", "(?\?= x (call load))" },
    { "x: ?int", "(: x (optional int))" },
    { "next: ?*Node = nil", "(: next (optional (ptr Node)) nil)" },
    { "fn f() -> ?[]u8 {}", "(fn f (-> (optional (slice u8))) (block))" },
    { "x: []?u8", "(: x (slice (optional u8)))" },
    { "x: *?T", "(: x (ptr (optional T)))" },
    { "x: ??int", "(: x (optional (optional int)))" },
    { "x := ??int", "(:= x (optional (optional int)))" },
    { "f(??[]int, ???T)", "(call f (optional (optional (slice int))) (optional (optional (optional T))))" },
    { "x = a ?? ??int", "(= x (?? a (optional (optional int))))" },
    { "f: fn(?int) -> ?a.B", "(: f (fn-type (optional int) (-> (optional (field a B)))))" },
    { "bits := bitcast(u32, f)", "(:= bits (bitcast u32 f))" },
    { "bitcast(*u8, &header)", "(bitcast (ptr u8) (& header))" },
    { "bitcast(*Header, raw).size", "(field (bitcast (ptr Header) raw) size)" },
    { "bitcast(?*T, p)", "(bitcast (optional (ptr T)) p)" },
    { "x := ?int", "(:= x (optional int))" },
    { "n := f(?*Node)", "(:= n (call f (optional (ptr Node))))" },
    { "?*Node(nil)!!", "(unwrap (call (optional (ptr (called Node))) nil))" },
    { "bitcast([4]u8, x)", "(bitcast (array 4 u8) x)" },
    { "bitcast(\n  u32,\n  a + b\n)", "(bitcast u32 (+ a b))" },
    { "n := u32(total)", "(:= n (call u32 total))" },
    { "n := f(*Node)", "(:= n (call f (ptr Node)))" },
    { "f([4]u32) + g([]u8)", "(+ (call f (array 4 u32)) (call g (slice u8)))" },
    { "n := sizeof(?*Node)", "(:= n (sizeof (optional (ptr Node))))" },
    { "sizeof([4]u32) + alignof([]u8)", "(+ (sizeof (array 4 u32)) (alignof (slice u8)))" },
    { "n * sizeof(*Node)", "(* n (sizeof (ptr Node)))" },
    { "sizeof(t!!) + sizeof(t ?\? int)", "(+ (sizeof (unwrap t)) (sizeof (?\? t int)))" },
    { "sizeof(f(x) catch int) + alignof(xs[i])", "(+ (sizeof (catch (call f x) int)) (alignof (index xs i)))" },
    { "sizeof(if a then b else c)", "(sizeof (if a b c))" },
    { "sizeof(switch n { 0 => u8, _ => t })", "(sizeof (switch n (case 0 u8) (case _ t)))" },
    { "sizeof(error!int) + sizeof(Gen(u8)!int)", "(+ (sizeof (! error int)) (sizeof (! (call Gen u8) int)))" },
    { "f([*]u8, [2, 3]int, [2][3]int)", "(call f (many u8) (array 2 (array 3 int)) (array 2 (array 3 int)))" },
    { "f(@soa [2]P.{}, @soa []P(x))", "(call f (literal (@soa (array 2 P))) (call (@soa (slice (called P))) x))" },
    { "q := (*u8)(p)", "(:= q (call (ptr u8) p))" },
    { "q := *u8(p)", "(:= q (call (ptr (called u8)) p))" },
    { "f([2]Gen(u8), []a.Gen(*Gen(int)))",
      "(call f (call (array 2 (called Gen)) u8) (call (slice (called (field a Gen))) (call (ptr (called Gen)) int)))" },
    { "f(*fn(Gen(int)) -> int, [sizeof(Gen(u8))]u8)",
      "(call f (ptr (fn-type (call Gen int) (-> int))) (array (sizeof (call Gen u8)) u8))" },
    { "q := []u8\n(p)", "(:= q (slice u8))\np" },
    { "f([]u8\n(p))", "(call f (call (slice (called u8)) p))" },
    { "*p = 5", "(= (ptr p) 5)" },
    { "if a == *p {}", "(if (== a (ptr p)) (block))" },
    { "if a == []T {}", "(if (== a (slice T)) (block))" },
    { "while a == [4]b.T {}", "(while (== a (array 4 (field b T))) (block))" },
    { "if a == [..]T { b }", "(if (== a (growable T)) (block b))" },
    { "* a", "(ptr a)" },
    { "a + * b", "(+ a (ptr b))" },
    { "a +% * b", "(+% a (ptr b))" },
    { "[4]int", "(array 4 int)" },
    { "union Bits {\n  f: f32\n  u: u32\n}", "(union Bits (: f f32) (: u u32))" },
    { "union Shape: u8 { circle: Circle, rect: Rect, none }",
      "(union Shape (: u8) (: circle Circle) (: rect Rect) none)" },
    { "union Event: EventKind {\n  key: KeyEvent\n  quit\n}", "(union Event (: EventKind) (: key KeyEvent) quit)" },
    { "pub union U { a: int }", "(pub (union U (: a int)))" },
    { "struct Value { kind: u8, union { i: i64, f: f64 } }", "(struct Value (: kind u8) (union (: i i64) (: f f64)))" },
    { "struct S { union: int }", "(struct S (: union int))" },
    { "struct S { struct { a: u8, b: u8 = 2 }, c: int }", "(struct S (struct (: a u8) (: b u8 2)) (: c int))" },
    { "struct S {\n  struct: u32 {\n    a: u31\n    b: bool\n  }\n  c: int\n}", "(struct S (struct (: u32) (: a u31) (: b bool)) (: c int))" },
    { "struct S { struct: a.b.C { x: u8 }, union: int, struct: a.b }",
      "(struct S (struct (: (field (field a b) C)) (: x u8)) (: union int) (: struct (field a b)))" },
    { "union U { struct { a: u8, union { b: u8, c: i8 } }, union { d: int } }",
      "(union U (struct (: a u8) (union (: b u8) (: c i8))) (union (: d int)))" },
    { "union U: Tag { struct { a: u8 }, union: int }", "(union U (: Tag) (struct (: a u8)) (: union int))" },
    { "x := $code struct { struct: u8 { a: u8 }, struct { b: u8 } }\ny := $code union { struct { c: u8 }, d: u8 }",
      "(:= x ($code (struct (: u8) (: a u8)) (struct (: b u8))))\n(:= y ($code (struct (: c u8)) (: d u8)))" },
    { "struct S { $if a { union { b: int } } else { struct { c: int } } }",
      "(struct S ($if a (then) (union (: b int)) (else) (struct (: c int))))" },
    { "switch v in e {\n  .key => press(v.code)\n  .quit => stop()\n}",
      "(switch e v (case (. key) (call press (field v code))) (case (. quit) (call stop)))" },
    { "switch &v in next() { .mouse => v.x += 1 }", "(switch (call next) (& v) (case (. mouse) (+= (field v x) 1)))" },
    { "switch v {}", "(switch v)" },
    { "if e is .key { press(e.key.code) }", "(if (is e (. key)) (block (call press (field (field e key) code))))" },
    { "ok := e is .quit and running", "(:= ok (and (is e (. quit)) running))" },
    { "outer: for x in xs { break outer }", "(label outer (for xs x (block (break outer))))" },
    { "outer: while a { continue outer }", "(label outer (while a (block (continue outer))))" },
    { "sw: switch s { .a => continue sw .b, _ => {} }",
      "(label sw (switch s (case (. a) (continue sw (. b))) (case _ (block))))" },
    { "blk: {\n  break blk\n}", "(label blk (block (break blk)))" },
    { "icon := found: {\n  if a { break found x }\n  break found y\n}",
      "(:= icon (label found (block (if a (block (break found x))) (break found y))))" },
    { "f(found: { break found 1 })", "(call f (label found (block (break found 1))))" },
    { "x := switch k { .a => 1, .b => 2 }", "(:= x (switch k (case (. a) 1) (case (. b) 2)))" },
    { "return switch k {\n  .a => 1\n  _ => 0\n}", "(return (switch k (case (. a) 1) (case _ 0)))" },
    { "x := if c then 1 else 2", "(:= x (if c 1 2))" },
    { "x = if a and b then f(1) else if c then 2 else 3", "(= x (if (and a b) (call f 1) (if c 2 3)))" },
    { "return if c then -x else x + 1", "(return (if c (- x) (+ x 1)))" },
    { "y := (if c then 1 else 2) * 3", "(:= y (* (if c 1 2) 3))" },
    { "x := if c\n  then 1\n  else 2", "(:= x (if c 1 2))" },
    { "switch k { 1 => y = if c then 1 else 2 }", "(switch k (case 1 (= y (if c 1 2))))" },
    { "f(if c then 1 else 2, s[if c then 0 else 1])", "(call f (if c 1 2) (index s (if c 0 1)))" },
    { "x := if a or b then c or d else e or f", "(:= x (if (or a b) (or c d) (or e f)))" },
    { "break\nx", "break\nx" },
    { "break found\nx", "(break found)\nx" },
    { "x: int\ny: {}", "(: x int)\n(label y (block))" },
    { "cfg := try parse(try read_file(path))", "(:= cfg (try (call parse (try (call read_file path)))))" },
    { "n := try open(path).size()", "(:= n (try (call (field (call open path) size))))" },
    { "n := (try open(path)).size()", "(:= n (call (field (try (call open path)) size)))" },
    { "x := try a() + try b()", "(:= x (+ (try (call a)) (try (call b))))" },
    { "x := !try f()", "(:= x (! (try (call f))))" },
    { "try a() catch b", "(catch (try (call a)) b)" },
    { "x := f() catch 0", "(:= x (catch (call f) 0))" },
    { "x := f() catch err => log(err)", "(:= x (catch (call f) err (call log err)))" },
    { "x := f() catch err => done: {\n  log(err)\n  break done 1\n}",
      "(:= x (catch (call f) err (label done (block (call log err) (break done 1)))))" },
    { "f() catch { return }", "(catch (call f) (block return))" },
    { "cfg := try parse(read_file(path) catch text)", "(:= cfg (try (call parse (catch (call read_file path) text))))" },
    { "a ?? b catch c", "(catch (?? a b) c)" },
    { "if f() catch false { go() }", "(if (catch (call f) false) (block (call go)))" },
    { "x := f()\n  catch 0", "(:= x (catch (call f) 0))" },
    { "defer catch destroy_texture(atlas)", "(defer-catch (call destroy_texture atlas))" },
    { "defer catch err => log(err)", "(defer-catch err (call log err))" },
    { "fn load() -> !Level {}", "(fn load (-> (! Level)) (block))" },
    { "fn load() -> LoadError!Level {}", "(fn load (-> (! LoadError Level)) (block))" },
    { "fn save() -> !void {}", "(fn save (-> (! void)) (block))" },
    { "fn save() -> LoadError!void {}", "(fn save (-> (! LoadError void)) (block))" },
    { "save: fn() -> !Level\ncount := 0", "(: save (fn-type (-> (! Level))))\n(:= count 0)" },
    { "x: error!int", "(: x (! error int))" },
    { "f: fn() -> io.Error!?*Node", "(: f (fn-type (-> (! (field io Error) (optional (ptr Node))))))" },
    { "return error.not_found", "(return (field error not_found))" },
    { "const LoadError := FileError | ParseError | error.{ out_of_slots }",
      "(const LoadError (| (| FileError ParseError) (error-set out_of_slots)))" },
    { "fn load() -> (FileError | ParseError)!Level {}", "(fn load (-> (! (| FileError ParseError) Level)) (block))" },
    { "fn save() -> error.{ full, closed }!void {}", "(fn save (-> (! (error-set full closed) void)) (block))" },
    { "x: (io.Error | error.{ eof, })", "(: x (| (field io Error) (error-set eof)))" },
    { "fn f() -> ((A | B) | error.{ c })!int {}", "(fn f (-> (! (| (| A B) (error-set c)) int)) (block))" },
    { "const E := error.{\n    a,\n    b,\n}", "(const E (error-set a b))" },
    { "x: (int, error.{ a })", "(: x (tuple int (error-set a)))" },
    { "x: (int, bool)", "(: x (tuple int bool))" },
    { "fn f() -> (int, (u8, bool)) {}", "(fn f (-> (tuple int (tuple u8 bool))) (block))" },
    { "p: *(int, []u8)", "(: p (ptr (tuple int (slice u8))))" },
    { "x: (int,)", "(: x (tuple int))" },
    { "return a, b", "(return (literal a b))" },
    { "return if c then 1 else 2, x: { break x 3 }, switch k { _ => 4 }",
      "(return (literal (if c 1 2) (label x (block (break x 3))) (switch k (case _ 4))))" },
    { "q, r := f()", "(:= q r (call f))" },
    { "a, b = b, a", "(= a b b a)" },
    { "a, _, c := 1, 2, 3", "(:= a _ c 1 2 3)" },
    { "_, b = f()", "(= _ b (call f))" },
    { "a.x, b = 1, 2", "(= (field a x) b 1 2)" },
    { "arr[i], arr[j] = arr[j], arr[i]", "(= (index arr i) (index arr j) (index arr j) (index arr i))" },
    { "p.*, q.* = 1, 2", "(= (deref p) (deref q) 1 2)" },
    { "(a), b = 1, 2", "(= a b 1 2)" },
    { "m[1, 2], k = 3, 4", "(= (index (index m 1) 2) k 3 4)" },
    { "a, x: { break x p }.y = 1, 2", "(= a (field (label x (block (break x p))) y) 1 2)" },
    { "switch k { 1 => a, 2 => b }", "(switch k (case 1 a) (case 2 b))" },
    { "switch k { 1 => f(), 2 => g() }", "(switch k (case 1 (call f)) (case 2 (call g)))" },
    { "switch k { 1 => { q, r := f() }, _ => {} }", "(switch k (case 1 (block (:= q r (call f)))) (case _ (block)))" },
    { "switch k { 1 => return a, 2 => return b }", "(switch k (case 1 (return a)) (case 2 (return b)))" },
    { "fn f() -> !(int, bool) {}", "(fn f (-> (! (tuple int bool))) (block))" },
    { "x: E!(u8, bool)", "(: x (! E (tuple u8 bool)))" },
    { "x: (int,\n    !\n    u8)", "(: x (tuple int (! u8)))" },
    { "fn divmod(a: int, b: int) -> (q: int, r: int) { return }",
      "(fn divmod (: a int) (: b int) (-> (results (: q int) (: r int))) (block return))" },
    { "fn f() -> (n: int) => 1", "(fn f (-> (results (: n int))) (return 1))" },
    { "fn f() -> !(n: int, s: string) { return }", "(fn f (-> (! (results (: n int) (: s string)))) (block return))" },
    { "fn f() -> LoadError!(n: int) => 1", "(fn f (-> (! LoadError (results (: n int)))) (return 1))" },
    { "fn f() -> error.{ a }!(n: ?int,\n    m: int) {}", "(fn f (-> (! (error-set a) (results (: n (optional int)) (: m int)))) (block))" },
    { "fn f() -> (A | B)!(n: int) {}", "(fn f (-> (! (| A B) (results (: n int)))) (block))" },
    { "fn f(g: fn(int) -> error!$T) {}", "(fn f (: g (fn-type int (-> (! error ($ T))))) (block))" },
    { "fn f(g: fn(int) -> !$T) {}", "(fn f (: g (fn-type int (-> (! ($ T))))) (block))" },
    { "fn f() -> (\n  q: int,\n  r: (u8, bool),\n) {}", "(fn f (-> (results (: q int) (: r (tuple u8 bool)))) (block))" },
    { "fn f() -> (\n  e: !\n  u8,\n) {}", "(fn f (-> (results (: e (! u8)))) (block))" },
    { "extern fn f() -> (n: i32)", "(extern (fn f (-> (results (: n i32)))))" },
    { "$if a { b } else if c {} else { d }", "($if a (then) b (else-if) c (then) (else) d)" },
    { "$switch k { 1, 2 => a, _ => { b } }", "($switch k (then) (case) 1 2 (then) a (case) _ (then) b)" },
    { "$for x, i in a { b }", "($for a x i b)" },
    { "fn f() { $for x, i in a { b } }", "(fn f (block ($for a x i (block b))))" },
    { "fn f() { $if a { x := 1 } }", "(fn f (block ($if a (then) (:= x 1))))" },
    { "struct S { a: int, $if b { c: u8 } else { d: u8, union { e: int } }, f: int }",
      "(struct S (: a int) ($if b (then) (: c u8) (else) (: d u8) (union (: e int))) (: f int))" },
    { "enum E { a, $switch k { 1 => b, _ => { c = 3 } } }", "(enum E a ($switch k (then) (case) 1 (then) b (case) _ (then) (= c 3)))" },
    { "enum E { $for r in R { $(r.name) = 1 } }", "(enum E ($for R r (= ($name (field r name)) 1)))" },
    { "struct S { $f: u8, $(\"a\", 1) := 2, $for x, i in X { $x: [i]u8 } }",
      "(struct S (: ($name f) u8) (:= ($name \"a\" 1) 2) ($for X x i (: ($name x) (array i u8))))" },
    { "union U: K { $k: int, $(a)\n$b }", "(union U (: K) (: ($name k) int) ($name a) ($name b))" },
    { "$for f in F { fn $(\"get_\", f)(p: P) -> f64 { return p.$f } }",
      "($for F f (fn ($name \"get_\" f) (: p P) (-> f64) (block (return (field p ($name f))))))" },
    { "const $(a, 1) := 2\nstruct $s { x: int }\nenum $e { a }\nunion $u { x: int }",
      "(const ($name a 1) 2)\n(struct ($name s) (: x int))\n(enum ($name e) a)\n(union ($name u) (: x int))" },
    { "$v := 1\n$(v, 2): int = 3\nexport fn $n() {}\nextern fn $(m)() -> int\npub fn $p() {}",
      "(:= ($name v) 1)\n(: ($name v 2) int 3)\n(export (fn ($name n) (block)))\n(extern (fn ($name m) (-> int)))\n(pub (fn ($name p) (block)))" },
    { "pub $v := 1\npub $(v, 2): int\nexport $n: int = 3\npub export \"go_*\" $(n, 2) := 4\nextern $m: int\npub extern \"c_*\" {\n    $(m, 2): int\n}",
      "(pub (:= ($name v) 1))\n(pub (: ($name v 2) int))\n(export (: ($name n) int 3))\n(pub (symbol \"go_*\" (export (:= ($name n 2) 4))))\n(extern (: ($name m) int))\n"
      "(pub (symbol \"c_*\" (extern-block (extern (: ($name m 2) int)))))" },
    { "x := p.$f.y + T.$(\"a\", 1)(2) + .$k",
      "(:= x (+ (+ (field (field p ($name f)) y) (call (field T ($name \"a\" 1)) 2)) (. ($name k))))" },
    { "x: e.$(\"a\", 1)\nfn f(p: *e.$k) -> ?e.$(k) {}\ny: [2]a.b.$c\nz: e.$(k)(T) = 3",
      "(: x (field e ($name \"a\" 1)))\n(fn f (: p (ptr (field e ($name k)))) (-> (optional (field e ($name k)))) (block))\n(: y (array 2 (field (field a b) ($name c))))\n(: z (call (field e ($name k)) T) 3)" },
    { "x := $code { a := $b\nfn $(c)() {} }",
      "(:= x ($code (:= a ($ b)) (fn ($name c) (block))))" },
    { "x := $code($a * b) + $code(1)",
      "(:= x (+ ($code (* ($ a) b)) ($code 1)))" },
    { "struct S { a: int, $f(1), $g\n$h.i() }",
      "(struct S (: a int) ($ (call f 1)) ($ g) ($ (call (field h i))))" },
    { "enum E { a, $f() }\nunion U: K { $g(), $k }\nunion V { $v }",
      "(enum E a ($ (call f)))\n(union U (: K) ($ (call g)) ($name k))\n(union V ($ v))" },
    { "x := $code struct { a: int, $(b): f32, $c() }",
      "(:= x ($code (: a int) (: ($name b) f32) ($ (call c))))" },
    { "x := $code enum { a, b = 2 }\ny := $code union { c, d: int }",
      "(:= x ($code a (= b 2)))\n(:= y ($code c (: d int)))" },
    { "x: $T = 1\ny: [4]$(f.type)\nz := bitcast($T, w) + sizeof($meta.elem(U))",
      "(: x ($ T) 1)\n(: y (array 4 ($ (field f type))))\n(:= z (+ (bitcast ($ T) w) (sizeof ($ (call (field meta elem) U)))))" },
};

static const struct
{
    const char *src;
    const char *error;
    u32 pos;
} ERRORS[] = {
    { "a +", "expected an expression", 3 },
    { "()", "expected an expression", 1 },
    { "(a", "expected `)`", 2 },
    { "a)", "expected `;` or a new line", 1 },
    { "a b", "expected `;` or a new line", 2 },
    { "a < b < c", "comparisons cannot be chained; add parentheses", 6 },
    { "a == b != c", "comparisons cannot be chained; add parentheses", 7 },
    { "a < b + c > d", "comparisons cannot be chained; add parentheses", 10 },
    { "x in y", "expected `..` or `..=`; `in` takes a range such as `lo..=hi` or a list such as `.{.a, .b}`", 6 },
    { "a in b..c == d", "comparisons cannot be chained; add parentheses", 10 },
    { "a == b in .{.c}", "comparisons cannot be chained; add parentheses", 7 },
    { "f(", "expected an expression", 2 },
    { "f(a", "expected `,` or `)`", 3 },
    { "f(a b)", "expected `,` or `)`", 4 },
    { "f(,)", "expected an expression", 2 },
    { "f(a,,)", "expected an expression", 4 },
    { "f(a))", "expected `;` or a new line", 4 },
    { "f(..)", "expected an expression", 4 },
    { "f(.. ..xs)", "expected an expression", 5 },
    { "f(1 + ..xs)", "expected an expression", 6 },
    { "..xs", "expected an expression", 0 },
    { "{ ..xs }", "expected an expression", 2 },
    { "f(..a b)", "expected `,` or `)`", 6 },
    { "a[", "expected an expression", 2 },
    { "a[]", "expected an expression", 2 },
    { "a[i", "expected `]`", 3 },
    { "a.", "expected a field name after `.`", 2 },
    { "a.(b)", "expected a field name after `.`", 2 },
    { "a.+", "expected a field name after `.`", 2 },
    { "a && b", "use `and` instead of `&&`", 2 },
    { "a || b", "use `or` instead of `||`", 2 },
    { "(a && b)", "use `and` instead of `&&`", 3 },
    { "a = b = c", "assignments cannot be chained", 6 },
    { "a := b := c", "expected `;` or a new line", 7 },
    { "x: 1", "expected a type", 3 },
    { "x :=", "expected an expression", 4 },
    { "a\n[i]", "expected a type", 5 },
    { "x := [4]int{1, 2}", "expected `.{` or `.[` after a type", 11 },
    { "x := []P.T{1}", "expected `.{` or `.[` after a type", 10 },
    { "x := ?int{1}", "expected `.{` or `.[` after a type", 9 },
    { "f([]int{1})", "expected `.{` or `.[` after a type", 7 },
    { "return [2]int{1}", "expected `.{` or `.[` after a type", 13 },
    { "if []int{1} == x {}", "expected `;` or a new line", 12 },
    { ".[1, 2", "expected `,` or `]`", 6 },
    { "u8.[1 2]", "expected `,` or `]`", 6 },
    { "{ a", "expected `}`", 3 },
    { "a }", "unmatched `}`", 2 },
    { "}", "unmatched `}`", 0 },
    { "if a b", "expected `{`", 5 },
    { "if a { b", "expected `}`", 8 },
    { "if a {} b", "expected `;` or a new line", 8 },
    { "if a {} else b", "expected `{`", 13 },
    { "if a {} else if {}", "expected an expression", 16 },
    { "while a", "expected `{`", 7 },
    { "return a b", "expected `;` or a new line", 9 },
    { "else {}", "expected an expression", 0 },
    { "fn f {}", "expected `(`", 5 },
    { "fn f(1) {}", "expected a parameter name", 5 },
    { "fn f($1) {}", "expected a parameter name", 5 },
    { "fn f($N: int = ) {}", "expected an expression", 15 },
    { "fn f($N: int = undefined) {}", "use `undefined` only as `name: Type = undefined`", 15 },
    { "fn f($N = 3) {}", "expected `,` or `)`", 8 },
    { "struct A($T: type = int $N) {}", "expected `,` or `)`", 24 },
    { "extern fn f($N: int, x: *u8) -> int", "an `extern fn` can't have a `$` parameter, since C compiled one copy of it", 12 },
    { "struct A(T: type) {}", "a type's parameter starts with `$`, as `$T: type`", 9 },
    { "struct A($T: type)\nx: int", "expected `{`", 19 },
    { "struct A x: int", "expected `{`", 9 },
    { "struct A: u8\nx: int", "expected `{`", 13 },
    { "union A\nx: int", "expected `{`", 8 },
    { "enum A\nx: int", "expected `{`", 7 },
    { "x := struct\ny := 1", "expected `{`", 12 },
    { "union A($T: type, n: int) {}", "a type's parameter starts with `$`, as `$T: type`", 18 },
    { "enum A($T: type 3) {}", "expected `,` or `)`", 16 },
    { "fn f(a b) {}", "expected `,` or `)`", 7 },
    { "fn f()", "expected `{` or `=>`", 6 },
    { "fn f() int {}", "expected `{` or `=>`", 7 },
    { "fn f() -> {}", "expected a type", 10 },
    { "fn f() => {}", "expected an expression", 10 },
    { "fn(", "expected a parameter name", 3 },
    { "const X = 1", "expected `:=` or `:`", 8 },
    { "const X: int", "expected `=`", 12 },
    { "const 1 := 2", "expected a name", 6 },
    { "f(.a = )", "expected an expression", 7 },
    { "f(.", "expected an expression", 2 },
    { "x: *", "expected a type", 4 },
    { "x: [*]", "expected a type", 6 },
    { "x: [..]", "expected a type", 7 },
    { "x: @soa int", "expected `[N]T`, `[]T`, `[*]T`, `[..]T` or `*T` after `@soa`", 8 },
    { "x: @cold [2]P", "expected `soa` after `@` in a type", 4 },
    { "x: 1", "expected a type", 3 },
    { "x: [4 int", "expected `]`", 6 },
    { "x: [1, 2 3]int", "expected `]`", 9 },
    { "m[1, 2..3, 4]", "expected `]`", 9 },
    { "f: fn(int", "expected `,` or `)`", 9 },
    { "f: fn int", "expected `(`", 6 },
    { "P.{ 1", "expected `,` or `}`", 5 },
    { ".{ 1 2 }", "expected `,` or `}`", 5 },
    { "struct {}", "expected a name", 7 },
    { "struct P: {}", "expected a type", 10 },
    { "struct P: u8 { union { a: u8 } }", "a packed struct can't hold a union", 15 },
    { "struct P: u8 { struct { a: u8 } }", "a packed struct takes these fields directly, without `struct`", 15 },
    { "struct P: u8 { struct: u8 { a: u8 } }", "a packed struct takes these fields directly, without `struct`", 15 },
    { "struct P { x }", "expected `:` or `:=`", 13 },
    { "struct P { 1 }", "expected a field name", 11 },
    { "struct P { x: int y: int }", "expected `,`, `;` or a new line", 18 },
    { "struct P { x: int", "expected `}`", 17 },
    { "struct P { x: int;; }", "expected a field name", 18 },
    { "enum E { 1 }", "expected a name", 9 },
    { "enum E { a b }", "expected `,`, `;` or a new line", 11 },
    { "enum E: { a }", "expected a type", 8 },
    { "for in a {}", "expected a name", 4 },
    { "for x a {}", "expected `in`", 6 },
    { "for x, in a {}", "expected a name", 7 },
    { "for & in a {}", "expected a name", 6 },
    { "for x, &i in a {}", "expected a name", 7 },
    { "$for &x in a { b }", "expected a name", 5 },
    { "for x in {}", "expected an expression", 9 },
    { "for x in a", "expected `{`", 10 },
    { "for i in 0..1..2 {}", "expected `{`", 13 },
    { "x := 0..n", "expected `;` or a new line", 6 },
    { "for i in 0..<n {}", "expected an expression", 12 },
    { "switch n { 0..<10 => a }", "expected an expression", 14 },
    { "switch x 1 => a", "expected `{`", 9 },
    { "switch x { 1 a }", "expected `,` or `=>`", 13 },
    { "x := switch k { _ => y = 1 }", "expected `,`, `;` or a new line", 23 },
    { "x := if c then 1", "expected `else`; an `if` expression needs both values", 16 },
    { "x := if c 1 else 2", "expected `then` after the condition", 10 },
    { "x := if c { 1 } else { 2 }", "expected `then` after the condition", 10 },
    { "x := 1 + if c then 1 else 2", "put parentheses around an `if` expression inside another expression", 9 },
    { "x := -if c then 1 else 2", "put parentheses around an `if` expression inside another expression", 6 },
    { "x := a or if c then true else false", "put parentheses around an `if` expression inside another expression", 10 },
    { "then := 1", "expected an expression", 0 },
    { "switch x { 1 => a b }", "expected `,`, `;` or a new line", 18 },
    { "switch x { 1 => a", "expected `}`", 17 },
    { "switch x { => a }", "expected an expression", 11 },
    { "switch n {\n  2 => p\n  .* => q\n}", "expected an expression", 22 },
    { "x := 1\npackage geo", "`package` must be the first line", 7 },
    { "fn f() { package geo }", "`package` must be the first line", 9 },
    { "package 1", "expected a package name", 8 },
    { "import fmt", "expected a path in quotes", 7 },
    { "x := import fmt", "expected a path in quotes", 12 },
    { "x := import(fmt)", "expected a path in quotes", 12 },
    { "x := import(\"a\", prefix = \"b\")", "expected an option such as `.prefix = \"SDL_\"`", 17 },
    { "x := import(\"a\" .b)", "expected `)`", 16 },
    { "x := import(\"a\", .name = 5)", "expected an option such as `.prefix = \"SDL_\"`", 17 },
    { "x := import(\"a\", .name = b())", "expected `)`", 26 },
    { "x := import(\"a\", .name = b.)", "expected `)`", 26 },
    { "x := import(\"a\", .name = b.c())", "expected `)`", 28 },
    { "x := import(\"a\", .prefix = \"b\", .name = d)", "an import takes one option, `.prefix` or `.name`", 30 },
    { "pub x = 1", "`pub` must come before a declaration", 0 },
    { "pub pub fn f() {}", "`pub` must come before a declaration", 0 },
    { "export struct P {}", "`export` must come before `fn` or a variable", 0 },
    { "export fn() {}", "`export` must come before `fn` or a variable", 0 },
    { "export \"go\" struct P {}", "`export` must come before `fn` or a variable", 0 },
    { "export \"go_*\" { fn f() {} }", "`export` must come before `fn` or a variable", 0 },
    { "export const X := 1", "`export` must come before `fn` or a variable", 0 },
    { "export x = 1", "`export` must come before `fn` or a variable", 0 },
    { "export $f()", "`export` must come before `fn` or a variable", 0 },
    { "pub $f()", "`pub` must come before a declaration", 0 },
    { "extern $f()", "`extern` must come before `fn`, `name: type` or a block", 0 },
    { "extern $x := 1", "`extern` must come before `fn`, `name: type` or a block", 10 },
    { "extern struct P {}", "`extern` must come before `fn`, `name: type` or a block", 0 },
    { "extern fn() {}", "`extern` must come before `fn`, `name: type` or a block", 0 },
    { "extern x := 1", "`extern` must come before `fn`, `name: type` or a block", 0 },
    { "extern \"C\" struct P {}", "`extern` must come before `fn`, `name: type` or a block", 0 },
    { "fn f() { context { x: int } }", "a `context` block belongs at the top level of a file", 9 },
    { "$if a { if b { context { x: int } } }", "a `context` block belongs at the top level of a file", 15 },
    { "pub context { x: int }", "`pub` must come before a declaration", 0 },
    { "context { ui.style: int }", "expected `:`, `:=` or `=`", 12 },
    { "context { ui.style.dark = 1 }", "expected `:`, `:=` or `=`", 12 },
    { "struct S { ui.style = 1 }", "expected `:` or `:=`", 13 },
    { "context { x }", "expected `:`, `:=` or `=`", 12 },
    { "context { x: int", "expected `}`", 16 },
    { "context { fn f() {} }", "expected `:`, `:=` or `=`", 13 },
    { "context { x = }", "expected an expression", 14 },
    { "context { x += 1 }", "expected `:`, `:=` or `=`", 12 },
    { "context { struct { x = 1 } }", "expected `:` or `:=`", 21 },
    { "struct S { x = 1 }", "expected `:` or `:=`", 13 },
    { "extern \"x_*\" { struct P {} }", "an `extern` block holds only `fn` and `name: type`", 15 },
    { "extern \"x_*\" { pub extern fn f() }", "an `extern` block holds only `fn` and `name: type`", 19 },
    { "extern \"x_*\" { $if a { fn f() } }", "put the `$` around the `extern` block", 15 },
    { "extern \"x_*\" { fn f() {} }", "an `extern fn` has no body", 22 },
    { "extern \"x_*\" { fn f() fn g() }", "expected `;` or a new line", 22 },
    { "extern \"x_*\" { fn f()", "expected `}`", 21 },
    { "fn f() { extern \"x_*\" { fn g() } }", "an `extern` block belongs at the top level of a file", 9 },
    { "fn f() { pub extern { fn g() } }", "an `extern` block belongs at the top level of a file", 13 },
    { "extern x: int = 1", "an `extern` global has no starting value", 14 },
    { "extern fn f() {}", "an `extern fn` has no body", 14 },
    { "extern fn f() => 1", "an `extern fn` has no body", 14 },
    { "@tail f(x)", "`@tail` must come before a `return`, as in `@tail return step(m)`", 6 },
    { "@tail fn f() {}", "`@tail` must come before a `return`, as in `@tail return step(m)`", 6 },
    { "@tail", "`@tail` must come before a `return`, as in `@tail return step(m)`", 5 },
    { "@tail return", "`@tail return` needs a call, as in `@tail return step(m)`", 12 },
    { "fn f() {\n  @tail return\n}", "`@tail return` needs a call, as in `@tail return step(m)`", 24 },
    { "@tail return f(x), 1", "expected `;` or a new line", 17 },
    { "@hot fn f() {}", "expected `@inline`, `@noinline`, `@cold` or `@tail`", 1 },
    { "@ fn f() {}", "expected `@inline`, `@noinline`, `@cold` or `@tail`", 2 },
    { "@", "expected `@inline`, `@noinline`, `@cold` or `@tail`", 1 },
    { "@inline extern fn f()", "`@inline`, `@noinline` and `@cold` must come before a function with a body", 0 },
    { "@inline struct P {}", "`@inline`, `@noinline` and `@cold` must come before a function with a body", 0 },
    { "@noinline x := 1", "`@inline`, `@noinline` and `@cold` must come before a function with a body", 0 },
    { "@inline f := fn() {}", "`@inline`, `@noinline` and `@cold` must come before a function with a body", 0 },
    { "@inline fn() {}", "`@inline`, `@noinline` and `@cold` must come before a function with a body", 0 },
    { "@inline @noinline fn f() {}", "`@inline`, `@noinline` and `@cold` must come before a function with a body", 0 },
    { "@inline pub pub fn f() {}", "`@inline`, `@noinline` and `@cold` must come before a function with a body", 0 },
    { "@cold extern fn f()", "`@inline`, `@noinline` and `@cold` must come before a function with a body", 0 },
    { "@noinline @cold fn f() {}", "`@inline`, `@noinline` and `@cold` must come before a function with a body", 0 },
    { "pub @inline fn f() {}", "`pub` must come before a declaration", 0 },
    { "@noinline fn f()", "expected `{` or `=>`", 16 },
    { "fn f(x: int, ..) {}", "only an `extern fn` can end with `..`", 13 },
    { "f := fn(..) {}", "only an `extern fn` can end with `..`", 8 },
    { "f: fn(int, ..) -> int", "only an `extern fn` can end with `..`", 11 },
    { "x := fn(*T) => 1", "expected a parameter name", 8 },
    { "x := fn(x: int = 3) -> int", "expected `{` or `=>`", 26 },
    { "x := fn(a := 3)", "expected `{` or `=>`", 15 },
    { "x := fn(xs: ..int) -> int", "expected `{` or `=>`", 25 },
    { "fn f(..int) {}", "only an `extern fn` can end with `..`", 5 },
    { "x := fn(int, ..int) -> int", "a function type takes a `..` list as a slice, as in `[]int`", 13 },
    { "f: fn(..int)", "a function type takes a `..` list as a slice, as in `[]int`", 6 },
    { "x := fn(int int)", "expected `,` or `)`", 12 },
    { "x := fn($T: type) -> T", "expected `{` or `=>`", 22 },
    { "f: extern fn(.., int)", "`..` must be the last parameter", 13 },
    { "extern fn f(.., x: int)", "`..` must be the last parameter", 12 },
    { "extern fn f(x: int, .., )", "`..` must be the last parameter", 20 },
    { "fn f(xs: ..int, y: int) {}", "`..` must be the last parameter", 14 },
    { "fn f(xs: ..int = .[1]) {}", "`..` must be the last parameter", 15 },
    { "fn f(xs: ..) {}", "expected a type", 11 },
    { "x: ..int", "expected a type", 3 },
    { "import \"a\".b", "expected `;` or a new line", 10 },
    { "*%x", "expected an expression", 0 },
    { "x := undefined", "use `undefined` only as `name: Type = undefined`", 5 },
    { "x = undefined", "use `undefined` only as `name: Type = undefined`", 4 },
    { "const N: int = undefined", "use `undefined` only as `name: Type = undefined`", 15 },
    { "fn f(x: int = undefined) {}", "use `undefined` only as `name: Type = undefined`", 14 },
    { "f(undefined)", "use `undefined` only as `name: Type = undefined`", 2 },
    { "x: int = undefined + 1", "expected `;` or a new line", 19 },
    { "a[..]", "expected an expression", 4 },
    { "a[1..<4]", "expected an expression", 5 },
    { "a[..<4]", "expected an expression", 4 },
    { "a[i..=]", "expected an expression", 6 },
    { "a[..=]", "expected an expression", 5 },
    { "!!x", "use `!!` only after a value on the same line", 0 },
    { "x := a\n!!", "use `!!` only after a value on the same line", 7 },
    { "a ??", "expected an expression", 4 },
    { "x ?= 1", "use `?\?=` instead of `?=`", 2 },
    { "MAX :: 5", "use `const name := value` instead of `::`", 4 },
    { "a?.b", "expected `;` or a new line", 1 },
    { "a ?: b", "expected `;` or a new line", 2 },
    { "x: ?", "expected a type", 4 },
    { "x: ?= 1", "expected a type", 3 },
    { "x := ?", "expected a type", 6 },
    { "x := try", "expected an expression", 8 },
    { "x := f() catch", "expected an expression", 14 },
    { "x := f() catch err =>", "expected an expression", 21 },
    { "defer catch", "expected an expression", 11 },
    { "x: int!", "expected a type after `!`, such as `void`", 6 },
    { "const E := error.{}", "expected an error name", 18 },
    { "const E := error.{ a b }", "expected `,` or `}`", 21 },
    { "fn f() -> (A | B {}", "expected `|` or `)`", 17 },
    { "x: (A | 1)", "expected a type", 8 },
    { "x: extern int", "expected `fn` after `extern`", 10 },
    { "fn save() -> ! {}", "expected a type after `!`, such as `void`", 13 },
    { "fn save() -> LoadError! {}", "expected a type after `!`, such as `void`", 22 },
    { "x: !(n: int)", "only a function declaration can name its results", 5 },
    { "x: LoadError!(n: int)", "only a function declaration can name its results", 14 },
    { "fn f(g: fn() -> !(n: int)) {}", "only a function declaration can name its results", 18 },
    { "fn f(g: fn() -> (n: int)) {}", "only a function declaration can name its results", 17 },
    { "fn f() -> ?!(n: int) {}", "only a function declaration can name its results", 13 },
    { "fn f() -> !(n: int, bool) {}", "name every result or none", 20 },
    { "save: fn() -> !\ncount := 0", "expected a type after `!`, such as `void`", 14 },
    { "try := 1", "expected an expression", 4 },
    { "bitcast u32", "expected `(`", 8 },
    { "bitcast(u32)", "expected `,`", 11 },
    { "bitcast(u32, f, g)", "expected `)`", 14 },
    { "bitcast(, f)", "expected a type", 8 },
    { "sizeof(u8, u16)", "expected `)`", 9 },
    { "sizeof u8", "expected `(`", 7 },
    { "alignof()", "expected a type", 8 },
    { "sizeof(1)", "expected a type", 7 },
    { "alignof(.red)", "expected a type", 8 },
    { "x := cast(u32) f", "expected `;` or a new line", 15 },
    { "x as u32", "expected `;` or a new line", 2 },
    { "union { a: int }", "expected a name", 6 },
    { "union U { a }", "expected `:`", 12 },
    { "union U: { a: int }", "expected a type", 9 },
    { "union U { a: int = 1 }", "expected `,`, `;` or a new line", 17 },
    { "struct S { union { a } }", "expected `:`", 21 },
    { "struct S { struct { a } }", "expected `:` or `:=`", 22 },
    { "struct S { struct {} b: int }", "expected `,`, `;` or a new line", 21 },
    { "struct S { struct: { a: u8 } }", "expected a type", 19 },
    { "struct S { struct: []u8 { a: u8 } }", "expected `,`, `;` or a new line", 24 },
    { "switch v in {}", "expected an expression", 12 },
    { "a is .x == b", "comparisons cannot be chained; add parentheses", 8 },
    { "break 5", "expected a label", 6 },
    { "x := a: 1", "expected `;` or a new line", 6 },
    { "a.b: {}", "expected `;` or a new line", 3 },
    { "outer: x := 1", "expected `;` or a new line", 9 },
    { "a[1..2, 3]", "expected `]`", 6 },
    { "x: (int", "expected `,` or `)`", 7 },
    { "x: (int bool)", "expected `,` or `)`", 8 },
    { "a, := 1", "expected an expression", 3 },
    { "a, 1 = 2", "expected a name, a field, an element or `p.*`", 3 },
    { "a, b", "expected `:=` or `=`", 4 },
    { "a, b += 1", "expected `:=` or `=`", 5 },
    { "a.x, b := 1, 2", "expected a name", 0 },
    { "a, b.x := 1, 2", "expected a name", 3 },
    { "a.x, b.y := 1, 2", "expected a name", 0 },
    { "(a), b := 1, 2", "expected a name", 0 },
    { "x + 1, y = 1, 2", "expected a name, a field, an element or `p.*`", 0 },
    { "a and b, c = 1, 2", "expected a name, a field, an element or `p.*`", 0 },
    { "return a,", "expected an expression", 9 },
    { "q, r := f(),", "expected an expression", 12 },
    { "fn f() -> (q: int, bool) {}", "name every result or none", 19 },
    { "fn f() -> (q: int r: int) {}", "expected `,` or `)`", 18 },
    { "g: fn() -> (q: int, r: int)", "only a function declaration can name its results", 12 },
    { "fn f() -> (if: int) {}", "expected a type", 11 },
    { "$if a b", "expected `{`", 6 },
    { "$switch a { 1 2 }", "expected `,` or `=>`", 14 },
    { "$for 1 in a {}", "expected a name", 5 },
    { "struct S { $if a { 1 } }", "expected a field name", 19 },
    { "enum E { $ }", "expected a name or `(` after `$`", 11 },
    { "enum E { $a.b }", "put an expression that makes a name in parentheses, as in `$(row.name)`", 11 },
    { "enum E { $(a b) }", "expected `,` or `)`", 13 },
    { "struct S { $f u8 }", "expected `:` or `:=`", 14 },
    { "enum E { $for x in a { $x }", "expected `}`", 27 },
    { "x := p.$", "expected a name or `(` after `$`", 8 },
    { "x := .$1", "expected a name or `(` after `$`", 7 },
    { "x: e.$", "expected a name or `(` after `$`", 6 },
    { "fn f(x: e.$1) {}", "expected a name or `(` after `$`", 11 },
    { "x: e.$(", "expected an expression", 7 },
    { "fn $ () {}", "expected an expression", 6 },
    { "const $a.b := 1", "put an expression that makes a name in parentheses, as in `$(row.name)`", 8 },
    { "struct $(a { }", "expected `,` or `)`", 11 },
    { "struct S { $a.b: int }", "put an expression that makes a name in parentheses, as in `$(row.name)`", 13 },
    { "union U: K { $a[0] }", "put an expression that makes a name in parentheses, as in `$(row.name)`", 15 },
    { "x := $code struct a", "expected `{`", 18 },
    { "x := $code enum { a b }", "expected `,`, `;` or a new line", 20 },
};

static const struct
{
    const char *src;
    const char *printed;
} HABITS[] = {
    { "n++", "a:1:3: use `+= 1` instead of `++`" },
    { "foe.hp--", "a:1:9: use `-= 1` instead of `--`" },
    { "y := \"a\" ++ \"b\"", "a:1:11: `format(\"{}{}\", a, b)` joins two texts" },
    { "y := n ** 2", "a:1:11: use `pow(x, y)` instead of `**`" },
    { "y := n === 3", "a:1:10: use `==` instead of `===`" },
    { "y := n !== 3", "a:1:10: use `!=` instead of `!==`" },
    { "if n = 3 { }", "a:1:6: use `==` to compare; `=` assigns" },
    { "y := if n = 3 then 1 else 2", "a:1:11: use `==` to compare; `=` assigns" },
    { "extern fn printf(format: cstring, ...) -> i32", "a:1:35: a C function with more arguments ends in `..`, as in `extern fn printf(format: cstring, ..) -> i32`" },
    { "n := 3\n*p = n", "a:2:4: use `.*` to dereference, as in `p.* = 3`" },
    { "n = 4\n*p = n", "a:2:4: use `.*` to dereference, as in `p.* = 3`" },
    { "y := foe->hp", "a:1:9: use `.` instead of `->`; it reaches through a pointer as well" },
    { "y := foes[i]->hp", "a:1:13: use `.` instead of `->`; it reaches through a pointer as well" },
    { "for i in 0...3 { }", "a:1:13: use `..` to leave out the end, or `..=` to include it" },
    { "y := find(3)!.hp", "a:1:13: use `!!` to take the value out of an optional, as in `find(3)!!`" },
    { "y: int? = nil", "a:1:7: an optional type starts with `?`, as in `?int`" },
    { "foe?.hp = 3", "a:1:4: test for `nil` first, as in `if foe { foe.hp -= 1 }`" },
    { "y := p ?: 3", "a:1:8: use `?\?` to replace `nil`, as in `find(3) ?\? 0`" },
    { "y := n == 3 ? 1 : 2", "a:1:13: a choice between two values is `if c then a else b`" },
    { "f(n == 3 ? 1 : 2)", "a:1:10: a choice between two values is `if c then a else b`" },
    { "/* a comment */ n := 3", "a:1:1: a comment starts with `//` and goes to the end of the line" },
    { "#include \"a.h\"", "a:1:1: there is no preprocessor: `const lib := import(\"lib.h\")` reads a C header, `const SIZE := 3` names a value, and `$if` chooses code" },
    { "y := `abc`", "a:1:6: a text stands in double quotes, and `format(\"{} hp\", hp)` puts values into it" },
    { "y := f\"abc\"", "a:1:7: a text stands in double quotes, and `format(\"{} hp\", hp)` puts values into it" },
    { "y := .5", "a:1:6: a fraction has digits on both sides of the point, as in `0.5`" },
    { "y := 5.", "a:1:8: a fraction has digits on both sides of the point, as in `0.5`" },
    { "let y = 3", "a:1:5: declare a variable as `name := value` or `name: Type = value`" },
    { "var y = 3", "a:1:5: declare a variable as `name := value` or `name: Type = value`" },
    { "auto y = 3", "a:1:6: declare a variable as `name := value` or `name: Type = value`" },
    { "static n := 3", "a:1:8: declare a variable as `name := value` or `name: Type = value`" },
    { "mut n := 3", "a:1:5: a variable can change without `mut`; `&foe` and `*Foe` are enough" },
    { "func f() { }", "a:1:6: a function starts with `fn`, as in `fn heal(foe: *Foe, hp: int) -> int`" },
    { "function f() { }", "a:1:10: a function starts with `fn`, as in `fn heal(foe: *Foe, hp: int) -> int`" },
    { "def f(): n = 3", "a:1:5: a function starts with `fn`, as in `fn heal(foe: *Foe, hp: int) -> int`" },
    { "proc f() { }", "a:1:6: a function starts with `fn`, as in `fn heal(foe: *Foe, hp: int) -> int`" },
    { "f := lambda x: x", "a:1:13: a function without a name starts with `fn`, as in `fn(x: int) => x * 2`" },
    { "impl Foe { }", "a:1:6: a function stands outside of the struct and takes it as a parameter; `fn heal(foe: *Foe)` is called as `foe.heal()`" },
    { "class Foe { }", "a:1:7: a type starts with `struct`, `enum` or `union`, as in `struct Foe { hp: int }`" },
    { "interface Foe { }", "a:1:11: a type starts with `struct`, `enum` or `union`, as in `struct Foe { hp: int }`" },
    { "record Foe { }", "a:1:8: a type starts with `struct`, `enum` or `union`, as in `struct Foe { hp: int }`" },
    { "type Foe struct { hp: int }", "a:1:6: a type starts with `struct`, `enum` or `union`, as in `struct Foe { hp: int }`" },
    { "typedef struct Foe Foe;", "a:1:9: a type starts with `struct`, `enum` or `union`, as in `struct Foe { hp: int }`" },
    { "unsigned int n = 3;", "a:1:10: the types without a sign are `u8`, `u16`, `u32` and `u64`" },
    { "use foes", "a:1:5: `import \"foes\"` brings a package, and `const lib := import(\"lib.h\")` a C header" },
    { "using foes", "a:1:7: `import \"foes\"` brings a package, and `const lib := import(\"lib.h\")` a C header" },
    { "from foes import heal", "a:1:6: `import \"foes\"` brings a package, and `const lib := import(\"lib.h\")` a C header" },
    { "switch n { case 3: n = 4 }", "a:1:17: an arm of a `switch` is `3 => …` or `.left => …`, and `_ => …` takes the rest" },
    { "match n { 3 => { } }", "a:1:7: use `switch`, as in `switch n { 3 => … }`" },
    { "if n == 3 { } elif n == 4 { }", "a:1:15: use `else if`" },
    { "if n == 3 { } elsif n == 4 { }", "a:1:15: use `else if`" },
    { "if n == 3 {\n} elseif n == 4 {\n}", "a:2:3: use `else if`" },
    { "do { n += 1 } while n < 3", "a:1:4: a loop that tests at its end is `while true { … if n == 3 { break } }`" },
    { "loop { }", "a:1:6: a loop without an end is `while true { … }`" },
    { "foreach x in xs { }", "a:1:9: use `for x in xs`" },
    { "throw late", "a:1:7: an error is a result, as in `return error.too_late`" },
    { "raise late", "a:1:7: an error is a result, as in `return error.too_late`" },
    { "print n", "a:1:7: a call has parentheses, as in `println(\"{} hp\", hp)`" },
    { "println \"a\"", "a:1:9: a call has parentheses, as in `println(\"{} hp\", hp)`" },
    { "assert n == 3", "a:1:8: a call has parentheses, as in `println(\"{} hp\", hp)`" },
    { "y := new Foe()", "a:1:10: a struct's value needs no `new`, as in `Foe.{ .hp = 3 }`" },
    { "y := not n", "a:1:10: use `!` instead of `not`" },
    { "public fn f() { }", "a:1:8: use `pub` instead of `public`" },
    { "y := n as f32", "a:1:8: a conversion starts with the type, as in `f32(x)`" },
    { "xs: int[3]", "a:1:8: the brackets of a type come first, as in `[3]int`, `[]int` or `[..]int`" },
    { "int[] xs = ys", "a:1:5: the brackets of a type come first, as in `[3]int`, `[]int` or `[..]int`" },
    { "xs: [int] = ys", "a:1:11: the brackets of a type come first, as in `[3]int`, `[]int` or `[..]int`" },
    { "y := n in [1, 2]", "a:1:17: `in` takes a range such as `1..=3` or a list such as `.{1, 3}`" },
    { "y := [1, 2, 3]", "a:1:15: a list of values is `.[1, 2, 3]` where its type is known, and `int.[1, 2, 3]` elsewhere" },
    { "y := vec![1, 2, 3]", "a:1:19: a list of values is `.[1, 2, 3]` where its type is known, and `int.[1, 2, 3]` elsewhere" },
    { "f([1, 2, 3])", "a:1:12: a list of values is `.[1, 2, 3]` where its type is known, and `int.[1, 2, 3]` elsewhere" },
    { "xs: list<int>", "a:1:9: a generic type takes its types in parentheses, as in `Table(int)`; a list is `[..]int`" },
    { "struct Foe<T> { x: T }", "a:1:11: a generic struct names its types in parentheses, as in `struct Table($T: type) { … }`" },
    { "fn f<T>(a: T) { }", "a:1:5: a generic function names a type with `$` where it first uses it, as in `fn largest(xs: []$T) -> T`" },
    { "fn f[T](a: T) { }", "a:1:5: a generic function names a type with `$` where it first uses it, as in `fn largest(xs: []$T) -> T`" },
    { "fn f() -> int, int { return 1, 2 }", "a:1:14: several results stand in parentheses, as in `-> (int, int)`" },
    { "fn f(a: int): int { return a }", "a:1:13: the type of the result comes after `->`, as in `fn heal(foe: *Foe, hp: int) -> int`" },
    { "fn f(a: int) int => a", "a:1:14: the type of the result comes after `->`, as in `fn heal(foe: *Foe, hp: int) -> int`" },
    { "fn f(&self) { }", "a:1:6: a parameter is `name: Type`, as in `foe: *Foe` or `hp: int`" },
    { "fn f(int a) { }", "a:1:10: a parameter is `name: Type`, as in `foe: *Foe` or `hp: int`" },
    { "fn f(Foe *foe) { }", "a:1:10: a parameter is `name: Type`, as in `foe: *Foe` or `hp: int`" },
    { "fn f(xs []int) { }", "a:1:9: a parameter is `name: Type`, as in `foe: *Foe` or `hp: int`" },
    { "heal(foe: *Foe) {\n}", "a:1:9: a function starts with `fn`, as in `fn heal(foe: *Foe, hp: int) -> int`" },
    { "see() -> int {\n  return 3\n}", "a:1:7: a function starts with `fn`, as in `fn heal(foe: *Foe, hp: int) -> int`" },
    { "see() => 3", "a:1:7: a function starts with `fn`, as in `fn heal(foe: *Foe, hp: int) -> int`" },
    { "int f(int a) { return a }", "a:1:5: a function starts with `fn`, as in `fn heal(foe: *Foe, hp: int) -> int`" },
    { "int n = 3", "a:1:5: the type comes after the name, as in `name: Type = value`" },
    { "int n;", "a:1:5: the type comes after the name, as in `name: Type = value`" },
    { "int xs[3] = ys", "a:1:5: the type comes after the name, as in `name: Type = value`" },
    { "struct Foe { int hp; }", "a:1:18: the type comes after the name, as in `name: Type = value`" },
    { "struct Foe { hp int }", "a:1:17: the type comes after the name, as in `name: Type = value`" },
    { "try { }", "a:1:5: an error is a value: `try read(path)` hands it on, and `read(path) catch 0` replaces it" },
    { "f := x => x * 2", "a:1:8: a function without a name starts with `fn`, as in `fn(x: int) => x * 2`" },
    { "f := (x) => x * 2", "a:1:10: a function without a name starts with `fn`, as in `fn(x: int) => x * 2`" },
    { "xs.sort((a, b) => a < b)", "a:1:11: a function without a name starts with `fn`, as in `fn(x: int) => x * 2`" },
    { "f := |x| x * 2", "a:1:6: a function without a name starts with `fn`, as in `fn(x: int) => x * 2`" },
    { "f := func(x: int) { }", "a:1:12: a function without a name starts with `fn`, as in `fn(x: int) => x * 2`" },
    { "return (1, 2)", "a:1:10: several values stand without parentheses, as in `return a, b` and `a, b := find()`" },
    { "(a, b) := f()", "a:1:3: several values stand without parentheses, as in `return a, b` and `a, b := find()`" },
    { "y := (float)n", "a:1:13: a conversion starts with the type, as in `f32(x)`" },
    { "y := n.(f32)", "a:1:8: a conversion starts with the type, as in `f32(x)`" },
    { "y := xs[:]", "a:1:9: a slice is `xs[1..3]`, `xs[..3]` or `xs[1..]`, and `xs[0..]` takes everything; `xs[1:3]` takes 3 elements from index 1 on" },
    { "y := xs[1:]", "a:1:11: a slice is `xs[1..3]`, `xs[..3]` or `xs[1..]`, and `xs[0..]` takes everything; `xs[1:3]` takes 3 elements from index 1 on" },
    { "y := xs[..]", "a:1:11: a slice is `xs[1..3]`, `xs[..3]` or `xs[1..]`, and `xs[0..]` takes everything; `xs[1:3]` takes 3 elements from index 1 on" },
    { "y := n in {1, 2}", "a:1:11: `in` takes a range such as `1..=3` or a list such as `.{1, 3}`" },
    { "foe: Foe = { 3 }", "a:1:12: a value in braces starts with a dot: `.{ .hp = 3 }` for a struct, `.[1, 2, 3]` for a list" },
    { "foe := Foe{ 3 }", "a:1:11: a struct's value is `Foe.{ .hp = 3 }`, or `.{ .hp = 3 }` where its type is known" },
    { "hurt(Foe{ 3 })", "a:1:9: a struct's value is `Foe.{ .hp = 3 }`, or `.{ .hp = 3 }` where its type is known" },
    { "foe := Foe.{ hp: 3 }", "a:1:16: a field or an argument is named with a dot, as in `.hp = 3`" },
    { "foe := Foe.{ hp = 3 }", "a:1:17: a field or an argument is named with a dot, as in `.hp = 3`" },
    { "f(hp: 3)", "a:1:5: a field or an argument is named with a dot, as in `.hp = 3`" },
    { "y := if n == 3 { 1 } else { 2 }", "a:1:16: a choice between two values is `if c then a else b`" },
    { "y := 1 if n == 3 else 2", "a:1:8: a choice between two values is `if c then a else b`" },
    { "for (i := 0; i < 3; i += 1) { }", "a:1:5: a loop is `for i in 0..n { … }`, or `while n < 3 { … }` for any other condition" },
    { "for i := 0; i < 3; i += 1 { }", "a:1:7: a loop is `for i in 0..n { … }`, or `while n < 3 { … }` for any other condition" },
    { "for n < 3 { }", "a:1:7: a loop is `for i in 0..n { … }`, or `while n < 3 { … }` for any other condition" },
    { "switch n {\n  3 => { }\n  else => { }\n}", "a:3:3: an arm of a `switch` is `3 => …` or `.left => …`, and `_ => …` takes the rest" },
    { "switch n { 3: n = 4 }", "a:1:13: an arm of a `switch` is `3 => …` or `.left => …`, and `_ => …` takes the rest" },
    { "if x := find(3) { }", "a:1:6: declare the variable first; inside of `if foe { … }` or `while foe { … }` it holds no `nil`" },
    { "if (x := find(3)) { }", "a:1:7: declare the variable first; inside of `if foe { … }` or `while foe { … }` it holds no `nil`" },
    { "if let x = find(3) { }", "a:1:8: declare the variable first; inside of `if foe { … }` or `while foe { … }` it holds no `nil`" },
    { "switch act { .walk => |n| go(n) }", "a:1:23: the live member's value gets its name in front, as in `switch n in act { .walk => … }`" },
    { "switch act { .walk |n| => go(n) }", "a:1:24: the live member's value gets its name in front, as in `switch n in act { .walk => … }`" },
    { "switch act { .walk in n => go(n) }", "a:1:25: the live member's value gets its name in front, as in `switch n in act { .walk => … }`" },
    { "switch act { .walk as n => go(n) }", "a:1:20: the live member's value gets its name in front, as in `switch n in act { .walk => … }`" },
    { "switch act { .walk n => go(n) }", "a:1:20: the live member's value gets its name in front, as in `switch n in act { .walk => … }`" },
    { "switch act { .walk{n} => go(n) }", "a:1:19: the live member's value gets its name in front, as in `switch n in act { .walk => … }`" },
    { "switch act { .walk(let n) => go(n) }", "a:1:24: the live member's value gets its name in front, as in `switch n in act { .walk => … }`" },
    { "switch act { .walk(n: f32) => go(n) }", "a:1:21: the live member's value gets its name in front, as in `switch n in act { .walk => … }`" },
    { "switch act { n := .walk => go(n) }", "a:1:16: the live member's value gets its name in front, as in `switch n in act { .walk => … }`" },
    { "switch act as n { }", "a:1:12: the live member's value gets its name in front, as in `switch n in act { .walk => … }`" },
    { "switch act |n| { }", "a:1:16: the live member's value gets its name in front, as in `switch n in act { .walk => … }`" },
    { "switch n := act { }", "a:1:10: the live member's value gets its name in front, as in `switch n in act { .walk => … }`" },
    { "switch foe.act in n { }", "a:1:21: the live member's value gets its name in front, as in `switch n in act { .walk => … }`" },
    { "switch act { .walk => |*n| go(n) }", "a:1:23: `switch &n in act { … }` gives a pointer to the live member's value" },
    { "switch act { .walk |*n| => go(n) }", "a:1:25: `switch &n in act { … }` gives a pointer to the live member's value" },
    { "if act is .walk n { }", "a:1:17: a test gives no name; inside of `if act is .walk { … }` the value is `act.walk`" },
    { "if act is .walk as n { }", "a:1:17: a test gives no name; inside of `if act is .walk { … }` the value is `act.walk`" },
    { "if act is .walk in n { }", "a:1:17: a test gives no name; inside of `if act is .walk { … }` the value is `act.walk`" },
    { "if (act is Act.walk n) { }", "a:1:21: a test gives no name; inside of `if act is .walk { … }` the value is `act.walk`" },
    { "if let .walk(n) = act { }", "a:1:17: a test gives no name; inside of `if act is .walk { … }` the value is `act.walk`" },
    { "if let Act::walk(n) = act { }", "a:1:8: a test gives no name; inside of `if act is .walk { … }` the value is `act.walk`" },
    { "if case .walk(let n) = act { }", "a:1:19: a test gives no name; inside of `if act is .walk { … }` the value is `act.walk`" },
    { "if act instanceof Walk { }", "a:1:8: `act is .walk` asks which member of a union is live" },
    { "act = .walk{ 5 }", "a:1:12: a union's value names its member, as in `.{ .walk = 5 }`" },
    { "go(.walk{ 5 })", "a:1:9: a union's value names its member, as in `.{ .walk = 5 }`" },
    { "act = Act::rest", "a:1:10: use `.` instead of `::`, as in `Side.left`" },
    { "switch n { 3 if m > 3 => go() }", "a:1:14: an arm takes no condition; write an `if` inside of it" },
    { "switch n { 3 when m > 3 => go() }", "a:1:14: an arm takes no condition; write an `if` inside of it" },
    { "switch n { > 3 => go() }", "a:1:12: an arm takes values and ranges, as in `3 => …` and `4..=9 => …`" },
    { "switch n { 1 to 3 => go() }", "a:1:14: an arm takes values and ranges, as in `3 => …` and `4..=9 => …`" },
    { "switch n { in 1..3 => go() }", "a:1:12: an arm takes values and ranges, as in `3 => …` and `4..=9 => …`" },
    { "switch act {\n  .rest =>\n  .walk => go()\n}", "a:3:9: an arm that does nothing is `.rest => {}`, and `.rest, .walk => …` takes both" },
    { "switch n { 3 -> go() }", "a:1:14: an arm of a `switch` is `3 => …` or `.left => …`, and `_ => …` takes the rest" },
    { "switch n { 3 { go() } }", "a:1:14: an arm of a `switch` is `3 => …` or `.left => …`, and `_ => …` takes the rest" },
    { "switch n { 3 => go(), 4 m }", "a:1:25: an arm of a `switch` is `3 => …` or `.left => …`, and `_ => …` takes the rest" },
    { "switch n { case _ => go() }", "a:1:17: an arm of a `switch` is `3 => …` or `.left => …`, and `_ => …` takes the rest" },
    { "switch act { is .walk => go() }", "a:1:14: an arm of a `switch` is `3 => …` or `.left => …`, and `_ => …` takes the rest" },
    { "match (n) { }", "a:1:11: use `switch`, as in `switch n { 3 => … }`" },
    { "when n { }", "a:1:6: use `switch`, as in `switch n { 3 => … }`" },
    { "if foe |f| { }", "a:1:12: declare the variable first; inside of `if foe { … }` or `while foe { … }` it holds no `nil`" },
    { "while foe |f| { }", "a:1:15: declare the variable first; inside of `if foe { … }` or `while foe { … }` it holds no `nil`" },
    { "while let n = next() { }", "a:1:11: declare the variable first; inside of `if foe { … }` or `while foe { … }` it holds no `nil`" },
    { "if (int n = find(3)) { }", "a:1:9: declare the variable first; inside of `if foe { … }` or `while foe { … }` it holds no `nil`" },
    { "read(path) catch |e| { }", "a:1:18: `catch e => { … }` names the error" },
    { "read(path) catch e { }", "a:1:20: `catch e => { … }` names the error" },
    { "n := read(path) catch (e) { return }", "a:1:27: `catch e => { … }` names the error" },
    { "n := read(path) catch (e) => 0", "a:1:27: `catch e => { … }` names the error" },
    { "n := read(path) catch return", "a:1:23: a handler that leaves stands in braces, as in `read(path) catch { return }`" },
    { "n := read(path) catch e => return 3", "a:1:28: a handler that leaves stands in braces, as in `read(path) catch { return }`" },
    { "n := read(path)?", "a:1:16: `try read(path)` hands an error on" },
    { "n := read(path) or_return", "a:1:17: `try read(path)` hands an error on" },
    { "n := find(3) ?\? return", "a:1:17: leave first, as in `if foe == nil { return }`; from there on `foe` holds no `nil`" },
    { "n := find(3) orelse return", "a:1:14: leave first, as in `if foe == nil { return }`; from there on `foe` holds no `nil`" },
    { "n := find(3) or break", "a:1:17: leave first, as in `if foe == nil { return }`; from there on `foe` holds no `nil`" },
    { "n := find(3) orelse 0", "a:1:14: `find(3) ?\? 0` replaces `nil`, and `read(path) catch 0` replaces an error" },
    { "go(find(3) or_else 0)", "a:1:12: `find(3) ?\? 0` replaces `nil`, and `read(path) catch 0` replaces an error" },
    { "n := find(3).?", "a:1:14: use `!!` to take the value out of an optional, as in `find(3)!!`" },
    { "if foe is not nil { }", "a:1:15: use `!=` to compare, as in `foe != nil`" },
    { "if not foe { }", "a:1:8: use `!` instead of `not`" },
    { "if x not in xs { }", "a:1:6: `!(…)` turns a whole test around, as in `!(n in 1..=3)`" },
    { "go(n as f32)", "a:1:6: a conversion starts with the type, as in `f32(x)`" },
    { "y := xs[n as int]", "a:1:11: a conversion starts with the type, as in `f32(x)`" },
    { "foreach (x in xs) { }", "a:1:17: use `for x in xs`" },
    { "if n == 3 { } elif (n == 4) { }", "a:1:15: use `else if`" },
    { "for xs |x| { }", "a:1:8: use `for x in xs`" },
    { "if n == 3 => go()", "a:1:11: what belongs to an `if`, `for` or `while` stands in braces, as in `if n == 3 { … }`" },
    { "if n == 3 then go()", "a:1:11: what belongs to an `if`, `for` or `while` stands in braces, as in `if n == 3 { … }`" },
    { "xs := [3]int{ 1, 2, 3 }", "a:1:13: a list of values is `.[1, 2, 3]` where its type is known, and `int.[1, 2, 3]` elsewhere" },
    { "xs := [3]int{}", "a:1:13: an array starts with zeros, as in `hits: [3]int`" },
    { "xs.0 = 3", "a:1:4: an element is `xs[0]`" },
    { "if n == 3: { }", "a:1:10: what belongs to an `if`, `for` or `while` stands in braces, as in `if n == 3 { … }`" },
    { "if (n == 3) n = 4", "a:1:13: what belongs to an `if`, `for` or `while` stands in braces, as in `if n == 3 { … }`" },
    { "struct Foe { pub hp: int }", "a:1:18: a struct's fields are always visible, so a field takes no `pub`" },
    { "struct Foe { hp: int fn heal() { } }", "a:1:22: a function stands outside of the struct and takes it as a parameter; `fn heal(foe: *Foe)` is called as `foe.heal()`" },
    { "struct Foe {\n  fn heal() { }\n}", "a:2:6: a function stands outside of the struct and takes it as a parameter; `fn heal(foe: *Foe)` is called as `foe.heal()`" },
    { "fn Foe.heal() { }", "a:1:7: a function stands outside of the struct and takes it as a parameter; `fn heal(foe: *Foe)` is called as `foe.heal()`" },
    { "if n == 3 go()", "a:1:11: expected `{`" },
    { "if act is .walk go()", "a:1:17: expected `{`" },
    { "if foe hp = 3 }", "a:1:8: expected `{`" },
    { "enum Side: u16 left = 3 }", "a:1:16: expected `{`" },
    { "switch act .walk => { }", "a:1:18: expected `{`" },
    { "foes.first { }", "a:1:12: expected `;` or a new line" },
    { "y := foe.act{ 3 }", "a:1:13: expected `;` or a new line" },
    { "y := .Foe{ 3 }", "a:1:10: a struct's value is `Foe.{ .hp = 3 }`, or `.{ .hp = 3 }` where its type is known" },
    { "n := m ? 3", "a:1:8: expected `;` or a new line" },
    { "go(Boss catch Foe:={ 3 })", "a:1:18: expected `,` or `)`" },
    { "switch act { .hit => go(), .wait { } }", "a:1:34: an arm of a `switch` is `3 => …` or `.left => …`, and `_ => …` takes the rest" },
    { "switch n { 3 4 => go() }", "a:1:14: an arm of a `switch` is `3 => …` or `.left => …`, and `_ => …` takes the rest" },
    { "use(foe: *Foe) {\n}", "a:1:8: a function starts with `fn`, as in `fn heal(foe: *Foe, hp: int) -> int`" },
    { "x y", "a:1:3: expected `;` or a new line" },
    { "return 3 4", "a:1:10: expected `;` or a new line" },
    { "n := 3 n = 4", "a:1:8: expected `;` or a new line" },
    { "f(a b)", "a:1:5: expected `,` or `)`" },
    { "println(\"{}\" n)", "a:1:14: expected `,` or `)`" },
    { "fn f( { }", "a:1:7: expected a parameter name" },
    { "fn f(a: int b: int) { }", "a:1:13: expected `,` or `)`" },
    { "fn f(n: ?int -> int { return 3 }", "a:1:14: expected `,` or `)`" },
    { "fn f(foe: *Foe { }", "a:1:16: expected `,` or `)`" },
    { "fn f(k: ?int, ?: int) { }", "a:1:15: expected a parameter name" },
    { "fn f() n = 3 }", "a:1:8: expected `{` or `=>`" },
    { "fn f(x => x", "a:1:8: expected `,` or `)`" },
    { "foe ?*Foe = nil", "a:1:5: expected `;` or a new line" },
    { "if foe.target == { }", "a:1:18: expected an expression" },
    { "foe :=\n{ n = 3 }", "a:2:1: expected an expression" },
    { "foes[].hp = 3", "a:1:6: expected an expression" },
    { "foe.(3)", "a:1:5: expected a field name after `.`" },
    { "x x = 5", "a:1:3: expected `;` or a new line" },
    { "struct Foe { hp hp: int }", "a:1:17: expected `:` or `:=`" },
    { "y if c then 1 else 3", "a:1:3: expected `;` or a new line" },
    { "[i].hp = 3", "a:1:4: expected a type" },
    { ".left => 3", "a:1:7: expected `;` or a new line" },
    { "fn save() -> ! {}", "a:1:14: a type follows `!`, as in `-> !void`; a function that never returns has no result, and ends in a call such as `exit(1)`" },
    { "fn save() -> ! => stop()", "a:1:14: a type follows `!`, as in `-> !void`; a function that never returns has no result, and ends in a call such as `exit(1)`" },
    { "@noreturn fn stop() {}", "a:1:2: leave `@noreturn` out: a function whose last statement is `exit(1)` or `assert(false)` never returns" },
    { "println!(\"a\")", "a:1:10: a call needs no `!`, as in `println(\"heal\")`" },
    { "x := format!(\"{}\", 3)", "a:1:14: a call needs no `!`, as in `println(\"heal\")`" },
    { "x := y !(3)", "a:1:10: expected a type" },
};
// clang-format on

#define NODE_KIND_NAME(name, ...) [name] = #name,
static const char *const node_kind_names[NNODES] = {
    CHIBI_NODES(NODE_KIND_NAME, NODE_KIND_NAME, NODE_KIND_NAME, NODE_KIND_NAME, NODE_KIND_NAME, NODE_KIND_NAME, NODE_KIND_NAME)
};

static bool
postorder_is(const char *text, const char *want)
{
    Arena arena;
    arena_init(&arena);
    Parse r = parse(&arena, text);

    char got[512] = "";
    size_t got_len = 0;
    for (int i = 0; i < r.count; i++) {
        const char *name = node_kind_names[r.nodes.kinds[i]] + strlen("NODE_");
        got_len += (size_t)
            snprintf(got + got_len, sizeof got - got_len, "%s%s", i ? " " : "", name);
    }

    bool same = r.count >= 0 && strcmp(got, want) == 0 &&
                tokens_used_at_most_twice(text, r);
    if (!same) {
        fprintf(stderr, "parse \"%s\"\n  got:  %s\n  want: %s\n", text, got, want);
    }

    arena_free(&arena);
    return same;
}

// clang-format off
static const struct
{
    const char *src;
    const char *want;
} POSTORDERS[] = {
    { "a and b", "NAME AND_LEFT NAME AND EXPR_STMT" },
    { "a or b and c", "NAME OR_LEFT NAME AND_LEFT NAME AND OR EXPR_STMT" },
    { "f(x)", "NAME CALL_ARGS NAME CALL EXPR_STMT" },
    { "{ a }", "BLOCK_START NAME EXPR_STMT BLOCK" },
    { "if a {}", "IF_START NAME IF_THEN BLOCK_START BLOCK IF" },
    { "if a {} else if b {} else {}",
      "IF_START NAME IF_THEN BLOCK_START BLOCK ELSE_IF NAME IF_THEN BLOCK_START BLOCK ELSE BLOCK_START BLOCK IF" },
    { "while a {}", "WHILE_START NAME WHILE_BODY BLOCK_START BLOCK WHILE" },
    { "defer f()", "DEFER_START NAME CALL_ARGS CALL EXPR_STMT DEFER" },
    { "x := 1", "INT VAR_INIT" },
    { "x: T", "NAME VAR_TYPE" },
    { "x: T = 1", "NAME VALUE INT VAR_TYPE_INIT" },
    { "a.b = c", "NAME FIELD VALUE NAME ASSIGN" },
    { "fn f(a, b: T = 1) -> R {}",
      "FN_START PARAM NAME VALUE INT PARAM_TYPE_INIT NAME FN_RETURN FN_BODY BLOCK_START BLOCK FN" },
    { "fn(x) => x", "FN_START PARAM FN_BODY RETURN_START NAME RETURN_VALUE FN_LITERAL EXPR_STMT" },
    { "f(.a = 1)", "NAME CALL_ARGS ARG_NAME VALUE INT NAMED_ARG CALL EXPR_STMT" },
    { "f(1, ..xs)", "NAME CALL_ARGS INT SPREAD_START NAME SPREAD CALL EXPR_STMT" },
    { "const X := 1", "INT CONST_INIT" },
    { "const X: T = 1", "NAME VALUE INT CONST_TYPE_INIT" },
    { "return a", "RETURN_START NAME RETURN_VALUE" },
    { "x: *T", "NAME POINTER_TYPE VAR_TYPE" },
    { "x: [4, 4]T", "INT INT NAME ARRAY_TYPE ARRAY_TYPE VAR_TYPE" },
    { "f: fn(int, x: T) -> R", "FN_START NAME NAME PARAM_TYPE NAME FN_RETURN FN_TYPE VAR_TYPE" },
    { "m[i, j]", "NAME NAME INDEX NAME INDEX EXPR_STMT" },
    { "m[i, 1..]", "NAME NAME INDEX INT SLICE_FROM EXPR_STMT" },
    { "P.{ 1, .x = 2 }", "NAME LITERAL_START INT ARG_NAME VALUE INT NAMED_ARG LITERAL EXPR_STMT" },
    { ".{}", "ANON_LITERAL_START ANON_LITERAL EXPR_STMT" },
    { "x == .red", "NAME ENUM_LITERAL EQ EXPR_STMT" },
    { "struct P { x: T }", "STRUCT_START NAME MEMBER_TYPE STRUCT" },
    { "enum C: u8 { a, b = 1 }", "ENUM_START NAME ENUM_BACKING ENUM_MEMBER INT ENUM_VALUE ENUM" },
    { "struct P: u16 { a: u4, b: u12 }", "STRUCT_START NAME STRUCT_BACKING NAME MEMBER_TYPE NAME MEMBER_TYPE PACKED" },
    { ".[1]", "ANON_LITERAL_START INT ANON_ARRAY_LITERAL EXPR_STMT" },
    { "*T.[x]", "NAME POINTER_TYPE LITERAL_START NAME ARRAY_LITERAL EXPR_STMT" },
    { "for x, i in a {}", "FOR_START NAME FOR_VALUE FOR_INDEX BLOCK_START BLOCK FOR" },
    { "for &x in a {}", "FOR_START NAME FOR_REF BLOCK_START BLOCK FOR" },
    { "for &x, i in a {}", "FOR_START NAME FOR_REF FOR_INDEX BLOCK_START BLOCK FOR" },
    { "for i in 0..n {}", "FOR_START INT NAME RANGE FOR_VALUE BLOCK_START BLOCK FOR" },
    { "switch x { 1, 2 => a }", "SWITCH_START NAME CASE_START INT INT CASE_BODY NAME EXPR_STMT CASE SWITCH" },
    { "package p", "PACKAGE" },
    { "import \"a\"", "IMPORT_DECL" },
    { "const f := import \"a\"", "IMPORT CONST_INIT" },
    { "pub export fn f() {}", "FN_START FN_BODY BLOCK_START BLOCK FN EXPORT PUB" },
    { "@noinline pub fn f() {}", "FN_START FN_BODY BLOCK_START BLOCK FN PUB NOINLINE" },
    { "@inline fn f() {}", "FN_START FN_BODY BLOCK_START BLOCK FN INLINE" },
    { "@cold fn f() {}", "FN_START FN_BODY BLOCK_START BLOCK FN COLD" },
    { "pub extern fn f() -> int", "FN_START NAME FN_RETURN FN EXTERN PUB" },
    { "pub extern \"x_*\" {\n    fn f()\n    pub y: int\n}", "EXTERN_START FN_START FN EXTERN NAME VAR_TYPE EXTERN PUB EXTERN_BLOCK SYMBOL PUB" },
    { "extern fn f(x: int, ..) -> int", "FN_START NAME PARAM_TYPE VARIADIC NAME FN_RETURN FN EXTERN" },
    { "fn f(xs: ..int) {}", "FN_START NAME REST_TYPE PARAM_TYPE FN_BODY BLOCK_START BLOCK FN" },
    { "x: a.B", "NAME FIELD VAR_TYPE" },
    { "a[1..4]", "NAME INT INT SLICE EXPR_STMT" },
    { "a[i..]", "NAME NAME SLICE_FROM EXPR_STMT" },
    { "a[..n]", "NAME NAME SLICE_TO EXPR_STMT" },
    { "a[1..=3]", "NAME INT INT SLICE_INCLUSIVE EXPR_STMT" },
    { "a[..=n]", "NAME NAME SLICE_TO_INCLUSIVE EXPR_STMT" },
    { "a!!", "NAME UNWRAP EXPR_STMT" },
    { "a ?? b", "NAME OR_ELSE_LEFT NAME OR_ELSE EXPR_STMT" },
    { "x ?\?= y", "NAME OR_ELSE_TARGET NAME OR_ELSE_ASSIGN" },
    { "x: ?T", "NAME OPTIONAL_TYPE VAR_TYPE" },
    { "x: ??T", "NAME OPTIONAL_TYPE OPTIONAL_TYPE VAR_TYPE" },
    { "bitcast(u32, f)", "NAME BITCAST_VALUE NAME BITCAST EXPR_STMT" },
    { "sizeof(u32)", "NAME SIZEOF EXPR_STMT" },
    { "union U: u8 { a: int, b }", "UNION_START NAME UNION_TAG NAME MEMBER_TYPE EMPTY_MEMBER UNION" },
    { "struct S { union { a: int } }", "STRUCT_START UNION_START NAME MEMBER_TYPE ANON_UNION STRUCT" },
    { "context { a: int, b: int = 2 }", "STRUCT_START NAME MEMBER_TYPE NAME VALUE INT MEMBER_TYPE_INIT CONTEXT" },
    { "context { a = 1 + b }", "STRUCT_START MEMBER_VALUE_START INT NAME ADD MEMBER_VALUE CONTEXT" },
    { "struct S { struct { a: int } }", "STRUCT_START STRUCT_START NAME MEMBER_TYPE ANON_STRUCT STRUCT" },
    { "struct S { struct: u8 { a: u8 } }", "STRUCT_START STRUCT_START NAME STRUCT_BACKING NAME MEMBER_TYPE ANON_PACKED STRUCT" },
    { "switch v in e {}", "SWITCH_START NAME SWITCH_VALUE SWITCH" },
    { "switch &v in e {}", "SWITCH_START NAME SWITCH_REF SWITCH" },
    { "e is .a", "NAME ENUM_LITERAL IS EXPR_STMT" },
    { "x := try f()", "NAME CALL_ARGS CALL TRY VAR_INIT" },
    { "f() catch 0", "NAME CALL_ARGS CALL CATCH_LEFT INT CATCH EXPR_STMT" },
    { "f() catch e => 0", "NAME CALL_ARGS CALL CATCH_LEFT CATCH_NAME INT CATCH_NAMED EXPR_STMT" },
    { "defer catch e => f()", "DEFER_START CATCH_NAME NAME CALL_ARGS CALL EXPR_STMT DEFER_CATCH_NAMED" },
    { "x: E!T", "NAME NAME ERROR_UNION VAR_TYPE" },
    { "x: error.{ a, b }", "ERROR_SET_START ERROR_NAME ERROR_NAME ERROR_SET VAR_TYPE" },
    { "x: (A | B)!T", "NAME NAME BIT_OR NAME ERROR_UNION VAR_TYPE" },
    { "a: for x in b {}", "LABEL_START FOR_START NAME FOR_VALUE BLOCK_START BLOCK FOR LABELED" },
    { "break a 1", "BREAK_START INT BREAK_VALUE" },
    { "x := b: { break b 1 }", "VALUE_LABEL_START BLOCK_START BREAK_START INT BREAK_VALUE BLOCK LABELED_VALUE VAR_INIT" },
    { "f(b: { break b 1 }, c: {} + 1)", "NAME CALL_ARGS VALUE_LABEL_START BLOCK_START BREAK_START INT BREAK_VALUE BLOCK LABELED_VALUE ITEM VALUE_LABEL_START BLOCK_START BLOCK LABELED_VALUE INT ADD CALL EXPR_STMT" },
    { "x := switch k { .a => 1, _ => b: { break b 2 } }", "VALUE_SWITCH_START NAME CASE_START ENUM_LITERAL CASE_BODY INT CASE CASE_START NAME CASE_BODY VALUE_LABEL_START BLOCK_START BREAK_START INT BREAK_VALUE BLOCK LABELED_VALUE CASE VALUE_SWITCH VAR_INIT" },
    { "x := switch k { _ => return }", "VALUE_SWITCH_START NAME CASE_START NAME CASE_BODY RETURN CASE VALUE_SWITCH VAR_INIT" },
    { "f(switch k { _ => 1 }, switch k { _ => 1 } + 1)", "NAME CALL_ARGS VALUE_SWITCH_START NAME CASE_START NAME CASE_BODY INT CASE VALUE_SWITCH ITEM VALUE_SWITCH_START NAME CASE_START NAME CASE_BODY INT CASE VALUE_SWITCH INT ADD CALL EXPR_STMT" },
    { "x := if c then 1 else 2", "NAME VALUE_IF_THEN INT VALUE_IF_ELSE INT VALUE_IF VAR_INIT" },
    { "f(if c then 1 else 2, (if c then 1 else 2) + 1)", "NAME CALL_ARGS NAME VALUE_IF_THEN INT VALUE_IF_ELSE INT VALUE_IF ITEM NAME VALUE_IF_THEN INT VALUE_IF_ELSE INT VALUE_IF INT ADD CALL EXPR_STMT" },
    { "f($x, ($g(a)), $x + 1)", "NAME CALL_ARGS COMPTIME_START NAME COMPTIME ITEM COMPTIME_START NAME CALL_ARGS NAME CALL COMPTIME ITEM COMPTIME_START NAME COMPTIME INT ADD CALL EXPR_STMT" },
    { "return $x, $(y)", "RETURN_START ANON_LITERAL_START COMPTIME_START NAME COMPTIME ITEM COMPTIME_START NAME COMPTIME ITEM ANON_LITERAL RETURN_VALUE" },
    { "x: List($T)", "NAME CALL_ARGS COMPTIME_START NAME COMPTIME ITEM CALL VAR_TYPE" },
    { "x: T = undefined", "NAME VALUE UNDEFINED VAR_TYPE_INIT" },
    { "a +% -%b", "NAME NAME NEG_WRAP ADD_WRAP EXPR_STMT" },
    { "x *%= 2", "NAME VALUE INT MUL_WRAP_ASSIGN" },
    { "x: (int, bool)", "TUPLE_START NAME NAME TUPLE_TYPE VAR_TYPE" },
    { "return a, b", "RETURN_START ANON_LITERAL_START NAME NAME ANON_LITERAL RETURN_VALUE" },
    { "return x: { break x 1 }, 2", "RETURN_START ANON_LITERAL_START VALUE_LABEL_START BLOCK_START BREAK_START INT BREAK_VALUE BLOCK LABELED_VALUE ITEM INT ANON_LITERAL RETURN_VALUE" },
    { "q, r := f()", "TARGETS_START TARGET TARGET DESTRUCTURE_VALUE NAME CALL_ARGS CALL DESTRUCTURE_INIT" },
    { "a, b = b, a", "TARGETS_START NAME ASSIGN_TARGET NAME ASSIGN_TARGET DESTRUCTURE_VALUES NAME NAME DESTRUCTURE_ASSIGN" },
    { "a.x, b = 1, 2", "TARGETS_START NAME FIELD ASSIGN_TARGET NAME ASSIGN_TARGET DESTRUCTURE_VALUES INT INT DESTRUCTURE_ASSIGN" },
    { "fn f() -> (q: int, r: (u8, bool)) {}",
      "FN_START TUPLE_START NAME RESULT TUPLE_START NAME NAME TUPLE_TYPE RESULT RESULTS FN_RETURN FN_BODY BLOCK_START BLOCK FN" },
    { "$if a { b }", "COMPTIME_IF_START NAME COMPTIME_THEN NAME EXPR_STMT COMPTIME_IF" },
    { "$if a {} else if b {} else { c }",
      "COMPTIME_IF_START NAME COMPTIME_THEN COMPTIME_ELSE_IF NAME COMPTIME_THEN COMPTIME_ELSE NAME EXPR_STMT COMPTIME_IF" },
    { "$switch k { 1, 2 => a\n_ => { b } }",
      "COMPTIME_SWITCH_START NAME COMPTIME_THEN COMPTIME_CASE INT INT COMPTIME_THEN NAME EXPR_STMT COMPTIME_CASE NAME COMPTIME_THEN NAME EXPR_STMT COMPTIME_SWITCH" },
    { "$for x, i in a { b }", "COMPTIME_FOR_START NAME FOR_VALUE FOR_INDEX NAME EXPR_STMT COMPTIME_FOR" },
    { "fn f() { $for x in a { b } }",
      "FN_START FN_BODY BLOCK_START COMPTIME_FOR_START NAME FOR_VALUE BLOCK_START NAME EXPR_STMT BLOCK COMPTIME_FOR BLOCK FN" },
    { "enum E { $(a, b), $c }", "ENUM_START HOLE_START NAME HOLE_PART NAME HOLE ENUM_MEMBER HOLE_START NAME HOLE ENUM_MEMBER ENUM" },
    { "enum E { $for x in a { $x } }", "ENUM_START COMPTIME_FOR_START NAME FOR_VALUE HOLE_START NAME HOLE ENUM_MEMBER COMPTIME_FOR ENUM" },
    { "p.$f[0]\n.$(g)", "NAME HOLE_START NAME HOLE FIELD INT INDEX HOLE_START NAME HOLE FIELD EXPR_STMT" },
    { "x := $code { a }", "QUOTE_START NAME EXPR_STMT QUOTE VAR_INIT" },
    { "x := fn(a) => b", "FN_START PARAM FN_BODY RETURN_START NAME RETURN_VALUE FN_LITERAL VAR_INIT" },
    { "x := fn(a)", "FN_START NAME FN_TYPE VAR_INIT" },
    { "x := fn([(fn(a) => b)(3)]T, c)",
      "FN_START FN_START PARAM FN_BODY RETURN_START NAME RETURN_VALUE FN_LITERAL CALL_ARGS INT CALL NAME ARRAY_TYPE NAME FN_TYPE VAR_INIT" },
    { "$code($a)", "QUOTE_START COMPTIME_START NAME COMPTIME QUOTE_EXPR EXPR_STMT" },
};
// clang-format on

TEST_CASE(postorders)
{
    for (size_t i = 0; i < sizeof POSTORDERS / sizeof POSTORDERS[0]; i++) {
        REQUIRE(postorder_is(POSTORDERS[i].src, POSTORDERS[i].want));
    }
    return true;
}

static bool
top_ends_cover_nodes(Parse r)
{
    u32 start = 0;
    for (int i = 0; i < r.parser.top_count; i++) {
        if (r.nodes.top_ends[i] <= start) {
            return false;
        }
        start = r.nodes.top_ends[i];
    }
    return start == (u32)r.count;
}

static bool
top_level_is(const char *text, const char *want)
{
    Arena arena;
    arena_init(&arena);
    Parse r = parse(&arena, text);

    char got[512] = "";
    size_t got_len = 0;
    int top = 0;
    for (int i = 0; i < r.count; i++) {
        const char *gap = i == 0 ? "" : " ";
        if (top < r.parser.top_count && (u32)i == r.nodes.top_ends[top]) {
            gap = " | ";
            top++;
        }
        const char *name = node_kind_names[r.nodes.kinds[i]] + strlen("NODE_");
        got_len += (size_t)snprintf(got + got_len, sizeof got - got_len, "%s%s", gap, name);
    }

    bool same = r.count >= 0 && top_ends_cover_nodes(r) && strcmp(got, want) == 0;
    if (!same) {
        fprintf(stderr, "parse \"%s\"\n  got:  %s\n  want: %s\n", text, got, want);
    }

    arena_free(&arena);
    return same;
}

// clang-format off
static const struct
{
    const char *src;
    const char *want;
} TOP_LEVEL[] = {
    { "", "" },
    { "x := 1\ny := 2", "INT VAR_INIT | INT VAR_INIT" },
    { "x := []T\n{ a }", "NAME SLICE_TYPE VAR_INIT | BLOCK_START NAME EXPR_STMT BLOCK" },
    { ";\nx := 1;;\n;", "INT VAR_INIT" },
    { "fn f() {\n    a := 1\n    b := 2\n}\nconst N := 4",
      "FN_START FN_BODY BLOCK_START INT VAR_INIT INT VAR_INIT BLOCK FN | INT CONST_INIT" },
    { "package main\nimport \"fmt\"\npub fn f() {}",
      "PACKAGE | IMPORT_DECL | FN_START FN_BODY BLOCK_START BLOCK FN PUB" },
    { "struct S { x: int }\nif a {}\nf()",
      "STRUCT_START NAME MEMBER_TYPE STRUCT | IF_START NAME IF_THEN BLOCK_START BLOCK IF | NAME CALL_ARGS CALL EXPR_STMT" },
    { "$if a {\n    const X := 1\n    f()\n} else {\n    g()\n}\nh()",
      "COMPTIME_IF_START NAME COMPTIME_THEN | INT CONST_INIT | NAME CALL_ARGS CALL EXPR_STMT | COMPTIME_ELSE | NAME CALL_ARGS CALL EXPR_STMT | COMPTIME_IF | NAME CALL_ARGS CALL EXPR_STMT" },
    { "$switch k {\n    .a => const X := 1\n    _ => {}\n}",
      "COMPTIME_SWITCH_START NAME COMPTIME_THEN | COMPTIME_CASE ENUM_LITERAL COMPTIME_THEN | INT CONST_INIT | COMPTIME_CASE NAME COMPTIME_THEN | COMPTIME_SWITCH" },
    { "$if a {\n    $if b {\n        f()\n    }\n}",
      "COMPTIME_IF_START NAME COMPTIME_THEN | COMPTIME_IF_START NAME COMPTIME_THEN | NAME CALL_ARGS CALL EXPR_STMT | COMPTIME_IF | COMPTIME_IF" },
    { "context { x: int }\n$if a {\n    context { y: int }\n}",
      "STRUCT_START NAME MEMBER_TYPE CONTEXT | COMPTIME_IF_START NAME COMPTIME_THEN | STRUCT_START NAME MEMBER_TYPE CONTEXT | COMPTIME_IF" },
    { "$for x in a {}\n$assert(a)",
      "COMPTIME_FOR_START NAME FOR_VALUE | COMPTIME_FOR | COMPTIME_START NAME CALL_ARGS NAME CALL COMPTIME EXPR_STMT" },
    { "fn f() {\n    $if a {\n        g()\n    }\n}",
      "FN_START FN_BODY BLOCK_START COMPTIME_IF_START NAME COMPTIME_THEN NAME CALL_ARGS CALL EXPR_STMT COMPTIME_IF BLOCK FN" },
    { "$for x in a {\n    fn $x() {}\n    $for y in b {\n        const $(x, y) := 1\n    }\n}",
      "COMPTIME_FOR_START NAME FOR_VALUE | FN_START HOLE_START NAME HOLE FN_BODY BLOCK_START BLOCK FN | COMPTIME_FOR_START NAME FOR_VALUE | HOLE_START NAME HOLE_PART NAME HOLE INT CONST_INIT | COMPTIME_FOR | COMPTIME_FOR" },
};
// clang-format on

TEST_CASE(top_level)
{
    for (size_t i = 0; i < sizeof TOP_LEVEL / sizeof TOP_LEVEL[0]; i++) {
        REQUIRE(top_level_is(TOP_LEVEL[i].src, TOP_LEVEL[i].want));
    }
    return true;
}

static bool
quote_items_are(const char *text, const char *want)
{
    Arena arena;
    arena_init(&arena);
    Parse r = parse(&arena, text);

    char got[512] = "";
    size_t got_len = 0;
    bool ordered = r.count >= 0;
    for (int q = 0; q < r.count; q++) {
        if (r.nodes.kinds[q] != NODE_QUOTE) {
            continue;
        }
        int start = q;
        int depth = 0;
        while (r.nodes.kinds[start] != NODE_QUOTE_START || depth != 0) {
            depth += r.nodes.kinds[start] == NODE_QUOTE;
            start--;
            depth -= r.nodes.kinds[start] == NODE_QUOTE_START && depth > 0;
        }
        u32 first = r.tokens.ids[r.nodes.tokens[start] + 1];
        u32 n = r.tokens.ids[r.nodes.tokens[q]];
        ordered = ordered && first + n <= (u32)r.ntokens && (n == 0 || r.nodes.top_ends[first + n - 1] == (u32)q);
        u32 item = first;
        got_len += (size_t)snprintf(got + got_len, sizeof got - got_len, "%s[", got_len == 0 ? "" : " ");
        for (int i = start + 1; i < q; i++) {
            const char *gap = i == start + 1 ? "" : " ";
            if (item < first + n && (u32)i == r.nodes.top_ends[item]) {
                gap = " | ";
                item++;
            }
            const char *name = node_kind_names[r.nodes.kinds[i]] + strlen("NODE_");
            got_len += (size_t)snprintf(got + got_len, sizeof got - got_len, "%s%s", gap, name);
        }
        got_len += (size_t)snprintf(got + got_len, sizeof got - got_len, "]");
    }

    bool same = ordered && top_ends_cover_nodes(r) && strcmp(got, want) == 0;
    if (!same) {
        fprintf(stderr, "parse \"%s\"\n  got:  %s\n  want: %s\n", text, got, want);
    }

    arena_free(&arena);
    return same;
}

// clang-format off
static const struct
{
    const char *src;
    const char *want;
} QUOTE_ITEMS[] = {
    { "x := $code {}", "[]" },
    { "x := $code {\n    a := 1\n    f()\n}",
      "[INT VAR_INIT | NAME CALL_ARGS CALL EXPR_STMT]" },
    { "fn g() -> code {\n    return $code {\n        $for x in a {\n            fn $x() {}\n        }\n        $if b {\n            c()\n        }\n    }\n}",
      "[COMPTIME_FOR_START NAME FOR_VALUE | FN_START HOLE_START NAME HOLE FN_BODY BLOCK_START BLOCK FN | COMPTIME_FOR | COMPTIME_IF_START NAME COMPTIME_THEN | NAME CALL_ARGS CALL EXPR_STMT | COMPTIME_IF]" },
    { "x := $code {\n    a := $(f($code { b() }))\n    c()\n}\ny := $code { d() }",
      "[NAME CALL_ARGS CALL EXPR_STMT] [COMPTIME_START NAME CALL_ARGS QUOTE_START NAME CALL_ARGS CALL EXPR_STMT QUOTE CALL COMPTIME VAR_INIT | NAME CALL_ARGS CALL EXPR_STMT] [NAME CALL_ARGS CALL EXPR_STMT]" },
};
// clang-format on

TEST_CASE(quote_items)
{
    for (size_t i = 0; i < sizeof QUOTE_ITEMS / sizeof QUOTE_ITEMS[0]; i++) {
        REQUIRE(quote_items_are(QUOTE_ITEMS[i].src, QUOTE_ITEMS[i].want));
    }
    return true;
}

TEST_CASE(trees)
{
    for (size_t i = 0; i < sizeof TREES / sizeof TREES[0]; i++) {
        REQUIRE(parses_to(TREES[i].src, TREES[i].want));
    }
    return true;
}

TEST_CASE(errors)
{
    for (size_t i = 0; i < sizeof ERRORS / sizeof ERRORS[0]; i++) {
        REQUIRE(fails_with(ERRORS[i].src, ERRORS[i].error, ERRORS[i].pos));
    }
    return true;
}

TEST_CASE(habits)
{
    for (size_t i = 0; i < sizeof HABITS / sizeof HABITS[0]; i++) {
        REQUIRE(explained_as(HABITS[i].src, HABITS[i].printed));
    }
    return true;
}

static char *
nested(const char *open, int depth, const char *close, const char *prefix)
{
    size_t open_len = strlen(open), close_len = strlen(close),
           prefix_len = strlen(prefix);
    char *s = malloc(prefix_len + (open_len + close_len) * (size_t)depth + 2);
    memcpy(s, prefix, prefix_len);
    char *p = s + prefix_len;
    for (int i = 0; i < depth; i++, p += open_len) {
        memcpy(p, open, open_len);
    }
    *p++ = 'x';
    for (int i = 0; i < depth; i++, p += close_len) {
        memcpy(p, close, close_len);
    }
    *p = '\0';
    return s;
}

static bool
depth_ok(const char *open, const char *close, u32 at, const char *prefix)
{
    char *deepest = nested(open, PARSER_MAX_DEPTH, close, prefix);
    char *too_deep = nested(open, PARSER_MAX_DEPTH + 1, close, prefix);

    Arena arena;
    arena_init(&arena);
    bool ok = parse(&arena, deepest).count >= 0;
    u32 failing_byte = (u32)strlen(prefix) + PARSER_MAX_DEPTH * (u32)strlen(open) + at;
    ok = ok && fails_with(too_deep, "nested too deeply", failing_byte);

    arena_free(&arena);
    free(deepest);
    free(too_deep);
    return ok;
}

TEST_CASE(depth_limit)
{
    REQUIRE(depth_ok("(", ")", 0, ""));
    REQUIRE(depth_ok("-", "", 0, ""));
    REQUIRE(depth_ok("! ", "", 0, ""));
    REQUIRE(depth_ok("f(", ")", 1, ""));
    REQUIRE(depth_ok("f(..", ")", 1, ""));
    REQUIRE(depth_ok("(..", ")", 0, "f"));
    REQUIRE(depth_ok("a[", "]", 1, ""));
    REQUIRE(depth_ok("a[..", "]", 1, ""));
    REQUIRE(depth_ok("a[", "..]", 1, ""));
    REQUIRE(depth_ok("{", "}", 0, ""));
    REQUIRE(depth_ok("defer ", "", 0, ""));
    REQUIRE(depth_ok("if a {", "}", 5, ""));
    REQUIRE(depth_ok("fn() => ", "", 0, ""));
    REQUIRE(depth_ok(".{", "}", 0, ""));
    REQUIRE(depth_ok("P.{", "}", 1, ""));
    REQUIRE(depth_ok(".[", "]", 0, ""));
    REQUIRE(depth_ok("for x in a {", "}", 11, ""));
    REQUIRE(depth_ok("switch a { 1 => ", "}", 0, ""));
    REQUIRE(depth_ok("*", "", 0, "y: "));
    REQUIRE(depth_ok("*", "", 0, ""));
    REQUIRE(depth_ok("*f(", ")", 0, ""));
    REQUIRE(depth_ok("[]", "", 0, "y: "));
    REQUIRE(depth_ok("[]", "", 0, ""));
    REQUIRE(depth_ok("[1]", "", 0, "y: "));
    REQUIRE(depth_ok("fn() -> ", "", 0, "y: "));
    REQUIRE(depth_ok("if c then ", " else y", 0, "z := "));
    return true;
}

TEST_CASE(long_chains)
{
    char *chain = nested("", PARSER_MAX_DEPTH + 1, ".b(c)[d]", "");

    Arena arena;
    arena_init(&arena);
    bool ok = parse(&arena, chain).count >= 0;

    arena_free(&arena);
    free(chain);
    REQUIRE(ok);
    return true;
}

TEST_CASE(long_else_if)
{
    const char *link = " else if a {}";
    size_t link_len = strlen(link);
    int nlinks = 10 * PARSER_MAX_DEPTH;

    char *chain = malloc(strlen("if a {}") + link_len * (size_t)nlinks + 1);
    char *p = stpcpy(chain, "if a {}");
    for (int i = 0; i < nlinks; i++) {
        p = stpcpy(p, link);
    }

    Arena arena;
    arena_init(&arena);
    bool ok = parse(&arena, chain).count >= 0;

    arena_free(&arena);
    free(chain);
    REQUIRE(ok);
    return true;
}

TEST_CASE(long_conditionals)
{
    const char *line = "x = if c then 1 else 2\n";
    size_t line_len = strlen(line);
    int nlines = PARSER_MAX_DEPTH + 1;

    char *text = malloc(line_len * (size_t)nlines + 1);
    char *p = text;
    for (int i = 0; i < nlines; i++) {
        p = stpcpy(p, line);
    }

    Arena arena;
    arena_init(&arena);
    bool ok = parse(&arena, text).count >= 0;

    arena_free(&arena);
    free(text);
    REQUIRE(ok);
    return true;
}

TEST_CASE(generated_code)
{
    enum
    {
        NPROGRAMS = 200,
        PROGRAM_SIZE = 8192,
    };

    Arena arena;
    arena_init(&arena);
    u64 rng = 1;
    Vocabulary *words = random_vocabulary(&rng);

    bool ok = true;
    for (int i = 0; i < NPROGRAMS && ok; i++) {
        char *text = random_code(&rng, words, PROGRAM_SIZE);

        ArenaMark mark = arena_mark(&arena);
        Parse r = parse(&arena, text);
        ok = r.count >= 0;
        if (!ok) {
            fprintf(stderr, "generated program #%d\n", i);
            parser_print_error(stderr, &r.parser, "chibi", r.src);
        }
        if (ok && !top_ends_cover_nodes(r)) {
            fprintf(stderr, "generated program #%d: top-level ends do not cover the nodes\n", i);
            ok = false;
        }
        arena_restore(&arena, mark);
        free(text);
    }

    free(words);
    arena_free(&arena);
    REQUIRE(ok);
    return true;
}

TEST_SUITE(parser_tests)
{
    RUN_TEST_CASE(trees);
    RUN_TEST_CASE(postorders);
    RUN_TEST_CASE(top_level);
    RUN_TEST_CASE(quote_items);
    RUN_TEST_CASE(errors);
    RUN_TEST_CASE(habits);
    RUN_TEST_CASE(depth_limit);
    RUN_TEST_CASE(long_chains);
    RUN_TEST_CASE(long_else_if);
    RUN_TEST_CASE(long_conditionals);
    RUN_TEST_CASE(generated_code);
}
