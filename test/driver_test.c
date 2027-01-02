#define _DEFAULT_SOURCE

#include "c/check.h"
#include "c/common.h"
#include "c/driver.h"
#include "../vendor/pico_unit/pico_unit.h"
#include "backend_programs.h"
#include "child.h"

#include <fcntl.h>
#include <glob.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef __APPLE__
#include <sys/sysctl.h>
#endif

#ifdef CHIBI_TEST_CC

static const char USAGE[] =
    "usage: chibi build [--release-fast] [--target arch-os] [-o program] source... [-- C compiler arguments]\n"
    "       chibi c [--release-fast] [--target arch-os] [--layouts] [-o program.c] source...\n"
    "       chibi c-header [--target arch-os] [-o file.chibi] header.h... [name...]\n"
    "       chibi run source [arguments...]\n"
    "       chibi hints [--target arch-os] source...\n"
    "       chibi hints --run source [arguments...]\n"
    "       chibi tokens file.chibi\n"
    "A source is a .chibi file or a folder of them.\n";

static const char FIB_MAIN[] =
    "extern fn puts(s: [*]u8) -> i32\n"
    "extern fn putchar(c: i32) -> i32\n"
    "extern fn atoi(s: [*]u8) -> i32\n"
    "\n"
    "fn put_number(n: int) {\n"
    "    digits: [20]u8\n"
    "    k := 0\n"
    "    m := n\n"
    "    while true {\n"
    "        digits[k] = u8(48 + m % 10)\n"
    "        k += 1\n"
    "        m = m / 10\n"
    "        if m == 0 { break }\n"
    "    }\n"
    "    while k > 0 {\n"
    "        k -= 1\n"
    "        _ = putchar(i32(digits[k]))\n"
    "    }\n"
    "}\n"
    "\n"
    "export fn main(argc: i32, argv: [*][*]u8) -> i32 {\n"
    "    _ = puts(argv[1])\n"
    "    put_number(fib(int(atoi(argv[2]))))\n"
    "    _ = putchar(10)\n"
    "    return argc\n"
    "}\n";

static const char TWICE[] =
    "extern fn chibi_test_twice(x: int) -> int\n"
    "\n"
    "export fn main(argc: i32, argv: [*][*]u8) -> i32 {\n"
    "    return i32(chibi_test_twice(int(argc)))\n"
    "}\n";

static const char TWICE_C[] =
    "#include <stdint.h>\n"
    "\n"
    "int64_t\n"
    "chibi_test_twice(int64_t x)\n"
    "{\n"
    "    return 2 * x;\n"
    "}\n";

static const char PAIR[] =
    "struct Pair { a: u8, b: u32 }\n"
    "\n"
    "export fn first(p: *Pair) -> u8 {\n"
    "    return p.a\n"
    "}\n";

static const char PAIR_LAYOUTS[] =
    "#include <stddef.h>\n"
    "\n"
    "_Static_assert(sizeof(Pair) == 8 && _Alignof(Pair) == 4, \"Pair\");\n"
    "_Static_assert(offsetof(Pair, a) == 0, \"Pair.a\");\n"
    "_Static_assert(offsetof(Pair, b) == 4, \"Pair.b\");\n";

static const char TARGET_MAIN[] =
    "extern fn tg_gone(x: int) -> int\n"
    "\n"
    "export fn main() -> i32 {\n"
    "    x := 0\n"
    "    if target_os == .windows {\n"
    "        while x < 10 {\n"
    "            x += tg_gone(x)\n"
    "        }\n"
    "    }\n"
    "    return i32(x) + 2 + i32(target_os) * 10 + i32(target_arch)\n"
    "}\n";

static const char TARGET_FOLD[] =
    "const WIDE: u8 = if target_arch == .arm64 then 256 else 1\n"
    "const HUGE: u8 = if target_os == .windows then 256 else 1\n"
    "\n"
    "fn f() -> u8 {\n"
    "    return WIDE + HUGE\n"
    "}\n";

static const char *const TARGET_WORDS[] = { "linux", "macos", "windows", "arm64", "x86_64" };

static const char ENTRY[] =
    "export fn main() -> i32 {\n"
    "    return 0\n"
    "}\n";

static const char CODE[] =
    "fn g() -> int {\n"
    "    return 2\n"
    "}\n"
    "_ = g()\n";

static const char TOP_MAIN[] =
    "import \"std/os\"\n"
    "extern fn puts(s: cstring) -> i32\n"
    "\n"
    "words :=\n"
    "    0\n"
    "skip_program()\n"
    "defer _ = puts(\"end\")\n"
    "for a in os.args {\n"
    "    defer words += 1\n"
    "    _ = puts(a)\n"
    "}\n"
    "if words == 0 {\n"
    "    return\n"
    "}\n"
    "return i32(words) * scale + last_length()\n";

static const char TOP_LIBRARY[] =
    "import \"std/os\"\n"
    "extern fn strlen(s: cstring) -> u64\n"
    "\n"
    "scale: i32 = 10\n"
    "\n"
    "fn skip_program() {\n"
    "    os.args = os.args[1..]\n"
    "}\n"
    "\n"
    "fn last_length() -> i32 {\n"
    "    return i32(strlen(os.args[os.args.len - 1]))\n"
    "}\n";

static const char GENERATED_MAIN[] =
    "extern fn printf(format: [*]u8, ..) -> i32\n"
    "\n"
    "total := 0\n"
    "$for k in int.[1, 2, 3] {\n"
    "    total += k\n"
    "    $(\"seen_\", k) := k * 10\n"
    "}\n"
    "\n"
    "fn seen() -> int {\n"
    "    return seen_1 + seen_2 + seen_3\n"
    "}\n"
    "\n"
    "_ = printf(\"%d %d\\n\", total, seen())\n"
    "$greet(100)\n"
    "_ = printf(\"%d %d\\n\", hello_count, greeted())\n"
    "$parse(\"late := 9\\n_ = printf(\\\"parsed %d\\\\n\\\", late)\")\n";

static const char GENERATED_LIBRARY[] =
    "fn greet(base: int) -> code {\n"
    "    return $code {\n"
    "        hello_count := $base\n"
    "        $for i in 0..3 {\n"
    "            hello_count += $i + 1\n"
    "        }\n"
    "        fn greeted() -> int {\n"
    "            return 7\n"
    "        }\n"
    "    }\n"
    "}\n";

static const char GENERATED_ONLY[] =
    "extern fn printf(format: [*]u8, ..) -> i32\n"
    "\n"
    "$for k in int.[1, 2] {\n"
    "    _ = printf(\"%d\\n\", $k)\n"
    "}\n";

static const char RUN_MAIN[] =
    "#!/usr/bin/env -S chibi run\n"
    "import \"std/os\"\n"
    "extern fn puts(s: cstring) -> i32\n"
    "\n"
    "struct Greeting {\n"
    "    text: cstring = \"hi\",\n"
    "    times: int = 2,\n"
    "}\n"
    "\n"
    "fn greet() {\n"
    "    for i in 0..greeting.times {\n"
    "        _ = puts(greeting.text)\n"
    "    }\n"
    "    count += 1\n"
    "}\n"
    "\n"
    "count := 0\n"
    "greeting: Greeting\n"
    "greet()\n"
    "for a in os.args[1..] {\n"
    "    _ = puts(a)\n"
    "    greeting.times = 1\n"
    "    greet()\n"
    "}\n"
    "return i32(count)\n";

static const char RUN_MATH[] = "extern \"sqrt\" fn root(x: f64) -> f64\n"
                               "const ROOT := root(6.25)\n"
                               "export \"main\" fn start(argc: i32, argv: [*]cstring) -> i32 {\n"
                               "    return i32(root(f64(argc) * 16.0)) + i32(ROOT * 10.0)\n"
                               "}\n";

static const char RUN_DEAD_MAIN[] =
    "$if target_os == .windows {\n"
    "    export fn main() -> i32 {\n"
    "        return 1\n"
    "    }\n"
    "}\n"
    "return 5\n";

static const char RUN_UNLOADED[] =
    "extern \"chibi_no_*\" {\n"
    "    fn such()\n"
    "    one: i32\n"
    "}\n"
    "\n"
    "import \"std/os\"\n"
    "if os.args.len == 9 {\n"
    "    such()\n"
    "}\n";

static const char RUN_TRAP[] =
    "import \"std/os\"\n"
    "extern fn puts(s: cstring) -> i32\n"
    "\n"
    "_ = puts(\"before\")\n"
    "n := 100 / (int(os.args.len) - 2)\n"
    "_ = puts(\"after\")\n"
    "return i32(n)\n";

static const char RUN_GROWABLE[] =
    "import \"std/os\"\n"
    "\n"
    "fn last(xs: *[..]int) -> int {\n"
    "    return xs.pop()\n"
    "}\n"
    "\n"
    "xs: [..]int = .[1, 2]\n"
    "n := last(&xs) + last(&xs)\n"
    "if os.args.len > 1 {\n"
    "    n += last(&xs)\n"
    "}\n"
    "return i32(n)\n";

static const char BUILD_COLD[] =
    "import \"std/os\"\n"
    "\n"
    "const Nest := struct { depth: int, limit: int }\n"
    "\n"
    "@cold fn depth(nest: *Nest) -> int {\n"
    "    n := nest.depth\n"
    "    while n > 7 {\n"
    "        n >>= 1\n"
    "    }\n"
    "    return n\n"
    "}\n"
    "\n"
    "@cold fn deep(nest: *Nest) -> bool {\n"
    "    return depth(nest) > nest.limit\n"
    "}\n"
    "\n"
    "@noinline fn weigh(nest: *Nest, a: int, b: int, c: int, d: int) -> int {\n"
    "    found := deep(nest)\n"
    "    return a + b * 2 + c * 3 + d * 4 + int(found)\n"
    "}\n"
    "\n"
    "nest := Nest.{ .depth = 300, .limit = 1 }\n"
    "n := int(os.args.len)\n"
    "return i32(weigh(&nest, n, n + 1, n + 2, n + 3))\n";

static const char RUN_CONSTANT_WRITE[] =
    "extern fn puts(s: cstring) -> i32\n"
    "\n"
    "const A: [3]int = .[1, 2, 3]\n"
    "\n"
    "fn poke(s: []int) {\n"
    "    s[0] = 9\n"
    "}\n"
    "\n"
    "_ = puts(\"before\")\n"
    "poke(A)\n"
    "return i32(A[0])\n";

static const char RUN_CONSTANT_COPY[] =
    "const A: [4]int = .[1, 2, 3, 4]\n"
    "\n"
    "fn shift(s: []int) {\n"
    "    n := s.len\n"
    "    s[0..n - 1] = s[1..]\n"
    "    s[n - 1] = 0\n"
    "}\n"
    "\n"
    "shift(A)\n"
    "return i32(A[0])\n";

static const char ODD_NAME[] = "b \"q\\?\?=.chibi";

static const char FIB[] =
    "fn fib(n: int) -> int {\n"
    "    a := 0\n"
    "    b := 1\n"
    "    i := 0\n"
    "    while i < n {\n"
    "        t := a + b\n"
    "        a = b\n"
    "        b = t\n"
    "        i += 1\n"
    "    }\n"
    "    return a\n"
    "}\n";

static const char MATH_MAIN[] =
    "extern fn printf(format: cstring, ..) -> i32\n"
    "extern fn hypot(x: f64, y: f64) -> f64\n"
    "\n"
    "struct Vec2 { x: f32, y: f32 }\n"
    "\n"
    "const STEPS := i32(round(swing(3.0) * 1000.0))\n"
    "\n"
    "fn swing(t: f32) -> f32 {\n"
    "    kept := round(t * 8.0)\n"
    "    return kept + sin(t) * cos(t * 0.5) + pow(t, 1.5) + atan2(t, 2.0)\n"
    "}\n"
    "\n"
    "fn min(a: Vec2, b: Vec2) -> Vec2 {\n"
    "    return if a.length() < b.length() then a else b\n"
    "}\n"
    "\n"
    "at := Vec2.{ 3.0, 4.0 }\n"
    "way := normalize(at) * 10.0\n"
    "short := min(at, .{ -1.0, 2.0 })\n"
    "size := length(way)\n"
    "_ = printf(\"%.3f %.3f %d\\n\", swing(3.0), swing(0.5), STEPS)\n"
    "_ = printf(\"%.3f %.3f %.3f %.3f\\n\", way.x, way.y, size, short.x.min(short.y))\n"
    "_ = printf(\"%.4f %.4f %.4f %.1f\\n\", exp(1.0), log2(at.x * at.y), clamp(tan(at.x), -0.1, 0.1), hypot(at.x, at.y))\n"
    "_ = printf(\"%d %d %.5f\\n\", min(7, STEPS), max(at.x.round(), 5.0) == 5.0, smoothstep(0.0, at.y, 1.0))\n";

static const char MATH_OUT[] = "30.189 5.063 30189\n6.000 8.000 10.000 -1.000\n2.7183 3.5850 -0.1000 5.0\n7 1 0.15625\n";

static const char LITERALS_MAIN[] =
    "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
    "struct Vec2 { x: f32, y: f32 }\n"
    "struct Rect { w: f32, h: f32 }\n"
    "struct Money { cents: int }\n"
    "struct Pair($T: type, $U: type) { a: T, b: U }\n"
    "struct Buf($T: type, $N: int) { items: [N]T }\n"
    "enum Side { left, right, up }\n"
    "fn blend(a: $T, b: T, t: f32) -> T => a + (b - a) * t\n"
    "fn draw(x: $T, at: Vec2) -> f32 => at.x * 10.0 + at.y\n"
    "fn row(x: $T, s: []T) -> T => s[s.len - 1]\n"
    "fn maybe(x: $T, y: ?T) -> bool => y != nil\n"
    "fn last(rest: ..$T) -> T => rest[rest.len - 1]\n"
    "fn boxed(p: *$T, v: T) {\n"
    "    p.* = v\n"
    "}\n"
    "fn filled($N: int, v: [N]int) -> int => v[N - 1]\n"
    "fn half(x: $T, at: Vec2, p: Pair(T, $U)) -> U => p.b\n"
    "fn buffer(x: $T, at: Vec2, b: *Buf(T, $N)) -> int => N\n"
    "fn zero(x: $T, at: Vec2, y: $U, z: U = 0) -> U => z\n"
    "fn sized(x: $T, at: Vec2, $N: int = sizeof(T)) -> int => N\n"
    "fn pick(x: $T, y: T) -> T => y\n"
    "fn apply(x: $T, f: extern fn(T) -> T) -> T => f(x)\n"
    "fn area(r: Rect) -> f32 => r.w * r.h\n"
    "fn area(r: Rect, by: f32) -> f32 => r.w * r.h * by\n"
    "fn area(v: Vec2, n: int, more: int) -> f32 => v.x + f32(n)\n"
    "fn has(xs: []int, ys: []int) -> bool => xs[0] == ys[0] and xs.len == ys.len\n"
    "fn has(x: int, ys: []int) -> bool => x == ys[0]\n"
    "fn max(a: Money, b: Money) -> Money => if a.cents > b.cents then a else b\n"
    "fn lerp(a: Rect, b: Rect, t: f32) -> string => \"own\"\n"
    "export fn c_negate(x: i32) -> i32 => -x\n"
    "fn turns(side: Side, on: bool, v: [2]int, p: Vec2) {\n"
    "    a := switch side { .left => v, .right => .[1, 2], .up => .[3, 4] }\n"
    "    b := pick(p, if on then p else .{ 8.0, 9.0 })\n"
    "    c := pick(a, switch side { .left => .[7, 8], .right => a, .up => v })\n"
    "    _ = say(\"%d %d %g %d %d\\n\", i32(a[0]), i32(a[1]), f64(b.y), i32(c[0]), i32(c[1]))\n"
    "}\n"
    "v := f32.[1.0, 2.0]\n"
    "p := Vec2.{ 1.0, 2.0 }\n"
    "a := blend(v, .[3.0, 6.0], 0.5)\n"
    "_ = say(\"%g %g %g\\n\", f64(a[0]), f64(a[1]), f64(draw(1, .{ 1.5, 2.0 })))\n"
    "_ = say(\"%g %d %d\\n\", f64(row(p, .[.{ 1.0, 2.0 }, .{ 3.0, 4.0 }]).y), i32(maybe(p, .{ 1.0, 2.0 })), i32(maybe(1, nil)))\n"
    "_ = say(\"%g %g\\n\", f64(last(p, .{ 1.0, 2.0 }, .{ 3.0, 5.0 }).y), f64(p.last(.{ 1.0, 7.0 }).y))\n"
    "boxed(&p, .{ 7.0, 8.0 })\n"
    "_ = say(\"%g %g\\n\", f64(p.x), f64(p.y))\n"
    "p.boxed(.{ .y = 9.0, .x = 10.0 })\n"
    "_ = say(\"%g %g\\n\", f64(p.x), f64(p.y))\n"
    "buf: Buf(int, 4)\n"
    "_ = say(\"%d %d %d\\n\", i32(filled(3, .[1, 2, 3])), i32(half(4, .{ 1.0, 2.0 }, Pair(int, u8).{ 1, 201 })), i32(buffer(1, .{ 1.0, 2.0 }, &buf)))\n"
    "_ = say(\"%d %g %d %d\\n\", i32(zero(1, .{ 1.0, 2.0 }, 6)), f64(zero(1, .{ 1.0, 2.0 }, 6.5, 2.5)), i32(sized(1, .{ 1.0, 2.0 })), i32(sized(1, .{ 1.0, 2.0 }, 3)))\n"
    "s: u8 = 3\n"
    "on := s == 3\n"
    "_ = say(\"%d %d %d\\n\", i32(pick(i64(5), if on then 7 else s)), i32(pick(s, 1 << s)), apply(i32(3), c_negate))\n"
    "_ = say(\"%g %g %g\\n\", f64(area(.{ 3.0, 4.0 })), f64(area(.{ 3.0, 4.0 }, 2.0)), f64(area(.{ 5.0, 6.0 }, 2, 3)))\n"
    "_ = say(\"%d %d %d\\n\", i32(has(1, .[1, 2])), i32(has(.[1, 2], .[1, 3])), i32(has(.[1, 2], .[1])))\n"
    "_ = say(\"%d %g %g\\n\", i32(max(Money.{ 5 }, .{ 9 }).cents), f64(max(v, .[0.5, 3.0])[1]), f64(lerp(if on then 1.0 else 2.0, 4.0, 0.5)))\n"
    "_ = say(\"%s %g\\n\", lerp(.{ 1.0, 2.0 }, .{ 3.0, 4.0 }, 0.5).ptr, f64(Vec2(lerp(p, .{ 3.0, 4.0 }, 0.5)).y))\n"
    "turns(.left, true, .[5, 6], p)\n"
    "turns(.right, false, .[5, 6], p)\n"
    "turns(.up, false, .[5, 6], p)\n";

static const char LITERALS_OUT[] =
    "2 4 17\n"
    "4 1 0\n"
    "5 7\n"
    "7 8\n"
    "10 9\n"
    "3 201 4\n"
    "0 2.5 8 3\n"
    "7 8 -3\n"
    "12 24 7\n"
    "1 1 0\n"
    "9 3 2.5\n"
    "own 6.5\n"
    "5 6 9 7 8\n"
    "1 2 9 1 2\n"
    "3 4 9 5 6\n";

static const char FUNCTIONS_MAIN[] =
    "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
    "extern fn qsort(base: [*]int, n: u64, size: u64, compare: extern fn(*int, *int) -> i32)\n"
    "extern fn strlen(s: cstring) -> u64\n"
    "\n"
    "const Unary := fn(int) -> int\n"
    "const Order := extern fn(*int, *int) -> i32\n"
    "\n"
    "struct Body { x: f64, y: f64, vx: f64, vy: f64 }\n"
    "\n"
    "struct Rule {\n"
    "    order: Order,\n"
    "    run: Unary = twice,\n"
    "    undo: ?Unary,\n"
    "    size: ?extern fn(cstring) -> u64,\n"
    "    move: fn(Body, f64) -> Body = fall,\n"
    "}\n"
    "\n"
    "fn twice(x: int) -> int => x * 2\n"
    "export fn thrice(x: int) -> int => x * 3\n"
    "@cold fn rare(x: int) -> int {\n"
    "    _ = say(\"rare %d\\n\", i32(x))\n"
    "    return x - 1\n"
    "}\n"
    "@noinline fn slow(x: int) -> int => x + 100\n"
    "fn up(a: *int, b: *int) -> i32 => i32(a.* > b.*) - i32(a.* < b.*)\n"
    "fn down(a: *int, b: *int) -> i32 => up(b, a)\n"
    "fn fall(b_in: Body, dt: f64) -> Body {\n"
    "    b := b_in\n"
    "    b.vy -= 10.0 * dt\n"
    "    b.y += b.vy * dt\n"
    "    return b\n"
    "}\n"
    "fn slide(b: Body, dt: f64) -> Body => .{ b.x + b.vx * dt, b.y, b.vx * 0.5, b.vy }\n"
    "fn half(x: int) -> !int => if x & 1 != 0 then error.Odd else x / 2\n"
    "fn small(x: ?int, low: f32) -> ?int => if x != nil and f32(x ?? 0) < low then nil else x\n"
    "\n"
    "const RULES := Rule.[\n"
    "    .{ .order = down, .undo = nil, .size = strlen },\n"
    "    .{ .order = up, .run = rare, .undo = thrice, .size = nil, .move = slide },\n"
    "]\n"
    "const OPS := Unary.[twice, thrice, rare, slow]\n"
    "\n"
    "fn pick(k: int) -> Unary => OPS[k]\n"
    "fn made() -> [4]Unary {\n"
    "    t: [4]Unary = .[slow, slow, slow, slow]\n"
    "    for i in 0..4 {\n"
    "        t[i] = pick(3 - i)\n"
    "    }\n"
    "    return t\n"
    "}\n"
    "fn sorted(k: int) -> [5]int {\n"
    "    xs := int.[4, 1, 5, 3, 2]\n"
    "    qsort(xs[0..].ptr, 5, 8, RULES[k].order)\n"
    "    return xs\n"
    "}\n"
    "fn chain(fs: []Unary, x_in: int) -> int {\n"
    "    x := x_in\n"
    "    a, b, c, d, e := x + 1, x + 2, x + 3, x + 4, x + 5\n"
    "    for f in fs {\n"
    "        x = f(x) + a * b - c * d + e\n"
    "    }\n"
    "    return x\n"
    "}\n"
    "\n"
    "const MADE := made()\n"
    "const DOWN := sorted(0)\n"
    "const LENGTH := RULES[0].size!!(\"seven\")\n"
    "current := pick(1)\n"
    "rule := RULES[1]\n"
    "\n"
    "fn swap(k: int) {\n"
    "    current = MADE[k]\n"
    "    rule.undo = if k > 1 then nil else current\n"
    "}\n"
    "\n"
    "_ = say(\"%d %d %d\\n\", i32(MADE[3](5)), i32(MADE[2](5)), i32(MADE[0](5)))\n"
    "_ = say(\"%d %d %d %d\\n\", i32(DOWN[0]), i32(DOWN[4]), i32(sorted(1)[0]), i32(LENGTH))\n"
    "_ = say(\"%d\\n\", i32(chain(OPS[0..], 3)))\n"
    "_ = say(\"%d %d\\n\", i32(current(7)), i32(rule.undo == thrice))\n"
    "swap(0)\n"
    "_ = say(\"%d %d\\n\", i32(current(7)), i32((rule.undo ?? twice)(1)))\n"
    "swap(2)\n"
    "_ = say(\"%d %d\\n\", i32(current(7)), i32((rule.undo ?? twice)(1)))\n"
    "for r in RULES {\n"
    "    b := Body.{ 1.0, 2.0, 3.0, 4.0 }\n"
    "    c := r.move(r.move(b, 0.5), 0.5)\n"
    "    _ = say(\"%d: %g %g %g %g, %g\\n\", i32(r.run(8)), c.x, c.y, c.vx, c.vy, b.x + b.vy)\n"
    "}\n"
    "f: fn(?int, f32) -> ?int = small\n"
    "g: fn(int) -> error!int = half\n"
    "_ = say(\"%d %d %d\\n\", i32(f(3, 2.5) ?? -1), i32(f(2, 2.5) ?? -1), i32(f(nil, 2.5) ?? -1))\n"
    "_ = say(\"%d %d\\n\", i32(g(8) catch -1), i32(g(7) catch e => (if e == error.Odd then -2 else -3)))\n";

static const char FUNCTIONS_OUT[] =
    "10 15 105\n"
    "5 1 1 5\n"
    "rare -38\n"
    "33\n"
    "21 1\n"
    "107 101\n"
    "21 2\n"
    "16: 1 -1.5 3 -6, 5\n"
    "rare 8\n"
    "7: 3.25 2 0.75 4, 5\n"
    "3 -1 -1\n"
    "4 -2\n";

static const char FUNCTIONS_KEPT[] =
    "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
    "extern \"qsort\" fn sort_maybe(base: [*]int, n: u64, size: u64, compare: ?extern fn(*int, *int) -> i32)\n"
    "extern \"bcmp\" fn differ(a: *Box, b: *Box, n: u64) -> i32\n"
    "extern fn strlen(s: cstring) -> u64\n"
    "extern fn labs(x: int) -> int\n"
    "\n"
    "const Order := extern fn(*int, *int) -> i32\n"
    "\n"
    "struct Box { at: ?*int, n: int }\n"
    "\n"
    "struct Hooks { order: Order, size: extern fn(cstring) -> u64, all: []Order }\n"
    "\n"
    "fn up(a: *int, b: *int) -> i32 => i32(a.* > b.*) - i32(a.* < b.*)\n"
    "fn down(a: *int, b: *int) -> i32 => up(b, a)\n"
    "fn near(a: *int, b: *int) -> i32 => up(a, b)\n"
    "fn sorted(order: Order) -> [5]int {\n"
    "    xs := int.[4, 1, 5, 3, 2]\n"
    "    sort_maybe(xs[0..].ptr, 5, 8, order)\n"
    "    return xs\n"
    "}\n"
    "fn orders(k: int) -> [2]Order => if k > 0 then .[down, near] else .[near, down]\n"
    "fn hooks(k: int) -> Hooks {\n"
    "    all: [..]Order = .[]\n"
    "    for i in 0..k {\n"
    "        all.push(if i & 1 == 0 then down else near)\n"
    "    }\n"
    "    return .{ .order = down, .size = strlen, .all = all[0..] }\n"
    "}\n"
    "fn boxes(k: int) -> int {\n"
    "    a := Box.{ nil, k }\n"
    "    b := Box.{ nil, 4 }\n"
    "    return int(differ(&a, &b, sizeof(Box)) != 0)\n"
    "}\n"
    "\n"
    "const FIRST := sorted(down)\n"
    "const ORDERS := orders(1)\n"
    "const HOOKS := hooks(3)\n"
    "const BOXES := boxes(4) * 10 + boxes(5)\n"
    "const SIGNS := (extern fn(int) -> int).[labs, twice]\n"
    "const TWO: [2]int = .[1, 2]\n"
    "const FOUR: [4]int = .[1, 2, 3, 4]\n"
    "\n"
    "fn unknown(f: ?fn([2]int, [4]int) -> [3]i8, g: ?fn([5]i8) -> [6]i8, xs: *[5]i8) -> int {\n"
    "    n := 0\n"
    "    if f != nil { n += int(f(TWO, FOUR)[1]) }\n"
    "    if g != nil { n += int(g(xs.*)[2]) }\n"
    "    return n\n"
    "}\n"
    "fn spread(xs: [2]int, ys: [4]int) -> [3]i8 => .[i8(xs[1]), i8(ys[3] + xs[0]), 9]\n"
    "\n"
    "fn both(c: bool, h: extern fn(cstring) -> u64) -> u64 {\n"
    "    a := if c then strlen else h\n"
    "    b := if c then h else count\n"
    "    return a(\"four\") * 10 + b(\"three\")\n"
    "}\n"
    "fn count(s: cstring) -> u64 => 7\n"
    "fn twice(x: int) -> int => x * 2\n"
    "\n"
    "xs: [5]i8 = 1\n"
    "_ = say(\"%d %d %d\\n\", i32(FIRST[0]), i32(sorted(ORDERS[0])[1]), i32(sorted(ORDERS[1])[1]))\n"
    "_ = say(\"%d %d %d\\n\", i32(sorted(HOOKS.order)[4]), i32(HOOKS.size(\"nine!\")), i32(HOOKS.all.len))\n"
    "for order in HOOKS.all {\n"
    "    _ = say(\"%d \", i32(sorted(order)[0]))\n"
    "}\n"
    "_ = say(\"%d\\n\", i32(BOXES))\n"
    "_ = say(\"%d %d\\n\", i32(unknown(nil, nil, &xs)), i32(unknown(spread, nil, &xs)))\n"
    "_ = say(\"%d %d\\n\", i32(both(true, count)), i32(both(false, strlen)))\n"
    "_ = say(\"%d %d\\n\", i32(SIGNS[0](-3)), i32(SIGNS[1](4)))\n";

static const char FUNCTIONS_KEPT_OUT[] =
    "5 4 2\n"
    "1 5 3\n"
    "5 1 5 1\n"
    "0 5\n"
    "47 47\n"
    "3 8\n";

static const char FUNCTION_LITERALS_MAIN[] =
    "import \"std/meta\"\n"
    "\n"
    "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
    "extern fn qsort(base: *void, n: u64, size: u64, compare: extern fn(*void, *void) -> i32)\n"
    "\n"
    "const Unary := fn(int) -> int\n"
    "\n"
    "struct Button { x: int, on_click: fn(*Button) -> int = fn(b) => b.x * 2 }\n"
    "struct Enemy { hp: int, name: string }\n"
    "struct Order($T: type) { before: fn(T, T) -> bool = fn(a, b) => a < b, n: int }\n"
    "struct Table($K: type, $hash: fn(K) -> u64 = fn(x) => u64(x) * 3) { first: K, last: K }\n"
    "\n"
    "const OPS := (fn(int, int) -> int).[fn(a, b) => a + b, fn(a, b) => a - b]\n"
    "const PICKED: Unary = if OPS.len == 2 then fn(x) => x * 7 else fn(x) => x\n"
    "const FROM_CALL := $adder(5)(7)\n"
    "const UP_TWO := twice(fn(x) => x + 1)\n"
    "\n"
    "hits := 0\n"
    "handler: Unary = fn(x) => x + 100\n"
    "\n"
    "fn show(x: int) { _ = say(\"%lld \", x) }\n"
    "fn line() { _ = say(\"\\n\") }\n"
    "fn apply(f: fn(int, int) -> int, a: int, b: int) -> int => f(a, b)\n"
    "fn each(xs: []$T, $visit: fn(T)) {\n"
    "    for x in xs { visit(x) }\n"
    "}\n"
    "fn mapped(xs: []$T, f: fn(T) -> $U, out: []U) {\n"
    "    for x, i in xs { out[i] = f(x) }\n"
    "}\n"
    "fn sort(xs: []$T, $before: fn(a: T, b: T) -> bool) {\n"
    "    for i in 1..xs.len {\n"
    "        x := xs[i]\n"
    "        j := i\n"
    "        while j > 0 and before(x, xs[j - 1]) {\n"
    "            xs[j] = xs[j - 1]\n"
    "            j -= 1\n"
    "        }\n"
    "        xs[j] = x\n"
    "    }\n"
    "}\n"
    "fn least(xs: []$T, before: fn(T, T) -> bool = fn(a, b) => a < b) -> T {\n"
    "    best := xs[0]\n"
    "    for x in xs {\n"
    "        if before(x, best) { best = x }\n"
    "    }\n"
    "    return best\n"
    "}\n"
    "fn scaled(x: int, $f: ?Unary = nil) -> int {\n"
    "    $if f == nil { return x } else { return f(x) }\n"
    "}\n"
    "fn pick(f: Unary) -> int => f(1)\n"
    "fn pick(f: fn(int, int) -> int) -> int => f(10, 20)\n"
    "fn over(f: extern fn(int) -> int) -> int => f(-3)\n"
    "fn over(f: extern fn(int, int) -> int) -> int => f(3, 4)\n"
    "fn best(f: Unary) -> int => f(3) + 1000\n"
    "fn best(f: extern fn(int) -> int) -> int => f(-3)\n"
    "fn later(f: extern fn(int) -> int, n: int) -> int => f(n)\n"
    "fn later(f: extern fn(int) -> int, n: f32) -> int => f(4)\n"
    "fn checked(f: fn(int) -> error!int) -> int => f(3) catch 0 - 1\n"
    "fn checked(f: Unary) -> int => f(3) + 100\n"
    "fn doubled(x: int) -> int => x * 2\n"
    "fn adder($n: int) -> Unary => fn(x) => x + n\n"
    "fn twice($f: Unary) -> Unary => fn(x) => f(f(x))\n"
    "fn timed(work: fn() -> $R) -> R {\n"
    "    show(hits)\n"
    "    $if R == void { work() } else { return work() }\n"
    "}\n"
    "fn hashed(t: *Table($K, $hash)) -> u64 => hash(t.first) ^ hash(t.last)\n"
    "fn risky(x: int) -> !int {\n"
    "    if x > 3 { return error.TooBig }\n"
    "    return x * 2\n"
    "}\n"
    "fn tried(f: fn(int) -> error.{ TooBig }!int, x: int) -> int => f(x) catch 0 - 1\n"
    "fn total(xs: []int, f: Unary) -> int {\n"
    "    sum := 0\n"
    "    for x in xs { sum += f(x) }\n"
    "    return sum\n"
    "}\n"
    "fn summed(xs: code, e: code) -> code {\n"
    "    return $code(total($xs, fn(x) => $e))\n"
    "}\n"
    "fn rows(n: int) -> code {\n"
    "    return $code {\n"
    "        $for i in 0..n {\n"
    "            $(\"row_\", i): Unary = fn(x) => x * $i\n"
    "            show($(meta.ident(\"row_\", i))(10))\n"
    "        }\n"
    "    }\n"
    "}\n"
    "\n"
    "fn values(k: int) {\n"
    "    f: Unary = if k > 1 then fn(x) => x * 10 else fn(x) => x + 100\n"
    "    g := fn(x: int) -> int {\n"
    "        h := fn(y: int) => y + 1\n"
    "        return h(x) * h(x + 1)\n"
    "    }\n"
    "    m: ?Unary = nil\n"
    "    b := Button.{ .x = 21 }\n"
    "    show(f(k) + g(2) + (m ?? fn(x) => x - 1)(8))\n"
    "    show((b.on_click)(&b) + (fn(x: int) => x * x)(9))\n"
    "    show(OPS[k & 1](6, 7) + PICKED(2) + FROM_CALL + UP_TWO(40) + handler(1))\n"
    "    handler = fn(x) => x + 300\n"
    "    show(handler(1))\n"
    "    $for n in 1..=3 {\n"
    "        scale: Unary = fn(x) => x * n\n"
    "        show(scale(5))\n"
    "    }\n"
    "    $rows(3)\n"
    "    line()\n"
    "}\n"
    "fn calls(xs: []int, enemies: []Enemy) {\n"
    "    halves: [4]f32 = 0\n"
    "    mapped(xs, fn(x) => f32(x) / 2.0, halves[0..])\n"
    "    _ = say(\"%.1f %.1f \", f64(halves[0]), f64(halves[1]))\n"
    "    xs.sort(fn(a, b) => a < b)\n"
    "    each(xs, fn(x) => show(x))\n"
    "    sort(enemies, fn(a, b) => a.hp > b.hp)\n"
    "    each(enemies, fn(e) { hits += e.hp })\n"
    "    show(hits * 10 + int(enemies[0].name.len))\n"
    "    show(least(xs) * 100 + least(xs, fn(a, b) => a > b))\n"
    "    show(int(least(enemies, fn(a, b) => a.name.len < b.name.len).name.len))\n"
    "    show(scaled(4) + scaled(4, fn(x) => x * 1000) + pick(fn(x) => x + 1) + pick(fn(x, y) => x * y))\n"
    "    line()\n"
    "}\n"
    "\n"
    "_ = say(\"%lld %lld\\n\", apply(fn(a, b) => a + b, 3, 4), apply(fn(a, b) { return a * b }, 3, 4))\n"
    "values(1)\n"
    "values(2)\n"
    "xs := int.[5, 3, 9, 1]\n"
    "enemies := Enemy.[.{ 3, \"three\" }, .{ 1, \"one\" }, .{ 7, \"seven\" }]\n"
    "calls(xs[0..], enemies[0..])\n"
    "timed(fn() => line())\n"
    "timed(fn() { hits += 1 })\n"
    "show(timed(fn() => hits + 5))\n"
    "order := Order(int).{ .n = 1 }\n"
    "other := Order(Enemy).{ .n = 1, .before = fn(a, b) => a.hp < b.hp }\n"
    "show(int(order.before(1, 2)) * 10 + int(other.before(enemies[0], enemies[1])))\n"
    "table := Table(int).{ 5, 9 }\n"
    "bytes := Table(string, fn(s) => u64(s.len)).{ \"four\", \"eleven\" }\n"
    "show(int(hashed(&table)) * 100 + int(hashed(&bytes)))\n"
    "show(tried(fn(x) => risky(x), 2) * 100 + tried(fn(x) => risky(x), 5))\n"
    "show(tried(fn(x) {\n"
    "    y := try risky(x)\n"
    "    return y + 1\n"
    "}, 3))\n"
    "show($summed($code(xs[0..]), $code(x * x)))\n"
    "line()\n"
    "small := i32.[5, 3, 9, 1]\n"
    "qsort(&small, 4, 4, fn(a, b) => bitcast(*i32, a).* - bitcast(*i32, b).*)\n"
    "each(small[0..], fn(x) => show(int(x)))\n"
    "line()\n"
    "show(over(doubled) + over(fn(x) => x * 5) * 100 + over(fn(x, y) => x * y) * 10000)\n"
    "show(best(doubled) + best(fn(x: int) => x * 5) * 10000)\n"
    "show(later(doubled, 7) + later(doubled, 7.0) * 100)\n"
    "show(checked(risky) + checked(doubled) * 10 + checked(fn(x: int) => risky(x + 1)) * 10000)\n"
    "line()\n";

static const char FUNCTION_LITERALS_OUT[] =
    "7 12\n"
    "120 123 168 301 5 10 15 0 10 20 \n"
    "39 123 382 301 5 10 15 0 10 20 \n"
    "2.5 1.5 1 3 5 9 115 109 3 4206 \n"
    "11 \n"
    "11 12 17 10 2002 399 7 116 \n"
    "1 3 5 9 \n"
    "118494 10151006 814 -8934 \n";

static const char CAPTURED_LOCALS_MAIN[] =
    "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
    "\n"
    "struct Vec { x: f32; y: f32; z: f32 }\n"
    "struct Item { at: Vec; hp: int; next: ?*Item }\n"
    "struct Flags: u16 { on: bool; level: u7; kind: u8 }\n"
    "struct Big { a: int; b: int; c: int; d: [3]int }\n"
    "union Bits { whole: u32; part: [2]u16 }\n"
    "enum Kind { small, large }\n"
    "\n"
    "fn each(n: int, $body: fn(i: int) -> void) {\n"
    "    for i in 0..n {\n"
    "        body(i)\n"
    "    }\n"
    "}\n"
    "\n"
    "fn attempt(n: int, $body: fn(i: int) -> error.{ Odd, Large }!int) -> error.{ Odd, Large }!int {\n"
    "    sum := 0\n"
    "    for i in 0..n {\n"
    "        sum += try body(i)\n"
    "    }\n"
    "    return sum\n"
    "}\n"
    "\n"
    "fn count(n: int, $test: fn(i: int) -> bool) -> int {\n"
    "    total := 0\n"
    "    for i in 0..n {\n"
    "        if test(i) { total += 1 }\n"
    "    }\n"
    "    return total\n"
    "}\n"
    "\n"
    "fn once($f: fn() -> $T) -> T => f()\n"
    "\n"
    "fn every(xs: []int, $f: fn(x: int) -> void) {\n"
    "    for x in xs {\n"
    "        f(x)\n"
    "    }\n"
    "}\n"
    "\n"
    "fn twice(body: code) -> code {\n"
    "    return $code {\n"
    "        $body\n"
    "        $body\n"
    "    }\n"
    "}\n"
    "\n"
    "fn counted(xs: code, n: code) -> code {\n"
    "    return $code {\n"
    "        {\n"
    "            seen := 0\n"
    "            every($xs, fn(item) {\n"
    "                seen += 1\n"
    "                $n = $n + item\n"
    "            })\n"
    "            $n = $n + 100 * seen\n"
    "        }\n"
    "    }\n"
    "}\n"
    "\n"
    "fn sort(items: []$T, $less: fn(a: T, b: T) -> bool) {\n"
    "    for i in 1..items.len {\n"
    "        k := i\n"
    "        while k > 0 and less(items[k], items[k - 1]) {\n"
    "            t := items[k]\n"
    "            items[k] = items[k - 1]\n"
    "            items[k - 1] = t\n"
    "            k -= 1\n"
    "        }\n"
    "    }\n"
    "}\n"
    "\n"
    "fn split(x: int) -> (q: int, r: int) { return x / 10, x % 10 }\n"
    "fn double(x: int) -> int => x * 2\n"
    "fn triple(x: int) -> int => x * 3\n"
    "\n"
    "fn swap(a: *int, b: *int) {\n"
    "    t := a.*\n"
    "    a.* = b.*\n"
    "    b.* = t\n"
    "}\n"
    "\n"
    "fn targets() {\n"
    "    a := 1\n"
    "    b := 2\n"
    "    each(3, fn(i) { a, b = b, a + i })\n"
    "    _ = say(\"swap %lld %lld\\n\", a, b)\n"
    "    each(3, fn(i) { a, b = split(a * 7 + i) })\n"
    "    _ = say(\"split %lld %lld\\n\", a, b)\n"
    "    each(3, fn(i) { swap(&a, &b); a += 1 })\n"
    "    _ = say(\"address %lld %lld\\n\", a, b)\n"
    "    o: ?int = nil\n"
    "    each(3, fn(i) { o ?\?= i + 10; b += o })\n"
    "    _ = say(\"or else %lld %lld\\n\", o ?? -1, b)\n"
    "    p: ?*int = nil\n"
    "    each(3, fn(i) { p ?\?= &a; p.* += i })\n"
    "    _ = say(\"or else pointer %lld\\n\", a)\n"
    "}\n"
    "\n"
    "fn operators() {\n"
    "    n: u8 = 250\n"
    "    f: f32 = 1.5\n"
    "    k := Kind.small\n"
    "    flag := false\n"
    "    wide: i128 = 1\n"
    "    each(4, fn(i) {\n"
    "        n +%= 3\n"
    "        f *= 2.0\n"
    "        k = if i == 2 then .large else .small\n"
    "        flag = !flag\n"
    "        wide <<= 20\n"
    "        wide |= 1\n"
    "        n ^= 5\n"
    "    })\n"
    "    _ = say(\"%d %f %d %d %lld\\n\", i32(n), f64(f), i32(k), if flag then i32(1) else i32(0), i64(wide >> 40))\n"
    "}\n"
    "\n"
    "fn aggregates() {\n"
    "    v := Vec.{ 1.0, 2.0, 3.0 }\n"
    "    w := Flags.{ .on = false, .level = 3, .kind = 9 }\n"
    "    u: Bits = undefined\n"
    "    u.whole = 0x10002\n"
    "    grid: [3][2]int = undefined\n"
    "    grid[0] = .[ 1, 2 ]\n"
    "    grid[1] = .[ 3, 4 ]\n"
    "    grid[2] = .[ 5, 6 ]\n"
    "    four: [4]f32 = .[ 1.0, 2.0, 3.0, 4.0 ]\n"
    "    each(3, fn(i) {\n"
    "        v.y += f32(i)\n"
    "        v = v * 2.0\n"
    "        w.level += 2\n"
    "        w.on = !w.on\n"
    "        u.part[0] += 1\n"
    "        grid[i][1] += grid[2 - i][0]\n"
    "        four += four\n"
    "        row := &grid[i]\n"
    "        row[0] += 1\n"
    "    })\n"
    "    _ = say(\"%f %f %f\\n\", f64(v.x), f64(v.y), f64(v.z))\n"
    "    _ = say(\"%d %d %d %u\\n\", i32(w.level), if w.on then i32(1) else i32(0), i32(w.kind), u.whole)\n"
    "    _ = say(\"%lld %lld %lld %lld %lld %lld %f\\n\", grid[0][0], grid[0][1], grid[1][0], grid[1][1], grid[2][0], grid[2][1], f64(four[3]))\n"
    "}\n"
    "\n"
    "fn lists() {\n"
    "    list: [..]int\n"
    "    defer list.free()\n"
    "    rows: @soa [..]Item\n"
    "    defer rows.free()\n"
    "    name: string = \"abc\"\n"
    "    each(5, fn(i) {\n"
    "        list.push(i * i)\n"
    "        rows.push(.{ .at = .{ f32(i), 0.0, 0.0 }, .hp = i, .next = nil })\n"
    "        rows[i / 2].hp += 10\n"
    "        if list.len > 3 { name = name[1..] }\n"
    "    })\n"
    "    view := rows[1..4]\n"
    "    total := 0\n"
    "    each(3, fn(i) {\n"
    "        view[i].hp *= 2\n"
    "        total += view[i].hp\n"
    "        for x in list { total += x }\n"
    "    })\n"
    "    _ = say(\"%lld %lld %lld %lld\\n\", list.len, rows.len, total, name.len)\n"
    "}\n"
    "\n"
    "fn failing() -> error.{ Odd, Large }!int {\n"
    "    seen := 0\n"
    "    last: ?int = nil\n"
    "    got := attempt(4, fn(i) {\n"
    "        defer seen += 1\n"
    "        if last != nil and last > 1 { return error.Large }\n"
    "        last = i\n"
    "        return i * 2\n"
    "    }) catch e => (if e == error.Large then 5 else 6)\n"
    "    _ = say(\"failing %lld %lld %lld\\n\", got, seen, last ?? -1)\n"
    "    more := try attempt(2, fn(i) {\n"
    "        x := try attempt(i, fn(j) { seen += 100; return j })\n"
    "        return x + seen\n"
    "    })\n"
    "    _ = say(\"more %lld %lld\\n\", more, seen)\n"
    "    return try attempt(3, fn(i) { seen += 1; if i == 1 { return error.Odd }; return seen })\n"
    "}\n"
    "\n"
    "fn generic(xs: []$T, start: T, $K: int) -> T {\n"
    "    best := start\n"
    "    seen: [K]T = undefined\n"
    "    each(min(xs.len, K), fn(i) {\n"
    "        seen[i] = xs[i]\n"
    "        if xs[i] > best { best = xs[i] }\n"
    "    })\n"
    "    return best + seen[K - 1]\n"
    "}\n"
    "\n"
    "fn values(f: fn(int) -> int, $g: fn(x: int) -> int) -> int {\n"
    "    h := f\n"
    "    sum := 0\n"
    "    each(4, fn(i) {\n"
    "        sum += h(i) + g(i)\n"
    "        if i == 1 { h = double }\n"
    "    })\n"
    "    return sum\n"
    "}\n"
    "\n"
    "fn deferred(n: int) -> int {\n"
    "    total := 0\n"
    "    p: ?int = nil\n"
    "    defer _ = say(\"deferred %lld %lld\\n\", total, p ?? -1)\n"
    "    defer each(3, fn(i) { total += i; p = total })\n"
    "    for k in 0..3 {\n"
    "        defer each(2, fn(i) { total *= 2; if p != nil { p += i } })\n"
    "        if k == n { return total }\n"
    "        total += k + 1\n"
    "    }\n"
    "    return total\n"
    "}\n"
    "\n"
    "fn named(n: int) -> (sum: int, most: int) {\n"
    "    each(n, fn(i) { sum += i * 3 % 7; most = max(most, i * 3 % 7) })\n"
    "    if n > 4 { return }\n"
    "    each(n, fn(i) { most += 1 })\n"
    "    return\n"
    "}\n"
    "\n"
    "fn conditions(n: int) -> int {\n"
    "    limit := 0\n"
    "    while count(n, fn(i) => i > limit) > 2 {\n"
    "        limit += 1\n"
    "    }\n"
    "    steps := 0\n"
    "    for i in 0..count(n, fn(i) => i < limit) {\n"
    "        steps += i\n"
    "    }\n"
    "    pick := if count(n, fn(i) => i == limit) == 1 then once(fn() => limit * 100) else once(fn() => -limit)\n"
    "    pick += switch count(n, fn(i) => i <= limit) {\n"
    "        1 => once(fn() => steps)\n"
    "        2, 3 => once(fn() => steps * 2)\n"
    "        _ => 7\n"
    "    }\n"
    "    if count(n, fn(i) => i > limit) > 0 and count(n, fn(i) => i < steps) > 0 { pick += 5 }\n"
    "    return pick + steps\n"
    "}\n"
    "\n"
    "fn pointers(n: int) -> int {\n"
    "    a := 1\n"
    "    b := 2\n"
    "    p := &a\n"
    "    each(n, fn(i) {\n"
    "        p.* += i\n"
    "        p = if p == &a then &b else &a\n"
    "    })\n"
    "    return a * 100 + b\n"
    "}\n"
    "\n"
    "fn placed(xs: []int) {\n"
    "    n := 0\n"
    "    $twice($code { every(xs, fn(x) { n += x }) })\n"
    "    _ = say(\"%lld\\n\", n)\n"
    "    $counted($code(xs), $code(n))\n"
    "    _ = say(\"%lld\\n\", n)\n"
    "    $for k in int.[10, 20] {\n"
    "        every(xs, fn(x) { n += x * k })\n"
    "        every(xs, fn(x) { n += x * $k })\n"
    "    }\n"
    "    _ = say(\"%lld\\n\", n)\n"
    "    every(xs, fn(x) {\n"
    "        $twice($code { n += x })\n"
    "        $for k in int.[1, 2] {\n"
    "            n -= k\n"
    "        }\n"
    "    })\n"
    "    _ = say(\"%lld\\n\", n)\n"
    "    every(xs, fn(x) {\n"
    "        $counted($code(xs), $code(n))\n"
    "    })\n"
    "    _ = say(\"%lld\\n\", n)\n"
    "}\n"
    "\n"
    "fn work(seed: int) -> int {\n"
    "    xs := int.[3, 1, 2]\n"
    "    rank := int.[0, 30, 10, 20]\n"
    "    n := seed\n"
    "    q: ?Vec = nil\n"
    "    c: ?int = nil\n"
    "    s := \"abc\"\n"
    "    g := Big.{ 1, 2, 3, int.[4, 5, 6] }\n"
    "    sort(xs[0..], fn(a, b) => rank[a] < rank[b])\n"
    "    every(xs[0..], fn(x) {\n"
    "        n = n * 10 + x\n"
    "        q = Vec.{ f32(x), 1.0, 2.0 }\n"
    "        c = (c ?? 0) + x\n"
    "        s = s[1..]\n"
    "        g.d[x - 1] += n\n"
    "        g.a += s.len\n"
    "    })\n"
    "    if q != nil and c != nil {\n"
    "        every(xs[0..], fn(x) { n += int(q.x) + c })\n"
    "    }\n"
    "    return n * 1000 + g.a * 100 + g.d[0] + g.d[1] + g.d[2] + (c ?? 0)\n"
    "}\n"
    "\n"
    "const W := work(4)\n"
    "\n"
    "targets()\n"
    "operators()\n"
    "aggregates()\n"
    "lists()\n"
    "_ = say(\"%lld\\n\", failing() catch e => (if e == error.Odd then -1 else -2))\n"
    "_ = say(\"%lld %f\\n\", generic(int.[ 3, 9, 4 ], 5, 2), f64(generic(f32.[ 3.0, 9.0, 4.0 ], 5.0, 3)))\n"
    "_ = say(\"%lld\\n\", values(triple, double))\n"
    "_ = say(\"%lld %lld %lld\\n\", deferred(0), deferred(1), deferred(9))\n"
    "for n in 0..6 {\n"
    "    s, m := named(n)\n"
    "    _ = say(\"%lld %lld %lld\\n\", s, m, conditions(n))\n"
    "}\n"
    "_ = say(\"%lld\\n\", pointers(5))\n"
    "_ = say(\"%lld %lld\\n\", W, work(4) - W)\n"
    "\n"
    "xs := int.[1, 2, 3]\n"
    "placed(xs[0..])\n"
    "total := 0\n"
    "$twice($code { every(xs[0..], fn(x) { total += x }) })\n"
    "$counted($code(xs[0..]), $code(total))\n"
    "if total > 0 {\n"
    "    local := 1\n"
    "    $twice($code { every(xs[0..], fn(x) { local += x }) })\n"
    "    $counted($code(xs[0..]), $code(local))\n"
    "    _ = say(\"%lld %lld\\n\", total, local)\n"
    "}\n";

static const char CAPTURED_LOCALS_OUT[] =
    "swap 3 3\n"
    "split 0 9\n"
    "address 11 1\n"
    "or else 10 31\n"
    "or else pointer 14\n"
    "2 24.000000 0 0 1099512676353\n"
    "8.000000 24.000000 24.000000\n"
    "9 1 9 65541\n"
    "2 7 4 7 6 8 32.000000\n"
    "5 5 162 1\n"
    "failing 5 4 2\n"
    "more 108 104\n"
    "-1\n"
    "18 13.000000\n"
    "25\n"
    "deferred 3 3\n"
    "deferred 19 19\n"
    "deferred 111 111\n"
    "0 4 108\n"
    "0 0 7\n"
    "0 1 0\n"
    "3 5 0\n"
    "9 9 0\n"
    "11 10 100\n"
    "16 6 208\n"
    "706\n"
    "4257117 0\n"
    "12\n"
    "318\n"
    "678\n"
    "681\n"
    "1599\n"
    "318 319\n";

static const char SHARED_LOCALS_MAIN[] =
    "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
    "struct Node { v: int, next: ?*Node }\n"
    "struct Small { x: int, y: int }\n"
    "struct Big { x: int, y: int, more: [4]int }\n"
    "struct Wide { a: int, b: int, c: int }\n"
    "struct Empty {}\n"
    "kept: ?*Node = nil\n"
    "held: ?*?*Node = nil\n"
    "seen: ?*int = nil\n"
    "fn twice($f: fn(i: int) -> void) { f(1); f(2) }\n"
    "fn both($f: fn(i: int) -> void, $g: fn(i: int) -> void) { f(1); g(1); f(2); g(2) }\n"
    "fn run($f: fn() -> int) -> int => f()\n"
    "fn keep(p: *Node) { kept = p }\n"
    "fn change() { if kept != nil { kept.v += 10; kept.next = nil } }\n"
    "fn bump(n: *Node, by: int) { n.v += by }\n"
    "fn hold(p: *?*Node) { held = p }\n"
    "fn note(p: *int) { seen = p }\n"
    "fn look() -> int => if held != nil and held.* != nil then held.*.v else -1\n"
    "fn show() -> int => if seen != nil then seen.* else -1\n"
    "fn held_by(n: code) -> code => $code { hold(&$n) }\n"
    "\n"
    "fn two(a: Big, b: int) -> int => a.x * 10 + b\n"
    "fn duo(a: Small, b: int) -> int => a.x * 10 + b\n"
    "fn opt(a: ?Small, b: int) -> int => (if a != nil then a.x else 7) * 10 + b\n"
    "fn wide(a: ?Big, b: int) -> int => (if a != nil then a.x else 7) * 10 + b\n"
    "fn earlier() {\n"
    "    w: Big = .{ .x = 1, .y = 2, .more = .[0, 0, 0, 0] }\n"
    "    s := Small.{ 1, 2 }\n"
    "    o: ?Small = Small.{ 1, 2 }\n"
    "    q: ?Big = w\n"
    "    a := two(w, run(fn() { w.x = 5; return 1 }))\n"
    "    b := duo(s, run(fn() { s.x = 5; return 1 }))\n"
    "    c := opt(o, run(fn() { o = nil; return 1 }))\n"
    "    d := wide(q, run(fn() { q = nil; return 1 }))\n"
    "    _ = say(\"%lld %lld %lld %lld\\n\", a, b, c, d)\n"
    "    o = Small.{ 1, 2 }\n"
    "    q = w\n"
    "    if o != nil and q != nil {\n"
    "        a = duo(o, run(fn() { o = nil; return 1 }))\n"
    "        b = two(q, run(fn() { q = nil; return 1 }))\n"
    "    }\n"
    "    _ = say(\"%lld %lld %d\\n\", a, b, o == nil and q == nil)\n"
    "}\n"
    "\n"
    "fn kept_address(first: *Node, second: *Node) -> int {\n"
    "    p: ?*Node = first\n"
    "    twice(fn(i) { $held_by($code(p)) })\n"
    "    p = second\n"
    "    return look()\n"
    "}\n"
    "fn placed() -> code {\n"
    "    inner := $code { twice(fn(x) { k += 1; r = r * 10 + show() }) }\n"
    "    return $code {\n"
    "        k := 5\n"
    "        r := 0\n"
    "        for j in 0..3 {\n"
    "            $inner\n"
    "            note(&k)\n"
    "        }\n"
    "        _ = say(\"%lld\\n\", r)\n"
    "    }\n"
    "}\n"
    "\n"
    "fn checked(start: ?Node) -> int {\n"
    "    s := start\n"
    "    n := 0\n"
    "    if s != nil {\n"
    "        twice(fn(i) {\n"
    "            twice(fn(j) { s.v += j; n = n * 10 + s.v })\n"
    "            s.bump(1)\n"
    "        })\n"
    "        both(fn(i) { s.v += 2 }, fn(i) { t := s; n = n * 10 + t.v })\n"
    "        n = n * 100 + s.v\n"
    "    }\n"
    "    return n\n"
    "}\n"
    "fn payload(first: ?Node) -> int {\n"
    "    s := first\n"
    "    n := 0\n"
    "    if s != nil {\n"
    "        keep(&s!!)\n"
    "        change()\n"
    "        twice(fn(i) { change(); n = n * 100 + s.v })\n"
    "        twice(fn(i) { s!! = Node.{ i, nil }; n = n * 100 + s.v; change(); n = n * 100 + s.v })\n"
    "        n = n * 100 + s.v\n"
    "    }\n"
    "    return n\n"
    "}\n"
    "fn kept_inside(first: ?Node) -> int {\n"
    "    s := first\n"
    "    n := 0\n"
    "    if s != nil {\n"
    "        twice(fn(i) { keep(&s!!); change(); n = n * 100 + s.v })\n"
    "        change()\n"
    "        n = n * 100 + s.v\n"
    "    }\n"
    "    return n\n"
    "}\n"
    "fn values(w: Wide, k: Wide) -> int {\n"
    "    u := w\n"
    "    u.b = 7\n"
    "    n := 0\n"
    "    twice(fn(i) { n = n * 10 + u.a + u.b * i + k.c })\n"
    "    return n\n"
    "}\n"
    "fn empties() -> int {\n"
    "    e := Empty.{}\n"
    "    m: ?Empty = e\n"
    "    k: ?Empty = nil\n"
    "    n := 0\n"
    "    twice(fn(i) { x := e; y := x; if m != nil { n += 10 }; if k == nil { n += 100; k = e } else { n += 1000 } })\n"
    "    twice(fn(i) { m = nil; if m == nil { n += 10000 } })\n"
    "    return n\n"
    "}\n"
    "fn beside(a: ?Wide, $f: fn() -> void) -> int {\n"
    "    f()\n"
    "    return if a != nil then a.a else 0\n"
    "}\n"
    "fn after($f: fn() -> void, a: ?Wide) -> int {\n"
    "    f()\n"
    "    return if a != nil then a.a else 0\n"
    "}\n"
    "fn lent() -> int {\n"
    "    w: ?Wide = Wide.{ 1, 2, 3 }\n"
    "    a := beside(w, fn() { if w != nil { w.a += 10 } })\n"
    "    b := after(fn() { if w != nil { w.a += 10 } }, w)\n"
    "    return (a * 100 + b) * 100 + (if w != nil then w.a else 0)\n"
    "}\n"
    "fn shows() -> code => $code { if w != nil { note(&w.a) } }\n"
    "fn before() -> int {\n"
    "    w: ?Wide = Wide.{ 1, 2, 3 }\n"
    "    $shows()\n"
    "    n := 0\n"
    "    twice(fn(i) {\n"
    "        if seen != nil { seen.* += 1 }\n"
    "        if w != nil { n = n * 10 + w.a }\n"
    "    })\n"
    "    return n\n"
    "}\n"
    "fn renew() -> code => $code { w = Wide.{ 5, 0, 0 } }\n"
    "fn renewed() -> int {\n"
    "    w := Wide.{ 1, 2, 3 }\n"
    "    twice(fn(i) {\n"
    "        w.a += 1\n"
    "        if i == 1 { $renew() }\n"
    "    })\n"
    "    return w.a\n"
    "}\n"
    "fn increase(x: code) -> code => $code { $x += 1 }\n"
    "fn increase_twice(x: code) -> code => $code {\n"
    "    $increase($code($x))\n"
    "    $increase($code($x))\n"
    "}\n"
    "fn through() -> code => $code {\n"
    "    total := 0\n"
    "    twice(fn(i) { $increase_twice($code(total)) })\n"
    "    _ = say(\"%lld\\n\", total)\n"
    "}\n"
    "fn all($f: fn(x: Wide) -> void, xs: ..Wide) { for x in xs { f(x) } }\n"
    "fn rest() -> int {\n"
    "    v := Wide.{ 1, 2, 3 }\n"
    "    w := Wide.{ 7, 2, 3 }\n"
    "    n := 0\n"
    "    all(fn(x) { y := w.a; n += x.a * y }, v, w, pick: { w = Wide.{ 100, 0, 0 }; break pick Wide.{ 5, 0, 0 } })\n"
    "    return n\n"
    "}\n"
    "fn grown(n: int) -> type {\n"
    "    k := n\n"
    "    t: type = u8\n"
    "    twice(fn(i) { k += 1; t = struct { items: [k]int } })\n"
    "    return t\n"
    "}\n"
    "fn longer(n: int) -> type {\n"
    "    t: type = u8\n"
    "    twice(fn(i) { t = struct { items: [n + i]int, more: [n]u8 } })\n"
    "    return t\n"
    "}\n"
    "const GROWN := $grown(3)\n"
    "const LONGER := $longer(8)\n"
    "fn go() {\n"
    "    a := Node.{ 1, nil }\n"
    "    b := Node.{ 2, nil }\n"
    "    earlier()\n"
    "    _ = say(\"%lld\\n\", kept_address(&a, &b))\n"
    "    $placed()\n"
    "    _ = say(\"%lld %lld\\n\", checked(a), checked(nil))\n"
    "    _ = say(\"%lld %lld\\n\", payload(a), kept_inside(a))\n"
    "    kept = nil\n"
    "    _ = say(\"%lld %lld\\n\", values(.{ 1, 2, 3 }, .{ 4, 5, 6 }), empties())\n"
    "    _ = say(\"%lld %lld %lld\\n\", lent(), before(), renewed())\n"
    "    $through()\n"
    "    _ = say(\"%lld %lld %lld\\n\", rest(), sizeof(GROWN), sizeof(LONGER))\n"
    "}\n"
    "go()\n";

static const char SHARED_LOCALS_OUT[] =
    "11 11 11 11\n"
    "11 51 1\n"
    "2\n"
    "-100989\n"
    "24692313 0\n"
    "21310111021212 112131\n"
    "161 21120\n"
    "11121 23 6\n"
    "4\n"
    "1300 40 88\n";

static const char MATH_H_MAIN[] =
    "extern fn printf(format: cstring, ..) -> i32\n"
    "\n"
    "const math := import \"math.h\"\n"
    "const lib := import \"stdlib.h\"\n"
    "\n"
    "fn lerp(a: int, b: int) -> int => a * 100 + b\n"
    "\n"
    "v := f32.[4.0, 9.0]\n"
    "_ = printf(\"%.3f %.3f %.1f %d %d\\n\", math.pow(2.0, 0.5), pow(2.0, 0.5), math.sqrt(v[1]), lib.abs(-3), abs(-4))\n"
    "_ = printf(\"%.1f %.1f %d %.1f %d\\n\", v.sqrt().y, math.fmax(1.0, 2.0), int(math.floor(2.5)) + lerp(1, 2), lerp(1.0, 2.0, 0.5), max(v.dot(.[1.0, 2.0]), 1.0) == 22.0)\n";

static const char MATH_H_OUT[] = "1.414 1.414 3.0 3 4\n3.0 2.0 104 1.5 1\n";

static const char MATH_H_WRONG[] =
    "const math := import \"math.h\"\n"
    "\n"
    "v := f32.[4.0, 9.0]\n"
    "a := math.sqrt(v)\n"
    "b := math.pow(v, .[1.0, 2.0])\n";

static const char RELEASE_FAST_MAIN[] =
    "extern fn putchar(c: i32) -> i32\n"
    "extern fn atoi(s: [*]u8) -> i32\n"
    "\n"
    "fn put_number(n: int) {\n"
    "    digits: [20]u8\n"
    "    k := 0\n"
    "    m := u64(n)\n"
    "    while true {\n"
    "        digits[k] = u8(48 + m % 10)\n"
    "        k += 1\n"
    "        m = m / 10\n"
    "        if m == 0 { break }\n"
    "    }\n"
    "    while k > 0 {\n"
    "        k -= 1\n"
    "        _ = putchar(i32(digits[k]))\n"
    "    }\n"
    "    _ = putchar(10)\n"
    "}\n"
    "\n"
    "export fn main(argc: i32, argv: [*][*]u8) -> i32 {\n"
    "    a := int(atoi(argv[1]))\n"
    "    b := int(atoi(argv[2]))\n"
    "    put_number(rf_wrap(a, b))\n"
    "    put_number(rf_shift(a, b))\n"
    "    put_number(rf_convert(a, b))\n"
    "    put_number(rf_enum(a, b))\n"
    "    put_number(rf_div(a, b))\n"
    "    put_number(rf_assert(a, b))\n"
    "    put_number(rf_checked(a, b))\n"
    "    put_number(rf_float(a, b))\n"
    "    put_number(rf_lanes(a, b))\n"
    "    return argc\n"
    "}\n";

static const char SHAPES_H[] =
    "#include <stdio.h>\n"
    "#include <stdlib.h>\n"
    "#include <unistd.h>\n"
    "\n"
    "typedef struct sh_point { int x, y; } sh_point;\n"
    "typedef struct { float w, h; } sh_size;\n"
    "struct sh_rect { sh_point origin; sh_size size; };\n"
    "typedef union { int i; float f; unsigned char bytes[4]; } sh_bits;\n"
    "typedef enum { SH_RED, SH_GREEN = 5, SH_BLUE } sh_color;\n"
    "enum sh_flags { SH_A = 1 << 0, SH_B = 1 << 3, SH_ALL = SH_A | SH_B, SH_BIG = 0x80000000u };\n"
    "enum { SH_NEG = -2, SH_POS = sizeof(struct sh_rect) };\n"
    "struct sh_node { struct sh_node *next; int in; struct { short a; char tag[3]; } inner; sh_color color; };\n"
    "typedef struct sh_opaque sh_opaque;\n"
    "typedef int sh_2d;\n"
    "struct sh_stat { int n; };\n"
    "int sh_stat(struct sh_stat *s);\n"
    "int sh_next(void);\n"
    "int sh_must(const sh_point *_Nonnull p);\n"
    "typedef struct { const char *word; int (*say)(const char *); } sh_table;\n"
    "typedef struct { int mark[2]; } sh_marks;\n"
    "typedef struct { int *mark; } sh_mark;\n"
    "enum { where = 7 };\n"
    "typedef int type;\n"
    "static const unsigned long long SH_LIMIT = 1ULL << 33;\n"
    "static const int SH_LOW = -3, SH_STEP = 1 << 4;\n"
    "static const float SH_QUARTER = 0.25f;\n"
    "static int sh_counter = 1;\n"
    "#define SH_HANDLE(n) typedef struct sh_handle_##n *sh_handle_##n;\n"
    "#define SH_FIVE(n) SH_HANDLE(n##0) SH_HANDLE(n##1) SH_HANDLE(n##2) SH_HANDLE(n##3) SH_HANDLE(n##4)\n"
    "SH_FIVE(1) SH_FIVE(2) SH_FIVE(3) SH_FIVE(4) SH_FIVE(5) SH_FIVE(6) SH_FIVE(7) SH_FIVE(8) SH_FIVE(9)\n"
    "SH_FIVE(11) SH_FIVE(12) SH_FIVE(13) SH_FIVE(14) SH_FIVE(15) SH_FIVE(16) SH_FIVE(17) SH_FIVE(18) SH_FIVE(19)\n"
    "#define SH_OPEN if (SH_MAX(\n"
    "#define SH_COUNT 42\n"
    "#define SH_next 9\n"
    "#define SH_MASK 0x80u\n"
    "#define SH_WIDE (1ULL << 40)\n"
    "#define SH_NAME \"sh\" \"apes\\x21\"\n"
    "#define SH_HALF 0.5f\n"
    "#define SH_SCALE (SH_COUNT / 16.0)\n"
    "#define SH_BYTE ((unsigned char)300)\n"
    "#define SH_SAY puts\n"
    "#define SH_PAIR sh_point\n"
    "#define sh_version 3\n"
    "#define SH_AREA(r) ((r).w * (r).h)\n"
    "#define SH_GONE SH_GONE_renamed\n"
    "#define SH_CALL sh_next()\n"
    "#define SH_TEMP 1\n"
    "#undef SH_TEMP\n"
    "#define SH_LARGER SH_MAX\n"
    "#define SH_LENGTH SH_LEN\n"
    "#define SH_RGB(r, g, b) (((r) << 16) | ((g) << 8) | (b))\n"
    "#define SH_MAX(a, b) ((a) > (b) ? (a) : (b))\n"
    "#define SH_IS_SET(f, b) (((f) & (b)) != 0)\n"
    "#define SH_PUT(s) puts(s)\n"
    "#define SH_SHOW(s) printf(\"<%s>\\n\", (s))\n"
    "#define SH_CLAMP(x, lo, hi) ((x) < (lo) ? (lo) : (x) > (hi) ? (hi) : (x))\n"
    "#define SH_DROP(x) ((void)0)\n"
    "#define SH_HAS(x) __has_builtin(x)\n"
    "#define SH_HAS_BOTH(x, y) (SH_HAS(x) && SH_HAS(y))\n"
    "#define SH_STR(x) #x\n"
    "#define SH_LOG(...) printf(__VA_ARGS__)\n"
    "#define SH_SWAP(a, b) do { int t = a; a = b; b = t; } while (0)\n"
    "#define SH_BUMP(x) ((x)++)\n"
    "#define SH_AS(t, x) ((t)(x))\n"
    "#define SH_LEN(a) (sizeof(a) / sizeof((a)[0]))\n"
    "#define SH_PAIRS(a, b) a, b\n"
    "#define SH_MARK(m) ((m)->mark)\n"
    "#define SH_FIELD(p, field) ((p)->field.next)\n"
    "#define SH_KIND_OF(p, tag) (((struct tag *)(p))->kind)\n"
    "#define SH_MUST(n) (sh_must(NULL) + (n))\n"
    "#define SH_NIL ((void *)0)\n"
    "#define SH_NO_NODE ((struct sh_node *)0)\n"
    "#define SH_FLUSH() fflush(NULL)\n"
    "#define SH_NEXT_IN(n) ((n)->next->in)\n"
    "#define SH_TAG(n, i) ((n)->inner.tag[i])\n"
    "#define SH_BYTES(p) ((const unsigned char *)(p))\n"
    "#define SH_WORD(p) (*(int *)(p))\n"
    "#define SH_READ16(b) ((*(b) << 8) | *((b) + 1))\n"
    "#define SH_SET(x) (!!(x))\n"
    "#define SH_UNUSED(x) ((void)(x))\n"
    "#define SH_BOTH(s, t) (puts(s), puts(t))\n"
    "#define SH_IN_OR(n) ((n)->in ? (n)->in : 5)\n"
    "#define SH_LINK(n, m) ((n)->next = (m))\n"
    "#define SH_CUT(n) ((n)->next = NULL)\n"
    "#define SH_MOVE(p, d) ((p)->x += (d), (p)->y -= (d))\n"
    "#define SH_TAKE(p) ((p)->x++)\n"
    "#define SH_TELL(t) ((t)->say((t)->word))\n"
    "#define SH_SUM_64(a0, a1, a2, a3, a4, a5, a6, a7, b0, b1, b2, b3, b4, b5, b6, b7, c0, c1, c2, c3, c4, c5, c6, c7, d0, d1, d2, d3, d4, d5, d6, d7, e0, e1, e2, e3, e4, e5, e6, e7, f0, f1, f2, f3, f4, f5, f6, f7, g0, g1, g2, g3, g4, g5, g6, g7, h0, h1, h2, h3, h4, h5, h6, h7) \\\n"
    "    (a0 + a1 + a2 + a3 + a4 + a5 + a6 + a7 + b0 + b1 + b2 + b3 + b4 + b5 + b6 + b7 + c0 + c1 + c2 + c3 + c4 + c5 + c6 + c7 + d0 + d1 + d2 + d3 + d4 + d5 + d6 + d7 + e0 + e1 + e2 + e3 + e4 + e5 + e6 + e7 + f0 + f1 + f2 + f3 + f4 + f5 + f6 + f7 + g0 + g1 + g2 + g3 + g4 + g5 + g6 + g7 + h0 + h1 + h2 + h3 + h4 + h5 + h6 + h7)\n"
    "#define SH_DEEP_8(x) -(-(-(-(-(-(-(-(x))))))))\n"
    "#define SH_DEEP_32(x) SH_DEEP_8(SH_DEEP_8(SH_DEEP_8(SH_DEEP_8(x))))\n"
    "#define SH_DEEP_96(x) SH_DEEP_32(SH_DEEP_32(SH_DEEP_32(x)))\n";

#define SHAPES_IMPORT "const sh := import(\"shapes.h\", .prefix = \"sh_\")\n"

static const char SHAPES_NAMED[] =
    "import \"std/c\"\n"
    "fn strip(name: string, kind: c.Kind) -> string => c.strip(name, \"sh_\")\n"
    "const sh := import(\"shapes.h\", .name = strip)\n";

static const char SHAPES[] =
    SHAPES_IMPORT
    "\n"
    "const RED := sh.SH_RGB(255, 0, 0)\n"
    "fn compare(a: ?*void, b: ?*void) -> i32 {\n"
    "    x := bitcast(*i32, a!!).*\n"
    "    y := bitcast(*i32, b!!).*\n"
    "    return if x < y then -1 else if x > y then 1 else 0\n"
    "}\n"
    "\n"
    "fn say(s: ?cstring) -> i32 {\n"
    "    return sh.puts(s!!)\n"
    "}\n"
    "\n"
    "fn none(o: ?*sh.opaque) -> bool {\n"
    "    return o == nil\n"
    "}\n"
    "\n"
    "p := sh.point.{ .x = 3, .y = 4 }\n"
    "r := sh.rect.{ .origin = p, .size = .{ .w = 1.5, .h = 2.5 } }\n"
    "b := sh.bits.{ .i = 0x01020304 }\n"
    "n := sh.node.{ .in_ = 7, .inner = .{ .a = 9 }, .color = sh.SH_GREEN }\n"
    "d: sh.sh_2d = 2\n"
    "_ = sh.printf(\"%d %d %d %d\\n\", r.origin.x, r.origin.y, i32(sizeof(sh.rect)), i32(sizeof(sh.node)))\n"
    "_ = sh.printf(\"%d %d %d %d %u %d\\n\", i32(sh.SH_BLUE), i32(sh.SH_ALL), i32(sh.SH_NEG), i32(sh.SH_POS), u32(sh.SH_BIG), i32(b.bytes[0]))\n"
    "_ = sh.printf(\"%d %d %d %d %d\\n\", n.in_, i32(n.inner.a), i32(n.color), i32(none(nil)), sh.optind + d)\n"
    "xs := i32.[5, 3, 9, 1, 7]\n"
    "sh.qsort(&xs, 5, 4, compare)\n"
    "_ = sh.printf(\"%d %d %d %d %d\\n\", xs[0], xs[1], xs[2], xs[3], xs[4])\n"
    "w: u8 = sh.SH_COUNT\n"
    "o: sh.SH_PAIR = .{ .x = 5, .y = 6 }\n"
    "_ = sh.printf(\"%d %u %llu %.3f %.3f %d %d %d\\n\", i32(w), sh.SH_MASK, sh.SH_WIDE, f64(sh.SH_HALF), sh.SH_SCALE, i32(sh.SH_BYTE), i32(sh.version), o.y)\n"
    "_ = sh.printf(\"%d %d %.1f %u %d %d\\n\", RED, sh.SH_RGB(1, 2, 3), sh.SH_LARGER(3, 2.5), sh.SH_MAX(-1, u32(1)), sh.SH_MAX(u8(200), -1), i32(sh.SH_IS_SET(5, 4)))\n"
    "_ = sh.SH_SAY(sh.SH_NAME)\n"
    "_ = sh.SH_PUT(\"put\")\n"
    "_ = sh.SH_SHOW(\"shown\")\n"
    "_ = sh.fputs(\"out\\n\", sh.stdout!!)\n"
    "\n"
    "m := sh.node.{ .in_ = 8, .next = &n }\n"
    "n.inner.tag[1] = 200\n"
    "sh.SH_LINK(&n, &m)\n"
    "bytes := u8.[1, 2]\n"
    "_ = sh.printf(\"%d %d %d %d %d %d\\n\", i32(sh.SH_AREA(r.size)), sh.SH_NEXT_IN(&n), i32(sh.SH_TAG(&n, 1)), i32(sh.SH_BYTES(&m.in_)!!.*), sh.SH_WORD(&n.in_), sh.SH_READ16(bytes[0..].ptr))\n"
    "sh.SH_CUT(&n)\n"
    "sh.SH_MOVE(&p, 2)\n"
    "took := sh.SH_TAKE(&p)\n"
    "_ = sh.printf(\"%d %d %d %d %d\\n\", took, p.x, p.y, i32(n.next == sh.SH_NO_NODE), sh.SH_IN_OR(&n))\n"
    "table := sh.table.{ .word = \"told\", .say = say }\n"
    "_ = sh.SH_TELL(&table)\n"
    "_ = sh.SH_BOTH(\"one\", \"two\")\n"
    "sh.SH_UNUSED(table)\n"
    "sh.SH_DROP(p.x == 5)\n"
    "_ = sh.SH_FLUSH()\n"
    "_ = sh.printf(\"%d %.1f\\n\", sh.SH_CLAMP(9, 0, 5), sh.SH_CLAMP(0.5, 1, 3))\n"
    "handle: sh.handle_184 = sh.SH_NIL\n"
    "k: sh.type = sh.where\n"
    "_ = sh.printf(\"%d %d %d %llu %d %d %.2f\\n\", i32(handle == nil), i32(sh.SH_SET(5)), k, sh.SH_LIMIT, sh.SH_LOW, sh.SH_STEP, f64(sh.SH_QUARTER))\n"
    "sh.counter += sh.SH_STEP\n"
    "_ = sh.printf(\"%d %d %d\\n\", sh.counter, sh.SH_DEEP_32(5), sh.SH_SUM_64(1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1))\n"
    "\n"
    "o = (o + p) * 2 - .{ 1, 1 }\n"
    "r.size = sh.size([2]f32(r.size) + 1.0)\n"
    "r.origin -= 1\n"
    "_ = sh.printf(\"%d %d %.1f %.1f %d %d %.1f\\n\", o.x, o.y, r.size.w, r.size.h, r.origin.y, i32(o == .{ 21, 15 }), sh.SH_AREA(sh.size([2]f32(r.size) * 2.0)))\n";

static const char SHAPES_OUT[] = "3 4 16 24\n6 9 -2 16 2147483648 4\n7 9 5 1 3\n1 3 5 7 9\n42 128 1099511627776 0.500 2.625 44 3 6\n16711680 66051 3.0 4294967295 200 1\nshapes!\nput\n<shown>\nout\n3 8 200 8 7 258\n5 6 2 1 7\ntold\none\ntwo\n5 1.0\n1 1 7 8589934592 -3 16 0.25\n17 5 64\n21 15 2.5 3.5 3 1 35.0\n";

static const char AREA[] =
    "const sh := import(\"shapes.h\", .prefix = \"sh_\")\n"
    "\n"
    "fn area(r: sh.rect) -> f32 {\n"
    "    return r.size.w * r.size.h\n"
    "}\n";

static const char AREA_MAIN[] =
    "const sh := import(\"shapes.h\", .prefix = \"sh_\")\n"
    "const ct := import \"count.h\"\n"
    "\n"
    "r := sh.rect.{ .size = .{ .w = 2.0, .h = 4.0 } }\n"
    "_ = sh.printf(\"%d %d\\n\", i32(area(r)), i32(ct.SH_COUNT))\n";

static const char NAMES[] =
    "const sh := import(\"shapes.h\", .prefix = .[\"sh_\", \"SH_\"])\n"
    "const old := import(\"shapes.h\", .prefix = \"sh_\")\n"
    "\n"
    "s := sh.struct_sh_stat.{ .n = sh.COUNT }\n"
    "f: sh.flags = sh.ALL\n"
    "_ = sh.printf(\"%d %d %d %d %d %d\\n\", s.n, i32(f), sh.RGB(1, 2, 3), i32(sizeof(sh.rect)), i32(old.SH_COUNT), i32(sh.SH_next))\n";

static const char RENAMED[] =
    "import \"std/c\"\n"
    "\n"
    "struct Row { from: string, to: string }\n"
    "const ROWS := Row.[.{ \"puts\", \"print\" }, .{ \"SH_COUNT\", \"fn\" }, .{ \"FILE\", \"\" }]\n"
    "\n"
    "fn lower(b: u8) -> u8 => if b in 'A'..='Z' then b + 32 else b\n"
    "\n"
    "fn rename(name: string, kind: c.Kind) -> string {\n"
    "    for r in ROWS {\n"
    "        if name == r.from {\n"
    "            return r.to\n"
    "        }\n"
    "    }\n"
    "    s := c.strip(name, \"sh_\", \"SH_\")\n"
    "    if s.len == name.len or !(kind in .{.function, .variable}) {\n"
    "        return s\n"
    "    }\n"
    "    out := c_malloc(u64(s.len))!!\n"
    "    for b, i in s {\n"
    "        out[i] = lower(b)\n"
    "    }\n"
    "    return out[0..s.len]\n"
    "}\n"
    "\n"
    "extern fn malloc(n: u64) -> ?[*]u8\n"
    "fn c_malloc(n: u64) -> ?[*]u8 => malloc(n)\n"
    "\n"
    "$if true {\n"
    "    fn bare(name: string, kind: c.Kind) => if kind == .constant then name else \"\"\n"
    "}\n"
    "\n"
    "const sh := import(\"shapes.h\", .name = rename)\n"
    "const all := import(\"shapes.h\", .name = bare)\n"
    "\n"
    "s := sh.struct_sh_stat.{ .n = sh.fn_ }\n"
    "p := sh.point.{ .x = 3, .y = 4 }\n"
    "_ = sh.print(\"renamed\")\n"
    "t := c.strip(\"SDL_Init\", \"SDL_\", \"S\")\n"
    "k: c.Kind = .variable\n"
    "_ = sh.printf(\"%.*s %d %d %d %d %d %d\\n\", i32(t.len), t.ptr, s.n, p.y, sh.rgb(0, 1, 2), i32(sh.GREEN), i32(all.SH_BLUE), i32(k))\n";

static const char NO_IMPORT[] = "p := sh.point.{ .x = 1 }\n";

static const char TWO_IMPORTS[] =
    "const sh := import(\"shapes.h\", .prefix = \"sh_\")\n"
    "const ct := import \"count.h\"\n"
    "_ = sh.printf(\"%d %d\\n\", i32(sh.SH_COUNT), i32(ct.SH_COUNT))\n";

static const char RECORDS_H[] =
    "#include <stdarg.h>\n"
    "#include <stdio.h>\n"
    "\n"
    "struct bits { unsigned a : 3; int b : 5; unsigned c : 24; };\n"
    "struct small { signed char x; unsigned char lone : 5, two : 2; short y; };\n"
    "struct any { int kind; union { int i; float f; struct { short lo, hi; }; }; struct { int q; } named[2]; };\n"
    "struct mixed { char x; unsigned a : 3, b : 9; short y; _Bool on : 1; long long far : 40; double d; };\n"
    "struct gap { unsigned a : 3; unsigned : 5; unsigned c : 4; };\n"
    "struct __attribute__((packed)) tight { char a; int b; short c; };\n"
    "struct lined { _Alignas(16) float v[4]; int n; };\n"
    "struct middle { char a; int b __attribute__((aligned(8))); char c; };\n"
    "struct held { int n; long double d; va_list ap; void (*log)(const char *, va_list); };\n"
    "#pragma pack(push, 1)\n"
    "struct one { char a; int b; struct bits c; };\n"
    "#pragma pack(push, 2)\n"
    "struct two { char a; int b; };\n"
    "#pragma pack(pop)\n"
    "struct last { char a; short b; int list[]; };\n"
    "#pragma pack(pop)\n"
    "union both { char c[5]; int i; double d; unsigned a : 3; };\n"
    "typedef struct { float x, y, z, w; } wide __attribute__((aligned(16)));\n"
    "struct taken { int pad_0; char a; _Alignas(8) char b; struct { int x, pad_1; }; char unused_2; short y : 9; };\n"
    "typedef union { struct { float x, y, z, w; }; struct { float r, g, b, a; }; float v[4]; } vec4;\n"
    "typedef struct { float x, y; } uneven __attribute__((aligned(16)));\n"
    "struct over { _Alignas(64) int x; };\n"
    "typedef struct shut shut;\n"
    "typedef struct { struct { int q; } at; } nest;\n"
    "\n"
    "struct bits make_bits(int a, int b, int c);\n"
    "int sum_bits(struct bits s);\n"
    "struct small make_small(int x, int lone, int y);\n"
    "int sum_small(struct small s);\n"
    "struct any make_any(int lo, int hi);\n"
    "int sum_any(struct any s);\n"
    "int sum_mixed(struct mixed s);\n"
    "void show_mixed(const struct mixed *s);\n"
    "void show_tight(const struct tight *t, const struct middle *m, const struct lined *l, const struct gap *g);\n"
    "void show_packed(const struct one *o, const struct two *t, const struct last *n);\n"
    "int take_tight(struct tight t);\n"
    "int take_wide(wide w);\n"
    "__int128 take_long(__int128 n);\n"
    "shut *next_shut(shut *s);\n"
    "int count_over(struct over list[4]);\n"
    "int nest_at(const nest *n);\n"
    "vec4 twice(vec4 v);\n"
    "#define LONE(s) ((s)->lone)\n"
    "#define SET_LONE(s, v) ((s)->lone = (v))\n"
    "#define ANY_SUM(a) ((a).lo - (a).hi * 2 + (a).named[1].q)\n"
    "#define FAR_ON(m) ((m)->far > 0 ? (m)->on : !(m)->on)\n"
    "#define HELD_AP(h) ((h)->ap)\n"
    "inline int half_of(int x) { return x / 2; }\n"
    "int third_of(int x) { return x / 3; }\n";

static const char RECORDS_C[] =
    "#include \"records.h\"\n"
    "\n"
    "extern int half_of(int x);\n"
    "struct bits make_bits(int a, int b, int c) { return (struct bits){ a, b, c }; }\n"
    "int sum_bits(struct bits s) { return s.a + s.b + s.c; }\n"
    "struct small make_small(int x, int lone, int y) { return (struct small){ x, lone, 1, y }; }\n"
    "int sum_small(struct small s) { return s.x + s.lone + s.two + s.y; }\n"
    "struct any make_any(int lo, int hi) { return (struct any){ .kind = 1, .lo = lo, .hi = hi, .named = { { 30 }, { 40 } } }; }\n"
    "int sum_any(struct any s) { return s.kind + s.lo + s.hi + s.named[0].q + s.named[1].q; }\n"
    "int nest_at(const nest *n) { return n->at.q * 2; }\n"
    "int sum_mixed(struct mixed s) { return s.x + s.a + s.b + s.y + s.on + (int)s.far + (int)s.d; }\n"
    "vec4 twice(vec4 v) { for (int i = 0; i < 4; i++) v.v[i] *= 2; return v; }\n"
    "void show_mixed(const struct mixed *s) { printf(\"%d %d %d %d %d %lld %.1f\\n\", s->x, s->a, s->b, s->y, s->on, (long long)s->far, s->d); }\n"
    "void show_tight(const struct tight *t, const struct middle *m, const struct lined *l, const struct gap *g) { printf(\"%d %d %d %d %d %d %.1f %d %d %d\\n\", t->a, t->b, t->c, m->a, m->b, m->c, l->v[3], l->n, g->a, g->c); }\n"
    "void show_packed(const struct one *o, const struct two *t, const struct last *n) { printf(\"%d %d %d %d %d %d %d\\n\", o->a, o->b, o->c.b, t->a, t->b, n->b, n->list[0]); }\n";

static const char RECORDS[] =
    "import \"std/mem\"\n"
    "const r := import \"records.h\"\n"
    "\n"
    "b := r.make_bits(5, -3, 70000)\n"
    "b.a += 2\n"
    "s := r.make_small(-7, 30, 900)\n"
    "s.lone -= 1\n"
    "a := r.make_any(3, 4)\n"
    "a.hi = 5\n"
    "a.named[1].q += 1\n"
    "_ = r.printf(\"%d %d %d %d %d %d\\n\", i32(b.a), i32(b.b), i32(b.c), r.sum_bits(b), r.sum_small(s), r.sum_any(a))\n"
    "\n"
    "m := r.mixed.{ .x = 1, .y = -2, .pad_0 = .[0xFF, 0xF], .d = 4.5, .far = 6 }\n"
    "m.on = true\n"
    "m.far -= 11\n"
    "r.show_mixed(&m)\n"
    "_ = r.printf(\"%d\\n\", r.sum_mixed(m))\n"
    "\n"
    "t := r.tight.{ .a = 1 }\n"
    "mem.unaligned_store(t.b[0..].ptr, i32(-70000))\n"
    "mem.unaligned_store(t.c[0..].ptr, i16(-3))\n"
    "d := r.middle.{ .a = 4, .b = 5, .c = 6 }\n"
    "l := r.lined.{ .v = .[1, 2, 3, 4.5], .n = 9 }\n"
    "g := r.gap.{ .a = 7, .c = 15 }\n"
    "r.show_tight(&t, &d, &l, &g)\n"
    "\n"
    "o := r.one.{ .a = 10 }\n"
    "mem.unaligned_store(o.b[0..].ptr, i32(11))\n"
    "mem.unaligned_store(o.c[0..].ptr, bitcast(u32, r.bits.{ .a = 1, .b = -12 }))\n"
    "w := r.two.{ .a = 13 }\n"
    "mem.unaligned_store(w.b[0..].ptr, i32(14))\n"
    "xs: [2]i32 = .[0x0F000500, 0x10]\n"
    "r.show_packed(&o, &w, bitcast(*r.last, &xs))\n"
    "_ = r.printf(\"%d %d %d\\n\", i32(sizeof(r.last)), i32(sizeof(r.taken)), i32(mem.unaligned_load(i32, t.b[0..].ptr)))\n"
    "n := r.nest.{ .at = .{ .q = 21 } }\n"
    "_ = r.printf(\"%d %d %d\\n\", r.half_of(84), r.third_of(126), r.nest_at(&n))\n"
    "_ = r.printf(\"%d %d %d\\n\", r.LONE(&s), r.ANY_SUM(a), i32(r.FAR_ON(&m)))\n"
    "v := r.twice(.{ .x = 1.5, .y = 2, .w = -4 })\n"
    "_ = r.printf(\"%.1f %.1f %.1f %.1f\\n\", f64(v.r), f64(v.v[1]), f64(v.z), f64(v.a))\n";

static const char RECORDS_OUT[] = "7 -3 70000 70004 923 80\n1 7 511 -2 1 -5 4.5\n517\n1 -70000 -3 4 5 6 4.5 9 7 15\n10 11 -12 13 14 5 4111\n3 24 -70000\n42 42 42\n29 34 0\n3.0 4.0 0.0 -8.0\n";

static const char BODIES_H[] =
    "#include <math.h>\n"
    "#include <stdbool.h>\n"
    "#include <stddef.h>\n"
    "#include <stdint.h>\n"
    "#include <stdio.h>\n"
    "#include <string.h>\n"
    "\n"
    "typedef struct { float x, y; } bd_vec;\n"
    "typedef struct { unsigned char r, g, b, a; } bd_color;\n"
    "typedef struct bd_item { int id; struct bd_item *next; struct { short lo, hi; } part; } bd_item;\n"
    "struct bd_flags { unsigned kind : 3; int level : 6; unsigned size : 23; };\n"
    "typedef enum { BD_IDLE, BD_WALK = 4, BD_RUN } bd_state;\n"
    "typedef int (*bd_step)(int);\n"
    "\n"
    "#define BD_RED (bd_color){ 230, 41, 55, 255 }\n"
    "#define BD_ORIGIN (bd_vec){ 0 }\n"
    "#define BD_FAR (2.0f * bd_units)\n"
    "#define BD_FIRST_ID(n) (&(n)->part)->lo\n"
    "static const int bd_primes[] = { 2, 3, 5, 7, 11 };\n"
    "static const bd_vec bd_corners[2] = { { 1.0f, 2.0f }, { -0.5f } };\n"
    "#define BD_CORNER_X(i) (bd_corners[i].x * 2)\n"
    "static const char bd_digits[] = \"0123456789abcdef\";\n"
    "static float bd_units = 1.5f;\n"
    "static int bd_count;\n"
    "\n"
    "static inline int bd_square(int x) { return x * x; }\n"
    "static int bd_twice(int x) { return x + x; }\n"
    "static int bd_hidden_sum(const int *xs, int n) { int sum = 0; for (int i = 0; i < n; i++) sum += xs[i]; return sum; }\n"
    "static inline int bd_sum(const int *xs, int n) { return n > 0 ? bd_hidden_sum(xs, n) : -1; }\n"
    "static inline float bd_dot(bd_vec a, bd_vec b) { return a.x * b.x + a.y * b.y; }\n"
    "static inline int bd_first_byte(bd_item *n, unsigned char *at, int most) { int sum = 0; for (int i = 0; i < most; i++) { sum = sum * 3 + n->id; *at = (unsigned char)(i + 1); } return sum; }\n"
    "static inline int bd_each_byte(bd_item *n, unsigned char *at, int most) { int sum = 0; for (int i = 0; i < most; i++) { sum = sum * 3 + n->id; at[i & 1] = (unsigned char)(i + 1); } return sum; }\n"
    "static inline bd_vec bd_scaled(bd_vec v, float by) { v.x *= by; v.y *= by; return v; }\n"
    "static inline float bd_reach(void) { bd_units += 0.5f; return BD_FAR; }\n"
    "static inline int bd_tick(void) { static int ticks = 10; bd_count++; return ticks += 2; }\n"
    "static inline int bd_ticks(void) { return bd_count; }\n"
    "\n"
    "static inline int bd_words(const char *text)\n"
    "{\n"
    "    int n = 0;\n"
    "    bool in = false;\n"
    "    for (; *text; text++) {\n"
    "        if (*text == ' ' || *text == '\\t') { in = false; continue; }\n"
    "        if (!in) n++;\n"
    "        in = true;\n"
    "    }\n"
    "    return n;\n"
    "}\n"
    "\n"
    "static inline unsigned bd_hash(const char *text)\n"
    "{\n"
    "    unsigned h = 2166136261u;\n"
    "    while (*text) h = (h ^ (unsigned char)*text++) * 16777619u;\n"
    "    return h;\n"
    "}\n"
    "\n"
    "static inline int bd_push(bd_item *list, bd_item *item)\n"
    "{\n"
    "    if (!list) return 0;\n"
    "    item->next = list->next;\n"
    "    list->next = item;\n"
    "    int n = 0;\n"
    "    for (bd_item *i = list->next; i != NULL; i = i->next) n++;\n"
    "    return n;\n"
    "}\n"
    "\n"
    "static inline int bd_kind(int c)\n"
    "{\n"
    "    switch (c) {\n"
    "    case '0': case '1': case '2': return 1;\n"
    "    case 'a': { int type = c - 90; if (type > 6) break; return type; }\n"
    "    case -1: return -1;\n"
    "    default:\n"
    "        if (c > 1000) return 3;\n"
    "        break;\n"
    "    }\n"
    "    return 2;\n"
    "}\n"
    "\n"
    "static inline int bd_state_name(bd_state s, char *out)\n"
    "{\n"
    "    const char *fn = \"?\";\n"
    "    switch (s) {\n"
    "    case BD_IDLE: fn = \"idle\"; break;\n"
    "    case BD_WALK: fn = \"walk\"; break;\n"
    "    case BD_RUN: fn = \"run\"; break;\n"
    "    }\n"
    "    int len = 0;\n"
    "    do out[len] = fn[len]; while (fn[len++]);\n"
    "    return len - 1;\n"
    "}\n"
    "\n"
    "static inline int bd_order(int *xs, int n)\n"
    "{\n"
    "    int swaps = 0;\n"
    "    for (int i = 1; i < n; i++) {\n"
    "        int x = xs[i], j = i;\n"
    "        while (j > 0 && xs[j - 1] > x) { xs[j] = xs[j - 1]; j--; swaps++; }\n"
    "        xs[j] = x;\n"
    "    }\n"
    "    return swaps;\n"
    "}\n"
    "\n"
    "static inline int bd_store(int *a, int i)\n"
    "{\n"
    "    a[i++] = 3;\n"
    "    a[a[0] & 3] = a[1] = 7;\n"
    "    int k = (a[a[2] & 3] = 2) + a[0];\n"
    "    return k * 100 + i;\n"
    "}\n"
    "\n"
    "static inline int bd_apply(bd_step f, int x) { return f ? f(x) : -1; }\n"
    "static inline int bd_pick(bool up, int x) { bd_step f = up ? bd_square : bd_twice; return f(x) + bd_apply(NULL, 0); }\n"
    "\n"
    "static inline int bd_checks(bd_item *a, bd_item *b, const int *xs, bd_step f)\n"
    "{\n"
    "    bd_item *p, *q, *n = a;\n"
    "    if (!a || !b || !xs || !f) return -1;\n"
    "    int sum = 0;\n"
    "    while (n) { sum += n->id; n = n->next; }\n"
    "    sum += (a->id > b->id ? a : b)->id * 10;\n"
    "    if ((p = q = a) != NULL) sum += (p = b)->id * 100;\n"
    "    if ((bd_item *)(void *)(sum > 9 ? a : b) == NULL) return 0;\n"
    "    const int *at = xs, *here = at++;\n"
    "    if (*at++ == 3) sum++;\n"
    "    bd_step g = f;\n"
    "    sum += g(({ const int *last = at; last; })[0]) + *here;\n"
    "    return sum * 10 + *++at + (n == NULL);\n"
    "}\n"
    "\n"
    "static inline unsigned bd_pack(struct bd_flags *f, int by)\n"
    "{\n"
    "    f->kind += 9;\n"
    "    f->level = f->level * 2 - by;\n"
    "    f->size |= 1u << 20;\n"
    "    return f->kind * 1000 + f->level + (f->size >> 20);\n"
    "}\n"
    "\n"
    "static inline int bd_mixed(short s, signed char c, unsigned u, long long w)\n"
    "{\n"
    "    int n = 0;\n"
    "    n += s >= 255u;\n"
    "    n += (c < u) << 1;\n"
    "    n += (s < w) << 2;\n"
    "    n += ((unsigned char)c > 200) << 3;\n"
    "    n += ((short)(w * 7) < 0) << 4;\n"
    "    n += (u - 1 > u) << 5;\n"
    "    n += (~c & 0xff) << 6;\n"
    "    return n;\n"
    "}\n"
    "\n"
    "static inline double bd_reals(float x, double y)\n"
    "{\n"
    "    double part = x > 1 ? 0.1 : 0.2;\n"
    "    if (isnan(y) || isinf(y)) return signbit(y) ? -1 : 1;\n"
    "    return y * (x < 0 ? 0.25 : 0.5) + part - part + (int)(x * 4) / 4.0;\n"
    "}\n"
    "\n"
    "static inline float bd_bits(float x) { uint32_t u; memcpy(&u, &x, sizeof u); u ^= 0x80000000u; memcpy(&x, &u, 4); return x; }\n"
    "\n"
    "static inline int bd_ends(const short *xs, int n)\n"
    "{\n"
    "    const short *it = xs, *end = &xs[n];\n"
    "    int sum = 0;\n"
    "    while (it < end) sum += *it++;\n"
    "    return sum * 10 + (int)(end - xs);\n"
    "}\n"
    "\n"
    "static inline unsigned bd_word_at(const void *bytes, int at)\n"
    "{\n"
    "    const unsigned char *b = (const unsigned char *)bytes + at;\n"
    "    return b[0] | b[1] << 8 | b[2] << 16 | (unsigned)b[3] << 24;\n"
    "}\n"
    "\n"
    "static inline size_t bd_sizes(void)\n"
    "{\n"
    "    struct { char c; double d; } *p = NULL;\n"
    "    return sizeof \"text\" * 1000 + sizeof(*p) * 10 + offsetof(bd_item, part.hi) % 10;\n"
    "}\n"
    "\n"
    "#define BD_MAX(a, b) ({ __typeof__(a) a_ = (a); __typeof__(b) b_ = (b); a_ > b_ ? a_ : b_; })\n"
    "static inline int bd_most(int a, int b, int c) { return BD_MAX(BD_MAX(a, b), c); }\n"
    "\n"
    "static inline int bd_loops(int n)\n"
    "{\n"
    "    int i, j, total = 0;\n"
    "    for (i = 0, j = n; i < j; i++, j--) {\n"
    "        if (i == 2) continue;\n"
    "        for (;;) {\n"
    "            if (total % 3 == 0) { total += 2; break; }\n"
    "            switch (total & 1) { case 0: total++; continue; default: break; }\n"
    "            total += i;\n"
    "            if (total > 50) return total;\n"
    "            total -= total % 3;\n"
    "        }\n"
    "    }\n"
    "    do { total--; if (total == 7) break; } while (total > 5);\n"
    "    return total;\n"
    "}\n"
    "\n"
    "struct bd_link { struct bd_link *prev, *next; };\n"
    "static inline int bd_ring(int n)\n"
    "{\n"
    "    struct bd_link head = { &head, &head };\n"
    "    struct bd_link links[4];\n"
    "    for (int i = 0; i < n && i < 4; i++) {\n"
    "        links[i] = (struct bd_link){ head.prev, &head };\n"
    "        head.prev->next = &links[i];\n"
    "        head.prev = &links[i];\n"
    "    }\n"
    "    int count = 0;\n"
    "    for (struct bd_link *l = head.next; l != &head; l = l->next) count++;\n"
    "    return count;\n"
    "}\n"
    "\n"
    "static inline int bd_text(char *out, int value)\n"
    "{\n"
    "    char tmp[12], *p = tmp + sizeof tmp;\n"
    "    unsigned u = value < 0 ? 0u - (unsigned)value : (unsigned)value;\n"
    "    do *--p = bd_digits[u % 10]; while (u /= 10);\n"
    "    if (value < 0) *--p = '-';\n"
    "    int len = (int)(tmp + sizeof tmp - p);\n"
    "    memcpy(out, p, len);\n"
    "    out[len] = 0;\n"
    "    return len;\n"
    "}\n"
    "\n"
    "static inline int bd_jumps(int n) { if (n < 0) goto out; n *= 2; out: return n; }\n"
    "static inline int bd_falls(int n) { switch (n) { case 0: n++; case 1: n++; } return n; }\n"
    "static inline int bd_watches(volatile int *p) { return *p; }\n"
    "static inline int bd_calls_jumps(int n) { return bd_jumps(n) + 1; }\n"
    "static inline int bd_wide(long double x) { return x < 0; }\n"
    "static inline int bd_never(double x, int n)\n"
    "{\n"
    "    if (sizeof(x) == 4)\n"
    "        return bd_wide(x) + bd_jumps(n);\n"
    "    return sizeof(x) == sizeof(double) ? n + (1 || bd_jumps(n)) : bd_wide((long double)x);\n"
    "}\n"
    "static inline double bd_shades(int n, unsigned char b, double y)\n"
    "{\n"
    "    b += n & 1 ? (n & 2 ? 1 : 151) : (n & 4 ? 165 : 3);\n"
    "    return y * (n & 1 ? (n & 2 ? 0.1 : 0.2) : (n & 4 ? 0.7 : 1e39)) + b;\n"
    "}\n"
    "static inline int bd_log(const char *format, ...) { return format[0]; }\n"
    "static int *bd_where = &bd_count;\n"
    "static inline int bd_reads_where(void) { return *bd_where; }\n"
    "struct bd_one { int only[1]; };\n"
    "struct bd_counter { unsigned wide : 31; unsigned low : 3; };\n"
    "#define BD_LIMIT 40\n"
    "static inline int bd_only(struct bd_one o) { o.only[0] += 2; return o.only[0] * 3; }\n"
    "static inline int bd_folds(int n)\n"
    "{\n"
    "    switch (38) { case -1: return 1; case 38: n += 5; break; default: return 3; }\n"
    "    bd_step f = 0 ? bd_square : bd_twice;\n"
    "    return f(n) + (1 ? n : bd_square(n)) + (BD_LIMIT ? 100 : 0) - -(n > 0 ? 7 : 9);\n"
    "}\n"
    "static inline int bd_wraps(struct bd_counter c)\n"
    "{\n"
    "    int below = 9, over = ++c.wide == 0x80000000u;\n"
    "    int past = c.low++ - below > 0;\n"
    "    c.low += 2.9f;\n"
    "    c.low -= (unsigned char)200;\n"
    "    return over * 100 + past * 10 + c.low;\n"
    "}\n"
    "static inline int bd_moves(int *a, int n)\n"
    "{\n"
    "    int kept = a[a[0] & 3] = --n;\n"
    "    a[1] = a[a[1] & 3] = 2;\n"
    "    a[a[2] & 1] += 40;\n"
    "    return kept * 1000 + a[0] * 100 + a[1] * 10 + a[2];\n"
    "}\n"
    "static inline int bd_arms(int n, unsigned u, unsigned long long w)\n"
    "{\n"
    "    w += (unsigned long long)(n ? -7 : 32u);\n"
    "    return (int)(w >> 32) + (n ? 1 : 2) * (n ? 3 : 4) + ((n ? 0 : -5) == (n ? 6 : 4) - n) + (int)(u - (n ? 0xFFFFFFFFu : 1));\n"
    "}\n"
    "static inline int bd_texts(int n)\n"
    "{\n"
    "    static const char text[] = \"\\0b\\33\" \"d\";\n"
    "    char copy[] = \"x\\1f\";\n"
    "    bd_vec v = { .x = 1, .y = 2, .x = (float)n };\n"
    "    return (int)(sizeof text + sizeof copy) * 1000 + text[1] + copy[2] + (int)v.x;\n"
    "}\n"
    "static inline unsigned short bd_swapped(unsigned short x) { return (unsigned short)(x << 8 | x >> 8); }\n"
    "#define BD_SWAP(x) ((unsigned short)(__builtin_constant_p(x) ? ((x) & 0xff) << 8 | (x) >> 8 : bd_swapped(x)))\n"
    "static inline int bd_known(void) { return (__builtin_constant_p(4 * 2) ? 10 : 20) + BD_SWAP(0x0102); }\n"
    "static struct { int hits, misses; } bd_totals;\n"
    "static inline int bd_scores(void) { struct { int a; } s = { bd_totals.hits }; s.a += 1; return s.a + bd_totals.misses; }\n"
    "\n"
    "static volatile int bd_live = 3;\n"
    "static inline int bd_keeps_live(void) { static volatile int n; return n; }\n"
    "static inline int bd_names_type(int n) { struct bd_pair { int l, r; } p = { n, n }; return p.l + p.r; }\n"
    "static inline int bd_keeps_address(void) { static int *at = &bd_count; return *at; }\n"
    "static inline int bd_chooses(int n) { return _Generic(n, int: 1, default: 2); }\n"
    "static inline int bd_aligns(int n) { _Alignas(32) int x = n; return x; }\n"
    "static inline int bd_assembles(int n) { __asm__(\"\" : \"+r\"(n)); return n; }\n"
    "static inline int bd_nests(int n) { bd_vec t[2] = { [1].x = 1 }; return n + (int)t[1].x; }\n";

static const char BODIES[] =
    "const c := import(\"bodies.h\", .prefix = \"bd_\")\n"
    "\n"
    "xs := i32.[5, 3, 9, 1, 7]\n"
    "_ = c.printf(\"%d %d %d %d\\n\", c.square(-7), c.sum(&xs, 5), c.sum(&xs, 0), c.twice(4))\n"
    "v := c.scaled(c.corners[0], 1.5)\n"
    "_ = c.printf(\"%.2f %.2f %.2f\\n\", f64(c.dot(v, c.corners[1])), f64(v.x), f64(v.y))\n"
    "o := c.BD_ORIGIN\n"
    "_ = c.printf(\"%d %d %.1f %d %s %.2f\\n\", i32(c.BD_RED.r), i32(c.BD_RED.a), f64(o.y), c.primes[4], \"text\", f64(c.BD_FAR()))\n"
    "r := c.reach()\n"
    "_ = c.printf(\"%.2f %.2f %.2f\\n\", f64(r), f64(c.BD_FAR()), f64(c.units))\n"
    "t0 := c.tick()\n"
    "t1 := c.tick()\n"
    "_ = c.printf(\"%d %d %d\\n\", t0, t1, c.ticks())\n"
    "_ = c.printf(\"%d %u %d\\n\", c.words(\"  two words\\tand three  \"), c.hash(\"chibi\"), c.words(\"\"))\n"
    "list := c.item.{ .id = 1 }\n"
    "a := c.item.{ .id = 2, .part = .{ .lo = 5, .hi = 6 } }\n"
    "b := c.item.{ .id = 3 }\n"
    "p0 := c.push(&list, &a)\n"
    "p1 := c.push(&list, &b)\n"
    "p2 := c.push(nil, &b)\n"
    "_ = c.printf(\"%d %d %d %d %d\\n\", p0, p1, p2, list.next!!.id, i32(c.BD_FIRST_ID(&a)))\n"
    "_ = c.printf(\"%d %d %d %d %d %d\\n\", c.kind('1'), c.kind('a'), c.kind(-1), c.kind(2000), c.kind(50), c.kind('b'))\n"
    "name: [8]u8\n"
    "n0 := c.state_name(c.BD_WALK, &name)\n"
    "_ = c.printf(\"%d %s\\n\", n0, name[0..].ptr)\n"
    "sw := c.order(&xs, 5)\n"
    "_ = c.printf(\"%d %d %d %d\\n\", sw, xs[0], xs[2], xs[4])\n"
    "st := i32.[0, 0, 2, 0]\n"
    "s0 := c.store(&st, 2)\n"
    "_ = c.printf(\"%d %d %d %d %d\\n\", s0, st[0], st[1], st[2], st[3])\n"
    "_ = c.printf(\"%d %d %d %d\\n\", c.pick(true, 5), c.pick(false, 5), c.apply(c.square, 9), c.never(1, 4))\n"
    "f := c.flags.{ .kind = 7, .level = 12, .size = 99 }\n"
    "k0 := c.pack(&f, 41)\n"
    "_ = c.printf(\"%u %d %d %u\\n\", k0, i32(f.kind), i32(f.level), u32(f.size))\n"
    "_ = c.printf(\"%d %d\\n\", c.mixed(-3, -5, 4000000000, 5000), c.mixed(300, 7, 0, -1))\n"
    "_ = c.printf(\"%.3f %.3f %.1f %.1f %.1f\\n\", c.reals(2.5, 8.5), c.reals(-1.25, 8.5), c.reals(1, -f64(c.INFINITY())), c.reals(1, f64(c.NAN())), f64(c.bits(3.5)))\n"
    "shorts := i16.[1, 2, 3]\n"
    "_ = c.printf(\"%d %x %zu\\n\", c.ends(&shorts, 3), c.word_at(\"\\x01\\x02\\x03\\x04\\x05\\x06\", 1), c.sizes())\n"
    "_ = c.printf(\"%d %d %d %d\\n\", c.most(3, 9, 4), c.loops(9), c.loops(30), c.ring(3))\n"
    "digits: [16]u8\n"
    "d0 := c.text(&digits, -90210)\n"
    "_ = c.printf(\"%d %s\\n\", d0, digits[0..].ptr)\n"
    "fixed := i32.[1, 2, 3, 4]\n"
    "_ = c.printf(\"%d %d %d %d\\n\", c.only(.{ .only = .[5] }), c.folds(3), c.folds(-20), c.wraps(.{ .wide = 0x7FFFFFFF, .low = 1 }))\n"
    "m0 := c.moves(&fixed, 9)\n"
    "_ = c.printf(\"%d %d %d %d\\n\", m0, c.arms(1, 5, 1 << 40), c.arms(0, 5, 3), c.texts(6))\n"
    "c.totals.hits = 4\n"
    "c.totals.misses = 10\n"
    "_ = c.printf(\"%d %d %d %d %.1f\\n\", c.scores(), c.totals.hits, i32(c.BD_SWAP(80)), c.known(), f64(c.BD_CORNER_X(1)))\n"
    "_ = c.printf(\"%.17g %.17g %.17g %.17g\\n\", c.shades(3, 255, 1), c.shades(1, 10, 1), c.shades(4, 100, 1), c.shades(0, 0, 2))\n"
    "_ = c.printf(\"%d %d\\n\", c.checks(&list, &a, &xs, c.twice), c.checks(&list, nil, &xs, c.twice))\n"
    "bytes := c.item.{ .id = 1 }\n"
    "b0 := c.first_byte(&bytes, bitcast(*u8, &bytes), 4)\n"
    "_ = c.printf(\"%d %d\\n\", b0, c.each_byte(&bytes, bitcast([*]u8, &bytes), 4))\n";

static const char BODIES_OUT[] = "49 25 -1 8\n-0.75 1.50 3.00\n230 255 0.0 11 text 3.00\n4.00 4.00 2.00\n12 14 2\n4 3701183748 0\n1 2 0 3 5\n1 2 -1 3 1 2\n4 walk\n5 1 5 9\n903 7 7 3 2\n24 9 81 5\n4294967280 0 -17 1048675\n285 15921\n6.750 0.875 -1.0 1.0 -3.5\n63 5040302 5168\n9 7 58 3\n6 -90210\n21 131 64 14\n8623 265 12 9206\n15 4 20480 523 -1.0\n0.10000000000000001 161.19999999999999 9.6999999999999993 1.9999999999999999e+39\n2388 -1\n45 2171\n";

#define WITH_TEXT(name, ...) \
    __VA_ARGS__              \
    static const char name[] = #__VA_ARGS__;

#ifdef __CHAR_UNSIGNED__
#define PASSED_CHAR "u8"
#else
#define PASSED_CHAR "i8"
#endif

WITH_TEXT(CHARS_H,
    typedef char (*ch_turn)(char c);
    struct ch_hooks { ch_turn turn; int (*count)(char c, int n); };
    int ch_value(char c);
    char ch_make(int n);
    int ch_total(char first, int n, ...);
    int ch_call(const struct ch_hooks *h, int n);
    int ch_apart(int p1, int p2, char);
    static inline char ch_flip(char ch_flip) { return (char)(ch_flip ^ 1); }
    static inline int ch_swap(struct ch_hooks *h, char c) { int before = h->turn(c); h->turn = ch_flip; return before * 1000 + h->turn(c) + ch_value(c); }
)

WITH_TEXT(CHARS_C,
    int ch_value(char c) { return c; }
    char ch_make(int n) { return (char)n; }
    int ch_total(char first, int n, ...) { __builtin_va_list rest; __builtin_va_start(rest, n); int sum = first; while (--n > 0) sum += __builtin_va_arg(rest, int); __builtin_va_end(rest); return sum; }
    int ch_call(const struct ch_hooks *h, int n) { return h->turn((char)n) * 1000 + h->count((char)n, 7); }
    int ch_apart(int p1, int p2, char c) { return p1 * p2 + c; }
)

static const char CHARS[] =
    "const h := import(\"chars.h\", .prefix = \"ch_\")\n"
    "const char := " PASSED_CHAR "\n"
    "extern fn printf(format: cstring, ..) -> i32\n"
    "\n"
    "fn next(c: char) -> char {\n"
    "    return c +% 1\n"
    "}\n"
    "\n"
    "fn times(c: char, n: i32) -> i32 {\n"
    "    return i32(c) * n\n"
    "}\n"
    "\n"
    "_ = printf(\"%d %d %d %d\\n\", h.value(226), i32(h.make(226)), h.total(bitcast(char, u8(226)), 3, i32(5), i32(6)), h.apart(3, 4, 200))\n"
    "hooks := h.hooks.{ .turn = next, .count = times }\n"
    "called := h.call(&hooks, 226)\n"
    "swapped := h.swap(&hooks, 226)\n"
    "_ = printf(\"%d %d %d\\n\", called, swapped, h.call(&hooks, 226))\n";

WITH_TEXT(NILS_H,
    struct nl_thing { int id; };
    int nl_draw(const struct nl_thing *thing, const struct nl_thing *from, const char *name);
    int nl_sort(int *xs, int n, int (*order)(const void *, const void *));
    int nl_first(const char *a, const char *b) __attribute__((nonnull(1)));
    int nl_every(const char *a, const char *b) __attribute__((__nonnull__));
    int nl_param(int n, const char *a __attribute__((nonnull)), const char *b);
    int nl_least(const float v[static 2], const float *w);
    __attribute__((unused)) static inline int nl_same(const struct nl_thing *a, const struct nl_thing *b) { return nl_draw(a, b, "inline"); }
    int nl_log(const char *text, int n, ...);
)

WITH_TEXT(NILS_C,
    int nl_draw(const struct nl_thing *thing, const struct nl_thing *from, const char *name) { return (thing ? thing->id : 0) * 1000 + (from ? from->id : 0) * 100 + (name ? name[0] - 96 : 0); }
    int nl_sort(int *xs, int n, int (*order)(const void *, const void *)) { return (xs ? xs[0] * 100 : 0) + (order ? order(xs, &n) * 10 : 0) + n; }
    int nl_first(const char *a, const char *b) { return a[0] - 96 + (b ? 100 : 200); }
    int nl_every(const char *a, const char *b) { return a[0] - b[0]; }
    int nl_param(int n, const char *a, const char *b) { return n + a[0] - 96 + (b ? 100 : 200); }
    int nl_least(const float v[static 2], const float *w) { return (int)(v[0] + v[1]) + (w ? 100 : 200); }
    int nl_log(const char *text, int n, ...) {
        va_list rest;
        va_start(rest, n);
        int sum = text ? text[0] - 96 : 0;
        for (int i = 0; i < n; i++) sum += va_arg(rest, int);
        va_end(rest);
        return sum;
    }
)

static const char NILS[] =
    "const nl := import \"nils.h\"\n"
    "\n"
    "extern fn printf(format: cstring, ..) -> i32\n"
    "\n"
    "fn show(n: i32) {\n"
    "    _ = printf(\"%d \", n)\n"
    "}\n"
    "\n"
    "fn pass(n: int, one: *nl.nl_thing, maybe: ?*nl.nl_thing, name: ?cstring) {\n"
    "    show(nl.nl_draw(nil, nil, nil))\n"
    "    show(nl.nl_draw(one, maybe ?? nil, name ?? nil))\n"
    "    show(nl.nl_draw(if n > 1 then one else nil, if n > 1 then nil else one, if n > 1 then \"b\" else nil))\n"
    "    show(nl.nl_draw(one, if n > 1 then nil else if n > 0 then one else maybe, if n > 0 then nil else \"c\"))\n"
    "    show(nl.nl_draw(one, switch n { 0 => one; 1 => nil; _ => maybe }, nil))\n"
    "    show(nl.nl_draw(one, found: {\n"
    "        if n > 1 { break found nil }\n"
    "        break found maybe\n"
    "    }, nil))\n"
    "    show(nl.nl_draw(one, (if n > 1 then maybe else one) ?? nil, nil))\n"
    "    show(nl.nl_sort(nil, 3, nil))\n"
    "    show(nl.nl_first(\"c\", nil))\n"
    "    show(nl.nl_param(1, \"c\", if n > 1 then \"d\" else nil))\n"
    "    show(nl.nl_least(&f32.[1.5, 2.5], nil))\n"
    "    show(nl.nl_same(one, nil))\n"
    "    show(nl.nl_log(nil, 0))\n"
    "    show(nl.nl_log(if n > 1 then \"d\" else nil, 2, 30, n))\n"
    "    if maybe != nil {\n"
    "        show(nl.nl_draw(maybe, maybe ?? nil, nil))\n"
    "    }\n"
    "    _ = printf(\"\\n\")\n"
    "}\n"
    "\n"
    "fn run() {\n"
    "    a := nl.nl_thing.{ 4 }\n"
    "    b := nl.nl_thing.{ 7 }\n"
    "    for n in 0..3 {\n"
    "        pass(n, &a, nil, nil)\n"
    "        pass(n, &a, &b, \"z\")\n"
    "    }\n"
    "}\n"
    "run()\n";

static const char NILS_OUT[] =
    "0 4000 400 4003 4400 4000 4400 3 203 204 204 4009 0 30 \n"
    "0 4726 400 4703 4400 4700 4400 3 203 204 204 4009 0 30 7700 \n"
    "0 4000 400 4400 4000 4000 4400 3 203 204 204 4009 0 31 \n"
    "0 4726 400 4400 4000 4700 4400 3 203 204 204 4009 0 31 7700 \n"
    "0 4000 4002 4000 4000 4000 4000 3 203 104 204 4009 0 36 \n"
    "0 4726 4002 4000 4700 4000 4700 3 203 104 204 4009 0 36 7700 \n";

static const char BAD_NILS[] =
    "const nl := import \"nils.h\"\n"
    "const sh := import \"shapes.h\"\n"
    "fn pass(n: int, one: *nl.nl_thing, maybe: ?*nl.nl_thing, name: ?cstring) {\n"
    "    _ = nl.nl_draw(maybe, nil, nil)\n"
    "    _ = nl.nl_draw(one, nil, name)\n"
    "    _ = nl.nl_draw(one, if n > 1 then one else maybe, nil)\n"
    "    _ = nl.nl_draw(one, name ?? nil, nil)\n"
    "    _ = nl.nl_draw(one, 5, nil)\n"
    "    _ = nl.nl_draw(one, found: { if n > 1 { break found other: { break other one } }; break found maybe }, nil)\n"
    "    _ = nl.nl_draw(nil)\n"
    "    _ = nl.nl_draw(nil, nil, nil, nil)\n"
    "    _ = nl.nl_sort(nil, nil, nil)\n"
    "    _ = nl.nl_first(nil, nil)\n"
    "    _ = nl.nl_first(name ?? nil, nil)\n"
    "    _ = nl.nl_every(\"a\", nil)\n"
    "    _ = nl.nl_every(nil, if n > 1 then \"b\" else nil)\n"
    "    _ = nl.nl_param(1, nil, nil)\n"
    "    _ = nl.nl_least(nil, nil)\n"
    "    _ = sh.sh_must(nil)\n"
    "    _ = nl.nl_log(name, 1, 2)\n"
    "}\n";

static const char BAD_NILS_ERRORS[] =
    "%1$s/bad_nils.chibi:4:20: `?*struct nl_thing` may be nil, so it needs `!!`, `??` or a check against `nil` first; `?? nil` passes it as it is\n"
    "%1$s/bad_nils.chibi:5:30: `?cstring` may be nil, so it needs `!!`, `??` or a check against `nil` first; `?? nil` passes it as it is\n"
    "%1$s/bad_nils.chibi:6:48: `?*struct nl_thing` may be nil, so it needs `!!`, `??` or a check against `nil` first\n"
    "%1$s/bad_nils.chibi:7:30: `?cstring` and `?*struct nl_thing` don't mix without a conversion\n"
    "%1$s/bad_nils.chibi:8:25: `untyped integer` and `*struct nl_thing` don't mix without a conversion\n"
    "%1$s/bad_nils.chibi:9:99: `?*struct nl_thing` may be nil, so it needs `!!`, `??` or a check against `nil` first\n"
    "%1$s/bad_nils.chibi:10:12: `nl_draw` needs a value for `from`, which has no default\n"
    "%1$s/bad_nils.chibi:11:12: `nl_draw` takes no argument after `name`\n"
    "%1$s/bad_nils.chibi:12:25: `i32` is never nil; a `?i32` may be\n"
    "%1$s/bad_nils.chibi:13:21: `cstring` is never nil; a `?cstring` may be\n"
    "%1$s/bad_nils.chibi:14:26: `?cstring` may be nil, so it needs `!!`, `??` or a check against `nil` first\n"
    "%1$s/bad_nils.chibi:15:26: `cstring` is never nil; a `?cstring` may be\n"
    "%1$s/bad_nils.chibi:16:49: `cstring` is never nil; a `?cstring` may be\n"
    "%1$s/bad_nils.chibi:17:24: `cstring` is never nil; a `?cstring` may be\n"
    "%1$s/bad_nils.chibi:18:21: `[*]f32` is never nil; a `?[*]f32` may be\n"
    "%1$s/bad_nils.chibi:19:20: `*sh_point` is never nil; a `?*sh_point` may be\n"
    "%1$s/bad_nils.chibi:20:19: `?cstring` may be nil, so it needs `!!`, `??` or a check against `nil` first; `?? nil` passes it as it is\n";

WITH_TEXT(ENDS_H,
    _Noreturn void en_one(int code);
    void en_two(int code) __attribute__((noreturn));
    extern __attribute__((__noreturn__)) void en_three(int code);
    void en_four(int code);
    void en_four(int code) __attribute__((__noreturn__));
    void en_five(int code);
    __attribute__((unused)) static inline void en_six(int code) { en_one(code + 1); }
    __attribute__((unused, noreturn)) static inline void en_seven(int code) { for (;;) { if (code > 3) { en_two(code); } code++; } }
)

WITH_TEXT(ENDS_C,
    void en_one(int code) { printf("one\n"); exit(code); }
    void en_two(int code) { printf("two\n"); exit(code); }
    void en_three(int code) { printf("three\n"); exit(code); }
    void en_four(int code) { printf("four\n"); exit(code); }
    void en_five(int code) { printf("five %d\n", code); }
)

static const char ENDS[] =
    "const en := import \"ends.h\"\n"
    "\n"
    "extern fn printf(format: cstring, ..) -> i32\n"
    "\n"
    "fn find(n: i32) -> ?i32 {\n"
    "    if n > 2 {\n"
    "        return nil\n"
    "    }\n"
    "    return n\n"
    "}\n"
    "\n"
    "fn stop(n: i32) {\n"
    "    _ = printf(\"stop %d\\n\", n)\n"
    "    en.en_four(n)\n"
    "}\n"
    "\n"
    "fn asked(n: i32) -> i32 {\n"
    "    a := find(n) ?? en.en_one(1)\n"
    "    b := find(a) ?? en.en_two(2)\n"
    "    c := find(b) ?? en.en_three(3)\n"
    "    d := find(c) ?? en.en_six(4)\n"
    "    e := find(d) ?? en.en_seven(0)\n"
    "    if e < 2 {\n"
    "        en.en_five(e)\n"
    "        return e\n"
    "    }\n"
    "    stop(e + 3)\n"
    "}\n"
    "\n"
    "_ = printf(\"%d\\n\", asked(1))\n"
    "_ = printf(\"%d\\n\", asked(2))\n";

static const char BAD_ENDS[] =
    "const en := import \"ends.h\"\n"
    "const lost := import \"lost.h\"\n"
    "\n"
    "fn find(n: i32) -> ?i32 {\n"
    "    return if n > 2 then nil else n\n"
    "}\n"
    "\n"
    "fn asked(n: i32) -> i32 {\n"
    "    x := find(n) ?? en.en_five(1)\n"
    "    if x > 1 {\n"
    "        return x\n"
    "    }\n"
    "    en.en_five(x)\n"
    "}\n"
    "\n"
    "struct Ends { en_one: fn(i32) }\n"
    "\n"
    "fn given(en: Ends, n: i32) {\n"
    "    en.en_one(n)\n"
    "}\n"
    "\n"
    "fn uses(en: Ends, n: i32) -> i32 {\n"
    "    given(en, n)\n"
    "}\n"
    "\n"
    "fn misspelled(n: i32) {\n"
    "    en.en_tow(n)\n"
    "}\n"
    "\n"
    "fn calls(n: i32) -> i32 {\n"
    "    misspelled(n)\n"
    "}\n";

static const char BAD_ENDS_ERRORS[] =
    "%1$s/bad_ends.chibi:9:24: this call has no value, because its function returns nothing; a call that never returns, such as `exit(1)`, could stand here\n"
    "%1$s/bad_ends.chibi:14:1: the function can reach its end without returning a value of type `i32`; `assert(false)` marks an end that nothing reaches\n"
    "%1$s/bad_ends.chibi:24:1: the function can reach its end without returning a value of type `i32`\n"
    "%1$s/bad_ends.chibi:27:8: the package `en` has no member `en_tow`; did you mean `en_two`?\n";

static const char LOST_H[] =
    "static inline _Noreturn void en_lost(int *n) { *n += 1; }\n";

static const char LOST[] =
    "const en := import \"lost.h\"\n"
    "\n"
    "n: i32 = 3\n"
    "en.en_lost(&n)\n"
    "println(\"{}\", n)\n";

static const char CUT_H[] =
    "_Noreturn void ct_stop(int n);\n"
    "void ct_go(int n);\n"
    "void ct_log(_Complex double x);\n";

static const char CUT[] =
    "import \"std/c\"\n"
    "const ct := import(\"cut.h\", .name = cut)\n"
    "const SIZE := size(3)\n"
    "\n"
    "fn cut(name: string, kind: c.Kind) -> string {\n"
    "    if name.len > 99 {\n"
    "        go(1)\n"
    "    }\n"
    "    return name[3..]\n"
    "}\n"
    "\n"
    "fn size(n: i32) -> i32 {\n"
    "    if n < 5 {\n"
    "        return n\n"
    "    }\n"
    "    stop(2)\n"
    "}\n"
    "\n"
    "fn stop(n: i32) {\n"
    "    ct.stop(n)\n"
    "}\n"
    "\n"
    "fn go(n: i32) {\n"
    "    ct.go(n)\n"
    "}\n"
    "\n"
    "fn after(n: i32) -> i32 {\n"
    "    go(n)\n"
    "}\n";

static const char NO_ENDS[] =
    "const no := import \"nowhere.h\"\n"
    "const ct := import(\"cut.h\", .name = cut)\n"
    "const all := import \"cut.h\"\n"
    "\n"
    "fn cut(name: string) -> string {\n"
    "    return name\n"
    "}\n"
    "\n"
    "fn leave(n: i32) {\n"
    "    no.leave(n)\n"
    "}\n"
    "\n"
    "fn stop(n: i32) {\n"
    "    ct.stop(n)\n"
    "}\n"
    "\n"
    "fn log(n: i32) {\n"
    "    all.ct_log(n)\n"
    "}\n"
    "\n"
    "fn first(n: i32) -> i32 {\n"
    "    leave(n)\n"
    "}\n"
    "\n"
    "fn second(n: i32) -> i32 {\n"
    "    stop(n)\n"
    "}\n"
    "\n"
    "fn third(n: i32) -> i32 {\n"
    "    log(n)\n"
    "}\n";

static const char NO_ENDS_ERRORS[] =
    "%1$s/no_ends.chibi:1:20: can't import \"nowhere.h\": 'nowhere.h' file not found\n"
    "%1$s/no_ends.chibi:2:37: `.name` needs a function that takes a `string` and a `c.Kind` from `std/c` and returns a `string`, and `cut` isn't one\n"
    "%1$s/no_ends.chibi:18:9: `ct_log` can't be imported from C yet: it uses a complex number\n";

static const char BACK_C[] =
    "#include <stdio.h>\n"
    "void thrd_exit(int code) { printf(\"asked %d\\n\", code); fflush(stdout); }\n";

static const char BACK[] =
    "extern fn thrd_exit(code: i32)\n"
    "\n"
    "fn leave(code: i32) {\n"
    "    thrd_exit(code)\n"
    "}\n"
    "\n"
    "fn pick(n: i32) -> i32 => if n > 4 then leave(n) else n\n"
    "\n"
    "println(\"{}\", pick(3))\n"
    "println(\"{}\", pick(5))\n";

static const char BRACKETS_H[] =
    "#define BK_CHECKED [[nodiscard]]\n"
    "#define BK_ENDS(n) [[gnu::cold, noreturn]]\n"
    "BK_CHECKED int bk_get(int n);\n"
    "[[noreturn]] void bk_die(int code);\n"
    "BK_ENDS(3) void bk_quit(int code);\n"
    "[[gnu::noreturn]] extern void bk_stop(int code);\n"
    "void bk_leave [[noreturn]] (int code);\n"
    "[[deprecated(\"use bk_get\"), _Noreturn]] void bk_late(void);\n"
    "[[msvc::noalias]] void bk_back(int code);\n"
    "struct [[gnu::packed]] bk_tight { char a; int b; };\n"
    "struct [[packed]] bk_loose { char a; int b; };\n"
    "struct bk_fields { char a; [[gnu::aligned(16)]] int b; int c [[gnu::aligned(8)]]; unsigned d [[maybe_unused]] : 3; };\n"
    "enum [[deprecated]] bk_kind { BK_ONE = 1, BK_TWO [[deprecated]] = 2, BK_THREE [[maybe_unused]] };\n"
    "int bk_params([[maybe_unused]] int x, int y [[maybe_unused]], int xs[static 2]);\n"
    "[[gnu::returns_nonnull]] int *bk_first([[maybe_unused]] int n);\n"
    "int *[[gnu::returns_nonnull]] bk_maybe(int n);\n"
    "void bk_end(int code) [[gnu::noreturn]];\n"
    "struct bk_star { char a; int *[[gnu::packed]] b; };\n"
    "struct bk_tail { char a; int b; } [[gnu::packed]] bk_tails[2];\n"
    "struct bk_raised { char a; int b[2] [[gnu::aligned(16)]]; };\n"
    "struct bk_guessed { char a; int b[2] [[gnu::aligned(BK_UNKNOWN)]]; };\n"
    "struct bk_typed { char a; int [[gnu::aligned(16)]] b; };\n"
    "struct bk_named { char a; struct bk_star [[gnu::aligned(16)]] b; };\n"
    "enum [[deprecated]] [[gnu::packed]] bk_small { BK_SMALL };\n"
    "enum bk_large { BK_LARGE } [[gnu::packed]];\n"
    "typedef float [[gnu::vector_size(16)]] bk_four;\n"
    "void bk_abi(int n) [[gnu::ms_abi]];\n"
    "int bk_grid [[gnu::aligned(16)]] [3][2];\n"
    "typedef int (*bk_call [[maybe_unused]])([[maybe_unused]] int);\n"
    "[[nodiscard]] static inline int bk_twice([[maybe_unused]] int n) { [[maybe_unused]] int two = 2; int ys[2] = { 0, 1 }; int xs[2] = { 1, 2 }; return n * two + xs[ys[1]]; }\n"
    "int bk_last(int n);\n";

static const char BRACKETS[] =
    "const bk := import \"brackets.h\"\n"
    "\n"
    "fn all(n: ?i32) -> i32 {\n"
    "    a := n ?? bk.bk_die(1)\n"
    "    b := n ?? bk.bk_quit(2)\n"
    "    c := n ?? bk.bk_stop(3)\n"
    "    d := n ?? bk.bk_leave(4)\n"
    "    e := n ?? bk.bk_late()\n"
    "    return a + b + c + d + e + bk.bk_first(a).* + bk.bk_twice(b)\n"
    "}\n"
    "\n"
    "fn back(n: ?i32) -> i32 => n ?? bk.bk_back(1)\n"
    "fn end(n: ?i32) -> i32 => n ?? bk.bk_end(1)\n";

static const char BRACKETS_OUT[] =
    "// chibi c-header --target x86_64-linux %s/brackets.h\n"
    "\n"
    "extern fn bk_get(n: i32) -> i32\n"
    "extern fn bk_die(code: i32)\n"
    "extern fn bk_quit(code: i32)\n"
    "extern fn bk_stop(code: i32)\n"
    "extern fn bk_leave(code: i32)\n"
    "extern fn bk_late()\n"
    "extern fn bk_back(code: i32)\n"
    "\n"
    "struct bk_tight {\n"
    "    a: u8,\n"
    "    b: [4]u8,\n"
    "}\n"
    "\n"
    "struct bk_loose {\n"
    "    a: u8,\n"
    "    b: i32,\n"
    "}\n"
    "\n"
    "struct bk_fields {\n"
    "    a: u8,\n"
    "    pad_0: [15]u8,\n"
    "    b: i32,\n"
    "    pad_1: [4]u8,\n"
    "    c: i32,\n"
    "    struct: u32 {\n"
    "        d: u3,\n"
    "        unused_2: u29,\n"
    "    },\n"
    "    align_3: [0]u128,\n"
    "}\n"
    "\n"
    "const bk_kind := u32\n"
    "const BK_ONE := 1\n"
    "const BK_TWO := 2\n"
    "const BK_THREE := 3\n"
    "\n"
    "extern fn bk_params(x: i32, y: i32, xs: [*]i32) -> i32\n"
    "extern fn bk_first(n: i32) -> *i32\n"
    "extern fn bk_maybe(n: i32) -> ?*i32\n"
    "extern fn bk_end(code: i32)\n"
    "\n"
    "struct bk_star {\n"
    "    a: u8,\n"
    "    b: ?*i32,\n"
    "}\n"
    "\n"
    "struct bk_tail {\n"
    "    a: u8,\n"
    "    b: i32,\n"
    "}\n"
    "\n"
    "extern bk_tails: [2]bk_tail\n"
    "\n"
    "struct bk_raised\n"
    "struct bk_guessed\n"
    "struct bk_typed\n"
    "struct bk_named\n"
    "\n"
    "const bk_small := u8\n"
    "const BK_SMALL := 0\n"
    "\n"
    "const bk_large := u32\n"
    "const BK_LARGE := 0\n"
    "\n"
    "extern bk_grid: [3][2]i32\n"
    "\n"
    "const bk_call := ?extern fn(i32) -> i32\n"
    "\n"
    "fn bk_twice(n: i32) -> i32 {\n"
    "    two: i32 = 2\n"
    "    ys: [2]i32 = .[0, 1]\n"
    "    xs: [2]i32 = .[1, 2]\n"
    "    return n * two + xs[ys[1]]\n"
    "}\n"
    "\n"
    "extern fn bk_last(n: i32) -> i32\n";

static const char BRACKETS_ERR[] =
    "chibi: wrote 33 of 35 declarations\n"
    "chibi: left out the fields of `bk_raised` and 3 more: it needs an alignment chibi can't give it\n"
    "chibi: left out `bk_four`: it uses a vector or a mode attribute\n"
    "chibi: left out `bk_abi`: it uses a calling convention chibi lacks\n";

static const char ALTERED_H[] =
    "enum __attribute__((mode(HI))) al_short { AL_SHORT = 1 };\n"
    "typedef enum { AL_WIDE } __attribute__((aligned(16))) al_wide;\n"
    "enum al_odd { AL_ODD } __attribute__((aligned(AL_UNKNOWN)));\n"
    "struct al_holds { char a; enum al_short b; };\n"
    "enum al_short al_next(enum al_short kind);\n"
    "enum al_small { AL_SMALL = 200 } __attribute__((packed));\n"
    "struct al_bits { char a; unsigned b : 30 __attribute__((packed)); char c; };\n"
    "struct al_star { char a; int *__attribute__((packed)) b; int c[2] __attribute__((aligned(16))); };\n"
    "struct __declspec(novtable) al_slot { int a; };\n"
    "typedef void (__attribute__((cdecl)) *al_hook)(int code);\n";

static const char ALTERED_OUT[] =
    "// chibi c-header --target x86_64-linux %s/altered.h\n"
    "\n"
    "const AL_SHORT := 1\n"
    "\n"
    "const AL_WIDE := 0\n"
    "const AL_ODD := 0\n"
    "\n"
    "struct al_holds\n"
    "\n"
    "const al_small := u8\n"
    "const AL_SMALL := 200\n"
    "\n"
    "struct al_bits {\n"
    "    a: u8,\n"
    "    pad_0: [4]u8,\n"
    "    c: u8,\n"
    "}\n"
    "\n"
    "struct al_star {\n"
    "    a: u8,\n"
    "    b: [8]u8,\n"
    "    pad_0: [7]u8,\n"
    "    c: [2]i32,\n"
    "    align_1: [0]u128,\n"
    "}\n"
    "\n"
    "struct al_slot {\n"
    "    a: i32,\n"
    "}\n"
    "\n"
    "const al_hook := ?extern fn(i32)\n";

static const char ALTERED_ERR[] =
    "chibi: wrote 10 of 14 declarations\n"
    "chibi: left out `al_short` and 1 more: it uses a vector or a mode attribute\n"
    "chibi: left out `al_wide` and 1 more: it needs an alignment chibi can't give it\n"
    "chibi: left out the fields of `al_holds`: it uses a vector or a mode attribute\n";

static const char CACHED_H[] =
    "#include \"depth.h\"\n"
    "static inline int cached_next(int x) { return x + 1; }\n";

static const char CACHED[] =
    "const c := import \"cached.h\"\n"
    "extern fn printf(format: [*]u8, ..) -> i32\n"
    "\n"
    "_ = printf(\"%d\\n\", i32(c.CACHED_DEPTH) + c.cached_next(1))\n";

static const char CACHED_TWICE[] =
    "const c := import \"cached.h\"\n"
    "extern fn printf(format: [*]u8, ..) -> i32\n"
    "\n"
    "_ = printf(\"%d %d\\n\", c.cached_next(c.CACHED_DEPTH), first_depth())\n";

static const char CACHED_FIRST[] =
    "const c := import \"cached.h\"\n"
    "\n"
    "fn first_depth() -> i32 {\n"
    "    return c.cached_next(c.CACHED_DEPTH)\n"
    "}\n";

static const char BAD_BODIES[] =
    "const c := import(\"bodies.h\", .prefix = \"bd_\")\n"
    "_ = c.jumps(1)\n"
    "_ = c.falls(1)\n"
    "_ = c.watches(nil)\n"
    "_ = c.calls_jumps(1)\n"
    "_ = c.log(\"\")\n"
    "_ = c.where\n"
    "_ = c.reads_where()\n"
    "_ = c.names_type(1)\n"
    "_ = c.keeps_address()\n"
    "_ = c.chooses(1)\n"
    "_ = c.aligns(1)\n"
    "_ = c.assembles(1)\n"
    "_ = c.nests(1)\n"
    "_ = c.live\n"
    "_ = c.keeps_live()\n"
    "c.primes[0] = 3\n";

static const char BAD_BODIES_ERRORS[] =
    "%1$s/bad_bodies.chibi:2:7: `jumps` can't be imported from C yet: it is `static`, and it uses `goto`\n"
    "%1$s/bad_bodies.chibi:3:7: `falls` can't be imported from C yet: it is `static`, and one `case` of its `switch` runs into the next\n"
    "%1$s/bad_bodies.chibi:4:7: `watches` can't be imported from C yet: it is `static`, and it uses `volatile`, which chibi lacks\n"
    "%1$s/bad_bodies.chibi:5:7: `calls_jumps` can't be imported from C yet: it is `static`, and it calls `bd_jumps`, which can't be imported\n"
    "%1$s/bad_bodies.chibi:6:7: `log` can't be imported from C yet: it is `static`, and it takes a variable number of arguments\n"
    "%1$s/bad_bodies.chibi:7:7: `where` can't be imported from C yet: it is `static`, and its value isn't a constant\n"
    "%1$s/bad_bodies.chibi:8:7: `reads_where` can't be imported from C yet: it is `static`, and it uses `bd_where`, which can't be imported\n"
    "%1$s/bad_bodies.chibi:9:7: `names_type` can't be imported from C yet: it is `static`, and it declares a type in its body\n"
    "%1$s/bad_bodies.chibi:10:7: `keeps_address` can't be imported from C yet: it is `static`, and it keeps a `static` variable whose first value isn't a constant\n"
    "%1$s/bad_bodies.chibi:11:7: `chooses` can't be imported from C yet: it is `static`, and it uses `_Generic`, which the import doesn't know\n"
    "%1$s/bad_bodies.chibi:12:7: `aligns` can't be imported from C yet: it is `static`, and it aligns a local variable\n"
    "%1$s/bad_bodies.chibi:13:7: `assembles` can't be imported from C yet: it is `static`, and it uses assembly\n"
    "%1$s/bad_bodies.chibi:14:7: `nests` can't be imported from C yet: it is `static`, and its body has `bd_vec t[2] = { [1].x = 1 }`, which the import can't translate\n"
    "%1$s/bad_bodies.chibi:15:7: `live` can't be imported from C yet: it is `static`, and it is `volatile`, which chibi lacks\n"
    "%1$s/bad_bodies.chibi:16:7: `keeps_live` can't be imported from C yet: it is `static`, and it uses `volatile`, which chibi lacks\n"
    "%1$s/bad_bodies.chibi:17:3: `bd_primes` is a constant, so it can't be assigned\n";

static const char FIRST_H[] =
    "typedef struct point { int x, y; } point;\n"
    "typedef struct body body;\n"
    "typedef struct shape { int sides; } shape;\n"
    "typedef struct { int size; } font;\n"
    "typedef long count_t;\n"
    "typedef enum { UP, DOWN } way;\n"
    "struct held { body *b; font *f; };\n"
    "#define LIMIT 10\n"
    "static int calls;\n"
    "static const int steps[] = { 1, 2 };\n"
    "static inline int lowest(int a, int b) { calls++; return a < b ? a : b; }\n"
    "static inline int counted(void) { return calls; }\n"
    "static inline int next_of(int x) { return x + 1; }\n"
    "static inline int size_of(const font *f) { return f->size; }\n"
    "static inline body *kept(body *b) { return b; }\n"
    "static inline int crossed(point p) { return p.x * p.y; }\n";

static const char SECOND_H[] =
    "typedef struct point { int x, y; } point;\n"
    "typedef struct body { int mass; } body;\n"
    "typedef struct shape shape;\n"
    "typedef struct { float w, h; } font;\n"
    "typedef long int count_t;\n"
    "typedef enum { LEFT, RIGHT } way;\n"
    "struct held { body *b; font *f; };\n"
    "#define LIMIT 20\n"
    "static int calls = 100;\n"
    "static const int steps[] = { 1, 2, 3 };\n"
    "static inline float lowest(float a, float b) { calls++; return a < b ? a : b; }\n"
    "static inline int counted(void) { return calls; }\n"
    "static inline int next_of(int x) { return x + 1; }\n"
    "static inline float size_of(const font *f) { return f->w * f->h; }\n"
    "static inline int sides_of(shape *s) { return s != 0; }\n"
    "static inline int mass_of(const body *b) { return b->mass; }\n";

static const char CLASHING[] =
    "const a := import \"first.h\"\n"
    "const b := import \"second.h\"\n"
    "extern fn printf(format: [*]u8, ..) -> i32\n"
    "\n"
    "p: a.point = b.point.{ .x = 3, .y = 4 }\n"
    "w := b.body.{ .mass = 9 }\n"
    "s := a.shape.{ .sides = 5 }\n"
    "one := a.font.{ .size = 7 }\n"
    "two := b.font.{ .w = 1.5, .h = 2 }\n"
    "n: a.count_t = b.count_t(5)\n"
    "_ = printf(\"%d %.1f %d %d\\n\", a.lowest(5, 3), f64(b.lowest(2.5, 0.5)), a.counted(), b.counted())\n"
    "_ = b.lowest(1, 2)\n"
    "_ = printf(\"%d %d %d %.1f\\n\", a.counted(), b.counted(), a.size_of(&one), f64(b.size_of(&two)))\n"
    "_ = printf(\"%d %d %d %d %d\\n\", a.crossed(p), b.mass_of(a.kept(&w)!!), b.sides_of(&s), i32(a.next_of(1) == b.next_of(1)), i32(n))\n"
    "_ = printf(\"%d %d %d %d\\n\", a.LIMIT, b.LIMIT, i32(a.steps.len), i32(b.steps.len))\n"
    "h := a.held.{ .b = &w, .f = &one }\n"
    "k := b.held.{ .b = &w, .f = &two }\n"
    "_ = printf(\"%d %.1f\\n\", h.f!!.size, f64(k.f!!.h))\n";

static const char HANDLES[] =
    "const a := import \"first.h\"\n"
    "const b := import \"second.h\"\n"
    "\n"
    "export fn main() -> i32 {\n"
    "    h := a.held.{}\n"
    "    return if h.b then h.b!!.mass else b.next_of(41)\n"
    "}\n";

#define TWIN_IDS \
    "extern fn printf(format: [*]u8, ..) -> i32\n" \
    "\n" \
    "fn show(t: type) {\n" \
    "    _ = printf(\"%016llx\\n\", bitcast(u64, t))\n" \
    "}\n" \
    "\n" \
    "show(a.font)\n" \
    "show(b.font)\n" \
    "show(a.held)\n" \
    "show(b.held)\n" \
    "show(a.point)\n" \
    "show(b.point)\n"

static const char TWINS_FIRST[] =
    "const a := import \"first.h\"\n"
    "const b := import \"second.h\"\n" TWIN_IDS;

static const char TWINS_SECOND[] =
    "const b := import \"second.h\"\n"
    "const a := import \"first.h\"\n" TWIN_IDS;

static const char PACKAGES_H[] =
    "typedef struct c { int n; } c;\n"
    "typedef struct bits { int n; } bits;\n"
    "#define PK_SUM(c, bits) ((c)->n * 2 + (bits)->n)\n"
    "static inline int pk_ones(const c *c, bits bits) { return __builtin_popcount(c->n) + bits.n; }\n"
    "static inline int in(int n) { return n + 10; }\n"
    "static inline int in_(int n) { return n + 20; }\n";

static const char PACKAGES[] =
    "const pk := import \"packages.h\"\n"
    "\n"
    "struct meta { x: i32, y: i32 }\n"
    "const bits := 5\n"
    "const c := 7\n"
    "\n"
    "export fn main() -> i32 {\n"
    "    rows: @soa [..]meta\n"
    "    rows.push(.{ .x = 3, .y = 4 })\n"
    "    a := pk.c.{ .n = c }\n"
    "    b := pk.bits.{ .n = bits }\n"
    "    return pk.PK_SUM(&a, &b) + pk.pk_ones(&a, b) + rows[0].y + pk.in_(1) * 2 + pk.in_2(1)\n"
    "}\n";

static const char WRITTEN_UNIT_H[] =
    "#pragma once\n"
    "typedef unsigned short wh_unit;\n"
    "typedef enum { WH_LEFT, WH_RIGHT } wh_side;\n"
    "#define WH_STRING(x) #x\n"
    "#define WH_EXPAND(x) WH_STRING(x)\n"
    "struct wh_point { float x, y; };\n"
    "int wh_unused(void);\n";

static const char WRITTEN_SHAPE_H[] =
    "#ifndef WH_SHAPE_H\n"
    "#define WH_SHAPE_H\n"
    "#include \"unit.h\"\n"
    "#define WH_MASK 0xF0u\n"
    "#define WH_LIMIT WH_FLAT\n"
    "typedef struct wh_shape {\n"
    "    struct { int x; } at;\n"
    "    struct wh_point from;\n"
    "    wh_unit size;\n"
    "    struct wh_shape *next;\n"
    "} wh_shape;\n"
    "struct wh_store;\n"
    "enum wh_kind { WH_ROUND = 1, WH_FLAT = 0x10 };\n"
    "extern int wh_count;\n"
    "int wh_shape_at(const wh_shape *shape);\n"
    "int wh_area(const wh_shape *shape, enum wh_kind kind, wh_side side);\n"
    "char wh_letter(char letter);\n"
    "int wh_old(int x) __asm__(WH_EXPAND(__USER_LABEL_PREFIX__) \"wh_new\");\n"
    "void wh_log(const char *format, __builtin_va_list list);\n"
    "static inline int wh_twice(int x) { return 2 * x; }\n"
    "#define wh_double wh_twice\n"
    "#define wh_space wh_area\n"
    "#define WH_SQUARE(x) ((x) * (x))\n"
    "#define WH_NAME(x) #x\n"
    "#endif\n";

static const char WRITTEN_STREAM_H[] =
    "#include <stdio.h>\n"
    "#include \"unit.h\"\n"
    "#define WH_OUT() stdout\n"
    "int wh_print(FILE *out, wh_unit n);\n";

static const char WRITTEN_C[] =
    "#include \"include/shape.h\"\n"
    "#include \"include/stream.h\"\n"
    "int wh_count = 40;\n"
    "int wh_shape_at(const wh_shape *shape) { return shape->at.x; }\n"
    "int wh_area(const wh_shape *shape, enum wh_kind kind, wh_side side) { return shape->size * (int)kind + side; }\n"
    "char wh_letter(char letter) { return (char)(letter + 1); }\n"
    "int wh_old(int x) { return x - 1; }\n"
    "int wh_print(FILE *out, wh_unit n) { return fprintf(out, \"%d\\n\", n); }\n";

static const char WRITTEN_SHAPE[] =
    "// chibi c-header --target x86_64-linux %1$s/include/shape.h\n"
    "\n"
    "import \"std/c\"\n"
    "\n"
    "struct wh_point {\n"
    "    x: f32,\n"
    "    y: f32,\n"
    "}\n"
    "\n"
    "const WH_MASK: u32 = 0xF0\n"
    "const WH_LIMIT := WH_FLAT\n"
    "\n"
    "struct wh_shape {\n"
    "    at: wh_shape_at2,\n"
    "    from: wh_point,\n"
    "    size: u16,\n"
    "    next: ?*wh_shape,\n"
    "}\n"
    "\n"
    "struct wh_shape_at2 {\n"
    "    x: i32,\n"
    "}\n"
    "\n"
    "struct wh_store\n"
    "\n"
    "const wh_kind := u32\n"
    "const WH_ROUND := 1\n"
    "const WH_FLAT := 0x10\n"
    "\n"
    "extern wh_count: i32\n"
    "\n"
    "extern fn wh_shape_at(shape: *wh_shape) -> i32\n"
    "extern fn wh_area(shape: *wh_shape, kind: wh_kind, side: u32) -> i32\n"
    "extern fn wh_letter(letter: i8) -> i8\n"
    "extern \"wh_new\" fn wh_old(x: i32) -> i32\n"
    "\n"
    "fn wh_twice(x: i32) -> i32 {\n"
    "    return 2 * x\n"
    "}\n"
    "\n"
    "fn WH_SQUARE(x: $X) where c.is_number(X) {\n"
    "    return c.mul(x, x)\n"
    "}\n";

static const char WRITTEN_SHAPE_ERR[] =
    "chibi: wrote 14 of 18 declarations\n"
    "chibi: left out `wh_log`: it uses `va_list`\n"
    "chibi: left out `wh_double` and 1 more: it is another name for `wh_twice`\n"
    "chibi: left out `WH_NAME`: it is a macro that uses the text of its argument\n"
    "chibi: included, but not named: unit.h\n";

static const char WRITTEN_NAMES[] =
    "// chibi c-header --target x86_64-linux %1$s/include/shape.h WH_ROUND wh_point wh_side WH_LIMIT\n"
    "\n"
    "const wh_side := u32\n"
    "const WH_LEFT := 0\n"
    "const WH_RIGHT := 1\n"
    "\n"
    "struct wh_point {\n"
    "    x: f32,\n"
    "    y: f32,\n"
    "}\n"
    "\n"
    "const WH_LIMIT := WH_FLAT\n"
    "const WH_ROUND := 1\n"
    "const WH_FLAT := 0x10\n";

static const char WRITTEN_REFUSED[] =
    "chibi: can't write `wh_log`: it uses `va_list`\n"
    "chibi: can't write `WH_NAME`: it is a macro that uses the text of its argument\n";

static const char WRITTEN_MAIN[] =
    "fn show(value: i32) {\n"
    "    _ = wh_print(WH_OUT()!!, u16(value))\n"
    "}\n"
    "\n"
    "export fn main() -> i32 {\n"
    "    shape := wh_shape.{ .at = .{ .x = 7 }, .from = .{ .x = 0.5 }, .size = 3 }\n"
    "    shape.next = &shape\n"
    "    wh_count += WH_LIMIT\n"
    "    show(wh_shape_at(&shape))\n"
    "    show(wh_area(&shape, WH_FLAT, 1))\n"
    "    show(i32(wh_letter(65)))\n"
    "    show(wh_old(9))\n"
    "    show(wh_count)\n"
    "    show(WH_SQUARE(wh_twice(9)))\n"
    "    return 0\n"
    "}\n";

static const char C_ARITHMETIC[] =
    "import \"std/c\"\n"
    "\n"
    "extern fn printf(format: cstring, ..) -> i32\n"
    "\n"
    "struct Link { value: i32, next: ?*Link }\n"
    "\n"
    "const FOLDED := c.shl(u8(1), c.sub(5, i8(1)))\n"
    "\n"
    "fn either(a: $A, b: $B) -> $(c.arith(A, B)) {\n"
    "    return if c.truth(a) then c.cast($(c.arith(A, B)), a) else c.cast($(c.arith(A, B)), b)\n"
    "}\n"
    "\n"
    "one: u32 = 1\n"
    "big: u8 = 200\n"
    "low: i16 = -3\n"
    "link := Link.{ 5, nil }\n"
    "_ = printf(\"%u %d %d %u %d\\n\", c.add(i32(-1), one), c.add(big, big), c.mul(low, big), c.div(low, one), FOLDED)\n"
    "_ = printf(\"%d %d %d %d\\n\", i32(c.lt(low, big)), i32(c.lt(low, one)), i32(c.truth(&link)), i32(c.eq(&link, 0)))\n"
    "_ = printf(\"%x %x %llx %x %u\\n\", c.bswap32(0x01020304), u32(c.bswap16(0x0102)), c.bswap64(0x0102030405060708), c.bit_not(big), c.neg(one))\n"
    "_ = printf(\"%.2f %d %u\\n\", either(0.0, big) + 0.25, either(low, big), either(0, one))\n"
    "c.set(&big, 300)\n"
    "_ = printf(\"%d %d %d\\n\", i32(big), c.some(c.cast(?*Link, c.cast(u64, &link))).value, c.at(Link, &link, 0).value)\n";

static const char C_ARITHMETIC_OUT[] = "0 400 -600 4294967293 16\n1 0 1 0\n4030201 201 807060504030201 ffffff37 4294967295\n200.25 -3 1\n44 5 5\n";

static const char CLASHING_OUT[] = "3 0.5 1 101\n1 102 7 3.0\n12 9 1 1 5\n10 20 2 3\n7 2.0\n";

static const char TWINS_OUT[] = "6a369a4c5acff6cf\n4fe850598fac770d\n53130b4fbae00553\n5b489ea29848a8b9\n746c1c7009af4e2e\n746c1c7009af4e2e\n";

static const char SYSTEM_H[] =
    "#include <ctype.h>\n"
    "#include <dirent.h>\n"
    "#include <dlfcn.h>\n"
    "#include <errno.h>\n"
    "#include <fcntl.h>\n"
    "#include <inttypes.h>\n"
    "#include <locale.h>\n"
    "#include <math.h>\n"
    "#include <poll.h>\n"
    "#include <pthread.h>\n"
    "#include <sched.h>\n"
    "#include <setjmp.h>\n"
    "#include <signal.h>\n"
    "#include <stdatomic.h>\n"
    "#include <stdio.h>\n"
    "#include <stdlib.h>\n"
    "#include <string.h>\n"
    "#include <sys/mman.h>\n"
    "#include <sys/resource.h>\n"
    "#include <sys/socket.h>\n"
    "#include <sys/stat.h>\n"
    "#include <sys/time.h>\n"
    "#include <sys/wait.h>\n"
    "#include <termios.h>\n"
    "#include <time.h>\n"
    "#include <unistd.h>\n"
    "#include <wchar.h>\n"
    "#ifdef __linux__\n"
    "#include <sys/epoll.h>\n"
    "#include <threads.h>\n"
    "#endif\n";

static const char SYSTEM[] =
    "const c := import \"system.h\"\n"
    "const r := import \"records.h\"\n"
    "const sh := import(\"shapes.h\", .prefix = \"sh_\")\n";

#if defined(__APPLE__) && defined(__aarch64__)
#define IMPORT_TARGET " -arch arm64"
#elif defined(__APPLE__)
#define IMPORT_TARGET " -arch x86_64"
#elif defined(__aarch64__)
#define IMPORT_TARGET " --target=aarch64-linux-gnu"
#else
#define IMPORT_TARGET " --target=x86_64-linux-gnu"
#endif

typedef struct
{
    const char *name;
    const char *text;
    const char *error;
} BadImport;

static const BadImport BAD_IMPORTS[] = {
    { "missing.chibi",
      "const c := import \"chibi_missing.h\"\n_ = c.puts(\"x\")\n",
      "%1$s/missing.chibi:1:19: can't import \"chibi_missing.h\": 'chibi_missing.h' file not found\n" },
    { "source.chibi", "const v := import \"stb_vorbis.c\"\n",
      "%1$s/source.chibi:1:19: can't import \"stb_vorbis.c\": an import takes a C header, whose name ends in `.h`; write one that includes this file\n" },
    { "broken.chibi", "const c := import \"broken.h\"\n", "%1$s/broken.chibi:1:19: can't import \"broken.h\": %1$s/broken.h:1:2: error: broken on purpose\n" },
    { "members.chibi",
      "const c := import \"stdio.h\"\n_ = c.vprintf(\"%d\", nil)\n_ = c.no_such_thing\nx := c\n",
      "%1$s/members.chibi:2:7: `vprintf` can't be imported from C yet: it uses `va_list`\n"
      "%1$s/members.chibi:3:7: the package `c` has no member `no_such_thing`\n"
      "%1$s/members.chibi:4:6: `c` is a package, so it can't be used here\n" },
    { "clash.chibi", "const c := import \"stdio.h\"\nfn c() {}\n", "%1$s/clash.chibi:1:7: `c` is already declared at %1$s/clash.chibi:2:4\n" },
    { "twice.chibi",
      "const c := import \"stdio.h\"\nconst c := import \"string.h\"\n",
      "%1$s/twice.chibi:2:7: `c` already names an import at %1$s/twice.chibi:1:7\n" },
    { "options.chibi",
      "const c := import(\"stdio.h\", .other = \"x\")\npub const d := import \"stdio.h\"\nconst u8 := import \"stdio.h\"\nconst e := import(\"stdio.h\", .prefix = d)\n",
      "%1$s/options.chibi:1:31: a C header's import takes `.prefix`, with a string or a list of strings, or `.name`, with a function\n"
      "%1$s/options.chibi:2:11: only the import of a folder can be public; a file that needs a C header or a package of `std/` imports it itself\n"
      "%1$s/options.chibi:3:7: `u8` is a builtin type name\n"
      "%1$s/options.chibi:4:31: a C header's import takes `.prefix`, with a string or a list of strings, or `.name`, with a function\n" },
    { "absent.chibi",
      "import \"std/c\"\n"
      "fn f(name: string, kind: c.Kind) -> string => if kind == .variable then \"\" else c.strip(name, \"sh_\")\n"
      "const a := import(\"shapes.h\", .prefix = \"sh_\")\n"
      "const b := import(\"shapes.h\", .name = f)\n"
      "_ = a.sh_next\n_ = b.sh_next\n_ = b.stdout\n_ = b.no_such_thing\n_ = c.no_such_thing\n",
      "%1$s/absent.chibi:5:7: `sh_next` is called `next` in this import\n"
      "%1$s/absent.chibi:6:7: `sh_next` is called `next` in this import\n"
      "%1$s/absent.chibi:7:7: `f` hides `stdout` from this import\n"
      "%1$s/absent.chibi:8:7: the package `b` has no member `no_such_thing`\n"
      "%1$s/absent.chibi:9:7: the package `c` has no member `no_such_thing`\n" },
    { "naming.chibi",
      "import \"std/c\"\n"
      "fn one(name: string) -> string => name\n"
      "fn any(name: string, kind: $T) -> string => name\n"
      "fn count(name: string, kind: c.Kind) -> int => name.len\n"
      "const TEXT := \"x\"\n"
      "const a := import(\"count.h\", .name = one)\n"
      "const b := import(\"count.h\", .name = any)\n"
      "const d := import(\"count.h\", .name = count)\n"
      "const e := import(\"count.h\", .name = TEXT)\n"
      "const f := import(\"count.h\", .name = nothing)\n",
      "%1$s/naming.chibi:6:38: `.name` needs a function that takes a `string` and a `c.Kind` from `std/c` and returns a `string`, and `one` isn't one\n"
      "%1$s/naming.chibi:7:38: `.name` needs a function that takes a `string` and a `c.Kind` from `std/c` and returns a `string`, and `any` isn't one\n"
      "%1$s/naming.chibi:8:38: `.name` needs a function that takes a `string` and a `c.Kind` from `std/c` and returns a `string`, and `count` isn't one\n"
      "%1$s/naming.chibi:9:38: `.name` needs a function that takes a `string` and a `c.Kind` from `std/c` and returns a `string`, and `TEXT` isn't one\n"
      "%1$s/naming.chibi:10:38: unknown name `nothing`\n" },
    { "renames.chibi",
      "import \"std/c\"\n"
      "fn spaced(name: string, kind: c.Kind) -> string => if name == \"SH_COUNT\" then \"a count\" else name\n"
      "fn traps(name: string, kind: c.Kind) -> string => if name == \"SH_COUNT\" then name[9..] else name\n"
      "fn local(name: string, kind: c.Kind) -> string {\n"
      "    text: [4]u8\n"
      "    text[0] = 'x'\n"
      "    return text[0..1]\n"
      "}\n"
      "fn own(name: string, kind: c.Kind) -> string {\n"
      "    _ = g.SH_COUNT\n"
      "    return name\n"
      "}\n"
      "const a := import(\"count.h\", .name = spaced)\n"
      "const b := import(\"count.h\", .name = traps)\n"
      "const d := import(\"one.h\", .name = local)\n"
      "const g := import(\"count.h\", .name = own)\n",
      "%1$s/renames.chibi:3:48: index 9 is out of bounds for a length of 8 while computing `traps` at %1$s/renames.chibi:14:38\n"
      "%1$s/renames.chibi:10:9: `g` depends on itself through `own`\n"
      "%1$s/renames.chibi:13:38: `SH_COUNT` can't be named `a count`: a name starts with a letter or `_` and holds only letters, digits and `_`\n"
      "%1$s/renames.chibi:14:38: `traps` was naming `SH_COUNT`\n"
      "%1$s/renames.chibi:15:36: this value points at memory that compile-time code doesn't keep, such as a local of a function that has returned; allocate that memory, or return the value itself\n"
      "%1$s/renames.chibi:15:36: `local` was naming `one`\n" },
    { "both.chibi",
      "const c := import \"count.h\"\nimport \"std/c\"\n",
      "%1$s/both.chibi:2:8: `c` already names an import at %1$s/both.chibi:1:7\n" },
    { "ambiguous.chibi",
      "const sh := import(\"shapes.h\", .prefix = .[\"sh_\", \"SH_\"])\n_ = sh.next\n",
      "%1$s/ambiguous.chibi:2:8: `next` could mean `sh_next` or `SH_next`; use one of those names\n" },
    { "mistakes.chibi",
      "const m := import \"mistakes.h\"\n_ = m.gap_low(nil)\n_ = m.loosen(nil)\n_ = m.body()\n_ = m.wide_bits\n_ = m.ODD_A\n_ = m.ODD_B\n_ = m.ODD_C\n_ = m.counts\n_ = m.sizes\n"
      "_ = m.nested\n_ = m.nothing\n_ = m.LIMIT\n_ = m.HUGE_RATIO\n_ = m.ROOM\n_ = m.last(1)\n",
      "%1$s/mistakes.chibi:4:7: `body` can't be imported from C yet: it is `static`, and the reader can't translate its body\n"
      "%1$s/mistakes.chibi:5:7: `wide_bits` can't be imported from C yet: it passes a value whose type has no body\n"
      "%1$s/mistakes.chibi:7:7: `ODD_B` can't be imported from C yet: it uses a constant the reader can't compute\n"
      "%1$s/mistakes.chibi:8:7: `ODD_C` can't be imported from C yet: it uses a constant the reader can't compute\n"
      "%1$s/mistakes.chibi:9:7: `counts` can't be imported from C yet: it uses a constant the reader can't compute\n"
      "%1$s/mistakes.chibi:10:7: `sizes` can't be imported from C yet: it uses a constant the reader can't compute\n"
      "%1$s/mistakes.chibi:11:7: the package `m` has no member `nested`\n"
      "%1$s/mistakes.chibi:12:7: `nothing` can't be imported from C yet: the reader can't read its declaration\n"
      "%1$s/mistakes.chibi:13:7: `LIMIT` can't be imported from C yet: it is `static`, and its value isn't a constant\n"
      "%1$s/mistakes.chibi:14:7: `HUGE_RATIO` can't be imported from C yet: it is `static`, and its value isn't a constant\n" },
    { "prefixes.chibi", "const c := import(\"stdio.h\", .prefix = .[\"a\", 5])\n", "%1$s/prefixes.chibi:1:47: expected a prefix in quotes\n" },
    { "commas.chibi", "const c := import(\"stdio.h\", .prefix = .[\"a\" \"b\"])\n", "%1$s/commas.chibi:1:46: expected `,` or `]`\n" },
    { "vectors.chibi",
      "const v := import \"vectors.h\"\n_ = v.scale\n_ = v.sv_f32\n_ = v.vector_call\n",
      "%1$s/vectors.chibi:2:7: `scale` can't be imported from C yet: it uses a scalable vector type\n"
      "%1$s/vectors.chibi:3:7: `sv_f32` can't be imported from C yet: it uses a scalable vector type\n"
      "%1$s/vectors.chibi:4:7: `vector_call` can't be imported from C yet: it uses a calling convention chibi lacks\n" },
    { "by_value.chibi",
      "const r := import \"records.h\"\n_ = r.take_tight\n_ = r.take_wide\n_ = r.take_long\n_ = r.SET_LONE\n_ = r.HELD_AP\n"
      "a: r.any = .{}\na.lo = 70000\na.named = 5\nm: r.mixed = .{}\nm.far = 1 << 40\nm.a = 3\np := &m.far\n",
      "%1$s/by_value.chibi:2:7: `take_tight` can't be imported from C yet: it passes by value a struct whose layout chibi can't pass to C\n"
      "%1$s/by_value.chibi:3:7: `take_wide` can't be imported from C yet: it passes by value a struct whose layout chibi can't pass to C\n"
      "%1$s/by_value.chibi:4:7: `take_long` can't be imported from C yet: it passes a 128-bit integer, which chibi can't pass to C\n"
      "%1$s/by_value.chibi:5:7: `SET_LONE` can't be imported from C yet: it is a macro that sets a bit field\n"
      "%1$s/by_value.chibi:6:7: `HELD_AP` can't be imported from C yet: it reads `ap`, which this import holds in another form\n"
      "%1$s/by_value.chibi:8:8: 70000 does not fit in `i16`\n"
      "%1$s/by_value.chibi:9:11: `untyped integer` and `[2]__typeof__(((struct any*)0)->named[0])` don't mix without a conversion\n"
      "%1$s/by_value.chibi:11:11: 1099511627776 does not fit in `i40`\n"
      "%1$s/by_value.chibi:12:3: `struct mixed` has no member `a`\n"
      "%1$s/by_value.chibi:13:9: a field of a packed struct has no address\n" },
    { "no_layout.chibi",
      "const r := import \"records.h\"\n"
      "struct Holder { n: int, w: r.shut, list: [2]r.over, next: ?*r.shut }\n"
      "union Either { n: int, u: r.uneven }\n"
      "h: Holder\n"
      "h.next = r.next_shut(h.next!!)\n"
      "a: r.over\n"
      "b := r.uneven.{}\n"
      "p: [*]r.shut = undefined\n"
      "xs: [..]r.shut\n"
      "o: ?r.over = nil\n"
      "fn f(w: r.shut) {}\n"
      "fn g(w: *r.shut, o: *r.over) -> i32 {\n"
      "    w.* = r.next_shut(w)!!.*\n"
      "    return r.count_over(o)\n"
      "}\n"
      "_ = sizeof(r.shut)\n"
      "fn k(w: *r.shut, o: *r.over) -> i32 => w.size + o.size\n",
      "%1$s/no_layout.chibi:2:25: `shut` works only through a pointer: the header declares it without a body\n"
      "%1$s/no_layout.chibi:2:36: `struct over` works only through a pointer: it needs an alignment chibi can't give it\n"
      "%1$s/no_layout.chibi:3:24: `uneven` works only through a pointer: it needs an alignment chibi can't give it\n"
      "%1$s/no_layout.chibi:6:6: `struct over` works only through a pointer: it needs an alignment chibi can't give it\n"
      "%1$s/no_layout.chibi:7:8: `uneven` works only through a pointer: it needs an alignment chibi can't give it\n"
      "%1$s/no_layout.chibi:8:4: `shut` works only through a pointer: the header declares it without a body\n"
      "%1$s/no_layout.chibi:9:5: `shut` works only through a pointer: the header declares it without a body\n"
      "%1$s/no_layout.chibi:10:4: `struct over` works only through a pointer: it needs an alignment chibi can't give it\n"
      "%1$s/no_layout.chibi:11:6: `shut` works only through a pointer: the header declares it without a body\n"
      "%1$s/no_layout.chibi:13:6: `shut` works only through a pointer: the header declares it without a body\n"
      "%1$s/no_layout.chibi:13:27: `shut` works only through a pointer: the header declares it without a body\n"
      "%1$s/no_layout.chibi:16:14: `shut` works only through a pointer: the header declares it without a body\n"
      "%1$s/no_layout.chibi:17:42: the members of `shut` aren't known here: the header declares it without a body\n"
      "%1$s/no_layout.chibi:17:51: the members of `struct over` aren't known here: it needs an alignment chibi can't give it\n" },
    { "macros.chibi",
      "const sh := import(\"shapes.h\", .prefix = \"sh_\")\n_ = sh.SH_GONE\n_ = sh.SH_CALL\n_ = sh.SH_TEMP\n_ = sh.SH_HAS_BOTH\n_ = sh.SH_STR\n_ = sh.SH_LOG\n_ = sh.SH_SWAP\n"
      "_ = sh.SH_BUMP\n_ = sh.SH_AS\n_ = sh.SH_LENGTH\n_ = sh.SH_PAIRS\n_ = sh.SH_MARK\n_ = sh.SH_MUST\n_ = sh.SH_DEEP_96\n_ = sh.SH_OPEN\n_ = sh.SH_FIELD\n_ = sh.SH_KIND_OF\n",
      "%1$s/macros.chibi:2:8: `SH_GONE` can't be imported from C yet: it expands to `SH_GONE_renamed`, which isn't declared\n"
      "%1$s/macros.chibi:4:8: the package `sh` has no member `SH_TEMP`\n"
      "%1$s/macros.chibi:5:8: `SH_HAS_BOTH` can't be imported from C yet: it is a macro that uses the text of its argument\n"
      "%1$s/macros.chibi:6:8: `SH_STR` can't be imported from C yet: it is a macro that uses the text of its argument\n"
      "%1$s/macros.chibi:7:8: `SH_LOG` can't be imported from C yet: it is a macro that takes a variable number of arguments\n"
      "%1$s/macros.chibi:8:8: `SH_SWAP` can't be imported from C yet: it is a macro whose body is statements\n"
      "%1$s/macros.chibi:9:8: `SH_BUMP` can't be imported from C yet: it is a macro that changes its argument or takes its address\n"
      "%1$s/macros.chibi:10:8: `SH_AS` can't be imported from C yet: it is a macro that takes a type\n"
      "%1$s/macros.chibi:11:8: `SH_LENGTH` can't be imported from C yet: it is a macro that uses the type of its argument\n"
      "%1$s/macros.chibi:12:8: `SH_PAIRS` can't be imported from C yet: it is a macro whose expansion `a, b` the import can't translate\n"
      "%1$s/macros.chibi:13:8: `SH_MARK` can't be imported from C yet: it is a macro whose result depends on a field's type, which the import can't know\n"
      "%1$s/macros.chibi:14:8: `SH_MUST` can't be imported from C yet: it passes NULL where `sh_must` takes a pointer that can't be null\n"
      "%1$s/macros.chibi:15:8: `SH_DEEP_96` can't be imported from C yet: it is a macro whose expansion `-(-(-(-(-(-(-(-(-(-(-(-(-(-(-(-(-(-(-(-(-(-(-(-(-(-(-(-(-...` the import can't translate\n"
      "%1$s/macros.chibi:16:8: `SH_OPEN` can't be imported from C yet: it is a macro that leaves a parenthesis open\n"
      "%1$s/macros.chibi:17:8: `SH_FIELD` can't be imported from C yet: it is a macro that takes a field's name\n"
      "%1$s/macros.chibi:18:8: `SH_KIND_OF` can't be imported from C yet: it is a macro that takes a type\n" },
    { "open.chibi", "const o := import \"open.h\"\n",
      "%1$s/open.chibi:1:19: can't import \"open.h\": clang stopped expanding the header's macros at `OPEN_NESTED`\n" },
};

static const char OPEN_H[] =
    "#define OPEN_RUN(x) run(x)\n"
    "#define OPEN_CALL(x) (void)OPEN_RUN(x\n"
    "#define OPEN_NESTED OPEN_CALL(1)\n"
    "#define OPEN_AFTER 1\n";

static const char VECTORS_H[] =
    "typedef __SVFloat32_t sv_f32;\n"
    "sv_f32 scale(sv_f32 x, __SVBool_t mask);\n"
    "__attribute__((__aarch64_vector_pcs__)) double vector_call(double x);\n";

static const char MISTAKES_H[] =
    "struct gap { unsigned , low : 3; int high; };\n"
    "int gap_low(struct gap *g);\n"
    "struct loose { int a; _Static_assert };\n"
    "int loosen(struct loose *x);\n"
    "static inline int body(void) { _Static_assert }\n"
    "struct wide { int bits : 200; };\n"
    "int wide_bits(struct wide w);\n"
    "enum odd { ODD_A = 1, ODD_B = , ODD_C };\n"
    "int counts[2.5];\n"
    "int sizes[-1];\n"
    "int (nested;\n"
    "int nothing(int x) __asm__();\n"
    "static const int LIMIT = 1 / 0;\n"
    "static const double HUGE_RATIO = 1e300 * 1e300;\n"
    "static const int ROOM = 3 << 2;\n"
    "int last(int x);\n";

typedef struct
{
    const char *name;
    const char *text;
    const char *error;
    bool build_only;
} BadFile;

static const BadFile BAD_FILES[] = {
    { "missing.chibi", NULL, "chibi: %s/missing.chibi: cannot open\n", false },
    { "bad_string.chibi", "fn f() -> int {\n    return \"abc\n}\n", "%s/bad_string.chibi:2:16: unterminated string\n", false },
    { "bad_parse.chibi", "fn f() -> int {\n    return 1 +\n}\n", "%s/bad_parse.chibi:3:1: expected an expression\n", false },
    { "bad_check.chibi", "fn f() -> int {\n    return x\n}\n", "%s/bad_check.chibi:2:12: unknown name `x`\n", false },
    { "no_main.chibi", "const RUNS := (extern fn() -> i32).[main]\n\nfn main() -> i32 {\n    return 0\n}\n", "chibi: the program has no code at the top level of %s/no_main.chibi and no `export fn main`\n", true },
    { "int_main.chibi", "export fn main() -> int {\n    return 1\n}\n", "%s/int_main.chibi:1:11: `export fn main` must return `i32`\n", true },
    { "only_dots.chibi",
      "extern fn tally(..) -> int\nexport fn main() -> i32 {\n    return 0\n}\n",
      "chibi: C11 can't declare an `extern fn` that takes only `..`\n",
      false },
    { "main_beside.chibi",
      "fn main() -> i32 {\n    return 0\n}\nreturn main()\n",
      "%1$s/main_beside.chibi:1:4: the program starts with the code at the top level of `%1$s/main_beside.chibi`, so it can't declare `main`\n",
      false },
    { "main_symbol.chibi",
      "export \"main\" fn start() -> i32 {\n    return 0\n}\nreturn 1\n",
      "%1$s/main_symbol.chibi:1:18: the program starts with the code at the top level of `%1$s/main_symbol.chibi`, so it can't declare `main`\n",
      false },
    { "args_no_code.chibi",
      "import \"std/os\"\nexport fn main() -> i32 {\n    return i32(os.args.len)\n}\n",
      "%s/args_no_code.chibi:3:19: `os.args` is set only when the program starts with code at its top level, not with `export fn main`\n",
      false },
};

typedef struct
{
    const char *args[5];
    const char *error;
    bool usage;
} BadArgs;

static const BadArgs BAD_ARGS[] = {
    { { "chibi" }, "", true },
    { { "chibi", "build" }, "", true },
    { { "chibi", "c" }, "", true },
    { { "chibi", "run" }, "", true },
    { { "chibi", "hints" }, "", true },
    { { "chibi", "tokens" }, "", true },
    { { "chibi", "tokens", "a.chibi", "b.chibi" }, "", true },
    { { "chibi", "build", "-x", "a.chibi" }, "chibi: unknown option -x\n", true },
    { { "chibi", "c", "--", "a.chibi" }, "chibi: unknown option --\n", true },
    { { "chibi", "build", "--layouts", "a.chibi" }, "chibi: unknown option --layouts\n", true },
    { { "chibi", "hints", "--run" }, "chibi: unknown option --run\n", true },
    { { "chibi", "hints", "-o", "a.chibi" }, "chibi: unknown option -o\n", true },
    { { "chibi", "hints", "--release-fast", "a.chibi" }, "chibi: unknown option --release-fast\n", true },
    { { "chibi", "c-header" }, "", true },
    { { "chibi", "c-header", "SDL_Init" }, "", true },
    { { "chibi", "c-header", "--release-fast", "a.h" }, "chibi: unknown option --release-fast\n", true },
    { { "chibi", "build", "a.chibi", "-o" }, "chibi: -o needs a file name\n", false },
    { { "chibi", "c", "a.chibi", "--target" }, "chibi: --target needs a target, such as arm64-linux\n", false },
    { { "chibi", "build", "program" }, "chibi: name the program with -o\n", false },
};

typedef struct
{
    const char *name;
    const char *program;
    int status;
    const char *want;
} Hints;

static const Hints HINTS[] = {
    { "sparks.chibi",
      "struct Spark { x: f32, y: f32, dx: f32, dy: f32, life: f32, hue: u8 }\n"
      "struct World { sparks: [..]Spark, lit: int }\n"
      "\n"
      "fn move(spark: *Spark, dt: f32) {\n"
      "    spark.x += spark.dx * dt\n"
      "    spark.y += spark.dy * dt\n"
      "}\n"
      "\n"
      "fn step(world: *World, dt: f32) {\n"
      "    for _ in 0..20 {\n"
      "        world.sparks.push(.{ 1, 2, 3, 4, 5, 6 })\n"
      "    }\n"
      "    for &spark in world.sparks {\n"
      "        move(spark, dt)\n"
      "        spark.life -= dt\n"
      "    }\n"
      "    i := 0\n"
      "    while i < world.sparks.len {\n"
      "        if world.sparks[i].life <= 0 {\n"
      "            _ = world.sparks.swap_remove(i)\n"
      "        } else {\n"
      "            i += 1\n"
      "        }\n"
      "    }\n"
      "    lit := 0\n"
      "    for spark in world.sparks {\n"
      "        if spark.hue > 9 { lit += 1 }\n"
      "    }\n"
      "    world.lit = lit\n"
      "}\n"
      "\n"
      "world: World\n"
      "for _ in 0..100 {\n"
      "    step(&world, 0.1)\n"
      "}\n",
      0,
      "%1$s/sparks.chibi:2:16: try `@soa [..]Spark` for `sparks`, so that loops can handle several elements at once\n"
      "%1$s/sparks.chibi:13:10: this loop uses 20 of the 24 bytes of each `Spark`\n"
      "%1$s/sparks.chibi:26:9: this loop uses 1 of the 24 bytes of each `Spark`\n" },
    { "bodies.chibi",
      "struct Body { x: f32, y: f32, dx: f32, dy: f32, mass: f32, next: int }\n"
      "bodies: [..]Body\n"
      "\n"
      "fn pull(a: *Body, b: *Body) {\n"
      "    a.dx += (b.x - a.x) * b.mass\n"
      "    a.dy += (b.y - a.y) * b.mass\n"
      "}\n"
      "\n"
      "fn step(first: int) {\n"
      "    for &body in bodies {\n"
      "        body.x += body.dx\n"
      "    }\n"
      "    i := first\n"
      "    while i >= 0 {\n"
      "        pull(&bodies[i], &bodies[bodies[i].next])\n"
      "        i = bodies[i].next\n"
      "    }\n"
      "}\n"
      "\n"
      "step(0)\n",
      0,
      "" },
    { "at_once.chibi",
      "struct Row { a: f32, b: f32, c: f32, n: int, kind: u8 }\n"
      "struct Table { moved: [..]Row, counted: [..]Row, most: [..]Row, clamped: [..]Row, shown: [..]Row, found: [..]Row, called: [..]Row, paired: [..]Row, resumed: [..]Row, shifted: [..]Row, jumped: [..]Row }\n"
      "struct Span { from: int, count: int }\n"
      "\n"
      "fn fall(row: *Row) {\n"
      "    row.b -= 9.8\n"
      "}\n"
      "\n"
      "fn place(span: *Span, i: int) {\n"
      "    span.from = i * 7 & 63\n"
      "}\n"
      "\n"
      "fn go(t: *Table, out: []f32) -> int {\n"
      "    for &row in t.moved { row.a += row.b }\n"
      "    n := 0\n"
      "    for row in t.counted {\n"
      "        if row.kind == 3 { n += 1 }\n"
      "    }\n"
      "    for row in t.most { n = max(n, row.n) }\n"
      "    for &row in t.clamped { row.a = if row.a < 10 then 10 else row.a }\n"
      "    for row, i in t.shown { out[i] = row.a * 2 }\n"
      "    for row in t.found {\n"
      "        if row.kind == 7 { break }\n"
      "    }\n"
      "    for &row in t.called { fall(row) }\n"
      "    for i in 1..t.paired.len { t.paired[i].a = t.paired[i - 1].b }\n"
      "    for &row in t.resumed {\n"
      "        if row.kind == 9 { n += 1 }\n"
      "        sum: { row.a += row.b }\n"
      "    }\n"
      "    span := Span.{ 2, n }\n"
      "    for i in 0..span.count { t.shifted[span.from + i].b = 0 }\n"
      "    other := span\n"
      "    for i in 0..n {\n"
      "        place(&other, i)\n"
      "        t.jumped[other.from + i].b = 0\n"
      "    }\n"
      "    return n\n"
      "}\n"
      "\n"
      "table: Table\n"
      "out: [64]f32\n"
      "println(\"{}\", go(&table, out))\n",
      0,
      "%1$s/at_once.chibi:2:115: try `@soa [..]Row` for `called`, so that loops can handle several elements at once\n"
      "%1$s/at_once.chibi:25:10: this loop uses 4 of the 32 bytes of each `Row`\n"
      "%1$s/at_once.chibi:2:83: try `@soa [..]Row` for `shown`, so that loops can handle several elements at once\n"
      "%1$s/at_once.chibi:21:9: this loop uses 4 of the 32 bytes of each `Row`\n"
      "%1$s/at_once.chibi:2:149: try `@soa [..]Row` for `resumed`, so that loops can handle several elements at once\n"
      "%1$s/at_once.chibi:27:10: this loop uses 9 of the 32 bytes of each `Row`\n"
      "%1$s/at_once.chibi:2:132: try `@soa [..]Row` for `paired`, so that loops can handle several elements at once\n"
      "%1$s/at_once.chibi:26:9: this loop uses 8 of the 32 bytes of each `Row`\n"
      "%1$s/at_once.chibi:2:32: try `@soa [..]Row` for `counted`, so that loops can handle several elements at once\n"
      "%1$s/at_once.chibi:16:9: this loop uses 1 of the 32 bytes of each `Row`\n"
      "%1$s/at_once.chibi:2:50: try `@soa [..]Row` for `most`, so that loops can handle several elements at once\n"
      "%1$s/at_once.chibi:19:9: this loop uses 8 of the 32 bytes of each `Row`\n"
      "%1$s/at_once.chibi:2:99: try `@soa [..]Row` for `found`, so that loops can handle several elements at once\n"
      "%1$s/at_once.chibi:22:9: this loop uses 1 of the 32 bytes of each `Row`\n"
      "%1$s/at_once.chibi:2:16: try `@soa [..]Row` for `moved`, so that loops can handle several elements at once\n"
      "%1$s/at_once.chibi:14:10: this loop uses 8 of the 32 bytes of each `Row`\n"
      "%1$s/at_once.chibi:2:65: try `@soa [..]Row` for `clamped`, so that loops can handle several elements at once\n"
      "%1$s/at_once.chibi:20:10: this loop uses 4 of the 32 bytes of each `Row`\n"
      "%1$s/at_once.chibi:2:167: try `@soa [..]Row` for `shifted`, so that loops can handle several elements at once\n"
      "%1$s/at_once.chibi:32:9: this loop uses 4 of the 32 bytes of each `Row`\n" },
    { "one_by_one.chibi",
      "struct Row { a: f32, b: f32, c: f32, n: int, kind: u8 }\n"
      "struct Pair { kind: u8, sum: int }\n"
      "struct Table { inner: [..]Row, summed: [..]Row, parted: [..]Row, divided: [..]Row, chosen: [..]Row, left: [..]Row, pushed: [..]Row, mixed: [..]Row, filled: [..]Row, late: [..]Row, kept: [..]Row, sent: [..]Row, sorted: [..]Row, lowered: [..]Row, stepped: [..]Row, drifted: [..]Row, ranked: [..]Row, paired: [..]Row, order: [..]int, by: int }\n"
      "\n"
      "fn fall(row: *Row) {\n"
      "    row.b -= 9.8\n"
      "}\n"
      "\n"
      "fn next(i: *int) {\n"
      "    i.* += 1\n"
      "}\n"
      "\n"
      "fn go(t: *Table, out: *[..]f32) -> f32 {\n"
      "    for &row in t.inner {\n"
      "        for k in 0..3 { row.a += f32(k) }\n"
      "    }\n"
      "    total: f32 = 0\n"
      "    for row in t.summed { total += row.a }\n"
      "    for &row in t.parted {\n"
      "        if row.a > 1 { row.b = 2 }\n"
      "    }\n"
      "    for &row in t.divided { row.n = row.n / t.by }\n"
      "    for &row in t.chosen {\n"
      "        switch row.kind {\n"
      "            0 => row.a = 1\n"
      "            _ => row.a = 2\n"
      "        }\n"
      "    }\n"
      "    for &row in t.left {\n"
      "        row.a = 1\n"
      "        if row.b > 3 { break }\n"
      "    }\n"
      "    for row in t.pushed { out.push(row.a) }\n"
      "    for i in t.order { t.mixed[i].a += 1 }\n"
      "    for &row in t.filled { row.* = .{ 1, 2, 3, 4, 5 } }\n"
      "    n := 0\n"
      "    for &row in t.late {\n"
      "        if row.a > 1 { n += row.n }\n"
      "    }\n"
      "    before := 0\n"
      "    for &row in t.kept {\n"
      "        row.n += before\n"
      "        before = row.n\n"
      "    }\n"
      "    for row, i in t.sent { t.mixed[t.order[i]].b = row.b }\n"
      "    for row in t.sorted {\n"
      "        switch row.kind {\n"
      "            0 => n += 1\n"
      "            _ => n += 2\n"
      "        }\n"
      "    }\n"
      "    for &row in t.lowered {\n"
      "        if row.a > 1 { fall(row) }\n"
      "    }\n"
      "    drift := 0\n"
      "    cursor := &drift\n"
      "    if t.by > 0 { cursor = &t.by }\n"
      "    for _ in 0..40 {\n"
      "        t.drifted[drift].a += 1\n"
      "        cursor.* += 3\n"
      "        drift += 1\n"
      "    }\n"
      "    rank := 0\n"
      "    for &row in t.ranked {\n"
      "        if row.kind == 1 { rank += 1 }\n"
      "        row.n = rank\n"
      "    }\n"
      "    pair := Pair.{ 0, 0 }\n"
      "    for &row in t.paired {\n"
      "        pair.kind = row.kind\n"
      "        pair.sum = pair.sum * 3 + row.n\n"
      "        row.n = int(pair.kind)\n"
      "    }\n"
      "    at := 0\n"
      "    while at < t.stepped.len {\n"
      "        t.stepped[at].a += 1\n"
      "        next(&at)\n"
      "        at += 1\n"
      "    }\n"
      "    return total + f32(n)\n"
      "}\n"
      "\n"
      "table: Table\n"
      "out: [..]f32\n"
      "println(\"{}\", go(&table, &out))\n",
      0,
      "" },
    { "searches.chibi",
      "struct Foe { x: f32, y: f32, hp: int, kind: u8, awake: bool }\n"
      "struct World { hit: [..]Foe, calm: [..]Foe, torn: [..]Foe, shaken: [..]Foe, guarded: [..]Foe, first: [..]Foe, passed: [..]Foe, other: [..]Foe, later: [..]Foe }\n"
      "\n"
      "fn hurt(world: *World, x: f32) -> int {\n"
      "    for &foe, i in world.hit {\n"
      "        if foe.x < x {\n"
      "            foe.hp -= 1\n"
      "            println(\"{}\", i)\n"
      "            return i\n"
      "        }\n"
      "    }\n"
      "    return -1\n"
      "}\n"
      "\n"
      "fn wake(world: *World) -> int {\n"
      "    n := 0\n"
      "    for &foe in world.calm {\n"
      "        if foe.kind == 1 {\n"
      "            n += 1\n"
      "        } else {\n"
      "            foe.awake = true\n"
      "            break\n"
      "        }\n"
      "    }\n"
      "    for &foe in world.torn {\n"
      "        if foe.kind == 3 {\n"
      "            for k in 0..3 { foe.y += f32(k) }\n"
      "            break\n"
      "        }\n"
      "        n += foe.hp\n"
      "    }\n"
      "    for &foe in world.shaken {\n"
      "        foe.x += 1\n"
      "        if foe.hp < 0 { break }\n"
      "    }\n"
      "    for &foe in world.guarded {\n"
      "        if foe.hp < 0 { continue }\n"
      "        foe.x += 1\n"
      "    }\n"
      "    for &foe in world.first {\n"
      "        if foe.kind == 4 {\n"
      "            foe.hp = 0\n"
      "            break\n"
      "        } else {\n"
      "            n += 1\n"
      "        }\n"
      "    }\n"
      "    for &foe in world.passed {\n"
      "        if foe.kind == 5 {\n"
      "            foe.hp = 0\n"
      "            continue\n"
      "        }\n"
      "        n += 1\n"
      "    }\n"
      "    total: f32 = 0\n"
      "    for &foe in world.other {\n"
      "        if foe.kind == 6 { break } else { total += foe.x }\n"
      "    }\n"
      "    for &foe in world.later {\n"
      "        if foe.kind == 7 { break }\n"
      "        sum: { total += foe.x }\n"
      "    }\n"
      "    return n + int(total)\n"
      "}\n"
      "\n"
      "world: World\n"
      "println(\"{} {}\", hurt(&world, 3), wake(&world))\n",
      0,
      "%1$s/searches.chibi:2:16: try `@soa [..]Foe` for `hit`, so that loops can handle several elements at once\n"
      "%1$s/searches.chibi:5:10: this loop uses 12 of the 24 bytes of each `Foe`\n"
      "%1$s/searches.chibi:2:45: try `@soa [..]Foe` for `torn`, so that loops can handle several elements at once\n"
      "%1$s/searches.chibi:25:10: this loop uses 13 of the 24 bytes of each `Foe`\n"
      "%1$s/searches.chibi:2:95: try `@soa [..]Foe` for `first`, so that loops can handle several elements at once\n"
      "%1$s/searches.chibi:40:10: this loop uses 9 of the 24 bytes of each `Foe`\n"
      "%1$s/searches.chibi:2:30: try `@soa [..]Foe` for `calm`, so that loops can handle several elements at once\n"
      "%1$s/searches.chibi:17:10: this loop uses 2 of the 24 bytes of each `Foe`\n" },
    { "ends.chibi",
      "struct Foe { x: f32, y: f32, hp: int, kind: u8, awake: bool }\n"
      "struct World { whole: [..]Foe, last: [..]Foe, first: [..]Foe, given: [..]Foe, turned: [..]Foe, deep: [..]Foe, both: [..]Foe, other: [..]Foe, rest: [..]Foe, outer: [..]Foe, awake: [..]Foe, again: [..]Foe, stop: bool }\n"
      "\n"
      "fn count(world: *World, most: int) -> int {\n"
      "    for i in 0..=most {\n"
      "        world.whole[i].x += 1\n"
      "    }\n"
      "    i := 0\n"
      "    while true {\n"
      "        world.last[i].x += 1\n"
      "        i += 1\n"
      "        if i >= world.last.len { break }\n"
      "    }\n"
      "    for &foe, k in world.first {\n"
      "        if k == most { break }\n"
      "        foe.x += 1\n"
      "    }\n"
      "    for &foe, k in world.given {\n"
      "        foe.x += 1\n"
      "        if k < most { i += 1 } else { return k }\n"
      "    }\n"
      "    return i\n"
      "}\n"
      "\n"
      "fn stop(world: *World, most: int) {\n"
      "    for &foe, k in world.turned {\n"
      "        foe.x += 1\n"
      "        if world.stop { break }\n"
      "        _ = k\n"
      "    }\n"
      "    for &foe, k in world.deep {\n"
      "        foe.x += 1\n"
      "        if k > 9 { if k == most { break } }\n"
      "    }\n"
      "    for &foe, k in world.both {\n"
      "        foe.x += 1\n"
      "        if k > 9 and k == most { break }\n"
      "    }\n"
      "    for k in 0..3 {\n"
      "        for &foe in world.other {\n"
      "            foe.x += 1\n"
      "            if k == most { break }\n"
      "        }\n"
      "    }\n"
      "    i := 0\n"
      "    while i < world.rest.len {\n"
      "        foe := &world.rest[i]\n"
      "        i += 1\n"
      "        if foe.hp < 0 { continue }\n"
      "        foe.x += 1\n"
      "    }\n"
      "    groups: for k in 0..most {\n"
      "        for &foe in world.outer {\n"
      "            foe.x += 1\n"
      "            if foe.hp == k { continue groups }\n"
      "        }\n"
      "    }\n"
      "    for &foe in world.awake {\n"
      "        foe.x += 1\n"
      "        if foe.awake { break }\n"
      "    }\n"
      "    k := 0\n"
      "    teams: while k < most {\n"
      "        k += 1\n"
      "        i = 0\n"
      "        while i < world.again.len {\n"
      "            foe := &world.again[i]\n"
      "            i += 1\n"
      "            foe.x += 1\n"
      "            if foe.hp == k { continue teams }\n"
      "        }\n"
      "    }\n"
      "}\n"
      "\n"
      "world: World\n"
      "println(\"{}\", count(&world, 40))\n"
      "stop(&world, 40)\n",
      0,
      "%1$s/ends.chibi:2:63: try `@soa [..]Foe` for `given`, so that loops can handle several elements at once\n"
      "%1$s/ends.chibi:18:10: this loop uses 4 of the 24 bytes of each `Foe`\n"
      "%1$s/ends.chibi:2:32: try `@soa [..]Foe` for `last`, so that loops can handle several elements at once\n"
      "%1$s/ends.chibi:9:11: this loop uses 4 of the 24 bytes of each `Foe`\n"
      "%1$s/ends.chibi:2:47: try `@soa [..]Foe` for `first`, so that loops can handle several elements at once\n"
      "%1$s/ends.chibi:14:10: this loop uses 4 of the 24 bytes of each `Foe`\n"
      "%1$s/ends.chibi:2:16: try `@soa [..]Foe` for `whole`, so that loops can handle several elements at once\n"
      "%1$s/ends.chibi:5:9: this loop uses 4 of the 24 bytes of each `Foe`\n" },
    { "kept.chibi",
      "struct Point { x: f32, y: f32, z: f32 }\n"
      "struct Pair { a: int, b: int }\n"
      "struct Row { at: Point, n: int, m: int, kind: u8 }\n"
      "struct Table { lowest: [..]Row, added: [..]Row, tallied: [..]Row, looked_up: [..]Row, summed: [..]Row, marked: [..]Row, moved: [..]Row }\n"
      "\n"
      "fn go(t: *Table, total: *int) -> f32 {\n"
      "    low: Point\n"
      "    for row in t.lowest { low = min(low, row.at) }\n"
      "    pair: Pair\n"
      "    for row in t.added {\n"
      "        pair.a += row.n\n"
      "        pair.b = max(pair.b, row.m)\n"
      "    }\n"
      "    counts: [256]int\n"
      "    for row in t.tallied { counts[row.kind] = 1 }\n"
      "    for &row in t.looked_up { row.n = counts[row.kind] }\n"
      "    sum := 0\n"
      "    for &row in t.summed {\n"
      "        sum += row.n\n"
      "        row.m = sum\n"
      "    }\n"
      "    for row in t.marked { total.* = row.n }\n"
      "    for &row in t.moved {\n"
      "        half := row.at * 0.5\n"
      "        row.at = half + half\n"
      "    }\n"
      "    return low.x + f32(pair.a + pair.b + counts[3])\n"
      "}\n"
      "\n"
      "table: Table\n"
      "total := 0\n"
      "println(\"{}\", go(&table, &total))\n",
      0,
      "%1$s/kept.chibi:4:121: try `@soa [..]Row` for `moved`, so that loops can handle several elements at once\n"
      "%1$s/kept.chibi:23:10: this loop uses 12 of the 40 bytes of each `Row`\n"
      "%1$s/kept.chibi:4:33: try `@soa [..]Row` for `added`, so that loops can handle several elements at once\n"
      "%1$s/kept.chibi:10:9: this loop uses 16 of the 40 bytes of each `Row`\n" },
    { "rare.chibi",
      "struct Foe { x: f32, y: f32, speed: f32, hp: int, next: int }\n"
      "struct Tween { from: f32, to: f32, time: f32, target: int, done: bool }\n"
      "struct Glyph { x: f32, y: f32, width: f32, code: int, page: int }\n"
      "struct Voice { at: f32, step: f32, loud: f32, fade: f32, note: int }\n"
      "struct World { foes: [..]Foe, graves: [..]Foe, tweens: [..]Tween, glyphs: [..]Glyph, split: [..]Foe, picked: [..]Foe, chased: [..]Foe, order: [64]int, voices: [32]Voice, mix: [64]f32 }\n"
      "\n"
      "fn bury(world: *World) {\n"
      "    for foe in world.foes {\n"
      "        if foe.hp <= 0 { world.graves.push(foe) }\n"
      "    }\n"
      "}\n"
      "\n"
      "fn renew(world: *World) {\n"
      "    for i in 0..64 { world.tweens.push(.{ 0, 1, 0, i, false }) }\n"
      "    for &tween in world.tweens { tween.time += 1 }\n"
      "}\n"
      "\n"
      "fn write(world: *World) {\n"
      "    world.glyphs.clear()\n"
      "    for i in 0..64 { world.glyphs.push(.{ 0, 0, 9, i, 1 }) }\n"
      "    for &glyph in world.glyphs { glyph.x += 1 }\n"
      "}\n"
      "\n"
      "fn part(world: *World) {\n"
      "    for _ in 0..7 {\n"
      "        for &foe in world.split { foe.x += foe.speed }\n"
      "    }\n"
      "    n := 0\n"
      "    for foe in world.split {\n"
      "        if foe.hp > 0 { n += 1 } else { world.graves.push(foe) }\n"
      "    }\n"
      "    for &foe in world.picked { foe.x = 0 }\n"
      "    for i in 0..64 {\n"
      "        at := world.order[i]\n"
      "        if i > 9 { world.picked[at].x = 1 }\n"
      "        world.picked[at].y = world.picked[at].speed + f32(world.picked[at].hp)\n"
      "    }\n"
      "    for &foe in world.chased { foe.x = 0 }\n"
      "    for i in 0..64 {\n"
      "        if i > 9 {\n"
      "            foe := &world.chased[world.order[i]]\n"
      "            foe.y = foe.speed + foe.x + f32(foe.hp)\n"
      "        }\n"
      "    }\n"
      "}\n"
      "\n"
      "fn sum_up(count: int) -> int {\n"
      "    fresh: [..]Foe\n"
      "    for i in 0..64 { fresh.push(.{ 0, 0, 0, i, 0 }) }\n"
      "    sum := 0\n"
      "    for foe in fresh { sum += foe.hp }\n"
      "    grown: [..]Foe\n"
      "    for i in 0..9 { grown.push(.{ 0, 0, 0, i, 0 }) }\n"
      "    for _ in 0..9 {\n"
      "        for &foe in grown { foe.x += foe.speed }\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn play(world: *World) {\n"
      "    for &voice in world.voices { voice.at = 0 }\n"
      "    for &voice in world.voices {\n"
      "        for &out in world.mix {\n"
      "            out.* += sin(voice.at) * voice.loud\n"
      "            voice.at += voice.step\n"
      "            voice.loud *= voice.fade\n"
      "        }\n"
      "    }\n"
      "}\n"
      "\n"
      "world: World\n"
      "for _ in 0..5 {\n"
      "    for &foe in world.foes { foe.x += foe.speed }\n"
      "}\n"
      "bury(&world)\n"
      "renew(&world)\n"
      "write(&world)\n"
      "part(&world)\n"
      "_ = sum_up(3)\n"
      "play(&world)\n",
      0,
      "%1$s/rare.chibi:52:5: try `@soa [..]Foe` for `grown`, so that loops can handle several elements at once\n"
      "%1$s/rare.chibi:55:14: this loop uses 8 of the 32 bytes of each `Foe`\n"
      "%1$s/rare.chibi:5:86: try `@soa [..]Foe` for `split`, so that loops can handle several elements at once\n"
      "%1$s/rare.chibi:26:14: this loop uses 8 of the 32 bytes of each `Foe`\n"
      "%1$s/rare.chibi:29:9: against it: this loop copies each `Foe` as a whole, and would have to gather its fields first\n"
      "%1$s/rare.chibi:5:16: try `@soa [..]Foe` for `foes`, so that loops can handle several elements at once\n"
      "%1$s/rare.chibi:73:10: this loop uses 8 of the 32 bytes of each `Foe`\n"
      "%1$s/rare.chibi:8:9: against it: this loop copies each `Foe` as a whole, and would have to gather its fields first\n"
      "%1$s/rare.chibi:5:48: try `@soa [..]Tween` for `tweens`, so that loops can handle several elements at once\n"
      "%1$s/rare.chibi:15:10: this loop uses 4 of the 32 bytes of each `Tween`\n"
      "%1$s/rare.chibi:14:22: against it: this line uses 5 fields of one `Tween`, which would then lie apart\n"
      "%1$s/rare.chibi:5:119: try `@soa [..]Foe` for `chased`, so that loops can handle several elements at once\n"
      "%1$s/rare.chibi:38:10: this loop uses 4 of the 32 bytes of each `Foe`\n"
      "%1$s/rare.chibi:41:13: against it: this line uses 4 fields of one `Foe`, which would then lie apart\n" },
    { "swapped.chibi",
      "struct Foe { x: f32, y: f32, speed: f32, hp: int, next: int }\n"
      "foes: [256]Foe\n"
      "count := 256\n"
      "\n"
      "fn step() {\n"
      "    for i in 0..count { foes[i].x += foes[i].speed }\n"
      "    i := 0\n"
      "    while i < count {\n"
      "        if foes[i].hp < 0 {\n"
      "            count -= 1\n"
      "            foes[i] = foes[count]\n"
      "        } else {\n"
      "            i += 1\n"
      "        }\n"
      "    }\n"
      "}\n"
      "\n"
      "step()\n",
      0,
      "%1$s/swapped.chibi:2:1: try `@soa [256]Foe` for `foes`, so that loops can handle several elements at once\n"
      "%1$s/swapped.chibi:6:9: this loop uses 8 of the 32 bytes of each `Foe`\n"
      "%1$s/swapped.chibi:8:13: against it: this loop uses 5 fields of each `Foe`, which would then lie apart\n" },
    { "twice.chibi",
      "struct Row { a: f32, b: f32, c: f32, d: f32, n: int }\n"
      "struct Table { busy: [..]Row, calm: [..]Row, left: [..]Row, right: [..]Row, far: [..]Row, twin: [..]Row, joined: [..]Row, warm: [..]Row, cold: [..]Row, order: [..]u32 }\n"
      "\n"
      "fn soften(rows: []Row) {\n"
      "    for &row in rows { row.b *= 0.5 }\n"
      "}\n"
      "\n"
      "fn settle(t: *Table) {\n"
      "    for _ in 0..3 { soften(t.busy) }\n"
      "    near := &t.busy[3]\n"
      "    near.a = near.b + near.c + near.d\n"
      "}\n"
      "\n"
      "fn meet(t: *Table) {\n"
      "    for &row, i in t.left { row.a += t.right[i].a }\n"
      "    for k in 0..30 {\n"
      "        near := &t.right[t.order[k]]\n"
      "        near.a = near.b + near.c + near.d\n"
      "    }\n"
      "    for &row, i in t.twin {\n"
      "        row.a = t.twin[i + 1].b\n"
      "    }\n"
      "    for &row in t.twin { row.a = 0 }\n"
      "    for &row in t.twin { row.b = 0 }\n"
      "    for &row in t.joined { row.b = 0 }\n"
      "    for k in t.order { t.joined[k].a = t.joined[k * 3 & 63].b + t.joined[k * 5 & 63].c + t.joined[k * 7 & 63].d }\n"
      "}\n"
      "\n"
      "fn blend(t: *Table) {\n"
      "    for &row, i in t.warm {\n"
      "        $for k in 0..40 { row.a = sqrt(row.a * t.cold[i].b + f32($k)) }\n"
      "    }\n"
      "}\n"
      "\n"
      "fn often(t: *Table) {\n"
      "    rows: [64]Row\n"
      "    for &row in rows { row.a = 1 }\n"
      "    for &row in t.far { row.n += rows[3].n }\n"
      "}\n"
      "\n"
      "table: Table\n"
      "$for k in 0..3 {\n"
      "    for &row in table.calm { row.d += f32($k) }\n"
      "}\n"
      "for &row in table.calm { row.a += 1 }\n"
      "for &row in table.calm { row.b += 1 }; for &row in table.calm { row.c += 1 }\n"
      "for _ in 0..9 {\n"
      "    settle(&table)\n"
      "    often(&table)\n"
      "}\n"
      "meet(&table)\n",
      0,
      "%1$s/twice.chibi:2:16: try `@soa [..]Row` for `busy`, so that loops can handle several elements at once\n"
      "%1$s/twice.chibi:5:10: this loop uses 4 of the 24 bytes of each `Row`\n"
      "%1$s/twice.chibi:2:77: try `@soa [..]Row` for `far`, so that loops can handle several elements at once\n"
      "%1$s/twice.chibi:38:10: this loop uses 8 of the 24 bytes of each `Row`\n"
      "%1$s/twice.chibi:36:5: try `@soa [64]Row` for `rows`, so that loops can handle several elements at once\n"
      "%1$s/twice.chibi:37:10: this loop uses 4 of the 24 bytes of each `Row`\n"
      "%1$s/twice.chibi:2:31: try `@soa [..]Row` for `calm`, so that loops can handle several elements at once\n"
      "%1$s/twice.chibi:43:10: this loop uses 4 of the 24 bytes of each `Row`\n"
      "%1$s/twice.chibi:45:6: this loop uses 4 of the 24 bytes of each `Row`\n"
      "%1$s/twice.chibi:46:6: this loop uses 4 of the 24 bytes of each `Row`\n"
      "%1$s/twice.chibi:2:91: try `@soa [..]Row` for `twin`, so that loops can handle several elements at once\n"
      "%1$s/twice.chibi:20:10: this loop uses 8 of the 24 bytes of each `Row`\n"
      "%1$s/twice.chibi:23:10: this loop uses 4 of the 24 bytes of each `Row`\n"
      "%1$s/twice.chibi:24:10: this loop uses 4 of the 24 bytes of each `Row`\n"
      "%1$s/twice.chibi:2:123: try `@soa [..]Row` for `warm`, so that loops can handle several elements at once\n"
      "%1$s/twice.chibi:30:10: this loop uses 4 of the 24 bytes of each `Row`\n"
      "%1$s/twice.chibi:2:138: try `@soa [..]Row` for `cold`, so that loops can handle several elements at once\n"
      "%1$s/twice.chibi:30:10: this loop uses 4 of the 24 bytes of each `Row`\n"
      "%1$s/twice.chibi:2:106: try `@soa [..]Row` for `joined`, so that loops can handle several elements at once\n"
      "%1$s/twice.chibi:25:10: this loop uses 4 of the 24 bytes of each `Row`\n"
      "%1$s/twice.chibi:2:46: try `@soa [..]Row` for `left`, so that loops can handle several elements at once\n"
      "%1$s/twice.chibi:15:10: this loop uses 4 of the 24 bytes of each `Row`\n" },
    { "passed.chibi",
      "struct Foe { x: f32, y: f32, speed: f32, hp: int, next: int }\n"
      "struct World { foes: [..]Foe, ghosts: [..]Foe, lent: [..]Foe, drawn: [..]Foe, healed: [..]Foe, hurt: [..]Foe, order: [64]int }\n"
      "struct View { ghosts: []Foe }\n"
      "extern \"draw\" fn draw(foes: [*]Foe, count: i32)\n"
      "\n"
      "fn heal(foe: ?*Foe) {\n"
      "    if foe {\n"
      "        foe.hp += int(foe.x + foe.y + foe.speed)\n"
      "    }\n"
      "}\n"
      "\n"
      "fn hurt(foe: *Foe) {\n"
      "    me := foe\n"
      "    me.hp -= int(me.x + me.y + me.speed)\n"
      "}\n"
      "\n"
      "fn touch(world: *World) {\n"
      "    for &foe in world.healed { foe.x = 0 }\n"
      "    for i in world.order { heal(&world.healed[i]) }\n"
      "    for &foe in world.hurt { foe.x = 0 }\n"
      "    for i in world.order { hurt(&world.hurt[i]) }\n"
      "}\n"
      "\n"
      "fn living(world: *World) -> []Foe {\n"
      "    return world.foes[0..]\n"
      "}\n"
      "\n"
      "fn lend(world: *World) -> [..]Foe {\n"
      "    return world.lent\n"
      "}\n"
      "\n"
      "fn borrow(world: *World) {\n"
      "    rows := lend(world)\n"
      "    for &row in rows { row.y = 0 }\n"
      "}\n"
      "\n"
      "fn show(foes: []Foe) {\n"
      "    draw(foes.ptr, i32(foes.len))\n"
      "}\n"
      "\n"
      "fn fade(view: *View) {\n"
      "    for &ghost in view.ghosts { ghost.y *= 0.9 }\n"
      "}\n"
      "\n"
      "world: World\n"
      "view: View\n"
      "view.ghosts = world.ghosts[0..]\n"
      "for &foe in living(&world) { foe.x += foe.speed }\n"
      "for _ in 0..20 { fade(&view) }\n"
      "borrow(&world)\n"
      "touch(&world)\n"
      "for &foe in world.drawn { foe.x += 1 }\n"
      "show(world.drawn)\n",
      0,
      "%1$s/passed.chibi:2:31: try `@soa [..]Foe` for `ghosts`, so that loops can handle several elements at once\n"
      "%1$s/passed.chibi:42:10: this loop uses 4 of the 32 bytes of each `Foe`\n"
      "%1$s/passed.chibi:2:16: try `@soa [..]Foe` for `foes`, so that loops can handle several elements at once\n"
      "%1$s/passed.chibi:48:6: this loop uses 8 of the 32 bytes of each `Foe`\n"
      "%1$s/passed.chibi:2:48: try `@soa [..]Foe` for `lent`, so that loops can handle several elements at once\n"
      "%1$s/passed.chibi:34:10: this loop uses 4 of the 32 bytes of each `Foe`\n"
      "%1$s/passed.chibi:33:5: try `@soa [..]Foe` for `rows`, so that loops can handle several elements at once\n"
      "%1$s/passed.chibi:34:10: this loop uses 4 of the 32 bytes of each `Foe`\n" },
    { "calls.chibi",
      "struct Foe { x: f32, y: f32, speed: f32, hp: int, kind: u8, path: [..]f32 }\n"
      "struct Point { x: f32, y: f32 }\n"
      "struct Spot { at: int, to: int, by: int }\n"
      "struct Pair { kind: u8, sum: int }\n"
      "struct World { pulled: [..]Foe, relayed: [..]Foe, stored: [..]Foe, split: [..]Foe, warm: [..]Foe, mixed: [..]Foe, counted: [..]Foe, nested: [..]Foe, shaken: [..]Foe, rolled: [..]Foe, aimed: [..]Foe, driven: [..]Foe, hurt: [..]Foe, sought: [..]Foe, blown: [..]Foe, peeked: [..]Foe, traced: [..]Foe, begun: [..]Foe, spotted: [..]Foe, sums: [..]f32, speeds: [8]f32, pull: f32, count: int }\n"
      "\n"
      "fn pull(world: *World, foe: *Foe) {\n"
      "    foe.y += world.pull\n"
      "}\n"
      "\n"
      "fn relay(foe: *Foe, world: *World) {\n"
      "    pull(world, foe)\n"
      "}\n"
      "\n"
      "fn put(out: [*]f32, at: int, x: f32) {\n"
      "    out[at] = x\n"
      "}\n"
      "\n"
      "fn fill(to: *Point, x: f32) {\n"
      "    to.x = x\n"
      "    to.y = x * 2\n"
      "}\n"
      "\n"
      "fn heat(world: *World) -> int => world.count\n"
      "\n"
      "fn mix(foe: *Foe) {\n"
      "    foe.x = foe.x * foe.x + foe.y * foe.y + foe.speed * foe.speed\n"
      "    foe.y = foe.x * foe.y + foe.speed\n"
      "    foe.speed = foe.x + foe.y + foe.speed\n"
      "    foe.x = foe.x - foe.y\n"
      "}\n"
      "\n"
      "fn count(world: *World, foe: *Foe) {\n"
      "    foe.y += 1\n"
      "    world.count += 1\n"
      "}\n"
      "\n"
      "fn count_too(foe: *Foe, world: *World) {\n"
      "    me := foe\n"
      "    all := world\n"
      "    count(all, me)\n"
      "}\n"
      "\n"
      "fn random(state: *u64) -> f32 {\n"
      "    state.* = state.* *% 25214903917 +% 11\n"
      "    return f32(state.* >> 40)\n"
      "}\n"
      "\n"
      "seed: u64 = 7\n"
      "\n"
      "fn roll() -> f32 {\n"
      "    seed = seed *% 25214903917 +% 11\n"
      "    return f32(seed >> 40)\n"
      "}\n"
      "\n"
      "fn speed_of(world: *World, kind: u8) -> f32 => world.speeds[kind & 7]\n"
      "\n"
      "fn drive(world: *World, at: int) {\n"
      "    world.driven[at * at & 63].x = 0\n"
      "}\n"
      "\n"
      "fn seek(world: *World, kind: u8) -> f32 {\n"
      "    for speed in world.speeds {\n"
      "        if speed > f32(kind) { return speed }\n"
      "    }\n"
      "    return 0\n"
      "}\n"
      "\n"
      "fn blow(world: *World, foe: *Foe) {\n"
      "    foe.y += world.pull + world.speeds[foe.kind & 7]\n"
      "}\n"
      "\n"
      "fn peek(foe: *Foe) -> f32 => foe.speed\n"
      "\n"
      "fn glance(foe: *Foe) -> f32 => if foe.hp > 0 then peek(foe) else 0\n"
      "\n"
      "fn first_of(foe: *Foe) -> f32 => foe.path[0]\n"
      "\n"
      "fn begin(pair: *Pair, kind: u8) {\n"
      "    pair.kind = kind\n"
      "}\n"
      "\n"
      "fn spot(i: int) -> Spot => .{ i * i & 63, i, 1 }\n"
      "\n"
      "fn step(world: *World) -> int {\n"
      "    for &foe in world.pulled { pull(world, foe) }\n"
      "    for &foe in world.relayed { relay(foe, world) }\n"
      "    for &foe, i in world.stored { put(world.sums[0..].ptr, i, foe.x) }\n"
      "    for &foe in world.split {\n"
      "        to: Point\n"
      "        fill(&to, foe.x)\n"
      "        foe.y = to.y\n"
      "    }\n"
      "    n := 0\n"
      "    for &foe in world.warm {\n"
      "        if foe.hp > 3 { n += heat(world) }\n"
      "    }\n"
      "    for &foe in world.mixed { mix(foe) }\n"
      "    for &foe in world.counted { count(world, foe) }\n"
      "    for &foe in world.nested { count_too(foe, world) }\n"
      "    state: u64 = 5\n"
      "    for &foe in world.shaken { foe.x = random(&state) }\n"
      "    for &foe in world.rolled { foe.x = roll() }\n"
      "    for &foe in world.aimed { foe.x = speed_of(world, foe.kind) }\n"
      "    for &foe, i in world.driven { drive(world, i) }\n"
      "    for &foe in world.hurt {\n"
      "        if foe.hp > 3 { pull(world, foe) }\n"
      "    }\n"
      "    for &foe in world.sought { foe.x = seek(world, foe.kind) }\n"
      "    for &foe in world.blown { blow(world, foe) }\n"
      "    for &foe in world.peeked { foe.x = glance(foe) }\n"
      "    for &foe in world.traced { foe.x = first_of(foe) }\n"
      "    pair: Pair\n"
      "    for &foe in world.begun {\n"
      "        begin(&pair, foe.kind)\n"
      "        pair.sum = pair.sum * 3 + foe.hp\n"
      "        foe.hp = int(pair.kind)\n"
      "    }\n"
      "    for i in 0..n {\n"
      "        spot := spot(i)\n"
      "        world.spotted[spot.at + i].x = 0\n"
      "    }\n"
      "    return n\n"
      "}\n"
      "\n"
      "world: World\n"
      "_ = step(&world)\n",
      0,
      "%1$s/calls.chibi:5:99: try `@soa [..]Foe` for `mixed`, so that loops can handle several elements at once\n"
      "%1$s/calls.chibi:98:10: this loop uses 12 of the 64 bytes of each `Foe`\n"
      "%1$s/calls.chibi:5:33: try `@soa [..]Foe` for `relayed`, so that loops can handle several elements at once\n"
      "%1$s/calls.chibi:87:10: this loop uses 4 of the 64 bytes of each `Foe`\n"
      "%1$s/calls.chibi:5:51: try `@soa [..]Foe` for `stored`, so that loops can handle several elements at once\n"
      "%1$s/calls.chibi:88:10: this loop uses 4 of the 64 bytes of each `Foe`\n"
      "%1$s/calls.chibi:5:68: try `@soa [..]Foe` for `split`, so that loops can handle several elements at once\n"
      "%1$s/calls.chibi:89:10: this loop uses 8 of the 64 bytes of each `Foe`\n"
      "%1$s/calls.chibi:5:16: try `@soa [..]Foe` for `pulled`, so that loops can handle several elements at once\n"
      "%1$s/calls.chibi:86:10: this loop uses 4 of the 64 bytes of each `Foe`\n"
      "%1$s/calls.chibi:5:84: try `@soa [..]Foe` for `warm`, so that loops can handle several elements at once\n"
      "%1$s/calls.chibi:95:10: this loop uses 8 of the 64 bytes of each `Foe`\n" },
    { "touches.chibi",
      "struct Foe { x: f32, y: f32, hp: int }\n"
      "struct Wind { a: f32, b: f32, c: f32, d: f32, e: f32, f: f32, g: f32, h: f32, sum: f32 }\n"
      "struct World { few: [..]Foe, many: [..]Foe, winds: [2]Wind }\n"
      "\n"
      "fn blow(foe: *Foe, a: *f32, b: *f32, c: *f32, d: *f32) {\n"
      "    foe.x = a.* + b.* + c.* + d.*\n"
      "}\n"
      "\n"
      "fn push(foe: *Foe, a: *f32, b: *f32, c: *f32, d: *f32, e: *f32, f: *f32, g: *f32, h: *f32, i: *f32, j: *f32, k: *f32, l: *f32, m: *f32, n: *f32, o: *f32, p: *f32, sum: *f32) {\n"
      "    foe.x = a.* + b.* + c.* + d.* + e.* + f.* + g.* + h.* + i.* + j.* + k.* + l.* + m.* + n.* + o.* + p.*\n"
      "    sum.* += 1\n"
      "}\n"
      "\n"
      "world: World\n"
      "v := &world.winds[0]\n"
      "w := &world.winds[1]\n"
      "for &foe in world.few { blow(foe, &v.a, &v.b, &v.c, &v.d) }\n"
      "for &foe in world.many { push(foe, &v.a, &v.b, &v.c, &v.d, &v.e, &v.f, &v.g, &v.h, &w.a, &w.b, &w.c, &w.d, &w.e, &w.f, &w.g, &w.h, &w.sum) }\n",
      0,
      "%1$s/touches.chibi:3:16: try `@soa [..]Foe` for `few`, so that loops can handle several elements at once\n"
      "%1$s/touches.chibi:17:6: this loop uses 4 of the 16 bytes of each `Foe`\n" },
    { "constants.chibi",
      "const DEBUG := false\n"
      "const FAST := true\n"
      "struct Foe { x: f32, y: f32, z: f32, hp: int }\n"
      "struct World { checked: [..]Foe, kept: [..]Foe, other: [..]Foe, whole: [..]Foe, ended: [..]Foe, first: [..]Foe, count: int }\n"
      "\n"
      "fn step(world: *World, most: int) {\n"
      "    for &foe in world.checked {\n"
      "        if DEBUG {\n"
      "            for k in 0..3 {\n"
      "                if foe.hp > k { world.count += 1 } else { world.count += 2 }\n"
      "            }\n"
      "        }\n"
      "        foe.x += foe.y\n"
      "    }\n"
      "    for &foe in world.kept {\n"
      "        if FAST { foe.x += foe.y } else { world.count += 1 }\n"
      "    }\n"
      "    for &foe in world.other {\n"
      "        if DEBUG { world.count += 1 } else { foe.x += foe.y }\n"
      "    }\n"
      "    for &foe in world.whole {\n"
      "        foe.x += foe.y\n"
      "        if DEBUG { break }\n"
      "    }\n"
      "    for &foe, k in world.ended {\n"
      "        if FAST { if k == most { break } }\n"
      "        foe.x += foe.y\n"
      "    }\n"
      "    for &foe in world.first {\n"
      "        foe.x += foe.y\n"
      "        if FAST { break }\n"
      "    }\n"
      "}\n"
      "\n"
      "world: World\n"
      "step(&world, 50)\n"
      "println(\"{}\", world.count)\n",
      0,
      "%1$s/constants.chibi:4:81: try `@soa [..]Foe` for `ended`, so that loops can handle several elements at once\n"
      "%1$s/constants.chibi:25:10: this loop uses 8 of the 24 bytes of each `Foe`\n"
      "%1$s/constants.chibi:4:16: try `@soa [..]Foe` for `checked`, so that loops can handle several elements at once\n"
      "%1$s/constants.chibi:7:10: this loop uses 8 of the 24 bytes of each `Foe`\n"
      "%1$s/constants.chibi:4:34: try `@soa [..]Foe` for `kept`, so that loops can handle several elements at once\n"
      "%1$s/constants.chibi:15:10: this loop uses 8 of the 24 bytes of each `Foe`\n"
      "%1$s/constants.chibi:4:49: try `@soa [..]Foe` for `other`, so that loops can handle several elements at once\n"
      "%1$s/constants.chibi:18:10: this loop uses 8 of the 24 bytes of each `Foe`\n"
      "%1$s/constants.chibi:4:65: try `@soa [..]Foe` for `whole`, so that loops can handle several elements at once\n"
      "%1$s/constants.chibi:21:10: this loop uses 8 of the 24 bytes of each `Foe`\n" },
    { "shapes.chibi",
      "enum Key: u8 { a0, a1, a2, a3, a4, a5, a6, a7, b0, b1, b2, b3, b4, b5, b6, b7, c0, c1, c2, c3, c4, c5, c6, c7, d0, d1, d2, d3, d4, d5, d6, d7, e0, e1, e2, e3, e4, e5, e6, e7 }\n"
      "struct Strip { heat: [8]f32 }\n"
      "struct Pair { a: f32, b: f32 }\n"
      "struct Foe { x: f32, y: f32, depth: f32, speed: f32, hp: int }\n"
      "struct Pool($T: type) { items: [..]T }\n"
      "\n"
      "strips: [..]Strip\n"
      "pairs: [..]Pair\n"
      "halves: [..]Pair\n"
      "keys: [Key]Foe\n"
      "foes: Pool(Foe)\n"
      "sorted: [..]Foe\n"
      "\n"
      "for &strip in strips { strip.heat[3] = 0 }\n"
      "for &pair in pairs { pair.a += pair.b }\n"
      "for &pair in halves { pair.a += 1 }\n"
      "for &foe in keys { foe.x += foe.speed }\n"
      "for &foe in foes.items { foe.x += foe.speed }\n"
      "for _ in 0..60 {\n"
      "    for &foe in sorted {\n"
      "        foe.x += foe.speed\n"
      "        foe.y = foe.y * 0.9 + foe.speed\n"
      "        foe.depth = foe.y - foe.x\n"
      "    }\n"
      "}\n"
      "sorted.sort(fn(a, b) => a.depth < b.depth)\n",
      0,
      "%1$s/shapes.chibi:12:1: try `@soa [..]Foe` for `sorted`, so that loops can handle several elements at once\n"
      "%1$s/shapes.chibi:20:10: this loop uses 16 of the 24 bytes of each `Foe`\n"
      "%1$s/shapes.chibi:26:1: against it: this line copies a `Foe` as a whole, and would have to gather its fields first\n"
      "%1$s/shapes.chibi:5:25: try `@soa` for `items`, so that loops can handle several elements at once\n"
      "%1$s/shapes.chibi:18:6: this loop uses 8 of the 24 bytes of each `Foe`\n"
      "%1$s/shapes.chibi:9:1: try `@soa [..]Pair` for `halves`, so that loops can handle several elements at once\n"
      "%1$s/shapes.chibi:16:6: this loop uses 4 of the 8 bytes of each `Pair`\n" },
    { "grid.chibi",
      "struct Cell { heat: f32, wet: f32, kind: u32, seen: bool, left: f32 }\n"
      "grid: [8][64]Cell\n"
      "near: [16]Cell\n"
      "\n"
      "for &row in grid {\n"
      "    for &cell in row {\n"
      "        cell.heat *= 0.5\n"
      "    }\n"
      "}\n"
      "for &cell in near {\n"
      "    cell.heat *= 0.5\n"
      "}\n",
      0,
      "%1$s/grid.chibi:2:1: try `[8]@soa [64]Cell` for `grid`, so that loops can handle several elements at once\n"
      "%1$s/grid.chibi:6:10: this loop uses 4 of the 20 bytes of each `Cell`\n" },
    { "to_c.chibi",
      "struct Vertex { x: f32, y: f32, u: f32, v: f32, color: u32 }\n"
      "extern \"draw\" fn draw(vertices: [*]Vertex, count: i32)\n"
      "vertices: [..]Vertex\n"
      "for &vertex in vertices {\n"
      "    vertex.x += 1\n"
      "}\n"
      "draw(vertices.ptr, i32(vertices.len))\n",
      0,
      "" },
    { "pool.chibi",
      "struct Pool($T: type) { items: [..]T, unused: [..]u32 }\n"
      "struct Enemy { x: f32, y: f32, dx: f32, dy: f32, life: f32 }\n"
      "struct Shot { x: f32, y: f32, life: f32, from: u32, power: f32 }\n"
      "\n"
      "fn age(pool: *Pool($T), dt: f32) {\n"
      "    for &item in pool.items {\n"
      "        item.life -= dt\n"
      "    }\n"
      "}\n"
      "\n"
      "enemies: Pool(Enemy)\n"
      "shots: Pool(Shot)\n"
      "age(&enemies, 0.1)\n"
      "age(&shots, 0.1)\n",
      0,
      "%1$s/pool.chibi:1:25: try `@soa` for `items`, so that loops can handle several elements at once\n"
      "%1$s/pool.chibi:6:10: this loop uses 4 of the 20 bytes of each `Shot`\n"
      "%1$s/pool.chibi:6:10: this loop uses 4 of the 20 bytes of each `Enemy`\n" },
    { "numbers.chibi",
      "struct Pool($T: type) { items: [..]T }\n"
      "struct Enemy { x: f32, y: f32, life: f32, power: f32, next: int }\n"
      "\n"
      "enemies: Pool(Enemy)\n"
      "scores: Pool(int)\n"
      "for &enemy in enemies.items {\n"
      "    enemy.life -= 1\n"
      "}\n"
      "scores.items.push(1)\n",
      0,
      "" },
    { "targets.chibi",
      "struct Foe { x: f32, y: f32, speed: f32, hp: int, next: int }\n"
      "struct Shot { target: ?*Foe, x: f32 }\n"
      "\n"
      "fn aim(foes: []Foe, shots: []Shot) {\n"
      "    for _ in 0..10 {\n"
      "        for &foe in foes {\n"
      "            foe.x += foe.speed\n"
      "        }\n"
      "    }\n"
      "    for &shot, i in shots {\n"
      "        shot.target = &foes[i % foes.len]\n"
      "    }\n"
      "}\n"
      "\n"
      "fn bury(from: []Foe, to: *[..]Foe) {\n"
      "    for foe in from {\n"
      "        to.push(foe)\n"
      "    }\n"
      "}\n"
      "\n"
      "foes: [..]Foe\n"
      "ghosts: [..]Foe\n"
      "graves: [..]Foe\n"
      "shots: [..]Shot\n"
      "aim(foes, shots)\n"
      "for _ in 0..30 {\n"
      "    for &ghost in ghosts {\n"
      "        ghost.y += ghost.speed\n"
      "    }\n"
      "}\n"
      "bury(ghosts, &graves)\n",
      0,
      "%1$s/targets.chibi:22:1: try `@soa [..]Foe` for `ghosts`, so that loops can handle several elements at once\n"
      "%1$s/targets.chibi:27:10: this loop uses 8 of the 32 bytes of each `Foe`\n"
      "%1$s/targets.chibi:16:9: against it: this loop copies each `Foe` as a whole, and would have to gather its fields first\n"
      "%1$s/targets.chibi:21:1: try `@soa [..]Foe` for `foes`, so that loops can handle several elements at once\n"
      "%1$s/targets.chibi:6:14: this loop uses 8 of the 32 bytes of each `Foe`\n"
      "%1$s/targets.chibi:11:21: against it: this line passes on a pointer to a `Foe`, whose type would become `@soa *Foe`\n" },
    { "many.chibi",
      "import \"std/meta\"\n"
      "struct Row { a: f32, b: f32, c: f32, d: f32, e: f32 }\n"
      "struct Table { a: [..]Row, b: [..]Row, c: [..]Row, d: [..]Row, e: [..]Row, f: [..]Row, g: [..]Row, h: [..]Row, i: [..]Row, j: [..]Row, k: [..]Row, l: [..]Row }\n"
      "table: Table\n"
      "$for column in meta.fields(Table) {\n"
      "    for &row in table.$(column.name) {\n"
      "        row.a *= 0.5\n"
      "    }\n"
      "}\n",
      0,
      "%1$s/many.chibi:3:16: try `@soa [..]Row` for `a`, so that loops can handle several elements at once\n"
      "%1$s/many.chibi:6:10: this loop uses 4 of the 20 bytes of each `Row`\n"
      "%1$s/many.chibi:3:28: try `@soa [..]Row` for `b`, so that loops can handle several elements at once\n"
      "%1$s/many.chibi:6:10: this loop uses 4 of the 20 bytes of each `Row`\n"
      "%1$s/many.chibi:3:40: try `@soa [..]Row` for `c`, so that loops can handle several elements at once\n"
      "%1$s/many.chibi:6:10: this loop uses 4 of the 20 bytes of each `Row`\n"
      "%1$s/many.chibi:3:52: try `@soa [..]Row` for `d`, so that loops can handle several elements at once\n"
      "%1$s/many.chibi:6:10: this loop uses 4 of the 20 bytes of each `Row`\n"
      "%1$s/many.chibi:3:64: try `@soa [..]Row` for `e`, so that loops can handle several elements at once\n"
      "%1$s/many.chibi:6:10: this loop uses 4 of the 20 bytes of each `Row`\n"
      "%1$s/many.chibi:3:76: try `@soa [..]Row` for `f`, so that loops can handle several elements at once\n"
      "%1$s/many.chibi:6:10: this loop uses 4 of the 20 bytes of each `Row`\n"
      "%1$s/many.chibi:3:88: try `@soa [..]Row` for `g`, so that loops can handle several elements at once\n"
      "%1$s/many.chibi:6:10: this loop uses 4 of the 20 bytes of each `Row`\n"
      "%1$s/many.chibi:3:100: try `@soa [..]Row` for `h`, so that loops can handle several elements at once\n"
      "%1$s/many.chibi:6:10: this loop uses 4 of the 20 bytes of each `Row`\n"
      "%1$s/many.chibi:3:112: try `@soa [..]Row` for `i`, so that loops can handle several elements at once\n"
      "%1$s/many.chibi:6:10: this loop uses 4 of the 20 bytes of each `Row`\n"
      "%1$s/many.chibi:3:124: try `@soa [..]Row` for `j`, so that loops can handle several elements at once\n"
      "%1$s/many.chibi:6:10: this loop uses 4 of the 20 bytes of each `Row`\n"
      "2 more lists could gain too\n" },
    { "scratch.chibi",
      "struct Foe { x: f32, y: f32, hp: int }\n"
      "struct Tile { cells: [300]f32 }\n"
      "\n"
      "fn nearest(foes: []Foe) -> int {\n"
      "    found := 0\n"
      "    for &foe in foes {\n"
      "        near: [..]int\n"
      "        defer near.free()\n"
      "        for &other, k in foes {\n"
      "            if other.x < foe.x { near.push(k) }\n"
      "        }\n"
      "        if near.len == 0 { continue }\n"
      "        found += near[0]\n"
      "    }\n"
      "    return found\n"
      "}\n"
      "\n"
      "fn aim(foes: []Foe, x: f32) -> int {\n"
      "    targets: [..]int\n"
      "    for &foe, k in foes {\n"
      "        if foe.x < x { targets.push(k) }\n"
      "    }\n"
      "    first := if targets.len != 0 then targets[0] else 0\n"
      "    targets.free()\n"
      "    return first\n"
      "}\n"
      "\n"
      "fn note(hp: int, words: *[..]u8) {\n"
      "    for k in 0..9 { words.push(u8(hp % 10 + k)) }\n"
      "}\n"
      "\n"
      "fn gather(list: *[..]Foe, foes: []Foe, x: f32) {\n"
      "    for &foe in foes {\n"
      "        if foe.x < x { add(list, foe) }\n"
      "    }\n"
      "}\n"
      "\n"
      "fn add(list: *[..]Foe, foe: *Foe) {\n"
      "    list.push(foe.*)\n"
      "}\n"
      "\n"
      "fn wounded(foes: []Foe) -> int {\n"
      "    sum := 0\n"
      "    rest: [..]Foe\n"
      "    for &foe in foes {\n"
      "        words: [..]u8\n"
      "        note(foe.hp, &words)\n"
      "        sum += words.len\n"
      "        words.free()\n"
      "\n"
      "        tiles: [..]Tile\n"
      "        for _ in 0..2 { tiles.push(.{}) }\n"
      "        sum += tiles.len\n"
      "        tiles.free()\n"
      "\n"
      "        gather(&rest, foes, foe.x)\n"
      "        sum += rest.len\n"
      "        rest.free()\n"
      "\n"
      "        begun: [..]int = .[1, 2, 3]\n"
      "        for k in 0..6 { begun.insert(0, k) }\n"
      "        sum += begun[0]\n"
      "        begun.free()\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn split(items: []$T) -> int {\n"
      "    sum := 0\n"
      "    for &item in items {\n"
      "        rows: @soa [..]T\n"
      "        for &other in items { rows.push(other.*) }\n"
      "        sum += rows.len\n"
      "        rows.free()\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn spread(items: []$T) -> int {\n"
      "    sum := 0\n"
      "    for &item in items {\n"
      "        row: [..]T\n"
      "        for &other in items { row.push(other.*) }\n"
      "        sum += row.len\n"
      "        row.free()\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "foes: [..]Foe\n"
      "tiles: [..]Tile\n"
      "for &foe in foes { foe.hp += aim(foes, foe.y) }\n"
      "println(\"{} {} {} {}\", nearest(foes), wounded(foes), split(tiles), split(foes))\n"
      "println(\"{} {}\", spread(foes), spread(tiles))\n",
      0,
      "%1$s/scratch.chibi:71:9: try to declare `rows` before the loop and to empty it with `clear`, since it allocates memory in every round\n"
      "%1$s/scratch.chibi:82:9: try to declare `row` before the loop and to empty it with `clear`, since it allocates memory in every round\n"
      "%1$s/scratch.chibi:7:9: try to declare `near` before the loop and to empty it with `clear`, since it allocates memory in every round\n"
      "%1$s/scratch.chibi:19:5: try to keep `targets` between calls and to empty it with `clear`, since it allocates memory in every call\n"
      "%1$s/scratch.chibi:46:9: try to declare `words` before the loop and to empty it with `clear`, since it allocates memory in every round\n"
      "%1$s/scratch.chibi:51:9: try to declare `tiles` before the loop and to empty it with `clear`, since it allocates memory in every round\n"
      "%1$s/scratch.chibi:58:9: try to empty `rest` with `clear` here and to free it after the loop, since it allocates memory in every round\n"
      "%1$s/scratch.chibi:60:9: try to declare `begun` before the loop and to empty it with `clear`, since it allocates memory in every round\n" },
    { "rounds.chibi",
      "struct Foe { x: f32, y: f32, hp: int }\n"
      "\n"
      "fn visit(foes: []Foe, at: int) -> int {\n"
      "    sum := 0\n"
      "    for &foe, k in foes {\n"
      "        nexts: [..]int\n"
      "        for &other, j in foes { if other.x < foe.x { nexts.push(j) } }\n"
      "        if at > 0 { sum += visit(foes, at - 1) }\n"
      "        sum += nexts.len\n"
      "        nexts.free()\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn batches(foes: []Foe) -> int {\n"
      "    sum := 0\n"
      "    batch: [..]int\n"
      "    if foes.len == 0 {\n"
      "        batch.free()\n"
      "        return 0\n"
      "    }\n"
      "    for &foe in foes {\n"
      "        for k in 0..6 { batch.push(k) }\n"
      "        if foe.hp > 3 {\n"
      "            sum += batch.len\n"
      "            batch.free()\n"
      "        }\n"
      "    }\n"
      "    batch.free()\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn add(list: *[..]int, hp: int) {\n"
      "    if hp > 90 { list.reserve(hp) }\n"
      "    for k in 0..6 { list.push(k) }\n"
      "}\n"
      "\n"
      "fn write(foes: []Foe) -> int {\n"
      "    sum := 0\n"
      "    for &foe in foes {\n"
      "        line: [..]u8\n"
      "        line.push_all(\"foe at \")\n"
      "        line.push_all(if foe.x > 3 then \"left\" else \"right\")\n"
      "        line.push_all(\", \")\n"
      "        sum += line.len\n"
      "        line.free()\n"
      "\n"
      "        row: [..]int\n"
      "        for k in 0..3 { for &slot in row.extend(3) { slot.* = k } }\n"
      "        sum += row.len\n"
      "        row.free()\n"
      "\n"
      "        added: [..]int\n"
      "        add(&added, foe.hp)\n"
      "        sum += added.len\n"
      "        added.free()\n"
      "\n"
      "        seldom: [..]int\n"
      "        if foe.hp > 90 { seldom.reserve(100) }\n"
      "        for k in 0..6 { seldom.push(k) }\n"
      "        sum += seldom.len\n"
      "        seldom.free()\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn say(foes: []Foe) -> int {\n"
      "    sum := 0\n"
      "    for &foe in foes {\n"
      "        text: [..]u8\n"
      "        text.print(\"foe at {}\", foe.x)\n"
      "        text.print(\", {}\", foe.y)\n"
      "        text.print(\" with {}\", foe.hp)\n"
      "        sum += text.len\n"
      "        text.free()\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn order(foes: []Foe, $busy: bool) -> int {\n"
      "    sum := 0\n"
      "    for &foe in foes {\n"
      "        $if busy {\n"
      "            for &other in foes {\n"
      "                for &third in foes { sum += third.hp * other.hp + int(third.x * third.y) }\n"
      "            }\n"
      "        }\n"
      "        ranks: [..]int\n"
      "        for k in 0..9 { ranks.push(k) }\n"
      "        sum += ranks.len\n"
      "        ranks.free()\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "foes: [..]Foe\n"
      "for &foe in foes { foe.hp += batches(foes) }\n"
      "println(\"{} {} {}\", visit(foes, 2), write(foes), say(foes))\n"
      "println(\"{} {}\", order(foes, true), order(foes, false))\n",
      0,
      "%1$s/rounds.chibi:6:9: try to declare `nexts` before the loop and to empty it with `clear`, since it allocates memory in every round\n"
      "%1$s/rounds.chibi:26:13: try to empty `batch` with `clear` here and to free it after the loop, since it allocates memory in every round\n"
      "%1$s/rounds.chibi:88:9: try to declare `ranks` before the loop and to empty it with `clear`, since it allocates memory in every round\n"
      "%1$s/rounds.chibi:41:9: try to declare `line` before the loop and to empty it with `clear`, since it allocates memory in every round\n"
      "%1$s/rounds.chibi:48:9: try to declare `row` before the loop and to empty it with `clear`, since it allocates memory in every round\n"
      "%1$s/rounds.chibi:53:9: try to declare `added` before the loop and to empty it with `clear`, since it allocates memory in every round\n"
      "%1$s/rounds.chibi:58:9: try to declare `seldom` before the loop and to empty it with `clear`, since it allocates memory in every round\n" },
    { "quiet.chibi",
      "import \"std/c\"\n"
      "\n"
      "struct Foe { x: f32, y: f32, hp: int }\n"
      "struct Tile { cells: [300]f32 }\n"
      "struct Node { kids: [..]int, hp: int }\n"
      "struct Squad { members: [..]int, hp: int }\n"
      "struct Empty {}\n"
      "\n"
      "extern \"fill\" fn fill(list: *void, count: i32)\n"
      "\n"
      "pool: Arena\n"
      "squads: [..]Squad\n"
      "lanes: [..][..]int\n"
      "saved: [..]int\n"
      "\n"
      "fn few(foes: []Foe) -> int {\n"
      "    sum := 0\n"
      "    for &foe in foes {\n"
      "        four: [..]int\n"
      "        for k in 0..4 { four.push(k) }\n"
      "        eight: [..]u8\n"
      "        for k in 0..8 { eight.push(u8(k)) }\n"
      "        one: [..]Tile\n"
      "        one.push(.{})\n"
      "        sum += four.len + eight.len + one.len\n"
      "        four.free()\n"
      "        eight.free()\n"
      "        one.free()\n"
      "    }\n"
      "    for &foe in foes {\n"
      "        none: [..]Empty\n"
      "        for _ in 0..9 { none.push(.{}) }\n"
      "        pieces: [..]int\n"
      "        for _ in 0..2 { pieces.push_all(.[foe.hp, 1]) }\n"
      "        sum += none.len + pieces.len\n"
      "        none.free()\n"
      "        pieces.free()\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn reserve(list: *[..]int) {\n"
      "    list.reserve(9)\n"
      "    for k in 0..9 { list.push(k) }\n"
      "}\n"
      "\n"
      "fn sized(foes: []Foe) -> int {\n"
      "    sum := 0\n"
      "    for &foe in foes {\n"
      "        kept: [..]int\n"
      "        kept.reserve(9)\n"
      "        for k in 0..9 { kept.push(k) }\n"
      "        made: [..]int\n"
      "        made.resize(3)\n"
      "        for k in 0..9 { made.push(k) }\n"
      "        roomy: [..]int\n"
      "        reserve(&roomy)\n"
      "        sum += kept.len + made.len + roomy.len\n"
      "        kept.free()\n"
      "        made.free()\n"
      "        roomy.free()\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn living(foes: []Foe) -> [..]int {\n"
      "    list: [..]int\n"
      "    for &foe, k in foes { if foe.hp > 0 { list.push(k) } }\n"
      "    return list\n"
      "}\n"
      "\n"
      "fn wounded(hp: int) -> [..]int {\n"
      "    some: [..]int\n"
      "    for k in 0..9 { some.push(hp) }\n"
      "    if hp < 9 { return some }\n"
      "    some.free()\n"
      "    return .[]\n"
      "}\n"
      "\n"
      "fn given(foes: []Foe) -> int {\n"
      "    sum := 0\n"
      "    for &foe in foes {\n"
      "        hurt := wounded(foe.hp)\n"
      "        for k in 0..9 { hurt.push(k) }\n"
      "        sum += hurt.len\n"
      "        hurt.free()\n"
      "\n"
      "        late: [..]int\n"
      "        late = wounded(foe.hp)\n"
      "        for k in 0..9 { late.push(k) }\n"
      "        sum += late.len\n"
      "        late.free()\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn moved(foes: []Foe) -> int {\n"
      "    sum := 0\n"
      "    for &foe in foes {\n"
      "        members: [..]int\n"
      "        for k in 0..9 { members.push(k) }\n"
      "        if foe.hp > 3 { squads.push(.{ .members = members, .hp = 3 }) } else { members.free() }\n"
      "\n"
      "        from: [..]int\n"
      "        for k in 0..9 { from.push(k) }\n"
      "        to: [..]int\n"
      "        if foe.hp > 3 { to = from } else { from.free() }\n"
      "        sum += to.len\n"
      "        to.free()\n"
      "    }\n"
      "    for &foe in foes {\n"
      "        lane: [..]int\n"
      "        for k in 0..9 { lane.push(k) }\n"
      "        if foe.hp > 3 { lanes.push(lane) } else { lane.free() }\n"
      "\n"
      "        own: [..]int\n"
      "        own.allocator = &pool.allocator\n"
      "        for k in 0..9 { own.push(k) }\n"
      "        sum += own.len\n"
      "        own.free()\n"
      "\n"
      "        for k in 0..9 { saved.push(k) }\n"
      "        sum += saved.len\n"
      "        saved.free()\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn take(list: *[..]int) {\n"
      "    lanes.push(list.*)\n"
      "}\n"
      "\n"
      "fn end(list: *[..]int) {\n"
      "    list.free()\n"
      "}\n"
      "\n"
      "fn swap(list: *[..]int) {\n"
      "    spare: [..]int\n"
      "    spare = list.*\n"
      "    lanes.push(spare)\n"
      "}\n"
      "\n"
      "fn lent(foes: []Foe, put: fn(list: *[..]int)) -> int {\n"
      "    sum := 0\n"
      "    for &foe in foes {\n"
      "        taken: [..]int\n"
      "        for k in 0..9 { taken.push(k) }\n"
      "        if foe.hp > 3 { take(&taken) } else { taken.free() }\n"
      "\n"
      "        ended: [..]int\n"
      "        for k in 0..9 { ended.push(k) }\n"
      "        end(&ended)\n"
      "        ended.free()\n"
      "\n"
      "        swapped: [..]int\n"
      "        for k in 0..9 { swapped.push(k) }\n"
      "        if foe.hp > 3 { swap(&swapped) } else { swapped.free() }\n"
      "    }\n"
      "    for &foe in foes {\n"
      "        put_in: [..]int\n"
      "        for k in 0..9 { put_in.push(k) }\n"
      "        put(&put_in)\n"
      "        put_in.free()\n"
      "\n"
      "        filled: [..]int\n"
      "        for k in 0..9 { filled.push(k) }\n"
      "        fill(&filled, 3)\n"
      "        filled.free()\n"
      "\n"
      "        first: [..]int\n"
      "        second: [..]int\n"
      "        which := &first\n"
      "        if foe.hp > 3 { which = &second }\n"
      "        for k in 0..9 { which.push(k) }\n"
      "        sum += first.len + second.len\n"
      "        which.free()\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn visit(nodes: []Node, at: int) -> int {\n"
      "    sum := nodes[at].hp\n"
      "    left: [..]int\n"
      "    for kid in nodes[at].kids { left.push(kid) }\n"
      "    for kid in left { sum += visit(nodes, kid) }\n"
      "    left.free()\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn even(nodes: []Node, at: int) -> int {\n"
      "    sum := nodes[at].hp\n"
      "    turns: [..]int\n"
      "    for kid in nodes[at].kids { turns.push(kid) }\n"
      "    for kid in turns { sum += odd(nodes, kid) }\n"
      "    turns.free()\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn odd(nodes: []Node, at: int) -> int {\n"
      "    return if at > 0 then even(nodes, at - 1) else nodes[at].hp\n"
      "}\n"
      "\n"
      "fn brief() -> int {\n"
      "    sum := 0\n"
      "    for k in 0..8 {\n"
      "        short: [..]int\n"
      "        for j in 0..9 { short.push(j * k) }\n"
      "        sum += short.len\n"
      "        short.free()\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn heavy(foes: []Foe) -> int {\n"
      "    sum := 0\n"
      "    for &foe in foes {\n"
      "        for &other in foes {\n"
      "            for &third in foes { sum += third.hp * other.hp + int(third.x * third.y) }\n"
      "        }\n"
      "        small: [..]int\n"
      "        for k in 0..9 { small.push(k) }\n"
      "        sum += small.len\n"
      "        small.free()\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "foes: [..]Foe\n"
      "nodes: [..]Node\n"
      "for &foe in foes {\n"
      "    foe.hp += visit(nodes, 0) + even(nodes, 0) + moved(foes) + lent(foes, take)\n"
      "}\n"
      "println(\"{} {} {} {} {}\", few(foes), sized(foes), given(foes), heavy(foes), brief())\n",
      0,
      "" },
    { "literals.chibi",
      "struct Foe { x: f32, y: f32, hp: int }\n"
      "struct Wave { steps: [..]int, hp: int }\n"
      "struct Empty {}\n"
      "struct World { waves: [..]Wave, paths: [..][..]int, teams: [..]@soa [..]Foe, blanks: [..][..]Empty, left: [..]int, right: [..]int }\n"
      "\n"
      "extern \"call_each_frame\" fn call_each_frame(run: extern fn(frame: i32))\n"
      "\n"
      "fn draw(frame: i32) {\n"
      "    world.waves.push(.{ .hp = format(\"frame {}\", frame).len })\n"
      "}\n"
      "\n"
      "fn keep(world: *World, steps: [..]int) {\n"
      "    world.paths.push(steps)\n"
      "}\n"
      "\n"
      "fn start(world: *World, foes: []Foe) -> int {\n"
      "    sum := 0\n"
      "    for &foe, k in foes {\n"
      "        world.waves.push(.{ .steps = .[k, k + 1, k + 2], .hp = foe.hp })\n"
      "        world.paths.push(.[foe.hp, 4])\n"
      "        keep(world, .[foe.hp])\n"
      "        world.teams.push(.[.{ foe.x, 0, 1 }, .{ 0, foe.y, 2 }])\n"
      "        world.paths.push(.[])\n"
      "        world.blanks.push(.[.{}, .{}])\n"
      "\n"
      "        place := &world.left\n"
      "        if foe.hp > 3 { place = &world.right }\n"
      "        place.free()\n"
      "        place.* = .[foe.hp, 7]\n"
      "\n"
      "        lost: [..]int = .[k, foe.hp, 3, 4]\n"
      "        sum += lost[0]\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn use(foes: []Foe) -> int {\n"
      "    sum := 0\n"
      "    for &foe, k in foes {\n"
      "        freed: [..]int = .[k, foe.hp, 3]\n"
      "        sum += freed[2]\n"
      "        freed.free()\n"
      "\n"
      "        path: [..]int\n"
      "        path = .[k, 2, 3]\n"
      "        for step in path { sum += step }\n"
      "        path.free()\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn rest(world: *World, foes: []Foe) {\n"
      "    for &foe in foes {\n"
      "        for &other in foes {\n"
      "            for &third in foes { foe.hp += third.hp * other.hp + int(third.x * third.y) }\n"
      "        }\n"
      "        world.paths.push(.[foe.hp, 9])\n"
      "    }\n"
      "}\n"
      "\n"
      "world: World\n"
      "foes: [..]Foe\n"
      "println(\"{} {}\", start(&world, foes), use(foes))\n"
      "rest(&world, foes)\n"
      "world.paths.push(.[1, 2, 3])\n"
      "call_each_frame(draw)\n",
      0,
      "%1$s/literals.chibi:19:9: try `[3]int` for this literal, since `[..]int` allocates memory each time\n"
      "%1$s/literals.chibi:20:9: try `[2]int` for this literal, since `[..]int` allocates memory each time\n"
      "%1$s/literals.chibi:21:9: try `[1]int` for this literal, since `[..]int` allocates memory each time\n"
      "%1$s/literals.chibi:22:9: try `@soa [2]Foe` for this literal, since `@soa [..]Foe` allocates memory each time\n"
      "%1$s/literals.chibi:29:17: try `[2]int` for this literal, since `[..]int` allocates memory each time\n"
      "%1$s/literals.chibi:31:9: try `[4]int` for this literal, since `[..]int` allocates memory each time\n" },
    { "arena.chibi",
      "struct Foe { x: f32, y: f32, hp: int }\n"
      "struct World { paths: [..][..]int, sum: int }\n"
      "\n"
      "fn step(world: *World, foes: []Foe) {\n"
      "    for &foe in foes {\n"
      "        world.paths.push(.[foe.hp, 2, 3])\n"
      "\n"
      "        near: [..]int\n"
      "        for &other, k in foes { if other.x < foe.x { near.push(k) } }\n"
      "        world.sum += near.len\n"
      "        near.free()\n"
      "    }\n"
      "}\n"
      "\n"
      "world: World\n"
      "foes: [..]Foe\n"
      "context.allocator = &context.temp.allocator\n"
      "step(&world, foes)\n"
      "println(\"{}\", world.sum)\n",
      0,
      "%1$s/arena.chibi:8:9: try to declare `near` before the loop and to empty it with `clear`, since it allocates memory in every round\n" },
    { "pools.chibi",
      "context { level: int }\n"
      "context { allocator = &pool.allocator, level = 3 }\n"
      "\n"
      "struct Foe { x: f32, y: f32, hp: int }\n"
      "struct World { paths: [..][..]int }\n"
      "\n"
      "pool: Arena\n"
      "\n"
      "fn step(world: *World, foes: []Foe) {\n"
      "    for &foe in foes { world.paths.push(.[foe.hp, 2, context.level]) }\n"
      "}\n"
      "\n"
      "world: World\n"
      "foes: [..]Foe\n"
      "step(&world, foes)\n",
      0,
      "" },
    { "lender.chibi",
      "context { level: int }\n"
      "context { level = 3 }\n"
      "\n"
      "struct Foe { x: f32, y: f32, hp: int }\n"
      "struct Pool { arena: Arena, allocator: ?*Allocator }\n"
      "struct World { paths: [..][..]int, pool: Pool }\n"
      "\n"
      "fn step(world: *World, foes: []Foe) {\n"
      "    context.level = 4\n"
      "    world.pool.allocator = &world.pool.arena.allocator\n"
      "    for &foe in foes { world.paths.push(.[foe.hp, 2, context.level]) }\n"
      "}\n"
      "\n"
      "world: World\n"
      "foes: [..]Foe\n"
      "step(&world, foes)\n",
      0,
      "%1$s/lender.chibi:11:24: try `[3]int` for this literal, since `[..]int` allocates memory each time\n" },
    { "light.chibi",
      "struct Foe { x: f32, y: f32, hp: int }\n"
      "\n"
      "fn first(hp: int) -> int {\n"
      "    found: [..]int\n"
      "    found.push(hp)\n"
      "    n := found.len\n"
      "    found.free()\n"
      "    return n\n"
      "}\n"
      "\n"
      "fn room(list: *[..]int) {\n"
      "    list.reserve(3)\n"
      "}\n"
      "\n"
      "fn light(foes: []Foe) -> int {\n"
      "    sum := 0\n"
      "    for &foe in foes {\n"
      "        two: [..]int\n"
      "        two.push(foe.hp)\n"
      "        two.push(3)\n"
      "        sum += two.len\n"
      "        two.free()\n"
      "    }\n"
      "    for &foe in foes {\n"
      "        sized: [..]int\n"
      "        sized.resize(3)\n"
      "        sum += sized[foe.hp]\n"
      "        sized.free()\n"
      "    }\n"
      "    for &foe in foes {\n"
      "        roomy: [..]int\n"
      "        room(&roomy)\n"
      "        sum += roomy.len\n"
      "        roomy.free()\n"
      "    }\n"
      "    for &foe in foes { foe.hp += first(foe.hp) }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn heavier(foes: []Foe) -> int {\n"
      "    sum := 0\n"
      "    for &foe in foes {\n"
      "        one: [..]int\n"
      "        one.push(foe.hp)\n"
      "        sum += one.len\n"
      "        one.free()\n"
      "        for k in 0..50 { sum += k * foe.hp }\n"
      "    }\n"
      "    for &foe in foes {\n"
      "        half: [..]int\n"
      "        if foe.hp > 3 { half.push(foe.hp) }\n"
      "        sum += half.len\n"
      "        half.free()\n"
      "    }\n"
      "    for turn in 0..4 {\n"
      "        for &foe in foes {\n"
      "            most: [..]int\n"
      "            if foe.hp < turn { sum += 1 } else { most.push(foe.hp) }\n"
      "            sum += most.len\n"
      "            most.free()\n"
      "            for k in 0..30 { sum += k * foe.hp }\n"
      "        }\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn six(list: *[..]int, hp: int) {\n"
      "    list.push_all(.[hp, 1, 2, 3, 4, 5])\n"
      "}\n"
      "\n"
      "fn batches(foes: []Foe, name: string) -> int {\n"
      "    sum := 0\n"
      "    for &foe in foes {\n"
      "        for k in 0..16 { sum += k * foe.hp }\n"
      "\n"
      "        once: [..]int\n"
      "        once.push_all(.[foe.hp, 1, 2, 3, 4, 5])\n"
      "        sum += once.len\n"
      "        once.free()\n"
      "\n"
      "        small: [..]int\n"
      "        for k in 0..3 { small.push_all(.[k]) }\n"
      "        sum += small.len\n"
      "        small.free()\n"
      "\n"
      "        added: [..]int\n"
      "        for &slot in added.extend(6) { slot.* = foe.hp }\n"
      "        sum += added.len\n"
      "        added.free()\n"
      "\n"
      "        helped: [..]int\n"
      "        six(&helped, foe.hp)\n"
      "        sum += helped.len\n"
      "        helped.free()\n"
      "\n"
      "        words: [..]u8\n"
      "        words.push_all(\"hp \")\n"
      "        words.push_all(\"is \")\n"
      "        words.push_all(\"3\")\n"
      "        sum += words.len\n"
      "        words.free()\n"
      "\n"
      "        label: [..]u8\n"
      "        label.push_all(name)\n"
      "        label.push_all(name)\n"
      "        sum += label.len\n"
      "        label.free()\n"
      "\n"
      "        title: [..]u8\n"
      "        title.push_all(name)\n"
      "        title.push_all(name)\n"
      "        title.push_all(name)\n"
      "        sum += title.len\n"
      "        title.free()\n"
      "\n"
      "        twice: [..]int\n"
      "        twice.push_all(.[foe.hp, 1, 2, 3, 4, 5])\n"
      "        six(&twice, foe.hp)\n"
      "        sum += twice.len\n"
      "        twice.free()\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "foes: [..]Foe\n"
      "println(\"{} {} {}\", light(foes), heavier(foes), batches(foes, if foes.len > 3 then \"orc\" else \"elf\"))\n",
      0,
      "%1$s/light.chibi:109:9: try to declare `title` before the loop and to empty it with `clear`, since it allocates memory in every round\n"
      "%1$s/light.chibi:116:9: try to declare `twice` before the loop and to empty it with `clear`, since it allocates memory in every round\n"
      "%1$s/light.chibi:4:5: try to keep `found` between calls and to empty it with `clear`, since it allocates memory in every call\n"
      "%1$s/light.chibi:18:9: try to declare `two` before the loop and to empty it with `clear`, since it allocates memory in every round\n"
      "%1$s/light.chibi:25:9: try to declare `sized` before the loop and to empty it with `clear`, since it allocates memory in every round\n"
      "%1$s/light.chibi:31:9: try to declare `roomy` before the loop and to empty it with `clear`, since it allocates memory in every round\n" },
    { "ways.chibi",
      "enum Kind: u8 { orc, elf, boss }\n"
      "struct Foe { x: f32, y: f32, hp: int, kind: Kind }\n"
      "struct Path { steps: [..]int, hp: int }\n"
      "\n"
      "fn first_hit(foes: []Foe, hp: int) -> int {\n"
      "    met: [..]int\n"
      "    defer met.free()\n"
      "    for &foe, k in foes {\n"
      "        met.push(k)\n"
      "        if foe.hp == hp { return met.len }\n"
      "    }\n"
      "    return -1\n"
      "}\n"
      "\n"
      "fn crowds(foes: []Foe) -> int {\n"
      "    sum := 0\n"
      "    outer: for &foe in foes {\n"
      "        near: [..]int\n"
      "        far: [..]int\n"
      "        defer near.free()\n"
      "        defer far.free()\n"
      "        for &other, k in foes {\n"
      "            if other.x < foe.x { near.push(k) } else { far.push(k) }\n"
      "            if near.len > 8 { continue outer }\n"
      "        }\n"
      "        sum += near.len + far.len\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn until_boss(foes: []Foe) -> int {\n"
      "    seen: [..]int\n"
      "    defer seen.free()\n"
      "    for &foe in foes {\n"
      "        seen.push(foe.hp)\n"
      "        switch foe.kind {\n"
      "            .boss => return seen.len\n"
      "            _ => {}\n"
      "        }\n"
      "    }\n"
      "    return 0\n"
      "}\n"
      "\n"
      "fn pairs(foes: []Foe) -> bool {\n"
      "    both: [..]int\n"
      "    defer both.free()\n"
      "    for &foe, k in foes {\n"
      "        for &other, j in foes {\n"
      "            if other.hp == foe.hp { both.push(k * j) }\n"
      "            if both.len == 30 { return true }\n"
      "        }\n"
      "    }\n"
      "    return false\n"
      "}\n"
      "\n"
      "fn rows(foes: []Foe) -> int {\n"
      "    sum := 0\n"
      "    row := 0\n"
      "    next: while row < foes.len {\n"
      "        row += 1\n"
      "        line: [..]int\n"
      "        k := 0\n"
      "        while k < 60 {\n"
      "            k += 1\n"
      "            line.push(k * row)\n"
      "            if k > foes[row - 1].hp {\n"
      "                line.free()\n"
      "                continue next\n"
      "            }\n"
      "        }\n"
      "        sum += line.len\n"
      "        line.free()\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn until_dead(foes: []Foe) -> int {\n"
      "    sum := 0\n"
      "    for &foe in foes {\n"
      "        hits: [..]int\n"
      "        for k in 0..9 { hits.push(k * foe.hp) }\n"
      "        sum += hits.len\n"
      "        hits.free()\n"
      "        if sum > 1000 { return sum }\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn sorted_out(foes: []Foe) -> int {\n"
      "    sum := 0\n"
      "    for &foe in foes {\n"
      "        rest: [..]int\n"
      "        for k in 0..9 { rest.push(k) }\n"
      "        sum += rest.len\n"
      "        if foe.hp > 3 { rest.free() } else { return sum }\n"
      "        kinds: [..]int\n"
      "        for k in 0..9 { kinds.push(k) }\n"
      "        sum += kinds.len\n"
      "        switch foe.kind {\n"
      "            .orc => kinds.free()\n"
      "            _ => return sum\n"
      "        }\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn follow(paths: *[..]Path, foes: []Foe) -> int {\n"
      "    sum := 0\n"
      "    outer: for &foe in foes {\n"
      "        for &other in foes[0..8] {\n"
      "            if other.hp == foe.hp {\n"
      "                paths.push(.{ .steps = .[foe.hp, 2, 3], .hp = 1 })\n"
      "                continue outer\n"
      "            }\n"
      "        }\n"
      "        for k in 0..60 {\n"
      "            for j in 0..60 { sum += k * j + foe.hp }\n"
      "        }\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn plan(paths: *[..]Path, foes: []Foe) {\n"
      "    for &foe in foes {\n"
      "        for &other in foes {\n"
      "            for &third in foes {\n"
      "                if other.hp + third.hp == foe.hp {\n"
      "                    paths.push(.{ .steps = .[foe.hp, 2], .hp = 1 })\n"
      "                    return\n"
      "                }\n"
      "            }\n"
      "        }\n"
      "    }\n"
      "}\n"
      "\n"
      "foes: [..]Foe\n"
      "paths: [..]Path\n"
      "sum := 0\n"
      "for turn in 0..100 {\n"
      "    sum += first_hit(foes, turn) + crowds(foes) + until_boss(foes) + rows(foes) + until_dead(foes) + sorted_out(foes)\n"
      "    if pairs(foes) { sum += 1 }\n"
      "}\n"
      "plan(&paths, foes)\n"
      "sum += follow(&paths, foes)\n"
      "println(\"{} {}\", sum, paths.len)\n",
      0,
      "%1$s/ways.chibi:18:9: try to declare `near` before the loop and to empty it with `clear`, since it allocates memory in every round\n"
      "%1$s/ways.chibi:19:9: try to declare `far` before the loop and to empty it with `clear`, since it allocates memory in every round\n"
      "%1$s/ways.chibi:61:9: try to declare `line` before the loop and to empty it with `clear`, since it allocates memory in every round\n"
      "%1$s/ways.chibi:80:9: try to declare `hits` before the loop and to empty it with `clear`, since it allocates memory in every round\n"
      "%1$s/ways.chibi:92:9: try to declare `rest` before the loop and to empty it with `clear`, since it allocates memory in every round\n"
      "%1$s/ways.chibi:96:9: try to declare `kinds` before the loop and to empty it with `clear`, since it allocates memory in every round\n"
      "%1$s/ways.chibi:6:5: try to keep `met` between calls and to empty it with `clear`, since it allocates memory in every call\n"
      "%1$s/ways.chibi:32:5: try to keep `seen` between calls and to empty it with `clear`, since it allocates memory in every call\n" },
    { "lists.chibi",
      "fn foe() -> int { sum := 0; for _ in 0..64 { foes: [..]int; for k in 0..9 { foes.push(k) }; sum += foes.len; foes.free() }; return sum }\n"
      "fn rock() -> int { sum := 0; for _ in 0..64 { rocks: [..]int; for k in 0..9 { rocks.push(k) }; sum += rocks.len; rocks.free() }; return sum }\n"
      "fn tree() -> int { sum := 0; for _ in 0..64 { trees: [..]int; for k in 0..9 { trees.push(k) }; sum += trees.len; trees.free() }; return sum }\n"
      "fn star() -> int { sum := 0; for _ in 0..64 { stars: [..]int; for k in 0..9 { stars.push(k) }; sum += stars.len; stars.free() }; return sum }\n"
      "fn door() -> int { sum := 0; for _ in 0..64 { doors: [..]int; for k in 0..9 { doors.push(k) }; sum += doors.len; doors.free() }; return sum }\n"
      "fn wall() -> int { sum := 0; for _ in 0..64 { walls: [..]int; for k in 0..9 { walls.push(k) }; sum += walls.len; walls.free() }; return sum }\n"
      "fn coin() -> int { sum := 0; for _ in 0..64 { coins: [..]int; for k in 0..9 { coins.push(k) }; sum += coins.len; coins.free() }; return sum }\n"
      "fn bomb() -> int { sum := 0; for _ in 0..64 { bombs: [..]int; for k in 0..9 { bombs.push(k) }; sum += bombs.len; bombs.free() }; return sum }\n"
      "fn lamp() -> int { sum := 0; for _ in 0..64 { lamps: [..]int; for k in 0..9 { lamps.push(k) }; sum += lamps.len; lamps.free() }; return sum }\n"
      "fn gate() -> int { sum := 0; for _ in 0..64 { gates: [..]int; for k in 0..9 { gates.push(k) }; sum += gates.len; gates.free() }; return sum }\n"
      "fn boat() -> int { sum := 0; for _ in 0..64 { boats: [..]int; for k in 0..9 { boats.push(k) }; sum += boats.len; boats.free() }; return sum }\n"
      "sum := foe() + rock() + tree() + star() + door() + wall() + coin() + bomb() + lamp() + gate() + boat()\n"
      "println(\"{}\", sum)\n",
      0,
      "%1$s/lists.chibi:1:46: try to declare `foes` before the loop and to empty it with `clear`, since it allocates memory in every round\n"
      "%1$s/lists.chibi:2:47: try to declare `rocks` before the loop and to empty it with `clear`, since it allocates memory in every round\n"
      "%1$s/lists.chibi:3:47: try to declare `trees` before the loop and to empty it with `clear`, since it allocates memory in every round\n"
      "%1$s/lists.chibi:4:47: try to declare `stars` before the loop and to empty it with `clear`, since it allocates memory in every round\n"
      "%1$s/lists.chibi:5:47: try to declare `doors` before the loop and to empty it with `clear`, since it allocates memory in every round\n"
      "%1$s/lists.chibi:6:47: try to declare `walls` before the loop and to empty it with `clear`, since it allocates memory in every round\n"
      "%1$s/lists.chibi:7:47: try to declare `coins` before the loop and to empty it with `clear`, since it allocates memory in every round\n"
      "%1$s/lists.chibi:8:47: try to declare `bombs` before the loop and to empty it with `clear`, since it allocates memory in every round\n"
      "%1$s/lists.chibi:9:47: try to declare `lamps` before the loop and to empty it with `clear`, since it allocates memory in every round\n"
      "%1$s/lists.chibi:10:47: try to declare `gates` before the loop and to empty it with `clear`, since it allocates memory in every round\n"
      "1 more list allocates too\n" },
    { "wrong.chibi",
      "struct Row { a: f32, b: f32 }\n"
      "rows: [..]Row\n"
      "rows[0].c = 1\n",
      1,
      "%1$s/wrong.chibi:3:9: `Row` has no member `c`\n" },
};

static const Hints COUNTED[] = {
    { "runs.chibi",
      "import \"std/os\"\n"
      "\n"
      "enum Mood: u8 { calm, angry, gone }\n"
      "struct Foe { x: f32, y: f32, hp: int, mood: Mood }\n"
      "struct World { walked: [..]Foe, twice: [..]Foe, upto: [..]Foe, left: [..]Foe, skipped: [..]Foe, moody: [..]Foe, repeated: [..]Foe, spread: [..]Foe, never: [..]Foe, both: [..]Foe }\n"
      "\n"
      "const SPREADS := true\n"
      "\n"
      "fn push_all(foes: []Foe) {\n"
      "    for &foe in foes {\n"
      "        foe.x += 1\n"
      "    }\n"
      "}\n"
      "\n"
      "fn drift(foes: []Foe) {\n"
      "    for &foe in foes {\n"
      "        foe.x += foe.y * 2\n"
      "        foe.y -= f32(foe.hp) * 0.5\n"
      "    }\n"
      "}\n"
      "\n"
      "fn blend(to: []Foe, from: []Foe) {\n"
      "    for &foe, k in to {\n"
      "        foe.x += from[k].y\n"
      "    }\n"
      "}\n"
      "\n"
      "fn angry(foe: *Foe) -> bool {\n"
      "    return foe.mood == .angry\n"
      "}\n"
      "\n"
      "fn act(world: *World, k: int) -> int {\n"
      "    steps := 0\n"
      "    act: switch world.repeated[k].mood {\n"
      "        .calm => {\n"
      "            steps += 1\n"
      "            continue act .angry\n"
      "        }\n"
      "        .angry => {\n"
      "            steps += 1\n"
      "            world.repeated[k].hp -= 1\n"
      "            if world.repeated[k].hp > 3 { continue act .calm }\n"
      "        }\n"
      "        .gone => world.repeated[k].x = 1\n"
      "    }\n"
      "    return steps\n"
      "}\n"
      "\n"
      "fn step(world: *World, turn: int) -> int {\n"
      "    steps := 0\n"
      "    for &foe in world.walked {\n"
      "        foe.x += foe.y\n"
      "    }\n"
      "    push_all(world.twice[0..])\n"
      "    if turn % 4 == 0 { push_all(world.twice[0..20]) }\n"
      "    if turn == 1 { push_all(world.twice[0..50]) }\n"
      "    blend(world.both[0..], world.both[0..])\n"
      "    drift(world.spread[0..])\n"
      "    push_all(world.spread[0..])\n"
      "    push_all(world.spread[0..])\n"
      "    for i in 0..=turn {\n"
      "        world.upto[i].y += 1\n"
      "    }\n"
      "    i := 0\n"
      "    while true {\n"
      "        world.left[i].x += 1\n"
      "        i += 1\n"
      "        if i == 30 { break }\n"
      "    }\n"
      "    for &foe in world.skipped {\n"
      "        if angry(foe) { continue }\n"
      "        foe.x = 0\n"
      "        foe.y = 0\n"
      "    }\n"
      "    for k in 0..world.moody.len {\n"
      "        foe := &world.moody[k]\n"
      "        switch foe.mood {\n"
      "            .calm => foe.x += 1\n"
      "            .angry => foe.hp -= 1\n"
      "            .gone => steps += 1\n"
      "        }\n"
      "    }\n"
      "    for k in 0..world.repeated.len {\n"
      "        steps += act(world, k)\n"
      "    }\n"
      "    $if SPREADS {\n"
      "        for &foe in world.spread { foe.y = f32(turn) }\n"
      "    }\n"
      "    if turn > 1000 {\n"
      "        for &foe in world.never { foe.x += 1 }\n"
      "    }\n"
      "    return steps\n"
      "}\n"
      "\n"
      "fn fill(foes: *[..]Foe, n: int) {\n"
      "    for k in 0..n {\n"
      "        foes.push(.{ .x = f32(k), .y = 1, .hp = k % 9, .mood = if k % 3 == 0 then .angry else if k % 3 == 1 then .calm else .gone })\n"
      "    }\n"
      "}\n"
      "\n"
      "world: World\n"
      "for foes in (*[..]Foe).[&world.walked, &world.twice, &world.upto, &world.left, &world.skipped, &world.moody, &world.repeated, &world.spread, &world.never, &world.both] {\n"
      "    fill(foes, 100)\n"
      "}\n"
      "for &foe in world.spread {\n"
      "    foe.x = (foe.x + foe.y) * 0.5 + (foe.x - foe.y) * 0.25 + 1\n"
      "}\n"
      "steps := 0\n"
      "for turn in 0..60 {\n"
      "    steps += step(&world, turn)\n"
      "}\n"
      "println(\"{} steps, {} arguments\", steps, os.args.len)\n"
      "return 7\n",
      7,
      "8090 steps, 3 arguments\n"
      "%1$s/runs.chibi:5:132: try `@soa [..]Foe` for `spread`, so that loops can handle several elements at once\n"
      "%1$s/runs.chibi:10:10: this loop uses 4 of the 24 bytes of each `Foe`; it ran 196 times, over 94 elements on average\n"
      "%1$s/runs.chibi:16:10: this loop uses 16 of the 24 bytes of each `Foe`; it ran 60 times, over 100 elements on average\n"
      "%1$s/runs.chibi:87:14: this loop uses 4 of the 24 bytes of each `Foe`; it ran 60 times, over 100 elements on average\n"
      "%1$s/runs.chibi:5:33: try `@soa [..]Foe` for `twice`, so that loops can handle several elements at once\n"
      "%1$s/runs.chibi:10:10: this loop uses 4 of the 24 bytes of each `Foe`; it ran 196 times, over 94 elements on average\n"
      "%1$s/runs.chibi:5:16: try `@soa [..]Foe` for `walked`, so that loops can handle several elements at once\n"
      "%1$s/runs.chibi:51:10: this loop uses 8 of the 24 bytes of each `Foe`; it ran 60 times, over 100 elements on average\n"
      "%1$s/runs.chibi:5:165: try `@soa [..]Foe` for `both`, so that loops can handle several elements at once\n"
      "%1$s/runs.chibi:23:10: this loop uses 8 of the 24 bytes of each `Foe`; it ran 60 times, over 100 elements on average\n"
      "%1$s/runs.chibi:5:49: try `@soa [..]Foe` for `upto`, so that loops can handle several elements at once\n"
      "%1$s/runs.chibi:61:9: this loop uses 4 of the 24 bytes of each `Foe`; it ran 60 times, over 31 elements on average\n"
      "%1$s/runs.chibi:5:64: try `@soa [..]Foe` for `left`, so that loops can handle several elements at once\n"
      "%1$s/runs.chibi:65:11: this loop uses 4 of the 24 bytes of each `Foe`; it ran 60 times, over 30 elements on average\n" },
    { "lines.chibi",
      "extern \"puts\" fn say(text: cstring) -> i32\n"
      "\n"
      "enum Mood: u8 { calm, angry, gone }\n"
      "struct Foe { x: f32, y: f32, z: f32, hp: int, mood: Mood }\n"
      "struct World { first: [..]Foe, second: [..]Foe, fallen: [..]Foe, behind: [..]Foe, tested: [..]Foe, constant: [..]Foe, again: [..]Foe, left: [..]Foe, called: [..]Foe, rare: [..]Foe }\n"
      "\n"
      "const SHORT := false\n"
      "\n"
      "fn push(foe: *Foe) {\n"
      "    foe.x += foe.y\n"
      "    foe.z -= f32(foe.hp)\n"
      "}\n"
      "\n"
      "fn is_far(foe: *Foe) -> bool {\n"
      "    return foe.x + foe.y * foe.z > f32(foe.hp)\n"
      "}\n"
      "\n"
      "fn act(world: *World, k: int) {\n"
      "    left := 3\n"
      "    act: switch world.again[k].mood {\n"
      "        .calm => {\n"
      "            left -= 1\n"
      "            if left > 0 { continue act .angry }\n"
      "        }\n"
      "        .angry => {\n"
      "            push(&world.again[(k * 7) % 100])\n"
      "            continue act .calm\n"
      "        }\n"
      "        .gone => {}\n"
      "    }\n"
      "}\n"
      "\n"
      "fn step(world: *World, turn: int) {\n"
      "    for k in 0..80 {\n"
      "        at := (k * 7 + turn) % 100\n"
      "        switch k % 4 {\n"
      "            0 => push(&world.first[at])\n"
      "            1 => push(&world.second[at])\n"
      "            _ => push(&world.fallen[at])\n"
      "        }\n"
      "        if k < 20 { act(world, k) }\n"
      "        if SHORT { left := 1; _ = left } else { if k % 2 == 0 { push(&world.constant[at]) } }\n"
      "    }\n"
      "    for k in 0..80 {\n"
      "        if k % 3 != 0 { continue }\n"
      "        push(&world.behind[(k * 7) % 100])\n"
      "    }\n"
      "    tested := 0\n"
      "    while tested < 30 and is_far(&world.tested[(tested * 7) % 100]) {\n"
      "        tested += 1\n"
      "    }\n"
      "    rows: for row in 0..10 {\n"
      "        for column in 0..10 {\n"
      "            if column > row { continue rows }\n"
      "            if row == 8 { break rows }\n"
      "            push(&world.left[(row * 7 + column) % 100])\n"
      "        }\n"
      "    }\n"
      "    if turn == 1 {\n"
      "        for k in 0..900 { push(&world.rare[(k * 7) % 100]) }\n"
      "    }\n"
      "}\n"
      "\n"
      "world: World\n"
      "lists := (*[..]Foe).[&world.first, &world.second, &world.fallen, &world.behind, &world.tested, &world.constant, &world.again, &world.left, &world.rare]\n"
      "for foes in lists {\n"
      "    for k in 0..100 {\n"
      "        foes.push(.{ .x = 5, .y = 1, .z = 0, .hp = k % 9 - 9, .mood = if k % 2 == 0 then .angry else .calm })\n"
      "    }\n"
      "}\n"
      "for turn in 0..60 {\n"
      "    step(&world, turn)\n"
      "    for &foe in world.first { foe.x += 1 }\n"
      "    for &foe in world.second { foe.x += 1 }\n"
      "    for &foe in world.fallen { foe.x += 1 }\n"
      "    for &foe in world.behind { foe.x += 1 }\n"
      "    for &foe in world.tested { foe.x += 1 }\n"
      "    for &foe in world.constant { foe.x += 1 }\n"
      "    for &foe in world.again { foe.x += 1 }\n"
      "    for &foe in world.left { foe.x += 1 }\n"
      "    for &foe in world.rare { foe.x += 1 }\n"
      "}\n"
      "_ = say(if world.first[3].x > 0 then \"done\" else \"lost\")\n",
      0,
      "done\n"
      "%1$s/lines.chibi:5:16: try `@soa [..]Foe` for `first`, so that loops can handle several elements at once\n"
      "%1$s/lines.chibi:73:10: this loop uses 4 of the 32 bytes of each `Foe`; it ran 60 times, over 100 elements on average\n"
      "%1$s/lines.chibi:37:18: against it: this line uses 4 fields of one `Foe`, which would then lie apart; it ran 1,200 times\n"
      "%1$s/lines.chibi:5:32: try `@soa [..]Foe` for `second`, so that loops can handle several elements at once\n"
      "%1$s/lines.chibi:74:10: this loop uses 4 of the 32 bytes of each `Foe`; it ran 60 times, over 100 elements on average\n"
      "%1$s/lines.chibi:38:18: against it: this line uses 4 fields of one `Foe`, which would then lie apart; it ran 1,200 times\n"
      "%1$s/lines.chibi:5:49: try `@soa [..]Foe` for `fallen`, so that loops can handle several elements at once\n"
      "%1$s/lines.chibi:75:10: this loop uses 4 of the 32 bytes of each `Foe`; it ran 60 times, over 100 elements on average\n"
      "%1$s/lines.chibi:39:18: against it: this line uses 4 fields of one `Foe`, which would then lie apart; it ran 2,400 times\n"
      "%1$s/lines.chibi:5:66: try `@soa [..]Foe` for `behind`, so that loops can handle several elements at once\n"
      "%1$s/lines.chibi:76:10: this loop uses 4 of the 32 bytes of each `Foe`; it ran 60 times, over 100 elements on average\n"
      "%1$s/lines.chibi:46:9: against it: this line uses 4 fields of one `Foe`, which would then lie apart; it ran 1,620 times\n"
      "%1$s/lines.chibi:5:83: try `@soa [..]Foe` for `tested`, so that loops can handle several elements at once\n"
      "%1$s/lines.chibi:77:10: this loop uses 4 of the 32 bytes of each `Foe`; it ran 60 times, over 100 elements on average\n"
      "%1$s/lines.chibi:49:23: against it: this line uses 4 fields of one `Foe`, which would then lie apart; it ran 1,800 times\n"
      "%1$s/lines.chibi:5:100: try `@soa [..]Foe` for `constant`, so that loops can handle several elements at once\n"
      "%1$s/lines.chibi:78:10: this loop uses 4 of the 32 bytes of each `Foe`; it ran 60 times, over 100 elements on average\n"
      "%1$s/lines.chibi:42:65: against it: this line uses 4 fields of one `Foe`, which would then lie apart; it ran 2,400 times\n"
      "%1$s/lines.chibi:5:119: try `@soa [..]Foe` for `again`, so that loops can handle several elements at once\n"
      "%1$s/lines.chibi:79:10: this loop uses 4 of the 32 bytes of each `Foe`; it ran 60 times, over 100 elements on average\n"
      "%1$s/lines.chibi:26:13: against it: this line uses 4 fields of one `Foe`, which would then lie apart; it ran 545 times\n"
      "%1$s/lines.chibi:5:135: try `@soa [..]Foe` for `left`, so that loops can handle several elements at once\n"
      "%1$s/lines.chibi:80:10: this loop uses 4 of the 32 bytes of each `Foe`; it ran 60 times, over 100 elements on average\n"
      "%1$s/lines.chibi:56:13: against it: this line uses 4 fields of one `Foe`, which would then lie apart; it ran 2,160 times\n"
      "%1$s/lines.chibi:5:167: try `@soa [..]Foe` for `rare`, so that loops can handle several elements at once\n"
      "%1$s/lines.chibi:81:10: this loop uses 4 of the 32 bytes of each `Foe`; it ran 60 times, over 100 elements on average\n"
      "%1$s/lines.chibi:60:27: against it: this line uses 4 fields of one `Foe`, which would then lie apart; it ran 900 times\n" },
    { "parts.chibi",
      "struct Foe { x: f32, y: f32, z: f32, hp: int }\n"
      "struct World { other: [..]Foe, sure: [..]Foe, large: [..]Foe, arrays: [..]Foe, rows: [..]Foe, hunted: [..]Foe, asked: [..]Foe, idle: [..]Foe, most: [..]Foe, steps: int }\n"
      "\n"
      "const SHORT := false\n"
      "\n"
      "fn push(foe: *Foe) {\n"
      "    foe.x += foe.y\n"
      "    foe.z -= f32(foe.hp)\n"
      "}\n"
      "\n"
      "fn is_far(foe: *Foe) -> bool {\n"
      "    return foe.x + foe.y * foe.z > f32(foe.hp)\n"
      "}\n"
      "\n"
      "fn weigh(foe: *Foe) -> i128 {\n"
      "    return i128(foe.hp) * 1000000007 + i128(foe.x + foe.y + foe.z)\n"
      "}\n"
      "\n"
      "fn spread(foe: *Foe) -> [8]int {\n"
      "    return [8]int(foe.hp + int(foe.x + foe.y + foe.z))\n"
      "}\n"
      "\n"
      "fn hunt(world: *World, goal: int) -> int {\n"
      "    for row in 0..10 {\n"
      "        for column in 0..10 {\n"
      "            if row * 10 + column == goal { return row }\n"
      "        }\n"
      "        push(&world.hunted[(row * 7 + goal) % 100])\n"
      "    }\n"
      "    return 0\n"
      "}\n"
      "\n"
      "fn scan(world: *World) {\n"
      "    row := 0\n"
      "    rows: while is_far(&world.rows[(row * 7) % 100]) and row < 30 {\n"
      "        row += 1\n"
      "        column := 0\n"
      "        while column < 30 {\n"
      "            column += 1\n"
      "            if column == row { continue rows }\n"
      "        }\n"
      "    }\n"
      "}\n"
      "\n"
      "fn step(world: *World, turn: int) {\n"
      "    for k in 0..40 {\n"
      "        at := (k * 7 + turn) % 100\n"
      "        if k % 3 != 0 { world.steps += 1 } else { push(&world.other[at]) }\n"
      "        if SHORT { world.steps += 1 } else { push(&world.sure[at]) }\n"
      "        weight := if k % 2 == 0 then i128(k) else weigh(&world.large[at])\n"
      "        parts := if k % 2 == 0 then [8]int(k) else spread(&world.arrays[at])\n"
      "        world.steps += parts[k % 8] + int(weight & 1)\n"
      "        while !is_far(&world.idle[at]) { world.steps += 1 }\n"
      "    }\n"
      "    for k in 0..44 {\n"
      "        at := (k * 7 + turn) % 100\n"
      "        if k == 40 { world.most[at].hp -= 1 }\n"
      "        if k < 30 { push(&world.most[at]) }\n"
      "    }\n"
      "    for more in 0..8 { world.steps += hunt(world, turn + more) }\n"
      "    scan(world)\n"
      "    asked := 0\n"
      "    while is_far(&world.asked[(asked * 7 + turn) % 100]) and asked < 30 { asked += 1 }\n"
      "}\n"
      "\n"
      "world: World\n"
      "lists := (*[..]Foe).[&world.other, &world.sure, &world.large, &world.arrays, &world.rows, &world.hunted, &world.asked, &world.idle, &world.most]\n"
      "for foes in lists {\n"
      "    for k in 0..100 {\n"
      "        foes.push(.{ .x = 5, .y = 1, .z = 0, .hp = k % 9 - 9 })\n"
      "    }\n"
      "}\n"
      "for turn in 0..60 {\n"
      "    step(&world, turn)\n"
      "    for &foe in world.other { foe.x += 1 }\n"
      "    for &foe in world.sure { foe.x += 1 }\n"
      "    for &foe in world.large { foe.x += 1 }\n"
      "    for &foe in world.arrays { foe.x += 1 }\n"
      "    for &foe in world.rows { foe.x += 1 }\n"
      "    for &foe in world.hunted { foe.x += 1 }\n"
      "    for &foe in world.asked { foe.x += 1 }\n"
      "    for &foe in world.idle { foe.x += 1 }\n"
      "    for &foe in world.most { foe.x += 1 }\n"
      "}\n"
      "println(\"{}\", world.steps)\n",
      0,
      "62832\n"
      "%1$s/parts.chibi:2:16: try `@soa [..]Foe` for `other`, so that loops can handle several elements at once\n"
      "%1$s/parts.chibi:75:10: this loop uses 4 of the 24 bytes of each `Foe`; it ran 60 times, over 100 elements on average\n"
      "%1$s/parts.chibi:48:51: against it: this line uses 4 fields of one `Foe`, which would then lie apart; it ran 840 times\n"
      "%1$s/parts.chibi:2:32: try `@soa [..]Foe` for `sure`, so that loops can handle several elements at once\n"
      "%1$s/parts.chibi:76:10: this loop uses 4 of the 24 bytes of each `Foe`; it ran 60 times, over 100 elements on average\n"
      "%1$s/parts.chibi:49:46: against it: this line uses 4 fields of one `Foe`, which would then lie apart; it ran 2,400 times\n"
      "%1$s/parts.chibi:2:47: try `@soa [..]Foe` for `large`, so that loops can handle several elements at once\n"
      "%1$s/parts.chibi:77:10: this loop uses 4 of the 24 bytes of each `Foe`; it ran 60 times, over 100 elements on average\n"
      "%1$s/parts.chibi:50:9: against it: this line uses 4 fields of one `Foe`, which would then lie apart; it ran 1,200 times\n"
      "%1$s/parts.chibi:2:63: try `@soa [..]Foe` for `arrays`, so that loops can handle several elements at once\n"
      "%1$s/parts.chibi:78:10: this loop uses 4 of the 24 bytes of each `Foe`; it ran 60 times, over 100 elements on average\n"
      "%1$s/parts.chibi:51:9: against it: this line uses 4 fields of one `Foe`, which would then lie apart; it ran 1,200 times\n"
      "%1$s/parts.chibi:2:80: try `@soa [..]Foe` for `rows`, so that loops can handle several elements at once\n"
      "%1$s/parts.chibi:79:10: this loop uses 4 of the 24 bytes of each `Foe`; it ran 60 times, over 100 elements on average\n"
      "%1$s/parts.chibi:35:54: against it: this line uses 4 fields of one `Foe`, which would then lie apart; it ran 1,860 times\n"
      "%1$s/parts.chibi:2:95: try `@soa [..]Foe` for `hunted`, so that loops can handle several elements at once\n"
      "%1$s/parts.chibi:80:10: this loop uses 4 of the 24 bytes of each `Foe`; it ran 60 times, over 100 elements on average\n"
      "%1$s/parts.chibi:28:9: against it: this line uses 4 fields of one `Foe`, which would then lie apart; it ran 1,368 times\n"
      "%1$s/parts.chibi:2:112: try `@soa [..]Foe` for `asked`, so that loops can handle several elements at once\n"
      "%1$s/parts.chibi:81:10: this loop uses 4 of the 24 bytes of each `Foe`; it ran 60 times, over 100 elements on average\n"
      "%1$s/parts.chibi:63:58: against it: this line uses 4 fields of one `Foe`, which would then lie apart; it ran 1,860 times\n"
      "%1$s/parts.chibi:2:128: try `@soa [..]Foe` for `idle`, so that loops can handle several elements at once\n"
      "%1$s/parts.chibi:82:10: this loop uses 4 of the 24 bytes of each `Foe`; it ran 60 times, over 100 elements on average\n"
      "%1$s/parts.chibi:53:15: against it: this line uses 4 fields of one `Foe`, which would then lie apart; it ran 2,400 times\n"
      "%1$s/parts.chibi:2:143: try `@soa [..]Foe` for `most`, so that loops can handle several elements at once\n"
      "%1$s/parts.chibi:83:10: this loop uses 4 of the 24 bytes of each `Foe`; it ran 60 times, over 100 elements on average\n"
      "%1$s/parts.chibi:58:21: against it: this line uses 4 fields of one `Foe`, which would then lie apart; it ran 1,800 times\n" },
    { "calls.chibi",
      "struct Foe { x: f32, y: f32, z: f32, hp: int }\n"
      "struct World { busy: [..]Foe, calm: [..]Foe, single: [..]Foe, late: [..]Foe, kept: [..]Foe, near: [..]Foe, shared: [..]Foe, sum: f32 }\n"
      "\n"
      "fn score(foes: []Foe) -> f32 {\n"
      "    sum: f32 = 0\n"
      "    for &foe in foes {\n"
      "        sum += foe.x * foe.y\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn replace(world: *World) {\n"
      "    for k in 0..8 {\n"
      "        _ = world.calm.swap_remove(k)\n"
      "        world.calm.push(.{ .x = 1, .y = 2, .z = 3, .hp = k })\n"
      "    }\n"
      "}\n"
      "\n"
      "fn nearest(foes: []Foe, k: int) -> *Foe {\n"
      "    return &foes[k]\n"
      "}\n"
      "\n"
      "fn reach(a: *Foe, b: *Foe) -> f32 {\n"
      "    return a.x * a.y + b.y * b.z\n"
      "}\n"
      "\n"
      "fn each(foes: []Foe, $go: fn(foe: *Foe)) {\n"
      "    for &foe in foes { go(foe) }\n"
      "}\n"
      "\n"
      "world: World\n"
      "for _ in 0..5000 {\n"
      "    for &foe in world.late { world.sum += foe.x * foe.y }\n"
      "}\n"
      "for foes in (*[..]Foe).[&world.busy, &world.calm, &world.single, &world.late, &world.kept, &world.near, &world.shared] {\n"
      "    for k in 0..100 {\n"
      "        foes.push(.{ .x = 5, .y = 1, .z = 0, .hp = k })\n"
      "    }\n"
      "}\n"
      "for turn in 0..60 {\n"
      "    for k in 0..40 {\n"
      "        _ = world.busy.swap_remove(k)\n"
      "        world.busy.push(.{ .x = 1, .y = 2, .z = 3, .hp = k })\n"
      "    }\n"
      "    replace(&world)\n"
      "    for k in 0..60 { world.sum += score(world.single[(k * 7 + turn) % 100:1]) }\n"
      "    for k in 0..8 { world.sum += nearest(world.kept[0..], (k * 7 + turn) % 100).z }\n"
      "    for k in 0..16 { world.sum += reach(&world.near[(k * 7 + turn) % 100], &world.near[(k * 3 + turn) % 100]) }\n"
      "    for k in 0..20 {\n"
      "        foe := &world.near[(k * 7 + turn) % 100]\n"
      "        world.sum += foe.x * foe.z\n"
      "    }\n"
      "    for &foe in world.busy { foe.x += 1 }\n"
      "    for &foe in world.calm { foe.x += 1 }\n"
      "    for &foe in world.single { foe.x += 1 }\n"
      "    for &foe in world.late { foe.x += 1 }\n"
      "    for &foe in world.kept { foe.x += 1 }\n"
      "    for &foe in world.near { foe.x += 1 }\n"
      "    each(world.shared[0..], fn(foe) { foe.x += 1 })\n"
      "    each(world.shared[0..], fn(foe) { foe.y += foe.z })\n"
      "}\n"
      "println(\"{}\", world.sum > 0)\n",
      0,
      "true\n"
      "%1$s/calls.chibi:2:108: try `@soa [..]Foe` for `shared`, so that loops can handle several elements at once\n"
      "%1$s/calls.chibi:28:10: this loop uses 12 of the 24 bytes of each `Foe`; it ran 120 times, over 100 elements on average\n"
      "%1$s/calls.chibi:2:31: try `@soa [..]Foe` for `calm`, so that loops can handle several elements at once\n"
      "%1$s/calls.chibi:54:10: this loop uses 4 of the 24 bytes of each `Foe`; it ran 60 times, over 100 elements on average\n"
      "%1$s/calls.chibi:14:11: against it: this line uses 4 fields of one `Foe`, which would then lie apart; it ran 480 times\n"
      "%1$s/calls.chibi:2:46: try `@soa [..]Foe` for `single`, so that loops can handle several elements at once\n"
      "%1$s/calls.chibi:55:10: this loop uses 4 of the 24 bytes of each `Foe`; it ran 60 times, over 100 elements on average\n"
      "%1$s/calls.chibi:6:10: against it: this loop uses 2 fields of each `Foe`, which would then lie apart; it ran 3,600 times, over 1 element on average\n"
      "%1$s/calls.chibi:2:63: try `@soa [..]Foe` for `late`, so that loops can handle several elements at once\n"
      "%1$s/calls.chibi:56:10: this loop uses 4 of the 24 bytes of each `Foe`; it ran 60 times, over 100 elements on average\n"
      "%1$s/calls.chibi:2:78: try `@soa [..]Foe` for `kept`, so that loops can handle several elements at once\n"
      "%1$s/calls.chibi:57:10: this loop uses 4 of the 24 bytes of each `Foe`; it ran 60 times, over 100 elements on average\n"
      "%1$s/calls.chibi:20:5: against it: this line passes on a pointer to a `Foe`, whose type would become `@soa *Foe`; it ran 480 times\n"
      "%1$s/calls.chibi:2:93: try `@soa [..]Foe` for `near`, so that loops can handle several elements at once\n"
      "%1$s/calls.chibi:58:10: this loop uses 4 of the 24 bytes of each `Foe`; it ran 60 times, over 100 elements on average\n"
      "%1$s/calls.chibi:48:32: against it: this line uses 3 fields of one `Foe`, which would then lie apart; it ran 960 times\n" },
    { "sizes.chibi",
      "struct Node { cost: f32, from: u32, x: f32, y: f32, kind: u32, more: [11]f32 }\n"
      "struct Rock { cost: f32, from: u32, more: [14]f32 }\n"
      "struct Star { cost: f32, from: u32, more: [14]f32 }\n"
      "struct Tree { x: f32, y: f32, z: f32, hp: f32, kind: u32 }\n"
      "struct Map { few: [..]Tree, some: [..]Tree, nodes: [..]Node, rocks: [..]Rock, stars: [..]Star, lost: [..]Tree }\n"
      "\n"
      "fn cheapest(nodes: []Node) -> int {\n"
      "    best := 0\n"
      "    low: f32 = 1000\n"
      "    for &node, i in nodes {\n"
      "        if node.cost < low {\n"
      "            low = node.cost\n"
      "            best = i\n"
      "        }\n"
      "    }\n"
      "    return best\n"
      "}\n"
      "\n"
      "fn follow(nodes: []Node, steps: int) -> f32 {\n"
      "    sum: f32 = 0\n"
      "    at: u32 = 0\n"
      "    for _ in 0..steps {\n"
      "        node := &nodes[int(at)]\n"
      "        sum += node.cost + node.x * node.y + f32(node.kind)\n"
      "        at = node.from\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn mix($T: type, parts: []T) -> u32 {\n"
      "    sum: u32 = 7\n"
      "    for &part in parts {\n"
      "        sum = (sum ^ part.from) *% 16777619\n"
      "        sum = (sum ^ sum >> 15) *% 48271\n"
      "        sum = (sum ^ sum >> 11) *% 69621\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "map: Map\n"
      "map.few.resize(8)\n"
      "map.some.resize(12)\n"
      "map.nodes.resize(17000)\n"
      "map.rocks.resize(17000)\n"
      "map.stars.resize(524288)\n"
      "map.lost.resize(40)\n"
      "for &node, i in map.nodes {\n"
      "    node.cost = f32(i % 977)\n"
      "    node.from = u32((i * 7919 + 13) % map.nodes.len)\n"
      "}\n"
      "\n"
      "total: f32 = 0\n"
      "for _ in 0..12 {\n"
      "    total += f32(cheapest(map.nodes[0..])) + follow(map.nodes[0..], 9000) + f32(mix(Rock, map.rocks[0..]) & 1)\n"
      "}\n"
      "for _ in 0..3 {\n"
      "    total += f32(mix(Star, map.stars[0..]) & 1)\n"
      "}\n"
      "for _ in 0..40000 {\n"
      "    for &tree in map.few { tree.x += 1 }\n"
      "    for &tree in map.some { tree.x += 1 }\n"
      "}\n"
      "for &tree in map.lost { tree.x += 1 }\n"
      "println(\"{}\", total > 0)\n",
      0,
      "true\n"
      "%1$s/sizes.chibi:5:79: try `@soa [..]Star` for `stars`, so that loops load only the fields they use\n"
      "%1$s/sizes.chibi:32:10: this loop uses 4 of the 64 bytes of each `Star`; it ran 3 times, over 524,288 elements on average\n"
      "%1$s/sizes.chibi:5:45: try `@soa [..]Node` for `nodes`, so that loops load only the fields they use\n"
      "%1$s/sizes.chibi:10:10: this loop uses 4 of the 64 bytes of each `Node`; it ran 12 times, over 17,000 elements on average\n"
      "%1$s/sizes.chibi:5:29: try `@soa [..]Tree` for `some`, so that loops can handle several elements at once\n"
      "%1$s/sizes.chibi:61:10: this loop uses 4 of the 20 bytes of each `Tree`; it ran 40,000 times, over 12 elements on average\n" },
    { "large.chibi",
      "struct Tree { x: f32, y: f32, z: f32, hp: f32, kind: u32, more: [15]f32 }\n"
      "struct Pine { x: f32, y: f32, kind: u32, more: [9]f32 }\n"
      "struct Node { cost: f32, from: u32, x: f32, y: f32, more: [28]f32 }\n"
      "struct Wall { cost: f32, from: u32, more: [62]f32 }\n"
      "struct Grid { cells: [28]f32, kind: u32, from: u32, more: [2]f32 }\n"
      "struct Map { woods: [..]Tree, pines: [..]Pine, grove: [..]Tree, close: [..]Node, sorted: [..]Node, mixed: [..]Node, scored: [..]Node, copied: [..]Node, walls: [..]Wall, grids: [..]Grid }\n"
      "\n"
      "fn cheapest(nodes: []Node) -> f32 {\n"
      "    low: f32 = 1000\n"
      "    for &node in nodes {\n"
      "        if node.cost + node.x < low { low = node.cost }\n"
      "    }\n"
      "    return low\n"
      "}\n"
      "\n"
      "fn stir(sum: u32, n: u32) -> u32 {\n"
      "    a := (sum ^ n) *% 16777619\n"
      "    b := (a ^ a >> 15) *% 48271\n"
      "    return (b ^ b >> 11) *% 69621\n"
      "}\n"
      "\n"
      "fn sort_out(nodes: []Node) -> f32 {\n"
      "    i := 0\n"
      "    kinds := 0\n"
      "    walk: while true {\n"
      "        if i == nodes.len { break }\n"
      "        from := nodes[i].from\n"
      "        i += 1\n"
      "        switch from % 3 {\n"
      "            0 => {\n"
      "                kinds += 1\n"
      "                continue walk\n"
      "            }\n"
      "            _ => continue walk\n"
      "        }\n"
      "    }\n"
      "    return f32(kinds)\n"
      "}\n"
      "\n"
      "map: Map\n"
      "map.woods.resize(80000)\n"
      "map.pines.resize(80000)\n"
      "map.grove.resize(100)\n"
      "map.close.resize(1000)\n"
      "map.sorted.resize(9000)\n"
      "map.mixed.resize(9000)\n"
      "map.scored.resize(9000)\n"
      "map.copied.resize(9000)\n"
      "map.walls.resize(5000)\n"
      "map.grids.resize(9000)\n"
      "total: f32 = 0\n"
      "low: f32 = 1000\n"
      "hash: u32 = 0\n"
      "node: Node\n"
      "grid: Grid\n"
      "\n"
      "for &tree in map.woods { tree.x += 1 }\n"
      "for &tree in map.woods {\n"
      "    if tree.x * tree.y < low { low = tree.x * tree.y }\n"
      "}\n"
      "for &pine in map.pines { pine.x += 1 }\n"
      "for &pine in map.pines {\n"
      "    if pine.x * pine.y < low { low = pine.x * pine.y }\n"
      "}\n"
      "for turn in 0..600 {\n"
      "    for &tree in map.grove { tree.x += 1 }\n"
      "    for k in 0..40 {\n"
      "        tree := &map.grove[(k * 7 + turn) % 100]\n"
      "        tree.x += tree.y * tree.z + tree.hp\n"
      "        tree.kind += 1\n"
      "    }\n"
      "    total += cheapest(map.close[0..])\n"
      "}\n"
      "for _ in 0..4 {\n"
      "    total += sort_out(map.sorted[0..])\n"
      "    for &node in map.scored {\n"
      "        if node.cost + node.x < low { low = node.cost }\n"
      "    }\n"
      "    for k in 0..1400 { node = map.scored[(k * 7919) % map.scored.len] }\n"
      "    for &node in map.copied { node.cost += node.x }\n"
      "    for k in 0..900 { node = map.copied[(k * 7919) % map.copied.len] }\n"
      "    for &wall in map.walls { hash = stir(hash, wall.from) }\n"
      "}\n"
      "for _ in 0..9 {\n"
      "    for &grid in map.grids { total += grid.cells[3] }\n"
      "    for k in 0..900 { grid = map.grids[(k * 7919) % map.grids.len] }\n"
      "}\n"
      "for &node in map.mixed { node.x = 1 }\n"
      "for _ in 0..14 {\n"
      "    for &node in map.mixed { hash = stir(hash, node.from + u32(node.y)) }\n"
      "}\n"
      "println(\"{}\", total + low + f32(hash) + node.cost + grid.cells[0] > 0)\n",
      0,
      "true\n"
      "%1$s/large.chibi:6:14: try `@soa [..]Tree` for `woods`, so that loops can handle several elements at once\n"
      "%1$s/large.chibi:57:6: this loop uses 4 of the 80 bytes of each `Tree`; it ran once over 80,000 elements\n"
      "%1$s/large.chibi:58:6: this loop uses 8 of the 80 bytes of each `Tree`; it ran once over 80,000 elements\n"
      "%1$s/large.chibi:6:135: try `@soa [..]Node` for `copied`, so that loops load only the fields they use\n"
      "%1$s/large.chibi:80:10: this loop uses 8 of the 128 bytes of each `Node`; it ran 4 times, over 9,000 elements on average\n"
      "%1$s/large.chibi:81:28: against it: this line copies a `Node` as a whole, and would have to gather its fields first; it ran 3,600 times\n"
      "%1$s/large.chibi:6:31: try `@soa [..]Pine` for `pines`, so that loops can handle several elements at once\n"
      "%1$s/large.chibi:61:6: this loop uses 4 of the 48 bytes of each `Pine`; it ran once over 80,000 elements\n"
      "%1$s/large.chibi:62:6: against it: this loop uses 2 fields of each `Pine`, which would then lie apart; it ran once over 80,000 elements\n"
      "%1$s/large.chibi:6:82: try `@soa [..]Node` for `sorted`, so that loops load only the fields they use\n"
      "%1$s/large.chibi:25:17: this loop uses 4 of the 128 bytes of each `Node`; it ran 4 times, over 9,000 elements on average\n"
      "%1$s/large.chibi:6:117: try `@soa [..]Node` for `scored`, so that loops load only the fields they use\n"
      "%1$s/large.chibi:76:10: this loop uses 8 of the 128 bytes of each `Node`; it ran 4 times, over 9,000 elements on average\n"
      "%1$s/large.chibi:79:29: against it: this line copies a `Node` as a whole, and would have to gather its fields first; it ran 5,600 times\n" },
    { "scratch.chibi",
      "struct Foe { x: f32, y: f32, hp: int }\n"
      "struct Path { steps: [..]int, hp: int }\n"
      "\n"
      "fn nearest(foes: []Foe) -> int {\n"
      "    found := 0\n"
      "    for &foe in foes {\n"
      "        near: [..]int\n"
      "        defer near.free()\n"
      "        for &other, k in foes {\n"
      "            if other.x < foe.x { near.push(k) }\n"
      "        }\n"
      "        if near.len == 0 { continue }\n"
      "        found += near.len\n"
      "    }\n"
      "    return found\n"
      "}\n"
      "\n"
      "fn fill(list: *[..]int) {\n"
      "    for k in 0..9 { list.push(k) }\n"
      "}\n"
      "\n"
      "fn rarely(foes: []Foe) -> int {\n"
      "    sum := 0\n"
      "    for &foe, k in foes {\n"
      "        seldom: [..]int\n"
      "        if k % 16 == 0 {\n"
      "            for j in 0..9 { seldom.push(j) }\n"
      "        }\n"
      "        sum += seldom.len\n"
      "        seldom.free()\n"
      "\n"
      "        often: [..]int\n"
      "        if k % 4 == 0 {\n"
      "            for j in 0..9 { often.push(j) }\n"
      "        } else if k % 4 == 1 {\n"
      "            for j in 0..12 { often.push(k) }\n"
      "        }\n"
      "        sum += often.len\n"
      "        often.free()\n"
      "\n"
      "        lent: [..]int\n"
      "        if k % 4 == 0 { fill(&lent) }\n"
      "        sum += lent.len\n"
      "        lent.free()\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn split(items: []$T) -> int {\n"
      "    sum := 0\n"
      "    for &item in items {\n"
      "        rows: [..]T\n"
      "        for _ in 0..9 { rows.push(item.*) }\n"
      "        sum += rows.len\n"
      "        rows.free()\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn count(turns: int) -> int {\n"
      "    sum := 0\n"
      "    for k in 0..turns {\n"
      "        digits: [..]u8\n"
      "        for j in 0..9 + k % 7 { digits.push(u8(j)) }\n"
      "        sum += digits.len\n"
      "        digits.free()\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn write(foes: []Foe) -> int {\n"
      "    sum := 0\n"
      "    for &foe in foes {\n"
      "        line: [..]u8\n"
      "        line.print(\"foe {}\", foe.hp)\n"
      "        line.print(\" and {}\", foe.hp + 1)\n"
      "        line.print(\"{}\", \"!\")\n"
      "        sum += line.len\n"
      "        line.free()\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn start(paths: *[..]Path, foes: []Foe) {\n"
      "    for &foe, k in foes {\n"
      "        if k % 2 == 0 {\n"
      "            paths.push(.{ .steps = .[foe.hp, 2, 3], .hp = k })\n"
      "        }\n"
      "    }\n"
      "    for k in 0..70 { paths.push(.{ .steps = .[k], .hp = k }) }\n"
      "    if foes.len > 5000 {\n"
      "        for k in 0..9 { paths.push(.{ .steps = .[k, 1], .hp = k }) }\n"
      "    }\n"
      "}\n"
      "\n"
      "foes: [..]Foe\n"
      "words: [..]int\n"
      "paths: [..]Path\n"
      "for k in 0..2000 {\n"
      "    foes.push(.{ .x = f32(k % 20), .y = 3, .hp = k })\n"
      "    words.push(k)\n"
      "}\n"
      "\n"
      "println(\"{} {}\", nearest(foes[0..200]), rarely(foes))\n"
      "println(\"{} {} {} {}\", split(foes), split(words), count(3463), write(foes[0..1000]))\n"
      "start(&paths, foes)\n"
      "for &path in paths { path.steps.free() }\n",
      0,
      "19000 16125\n"
      "18000 18000 41551 15783\n"
      "%1$s/scratch.chibi:52:9: try to declare `rows` before the loop and to empty it with `clear`, since it allocates memory in every round; that happened up to 4,000 times\n"
      "%1$s/scratch.chibi:63:9: try to declare `digits` before the loop and to empty it with `clear`, since it allocates memory in every round; that happened up to 3,463 times\n"
      "%1$s/scratch.chibi:74:9: try to declare `line` before the loop and to empty it with `clear`, since it allocates memory in every round; that happened up to 1,000 times\n"
      "%1$s/scratch.chibi:32:9: try to declare `often` before the loop and to empty it with `clear`, since it allocates memory in every round; that happened up to 1,000 times\n"
      "%1$s/scratch.chibi:87:13: try `[3]int` for this literal, since `[..]int` allocates memory each time; that happened 1,000 times\n"
      "%1$s/scratch.chibi:41:9: try to declare `lent` before the loop and to empty it with `clear`, since it allocates memory in every round; that happened up to 500 times\n"
      "%1$s/scratch.chibi:7:9: try to declare `near` before the loop and to empty it with `clear`, since it allocates memory in every round; that happened up to 200 times\n" },
    { "ways.chibi",
      "struct Foe { x: f32, y: f32, hp: int }\n"
      "struct Path { steps: [..]int, hp: int }\n"
      "\n"
      "fn first_hit(foes: []Foe, hp: int) -> int {\n"
      "    met: [..]int\n"
      "    defer met.free()\n"
      "    for &foe, k in foes {\n"
      "        met.push(k)\n"
      "        if foe.hp == hp { return met.len }\n"
      "    }\n"
      "    return -1\n"
      "}\n"
      "\n"
      "fn crowds(foes: []Foe) -> int {\n"
      "    sum := 0\n"
      "    outer: for &foe in foes {\n"
      "        near: [..]int\n"
      "        defer near.free()\n"
      "        for &other, k in foes {\n"
      "            if other.x <= foe.x { near.push(k) }\n"
      "            if near.len > 8 { continue outer }\n"
      "        }\n"
      "        sum += near.len\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn rows(foes: []Foe) -> int {\n"
      "    sum := 0\n"
      "    row := 0\n"
      "    next: while row < foes.len {\n"
      "        row += 1\n"
      "        line: [..]int\n"
      "        k := 0\n"
      "        while k < 60 {\n"
      "            k += 1\n"
      "            line.push(k * row)\n"
      "            if k > foes[row - 1].hp {\n"
      "                line.free()\n"
      "                continue next\n"
      "            }\n"
      "        }\n"
      "        sum += line.len\n"
      "        line.free()\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn twice(foes: []Foe) -> int {\n"
      "    sum := 0\n"
      "    list: [..]int\n"
      "    for &foe in foes {\n"
      "        for k in 0..9 { list.push(k * foe.hp) }\n"
      "        sum += list.len\n"
      "        list.free()\n"
      "        for k in 0..12 { list.push(k) }\n"
      "        sum += list.len\n"
      "        list.free()\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn supply(list: *[..]int) {\n"
      "    for k in 0..60 { list.push(k) }\n"
      "}\n"
      "\n"
      "fn seldom(foes: []Foe) -> int {\n"
      "    sum := 0\n"
      "    outer: for &foe in foes {\n"
      "        hit: [..]int\n"
      "        for &other in foes {\n"
      "            if other.hp == foe.hp + 36 {\n"
      "                supply(&hit)\n"
      "                sum += hit.len\n"
      "                hit.free()\n"
      "                continue outer\n"
      "            }\n"
      "        }\n"
      "        hit.free()\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "fn either(foes: []Foe) -> int {\n"
      "    sum := 0\n"
      "    outer: for &foe in foes {\n"
      "        part: [..]int\n"
      "        for k in 0..20 {\n"
      "            part.push(k)\n"
      "            if part.len > 5 {\n"
      "                if foe.hp != 39 {\n"
      "                    sum += part.len\n"
      "                    part.free()\n"
      "                    continue outer\n"
      "                }\n"
      "                part.free()\n"
      "                return sum\n"
      "            }\n"
      "        }\n"
      "        part.free()\n"
      "    }\n"
      "    return sum\n"
      "}\n"
      "\n"
      "foes: [..]Foe\n"
      "for k in 0..40 { foes.push(.{ .x = f32(k), .y = 1, .hp = k }) }\n"
      "sum := 0\n"
      "for turn in 0..1000 { sum += first_hit(foes, 10 + turn % 20) }\n"
      "for turn in 0..20 { sum += crowds(foes) + rows(foes) + twice(foes) + seldom(foes) + either(foes) }\n"
      "println(\"{}\", sum)\n",
      0,
      "47500\n"
      "%1$s/ways.chibi:58:9: try to empty `list` with `clear` here and to free it after the loop, since it allocates memory in every round; that happened up to 1,600 times\n"
      "%1$s/ways.chibi:5:5: try to keep `met` between calls and to empty it with `clear`, since it allocates memory in every call; that happened up to 1,000 times\n"
      "%1$s/ways.chibi:17:9: try to declare `near` before the loop and to empty it with `clear`, since it allocates memory in every round; that happened up to 800 times\n"
      "%1$s/ways.chibi:33:9: try to declare `line` before the loop and to empty it with `clear`, since it allocates memory in every round; that happened up to 800 times\n"
      "%1$s/ways.chibi:87:9: try to declare `part` before the loop and to empty it with `clear`, since it allocates memory in every round; that happened up to 800 times\n" },
    { "lists.chibi",
      "fn foe(turns: int) -> int { sum := 0; for _ in 0..turns { foes: [..]int; for k in 0..9 { foes.push(k) }; sum += foes.len; foes.free() }; return sum }\n"
      "fn rock(turns: int) -> int { sum := 0; for _ in 0..turns { rocks: [..]int; for k in 0..9 { rocks.push(k) }; sum += rocks.len; rocks.free() }; return sum }\n"
      "fn tree(turns: int) -> int { sum := 0; for _ in 0..turns { trees: [..]int; for k in 0..9 { trees.push(k) }; sum += trees.len; trees.free() }; return sum }\n"
      "fn star(turns: int) -> int { sum := 0; for _ in 0..turns { stars: [..]int; for k in 0..9 { stars.push(k) }; sum += stars.len; stars.free() }; return sum }\n"
      "fn door(turns: int) -> int { sum := 0; for _ in 0..turns { doors: [..]int; for k in 0..9 { doors.push(k) }; sum += doors.len; doors.free() }; return sum }\n"
      "fn wall(turns: int) -> int { sum := 0; for _ in 0..turns { walls: [..]int; for k in 0..9 { walls.push(k) }; sum += walls.len; walls.free() }; return sum }\n"
      "fn coin(turns: int) -> int { sum := 0; for _ in 0..turns { coins: [..]int; for k in 0..9 { coins.push(k) }; sum += coins.len; coins.free() }; return sum }\n"
      "fn bomb(turns: int) -> int { sum := 0; for _ in 0..turns { bombs: [..]int; for k in 0..9 { bombs.push(k) }; sum += bombs.len; bombs.free() }; return sum }\n"
      "fn lamp(turns: int) -> int { sum := 0; for _ in 0..turns { lamps: [..]int; for k in 0..9 { lamps.push(k) }; sum += lamps.len; lamps.free() }; return sum }\n"
      "fn gate(turns: int) -> int { sum := 0; for _ in 0..turns { gates: [..]int; for k in 0..9 { gates.push(k) }; sum += gates.len; gates.free() }; return sum }\n"
      "fn boat(turns: int) -> int { sum := 0; for _ in 0..turns { boats: [..]int; for k in 0..9 { boats.push(k) }; sum += boats.len; boats.free() }; return sum }\n"
      "fn ship(turns: int) -> int { sum := 0; for _ in 0..turns { ships: [..]int; for k in 0..9 { ships.push(k) }; sum += ships.len; ships.free() }; return sum }\n"
      "sum := foe(1000) + rock(990) + tree(980) + star(970) + door(960) + wall(950) + coin(940) + bomb(930) + lamp(920) + gate(910) + boat(900) + ship(890)\n"
      "println(\"{}\", sum)\n",
      0,
      "102060\n"
      "%1$s/lists.chibi:1:59: try to declare `foes` before the loop and to empty it with `clear`, since it allocates memory in every round; that happened up to 1,000 times\n"
      "%1$s/lists.chibi:2:60: try to declare `rocks` before the loop and to empty it with `clear`, since it allocates memory in every round; that happened up to 990 times\n"
      "%1$s/lists.chibi:3:60: try to declare `trees` before the loop and to empty it with `clear`, since it allocates memory in every round; that happened up to 980 times\n"
      "%1$s/lists.chibi:4:60: try to declare `stars` before the loop and to empty it with `clear`, since it allocates memory in every round; that happened up to 970 times\n"
      "%1$s/lists.chibi:5:60: try to declare `doors` before the loop and to empty it with `clear`, since it allocates memory in every round; that happened up to 960 times\n"
      "%1$s/lists.chibi:6:60: try to declare `walls` before the loop and to empty it with `clear`, since it allocates memory in every round; that happened up to 950 times\n"
      "%1$s/lists.chibi:7:60: try to declare `coins` before the loop and to empty it with `clear`, since it allocates memory in every round; that happened up to 940 times\n"
      "%1$s/lists.chibi:8:60: try to declare `bombs` before the loop and to empty it with `clear`, since it allocates memory in every round; that happened up to 930 times\n"
      "%1$s/lists.chibi:9:60: try to declare `lamps` before the loop and to empty it with `clear`, since it allocates memory in every round; that happened up to 920 times\n"
      "%1$s/lists.chibi:10:60: try to declare `gates` before the loop and to empty it with `clear`, since it allocates memory in every round; that happened up to 910 times\n"
      "2 more lists allocate too\n" },
    { "wrong.chibi",
      "struct Spark { x: f32, dx: f32, life: f32 }\n"
      "\n"
      "sparks: [..]Spark\n"
      "for &spark in sparks { spark.x += spark.speed }\n",
      1,
      "%1$s/wrong.chibi:4:41: `Spark` has no member `speed`\n" },
};

static const char LEAVES[] =
    "extern \"exit\" fn leave(status: i32)\n"
    "\n"
    "struct Spark { x: f32, dx: f32, life: f32 }\n"
    "\n"
    "sparks: [..]Spark\n"
    "sparks.resize(1000)\n"
    "for turn in 0..9 {\n"
    "    for &spark in sparks { spark.x += spark.dx }\n"
    "    if turn == 4 {\n"
    "        println(\"leaving\")\n"
    "        leave(3)\n"
    "    }\n"
    "}\n";

static const char TRAPS[] =
    "struct Spark { x: f32, dx: f32, life: f32 }\n"
    "\n"
    "sparks: [..]Spark\n"
    "sparks.resize(1000)\n"
    "for turn in 0..9 {\n"
    "    for &spark in sparks { spark.x += spark.dx }\n"
    "    sparks[turn * 250].life = 1\n"
    "}\n";

static const char HINTS_AT_EXIT[] =
    "leaving\n"
    "%1$s/leaves.chibi:5:1: try `@soa [..]Spark` for `sparks`, so that loops can handle several elements at once\n"
    "%1$s/leaves.chibi:8:10: this loop uses 8 of the 12 bytes of each `Spark`; it ran 5 times, over 1,000 elements on average\n";

typedef struct
{
    int status;
    char *out;
    size_t out_len;
    char *err;
    size_t err_len;
} Drive;

static Drive
drive(char **argv)
{
    int argc = 0;
    while (argv[argc]) {
        argc++;
    }

    Drive d = { 0 };
    FILE *out = open_memstream(&d.out, &d.out_len);
    FILE *err = open_memstream(&d.err, &d.err_len);
    d.status = driver_run(out, err, argc, argv, false);
    fclose(out);
    fclose(err);
    return d;
}

static void
release(Drive *d)
{
    free(d->out);
    free(d->err);
}

static bool
write_file(const char *dir, const char *name, const char *text)
{
    char path[96];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "w");
    if (!f) {
        return false;
    }
    fputs(text, f);
    return fclose(f) == 0;
}

static void
remove_files(const char *dir, const char *const *names, u32 n)
{
    for (u32 i = 0; i < n; i++) {
        char path[96];
        snprintf(path, sizeof path, "%s/%s", dir, names[i]);
        remove(path);
    }
    rmdir(dir);
}

static bool
drives_to(char **argv, int status, const char *out, const char *err)
{
    Drive d = drive(argv);
    bool ok = d.status == status && strcmp(d.out, out) == 0 && strcmp(d.err, err) == 0;
    if (!ok) {
        fputs("driver test:", stderr);
        for (u32 i = 0; argv[i]; i++) {
            fprintf(stderr, " %s", argv[i]);
        }
        fprintf(stderr, " gave %d, want %d\n  out: %s\n  err: %s  want err: %s", d.status, status, d.out, d.err, err);
    }
    release(&d);
    return ok;
}

static bool ends_process;

static int
run(char **argv, bool driver, char *out, size_t cap)
{
    ChildKind kind = !driver ? CHILD_PROGRAM : ends_process ? CHILD_LAST_DRIVER : CHILD_DRIVER;
    return child_run(NULL, argv, kind, out, cap);
}

static void
drop_callers(char *out, const char *want)
{
    char *line = strstr(out, "trap: ");
    if (!line || strstr(want, "\n    ")) {
        return;
    }

    char *end = strchr(line, '\n') + 1, *rest = end;
    while (strncmp(rest, "    ", 4) == 0) {
        rest = strchr(rest, '\n') + 1;
    }
    memmove(end, rest, strlen(rest) + 1);
}

static bool
finishes_as(char **argv, bool driver, const char *want, int code, int signal)
{
    char out[8192];
    int status = run(argv, driver, out, sizeof out);
    drop_callers(out, want);
    bool ok = strcmp(out, want) == 0 &&
              (signal ? WIFSIGNALED(status) && WTERMSIG(status) == signal
                      : WIFEXITED(status) && WEXITSTATUS(status) == code);
    if (!ok) {
        fputs("driver test:", stderr);
        for (u32 i = 0; argv[i]; i++) {
            fprintf(stderr, " %s", argv[i]);
        }
        fprintf(stderr, " gave status %d and\n%s  want exit %d, signal %d and\n%s", status, out, code, signal, want);
    }
    return ok;
}

static bool
runs_to(char **argv, const char *want, int code, int signal)
{
    return finishes_as(argv, false, want, code, signal);
}

static bool
aborts_with(char **argv, const char *want)
{
    char out[4096];
    int status = run(argv, true, out, sizeof out);
    drop_callers(out, want);
    size_t len = strlen(out), n = strlen(want);
    bool ok = WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT && len >= n && strcmp(out + len - n, want) == 0;
    if (!ok) {
        fprintf(stderr, "driver test: %s %s %s gave status %d and\n%s  want signal %d after\n%s", argv[0], argv[1], argv[2], status, out, SIGABRT, want);
    }
    return ok;
}

static const char MOVED_LISTS[] =
    "import \"std/os\"\n"
    "\n"
    "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
    "\n"
    "struct Row {\n"
    "    cells: [2]int,\n"
    "    items: [..]int,\n"
    "}\n"
    "\n"
    "struct Room {\n"
    "    rows: [..]Row,\n"
    "    table: @soa [..]Row,\n"
    "}\n"
    "\n"
    "rooms: [..]Room\n"
    "rows: [..]Row\n"
    "table: @soa [..]Row\n"
    "\n"
    "fn walk(how: int, i: int) {\n"
    "    if how == 0 {\n"
    "        for x in rows[i].items {\n"
    "            _ = say(\"%lld \", x)\n"
    "            rows.resize(1)\n"
    "        }\n"
    "    } else if how == 1 {\n"
    "        for &x in rows[i].cells {\n"
    "            _ = say(\"%lld \", x.*)\n"
    "            rows.resize(1)\n"
    "        }\n"
    "    } else if how == 2 {\n"
    "        for x in table[i].items {\n"
    "            _ = say(\"%lld \", x)\n"
    "            table.resize(1)\n"
    "        }\n"
    "    } else if how == 3 {\n"
    "        for &x in rooms[i].table[i].cells {\n"
    "            _ = say(\"%lld \", x.*)\n"
    "            rooms[i].table.free()\n"
    "        }\n"
    "    } else if how == 4 {\n"
    "        for &row in rooms[i].rows {\n"
    "            _ = say(\"%lld \", row.cells[1])\n"
    "            rooms.free()\n"
    "        }\n"
    "    } else if how == 5 {\n"
    "        for row in rows {\n"
    "            _ = say(\"%lld \", row.cells[1])\n"
    "            rows.resize(1)\n"
    "        }\n"
    "    } else {\n"
    "        for &row in table {\n"
    "            _ = say(\"%lld \", row.cells[1])\n"
    "            table.free()\n"
    "        }\n"
    "    }\n"
    "    _ = say(\"done\\n\")\n"
    "}\n"
    "\n"
    "for i in 0..2 {\n"
    "    row := Row.{ .cells = .[ i, i + 10 ], .items = .[ i + 20, i + 30 ] }\n"
    "    rows.push(row)\n"
    "    table.push(row)\n"
    "    rooms.push(.{ .rows = .[ row, row ], .table = .[ row, row ] })\n"
    "}\n"
    "walk(os.args.len - 1, 1)\n";

enum
{
    MAX_RUNS = 16,
};

static void
split_places(char *run_text, char *built_text)
{
    strcpy(built_text, run_text);
    char *library = strstr(run_text, "=<");
    if (!library) {
        return;
    }

    char *place = library;
    while (place != run_text && place[-1] != '\n') {
        place--;
    }
    strcpy(built_text + (place - run_text), library + 1);

    char *rest = strstr(library, ": trap");
    memmove(library, rest, strlen(rest) + 1);
}

static bool
runs_alike(const char *text, const char *const *runs, u32 nruns)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));
    setenv("CC", CHIBI_TEST_CC, 1);

    char source[64], program[64], want[256], built[256];
    snprintf(source, sizeof source, "%s/main.chibi", dir);
    snprintf(program, sizeof program, "%s/main", dir);
    bool ok = write_file(dir, "main.chibi", text);
    ok = ok && drives_to((char *[]){ "chibi", "build", source, "-o", program, NULL }, 0, "", "");
    for (u32 k = 0; ok && k < nruns; k++) {
        char *run_args[3 + MAX_RUNS] = { "chibi", "run", source };
        char *program_args[1 + MAX_RUNS] = { program };
        for (u32 i = 0; i < k; i++) {
            run_args[3 + i] = "x";
            program_args[1 + i] = "x";
        }
        int signal = strstr(runs[k], "trap") ? SIGABRT : 0;
        snprintf(want, sizeof want, runs[k], source);
        split_places(want, built);
        ok = finishes_as(run_args, true, want, 0, signal) && runs_to(program_args, built, 0, signal);
    }

    static const char *const files[] = { "main.chibi", "main" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    return ok;
}

TEST_CASE(finds_lists_again)
{
    static const char *const RUNS[] = {
        "21 %s:21: trap: index 1 is out of bounds for a length of 1\n",
        "1 %s:26: trap: index 1 is out of bounds for a length of 1\n",
        "21 %s:31: trap: index 1 is out of bounds for a length of 1\n",
        "1 %s:36: trap: index 1 is out of bounds for a length of 0\n",
        "11 %s:41: trap: index 1 is out of bounds for a length of 0\n",
        "10 done\n",
        "10 done\n",
    };
    REQUIRE(runs_alike(MOVED_LISTS, RUNS, sizeof RUNS / sizeof RUNS[0]));
    return true;
}

static const char SHOWN_NUMBERS[] =
    "import \"std/os\"\n"
    "\n"
    "struct Item { weight: int, kind: u8 }\n"
    "struct Bag { gold: int, items: [..]Item }\n"
    "\n"
    "fn nth(xs: []i32, i: i32) -> i32 {\n"
    "    return xs[i]\n"
    "}\n"
    "\n"
    "fn cell(grid: *[3][4]u8, y: int, x: u8) -> u8 {\n"
    "    return grid[y][x]\n"
    "}\n"
    "\n"
    "fn part(xs: []i32, from: int, to: int) -> int {\n"
    "    return xs[from..to].len\n"
    "}\n"
    "\n"
    "fn mixed(xs: []i32, a: int, b: int, c: int, d: int) -> int {\n"
    "    e := a ^ b\n"
    "    f := b ^ c\n"
    "    g := c ^ d\n"
    "    h := a + d\n"
    "    return int(xs[e + f]) ^ int(xs[g + h]) ^ a ^ b ^ c ^ d ^ e ^ f ^ g ^ h\n"
    "}\n"
    "\n"
    "fn changed(bag: *Bag, n: int) {\n"
    "    switch n {\n"
    "        10 => _ = bag.items.remove(n)\n"
    "        11 => bag.items.insert(n, Item.{ 1, 2 })\n"
    "        12 => bag.items.remove_range(n / 4, 2)\n"
    "        13 => bag.items.resize(-n)\n"
    "        14 => while true { _ = bag.items.pop() }\n"
    "        _ => while true { bag.items.push_reserved(Item.{ 3, 4 }) }\n"
    "    }\n"
    "}\n"
    "\n"
    "xs := i32.[1, 2, 3, 4, 5]\n"
    "grid: [3][4]u8\n"
    "bag: Bag\n"
    "bag.items.resize(4)\n"
    "n := os.args.len\n"
    "switch n {\n"
    "    1 => _ = nth(xs[0..], -2)\n"
    "    2 => _ = cell(&grid, n, 200)\n"
    "    3 => _ = cell(&grid, n, 1)\n"
    "    4 => _ = part(xs[0..], n, 2)\n"
    "    5 => _ = part(xs[0..], 1, n + 4)\n"
    "    6 => println(\"{}\", xs[n..].len)\n"
    "    7 => xs[1..n - 2] = xs[0..n - 4]\n"
    "    8 => _ = mixed(xs[0..], 1, 1, 3, n - 2)\n"
    "    9 => println(\"{}\", \"slime\"[n])\n"
    "    16 => println(\"{}\", xs[0..].ptr[0..9 - n].len)\n"
    "    _ => changed(&bag, n)\n"
    "}\n";

TEST_CASE(shows_numbers_in_traps)
{
    static const char *const RUNS[] = {
        "%s:7: trap: index -2 is out of bounds for a length of 5\n",
        "%s:11: trap: index 200 is out of bounds for a length of 4\n",
        "%s:11: trap: index 3 is out of bounds for a length of 3\n",
        "%s:15: trap: a range can't start at 4 and end at 2\n",
        "%s:15: trap: a range can't end at 9 with a length of 5\n",
        "%s:48: trap: index 6 is out of bounds for a length of 5\n",
        "%s:49: trap: a copy needs equal lengths, found 4 and 3\n",
        "%s:23: trap: index 12 is out of bounds for a length of 5\n",
        "%s:51: trap: index 9 is out of bounds for a length of 5\n",
        "%s:28: trap: index 10 is out of bounds for a length of 4\n",
        "%s:29: trap: index 11 is out of bounds for a length of 4\n",
        "%s:30: trap: a range can't start at 3 and end at 2\n",
        "%s:31: trap: a count can't be negative\n",
        "%s:32: trap: the list is empty\n",
        "%s:33: trap: the list has no reserved room left\n",
        "%s:52: trap: a range can't end at -7\n",
    };
    REQUIRE(runs_alike(SHOWN_NUMBERS, RUNS, sizeof RUNS / sizeof RUNS[0]));
    return true;
}

static const char CONTEXTS[] =
    "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
    "\n"
    "extern fn qsort(first: *i32, n: u64, size: u64, order: extern fn(a: *i32, b: *i32) -> i32)\n"
    "\n"
    "extern fn pthread_create(thread: *u64, options: ?*u8, run: extern fn(job: *Job) -> ?*u8, job: *Job) -> i32\n"
    "\n"
    "extern fn pthread_join(thread: u64, result: ?*u8) -> i32\n"
    "\n"
    "const NAMES := string.[ \"first\", \"second\" ]\n"
    "\n"
    "struct Log { write: fn(text: string), depth: int = 1 }\n"
    "\n"
    "struct Job { context: Context, sum: int }\n"
    "\n"
    "context {\n"
    "    log: Log = .{ .write = to_stdout }\n"
    "    down: bool\n"
    "}\n"
    "\n"
    "fn to_stdout(text: string) {\n"
    "    _ = say(\"%lld %.*s\\n\", context.log.depth, i32(text.len), text.ptr)\n"
    "}\n"
    "\n"
    "fn to_nowhere(text: string) {}\n"
    "\n"
    "fn write(text: string) {\n"
    "    context.log.write(text)\n"
    "}\n"
    "\n"
    "fn deeper(n: int) -> int {\n"
    "    context.log.depth += 1\n"
    "    return if n == 0 then context.log.depth else deeper(n - 1)\n"
    "}\n"
    "\n"
    "fn twice($f: fn(k: int)) {\n"
    "    context.log.depth *= 2\n"
    "    f(1)\n"
    "    f(2)\n"
    "}\n"
    "\n"
    "export fn up(a: *i32, b: *i32) -> i32 {\n"
    "    return if context.down then b.* - a.* else a.* - b.*\n"
    "}\n"
    "\n"
    "export fn work(job: *Job) -> ?*u8 {\n"
    "    write(\"a thread starts afresh\")\n"
    "    context = job.context\n"
    "    write(\"a thread\")\n"
    "    job.sum = deeper(3)\n"
    "    return nil\n"
    "}\n"
    "\n"
    "const EARLY := deeper(4)\n"
    "\n"
    "fn sorted(xs: [3]i32) -> [4]i32 {\n"
    "    ys := xs\n"
    "    qsort(&ys[0], 3, 4, up)\n"
    "    return .[ ys[0], ys[1], ys[2], i32(context.log.depth) ]\n"
    "}\n"
    "\n"
    "fn sorted_early() -> [4]i32 {\n"
    "    context.down = true\n"
    "    context.log.depth = 6\n"
    "    return sorted(.[ 3, 1, 2 ])\n"
    "}\n"
    "\n"
    "const EARLY_SORTED := sorted_early()\n"
    "\n"
    "write(\"start\")\n"
    "{\n"
    "    context.log.depth = 3\n"
    "    defer write(\"deferred\")\n"
    "    write(\"inner\")\n"
    "    context.log.write = to_nowhere\n"
    "    write(\"silent\")\n"
    "}\n"
    "write(\"outer\")\n"
    "\n"
    "context.log.depth = 5\n"
    "twice(fn(k) {\n"
    "    write(NAMES[k - 1])\n"
    "    context.log.depth = 0\n"
    "    write(\"in the literal\")\n"
    "})\n"
    "\n"
    "context.down = true\n"
    "ys := sorted(.[ 3, 1, 2 ])\n"
    "_ = say(\"%d %d %d %d\\n\", ys[0], ys[1], ys[2], ys[3])\n"
    "ys = EARLY_SORTED\n"
    "_ = say(\"%d %d %d %d\\n\", ys[0], ys[1], ys[2], ys[3])\n"
    "\n"
    "job := Job.{ .context = context }\n"
    "job.context.log.depth = 7\n"
    "thread: u64\n"
    "_ = pthread_create(&thread, nil, work, &job)\n"
    "_ = pthread_join(thread, nil)\n"
    "write(\"end\")\n"
    "_ = say(\"%lld %lld\\n\", job.sum, EARLY)\n";

TEST_CASE(passes_context)
{
    static const char *const RUNS[] = {
        "1 start\n"
        "3 inner\n"
        "3 deferred\n"
        "1 outer\n"
        "10 first\n"
        "0 in the literal\n"
        "10 second\n"
        "0 in the literal\n"
        "1 2 3 5\n"
        "1 2 3 6\n"
        "1 a thread starts afresh\n"
        "7 a thread\n"
        "5 end\n"
        "11 6\n",
    };
    REQUIRE(runs_alike(CONTEXTS, RUNS, sizeof RUNS / sizeof RUNS[0]));
    return true;
}

static const char LINKED_CONSTANTS[] =
    "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
    "\n"
    "extern \"malloc\" fn alloc(n: u64) -> ?[*]u8\n"
    "\n"
    "struct Home {\n"
    "    town: string,\n"
    "    door: int,\n"
    "}\n"
    "\n"
    "struct Person {\n"
    "    name: string,\n"
    "    home: ?Home = nil,\n"
    "    friend: ?*Person = nil,\n"
    "    lines: []string = .[],\n"
    "}\n"
    "\n"
    "const ANN: Person = .{ .name = \"Ann\", .home = Home.{ \"Rill\", 4 }, .friend = &BOB, .lines = .[ \"hello\", \"bye\" ] }\n"
    "const BOB: Person = .{ .name = \"Bob\", .lines = .[ \"hm\" ] }\n"
    "const PEOPLE: []*Person = .[ &ANN, &BOB ]\n"
    "const SPOKEN := PEOPLE[0].lines[1]\n"
    "\n"
    "struct Room {\n"
    "    name: string,\n"
    "    exits: []*Room,\n"
    "    first: ?*Room,\n"
    "    notes: *u8,\n"
    "    n: u64,\n"
    "}\n"
    "\n"
    "struct Notes {\n"
    "    room: *Room,\n"
    "    text: string,\n"
    "}\n"
    "\n"
    "struct Ends {\n"
    "    size: *u64,\n"
    "    first: *Room,\n"
    "}\n"
    "\n"
    "struct Block {\n"
    "    memory: [*]u8,\n"
    "    used: u64,\n"
    "}\n"
    "\n"
    "fn take(b: *Block, n: u64) -> [*]u8 {\n"
    "    at := b.used\n"
    "    b.used += (n + 15) & ~u64(15)\n"
    "    return b.memory + at\n"
    "}\n"
    "\n"
    "fn rooms(n: int) -> Ends {\n"
    "    b := Block.{ alloc(u64(n) * 256)!!, 0 }\n"
    "    first: ?*Room = nil\n"
    "    last: ?*Room = nil\n"
    "    for i in 0..n {\n"
    "        r := bitcast(*Room, take(&b, sizeof(Room)))\n"
    "        exits := bitcast([*]*Room, take(&b, 16))\n"
    "        notes := bitcast(*Notes, take(&b, sizeof(Notes)))\n"
    "        exits[0] = last ?\? r\n"
    "        exits[1] = r\n"
    "        notes.* = .{ r, if i % 2 == 0 then \"even\" else \"odd\" }\n"
    "        r.* = .{ \"room\", exits[0..2], first, bitcast(*u8, notes), u64(i) << 32 }\n"
    "        first = first ?\? r\n"
    "        last = r\n"
    "    }\n"
    "    return .{ &last!!.n, last!! }\n"
    "}\n"
    "\n"
    "fn walk(start: *Room) -> int {\n"
    "    r := start\n"
    "    total := 0\n"
    "    while r.exits[0] != r {\n"
    "        notes := bitcast(*Notes, r.notes)\n"
    "        total += notes.text.len + int(r.n >> 32) + int(notes.room == r) + r.first!!.name.len\n"
    "        r = r.exits[0]\n"
    "    }\n"
    "    return total\n"
    "}\n"
    "\n"
    "const ENDS := rooms(500)\n"
    "\n"
    "struct Lamp { oil: int }\n"
    "struct Bell { rings: int }\n"
    "\n"
    "fn light(l: *Lamp) -> int => l.oil * 2\n"
    "fn ring(b: *Bell) -> int => b.rings + 1\n"
    "\n"
    "struct Thing {\n"
    "    use: fn(data: *u8) -> int,\n"
    "    data: *u8,\n"
    "}\n"
    "\n"
    "const LAMP: Lamp = .{ 21 }\n"
    "const BELL: Bell = .{ 4 }\n"
    "const THINGS := Thing.[\n"
    "    .{ bitcast(fn(data: *u8) -> int, light), bitcast(*u8, &LAMP) },\n"
    "    .{ bitcast(fn(data: *u8) -> int, ring), bitcast(*u8, &BELL) },\n"
    "]\n"
    "\n"
    "current: *Person = &ANN\n"
    "spare: []string = ANN.lines[1..]\n"
    "\n"
    "for p in PEOPLE {\n"
    "    _ = say(\"%.*s %d: \", i32(p.name.len), p.name.ptr, i32(p.lines.len))\n"
    "}\n"
    "_ = say(\"%.*s %.*s\\n\", i32(SPOKEN.len), SPOKEN.ptr, i32(spare[0].len), spare[0].ptr)\n"
    "h := current.home!!\n"
    "_ = say(\"%.*s %lld %d\\n\", i32(h.town.len), h.town.ptr, h.door, i32(current.friend!!.home == nil))\n"
    "_ = say(\"%lld %lld\\n\", int(ENDS.size.* >> 32), walk(ENDS.first))\n"
    "for t in THINGS {\n"
    "    _ = say(\"%lld \", t.use(t.data))\n"
    "}\n"
    "_ = say(\"%lld\\n\", walk(rooms(500).first))\n";

TEST_CASE(keeps_linked_constants)
{
    static const char *const RUNS[] = {
        "Ann 2: Bob 1: bye bye\n"
        "Rill 4 1\n"
        "499 128991\n"
        "42 5 128991\n",
    };
    REQUIRE(runs_alike(LINKED_CONSTANTS, RUNS, sizeof RUNS / sizeof RUNS[0]));
    return true;
}

static const char ALLOCATED[] =
    "import \"std/os\"\n"
    "\n"
    "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
    "\n"
    "struct Foe {\n"
    "    hp: int = 100,\n"
    "    name: string = \"imp\",\n"
    "    next: ?*Foe,\n"
    "}\n"
    "\n"
    "struct Row {\n"
    "    cells: [2]f32,\n"
    "    allocator: int = 5,\n"
    "}\n"
    "\n"
    "struct Counter {\n"
    "    allocator: Allocator,\n"
    "    blocks: int,\n"
    "    bytes: int,\n"
    "}\n"
    "\n"
    "struct Fixed {\n"
    "    allocator: Allocator,\n"
    "    top: int,\n"
    "    memory: [2048]u8,\n"
    "}\n"
    "\n"
    "fn count(a: *Allocator, old: ?[*]u8, had: u64, want: u64) -> ?[*]u8 {\n"
    "    c := bitcast(*Counter, a)\n"
    "    if had == 0 {\n"
    "        c.blocks += 1\n"
    "    }\n"
    "    if want == 0 {\n"
    "        c.blocks -= 1\n"
    "    }\n"
    "    c.bytes += int(want) - int(had)\n"
    "    return c_heap.run(c_heap, old, had, want)\n"
    "}\n"
    "\n"
    "fn take(a: *Allocator, old: ?[*]u8, had: u64, want: u64) -> ?[*]u8 {\n"
    "    f := bitcast(*Fixed, a)\n"
    "    from := f.top + 15 & ~15\n"
    "    if want == 0 or from + int(want) > f.memory.len {\n"
    "        return nil\n"
    "    }\n"
    "    p := f.memory[from..].ptr\n"
    "    if old != nil {\n"
    "        for i in 0..int(had) {\n"
    "            p[i] = old[i]\n"
    "        }\n"
    "    }\n"
    "    f.top = from + int(want)\n"
    "    return p\n"
    "}\n"
    "\n"
    "fn new(a: *Allocator, hp: int) -> *Foe {\n"
    "    return a.new(Foe.{ .hp = hp })\n"
    "}\n"
    "\n"
    "fn load(foes: *[..]Foe, n: int) {\n"
    "    for i in 0..n {\n"
    "        foes.push(.{ .hp = i })\n"
    "    }\n"
    "}\n"
    "\n"
    "fn watch(f: *Fixed, xs: *[..]int) -> int {\n"
    "    seen := 0\n"
    "    for i in 0..20 {\n"
    "        xs.push(i)\n"
    "        seen += f.top\n"
    "    }\n"
    "    return seen\n"
    "}\n"
    "\n"
    "fn sum(n: int) -> int {\n"
    "    xs: [..]int\n"
    "    for i in 0..n {\n"
    "        xs.push(i * i)\n"
    "    }\n"
    "    total := c_heap.new(int)\n"
    "    for x in xs {\n"
    "        total.* += x\n"
    "    }\n"
    "    ys := context.allocator.alloc(int, 5)\n"
    "    ys[2] = total.*\n"
    "    xs.free()\n"
    "    c_heap.free(total)\n"
    "    return ys[2] + ys[3]\n"
    "}\n"
    "\n"
    "fn chain(n: int) -> *Foe {\n"
    "    first := c_heap.new(7)\n"
    "    for i in 0..n {\n"
    "        next := c_heap.new(Foe)\n"
    "        next.next = first\n"
    "        first = next\n"
    "    }\n"
    "    return first\n"
    "}\n"
    "\n"
    "fn chosen() -> [..]int {\n"
    "    return c_heap.array(int)\n"
    "}\n"
    "\n"
    "const SUM := sum(10)\n"
    "const CHAIN := chain(2)\n"
    "const CHOSEN := chosen()\n"
    "\n"
    "fn demo(how: int) {\n"
    "    counter := Counter.{ .allocator = .{ count } }\n"
    "    foes: [..]Foe\n"
    "    if how == 0 {\n"
    "        context.allocator = &counter.allocator\n"
    "        load(&foes, 10)\n"
    "    }\n"
    "    f := counter.allocator.new(Foe)\n"
    "    xs := counter.allocator.alloc(f32, 16)\n"
    "    _ = say(\"%lld %lld %lld %s %g\\n\", foes.len, counter.blocks, f.hp, f.name.ptr, f64(xs[15]))\n"
    "    counter.allocator.free(f)\n"
    "    counter.allocator.free(xs)\n"
    "    foes.free()\n"
    "    _ = say(\"%lld %lld\\n\", counter.blocks, counter.bytes)\n"
    "\n"
    "    fixed := Fixed.{ .allocator = .{ take } }\n"
    "    ys := fixed.allocator.array(int)\n"
    "    seen := watch(&fixed, &ys)\n"
    "    rows: @soa [..]Row\n"
    "    rows.allocator = &fixed.allocator\n"
    "    rows.push(.{ .cells = .[ 1, 2 ] })\n"
    "    rows.resize(3)\n"
    "    _ = say(\"%lld %lld %lld %g %lld\\n\", seen, fixed.top, ys[19], f64(rows[0].cells[1]), rows[2].allocator)\n"
    "\n"
    "    kept := CHOSEN\n"
    "    kept.push(3)\n"
    "    last := CHAIN.next!!.next!!\n"
    "    _ = say(\"%lld %lld %d\\n\", SUM + kept[0], CHAIN.hp + last.hp, i32(kept.allocator == c_heap))\n"
    "\n"
    "    if how == 1 {\n"
    "        ys.allocator = c_heap\n"
    "    } else if how == 2 {\n"
    "        _ = c_heap.alloc(int, how - 3)\n"
    "    } else if how == 3 {\n"
    "        ys.reserve(300)\n"
    "    } else if how == 4 {\n"
    "        _ = fixed.allocator.new([300]int)\n"
    "    }\n"
    "}\n"
    "\n"
    "demo(os.args.len - 1)\n";

TEST_CASE(runs_own_allocators)
{
    static const char *const RUNS[] = {
        "10 3 100 imp 0\n"
        "0 0\n"
        "4224 544 19 2 5\n"
        "288 107 1\n",
        "0 2 100 imp 0\n"
        "0 0\n"
        "4224 544 19 2 5\n"
        "288 107 1\n"
        "%s:139: trap: a list with memory got another allocator\n",
        "0 2 100 imp 0\n"
        "0 0\n"
        "4224 544 19 2 5\n"
        "288 107 1\n"
        "%s:141: trap: a count can't be negative\n",
        "0 2 100 imp 0\n"
        "0 0\n"
        "4224 544 19 2 5\n"
        "288 107 1\n"
        "%s:143=<[..]T>:27: trap: out of memory: an allocator returned nil\n",
        "0 2 100 imp 0\n"
        "0 0\n"
        "4224 544 19 2 5\n"
        "288 107 1\n"
        "%s:145=<allocators>:32: trap: out of memory: an allocator returned nil\n",
    };
    REQUIRE(runs_alike(ALLOCATED, RUNS, sizeof RUNS / sizeof RUNS[0]));
    return true;
}

static const char LEVEL_MEMORY[] =
    "import \"std/os\"\n"
    "\n"
    "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
    "\n"
    "struct Foe {\n"
    "    hp: int = 10,\n"
    "    name: string = \"bat\",\n"
    "    path: []f32,\n"
    "    next: ?*Foe,\n"
    "}\n"
    "\n"
    "struct Level {\n"
    "    memory: Arena,\n"
    "    foes: [..]*Foe,\n"
    "    last: ?*Foe,\n"
    "}\n"
    "\n"
    "fn load(l: *Level, n: int) {\n"
    "    context.allocator = &l.memory.allocator\n"
    "    for i in 0..n {\n"
    "        foe := l.memory.new(Foe)\n"
    "        foe.hp += i\n"
    "        foe.path = l.memory.alloc(f32, 16)\n"
    "        foe.next = l.last\n"
    "        l.last = foe\n"
    "        l.foes.push(foe)\n"
    "    }\n"
    "}\n"
    "\n"
    "fn strength(l: *Level) -> int {\n"
    "    total := 0\n"
    "    foe := l.last\n"
    "    while foe {\n"
    "        total += foe.hp + foe.path.len + foe.name.len\n"
    "        foe = foe.next\n"
    "    }\n"
    "    for listed in l.foes {\n"
    "        total += listed.hp\n"
    "    }\n"
    "    return total\n"
    "}\n"
    "\n"
    "fn scratch(a: *Arena, n: int) -> f32 {\n"
    "    m := a.mark()\n"
    "    defer a.restore(m)\n"
    "    xs := a.alloc(f32, n)\n"
    "    for i in 0..n {\n"
    "        xs[i] += f32(i)\n"
    "    }\n"
    "    return xs[n / 2] + xs[n - 1]\n"
    "}\n"
    "\n"
    "fn none(a: *Allocator, old: ?[*]u8, had: u64, want: u64) -> ?[*]u8 {\n"
    "    return nil\n"
    "}\n"
    "\n"
    "const NONE: Allocator = .{ none }\n"
    "\n"
    "counted: CountingAllocator\n"
    "level: Level\n"
    "\n"
    "fn demo(how: int) {\n"
    "    level.memory.from = &counted.allocator\n"
    "    load(&level, 3)\n"
    "    _ = say(\"%lld %lld %lld\\n\", strength(&level), counted.blocks, counted.bytes)\n"
    "    load(&level, 1000)\n"
    "    sum := scratch(&level.memory, 100000)\n"
    "    _ = say(\"%lld %g %lld %lld\\n\", strength(&level), f64(sum), counted.blocks, counted.bytes)\n"
    "\n"
    "    before := level.memory.mark()\n"
    "    foe := level.memory.new(Foe)\n"
    "    level.memory.restore(before)\n"
    "    left := foe.hp\n"
    "    again := level.memory.new(Foe)\n"
    "    _ = say(\"%llx %d %lld\\n\", left, i32(again == foe), again.hp)\n"
    "\n"
    "    small: Arena = .{ .from = &level.memory.allocator }\n"
    "    xs := small.array(int)\n"
    "    ys: @soa [..]Foe\n"
    "    ys.allocator = &small.allocator\n"
    "    for i in 0..500 {\n"
    "        xs.push(i)\n"
    "        ys.push(.{ .hp = xs[i / 2] })\n"
    "    }\n"
    "    _ = say(\"%lld %s %d\\n\", xs[499] + ys[499].hp, ys[499].name.ptr, i32(xs.allocator == ys.allocator))\n"
    "\n"
    "    if how == 1 {\n"
    "        small.restore(before)\n"
    "    } else if how == 2 {\n"
    "        _ = small.alloc(int, how - 3)\n"
    "    } else if how == 3 {\n"
    "        full: Arena = .{ .from = &NONE }\n"
    "        _ = full.new(Foe)\n"
    "    }\n"
    "\n"
    "    level.memory.reset()\n"
    "    kept := counted.blocks\n"
    "    level.memory.free()\n"
    "    level = .{}\n"
    "    _ = say(\"%lld %lld %lld %lld\\n\", kept, counted.blocks, counted.bytes, counted.most_bytes)\n"
    "}\n"
    "\n"
    "demo(os.args.len - 1)\n";

TEST_CASE(runs_arenas)
{
    static const char *const RUNS[] = {
        "123 1 4096\n"
        "1038123 149999 7 658080\n"
        "dddddddddddddddd 1 10\n"
        "748 bat 1\n"
        "1 0 0 658080\n",
        "123 1 4096\n"
        "1038123 149999 7 658080\n"
        "dddddddddddddddd 1 10\n"
        "748 bat 1\n"
        "%s:88: trap: the arena doesn't hold this mark\n",
        "123 1 4096\n"
        "1038123 149999 7 658080\n"
        "dddddddddddddddd 1 10\n"
        "748 bat 1\n"
        "%s:90: trap: a count can't be negative\n",
        "123 1 4096\n"
        "1038123 149999 7 658080\n"
        "dddddddddddddddd 1 10\n"
        "748 bat 1\n"
        "%s:93=<arena>:71: trap: out of memory: an allocator returned nil\n",
    };
    REQUIRE(runs_alike(LEVEL_MEMORY, RUNS, sizeof RUNS / sizeof RUNS[0]));
    return true;
}

TEST_CASE(runs_arenas_unchecked)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));
    setenv("CC", CHIBI_TEST_CC, 1);

    char source[64], program[64];
    snprintf(source, sizeof source, "%s/main.chibi", dir);
    snprintf(program, sizeof program, "%s/main", dir);
    static const char WANT[] =
        "123 1 4096\n"
        "1038123 149999 7 658080\n"
        "a 1 10\n"
        "748 bat 1\n"
        "1 0 0 658080\n";
    bool ok = write_file(dir, "main.chibi", LEVEL_MEMORY);
    ok = ok && drives_to((char *[]){ "chibi", "build", "--release-fast", source, "-o", program, NULL }, 0, "", "");
    ok = ok && runs_to((char *[]){ program, NULL }, WANT, 0, 0);
    ok = ok && runs_to((char *[]){ program, "x", NULL }, WANT, 0, 0);

    static const char *const files[] = { "main.chibi", "main" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

static const char STARTS[] =
    "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
    "\n"
    "struct P {\n"
    "    x: f32,\n"
    "    y: f32 = 2,\n"
    "}\n"
    "\n"
    "struct World {\n"
    "    hp: int = 5,\n"
    "    cells: [3000000]f32,\n"
    "    name: string = \"w\",\n"
    "    ends: [3]P,\n"
    "}\n"
    "\n"
    "struct Inner {\n"
    "    a: int = 7,\n"
    "    b: ?*int,\n"
    "}\n"
    "\n"
    "struct Bits: u8 {\n"
    "    low: u4 = 3,\n"
    "    high: u4,\n"
    "}\n"
    "\n"
    "struct Mixed {\n"
    "    inner: Inner,\n"
    "    struct {\n"
    "        depth: int = 4,\n"
    "        struct: u8 {\n"
    "            lo: u4 = 1,\n"
    "            hi: u4 = 2,\n"
    "        },\n"
    "    },\n"
    "    bits: Bits,\n"
    "    list: [..]int,\n"
    "    maybe: ?Inner,\n"
    "}\n"
    "\n"
    "fn run(a: *Allocator, old: ?[*]u8, had: u64, want: u64) -> ?[*]u8 {\n"
    "    return (c_heap.run)(c_heap, old, had, want)\n"
    "}\n"
    "\n"
    "fn grow(xs: *[..]int, need: int, size: int) {}\n"
    "fn allocate(xs: *[..]int, n: int, size: int) {}\n"
    "fn release(xs: *[..]int, size: int) {}\n"
    "fn allocator(xs: *[..]int) -> int => 4\n"
    "fn alloc_undefined(a: *Allocator, $T: type, n: int) -> []T {\n"
    "    none: []T\n"
    "    return none\n"
    "}\n"
    "\n"
    "const OWN: Allocator = .{ run }\n"
    "\n"
    "fn clear(w: *World) {\n"
    "    w.* = .{}\n"
    "}\n"
    "\n"
    "fn show(w: *World) {\n"
    "    _ = say(\"%lld %g %lld %g %g\\n\", w.hp, f64(w.cells[2999999]), w.name.len, f64(w.ends[2].y), f64(w.ends[1].x))\n"
    "}\n"
    "\n"
    "fn digits(m: *Mixed) -> int {\n"
    "    maybe := if m.maybe == nil then 0 else 1\n"
    "    return m.inner.a * 100000 + m.depth * 10000 + int(m.lo) * 1000 + int(m.hi) * 100 + int(m.bits.low) * 10 + m.list.len + maybe\n"
    "}\n"
    "\n"
    "fn started() -> int {\n"
    "    x: Mixed\n"
    "    x.depth = 8\n"
    "    x.inner.a = 0\n"
    "    x = .{}\n"
    "    x.inner = .{}\n"
    "    y: Inner = .{}\n"
    "    y.a = 1\n"
    "    y = .{}\n"
    "    return digits(&x) + y.a\n"
    "}\n"
    "\n"
    "const STARTED := started()\n"
    "\n"
    "fn demo(a: *Allocator) {\n"
    "    w := a.new(World)\n"
    "    show(w)\n"
    "    w.hp = 1\n"
    "    w.cells[2999999] = 4\n"
    "    w.ends[2].y = 9\n"
    "    clear(w)\n"
    "    show(w)\n"
    "    a.free(w)\n"
    "\n"
    "    m := a.new(Mixed)\n"
    "    m.inner.a = 1\n"
    "    m.depth = 2\n"
    "    m.lo = 9\n"
    "    m.bits.low = 0\n"
    "    m.maybe = Inner.{ .a = 3 }\n"
    "    before := digits(m)\n"
    "    m.* = .{}\n"
    "    m.inner.a = 3\n"
    "    m.inner = .{}\n"
    "    _ = say(\"%lld %lld %lld %lld\\n\", before, digits(m), started(), STARTED)\n"
    "\n"
    "    n := a.new(int)\n"
    "    o := a.new(?Inner)\n"
    "    s := a.new(string)\n"
    "    pairs := a.new([2][3]P)\n"
    "    list := a.new([..]int)\n"
    "    table := a.new(@soa [..]P)\n"
    "    list.push(4)\n"
    "    table.push(.{ .x = 1 })\n"
    "    _ = say(\"%lld %d %lld %g %lld %g\\n\", n.*, i32(o.* == nil), s.len, f64(pairs[1][2].y), list[0], f64(table[0].y))\n"
    "\n"
    "    many := a.alloc(Mixed, 3)\n"
    "    rows := a.alloc([2]P, 3)\n"
    "    grid: [..][2]P\n"
    "    grid.allocator = a\n"
    "    grid.resize(2)\n"
    "    _ = say(\"%lld %g %g %lld\\n\", digits(&many[2]), f64(rows[2][1].y), f64(grid[1][1].y), a.alloc_undefined(int, 3).len)\n"
    "\n"
    "    list.free()\n"
    "    table.free()\n"
    "    grid.free()\n"
    "    a.free(rows)\n"
    "    a.free(many)\n"
    "    a.free(table)\n"
    "    a.free(list)\n"
    "    a.free(pairs)\n"
    "    a.free(s)\n"
    "    a.free(o)\n"
    "    a.free(n)\n"
    "    a.free(m)\n"
    "}\n"
    "\n"
    "demo(&OWN)\n"
    "demo(c_heap)\n";

TEST_CASE(fills_new_memory)
{
    static const char *const RUNS[] = {
        "5 0 1 2 0\n"
        "5 0 1 2 0\n"
        "129201 741230 741237 741237\n"
        "0 1 0 2 4 2\n"
        "741230 2 2 0\n"
        "5 0 1 2 0\n"
        "5 0 1 2 0\n"
        "129201 741230 741237 741237\n"
        "0 1 0 2 4 2\n"
        "741230 2 2 0\n",
    };
    REQUIRE(runs_alike(STARTS, RUNS, sizeof RUNS / sizeof RUNS[0]));
    return true;
}

static const char OWN_NAMES[] =
    "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
    "\n"
    "struct Context {\n"
    "    a: int,\n"
    "}\n"
    "\n"
    "struct Allocator {\n"
    "    b: int,\n"
    "}\n"
    "\n"
    "struct Raw {\n"
    "    c: int,\n"
    "}\n"
    "\n"
    "struct Block {\n"
    "    d: int,\n"
    "}\n"
    "\n"
    "const c_heap := 5\n"
    "\n"
    "context {\n"
    "    volume: int = 7\n"
    "}\n"
    "\n"
    "fn take(b: *Block, n: int) -> int => b.d + n\n"
    "\n"
    "fn restore(b: *Block, n: int) -> int => b.d * n\n"
    "\n"
    "fn made(n: int) -> [..]int {\n"
    "    xs := context.allocator.array(int)\n"
    "    xs.resize(n)\n"
    "    return xs\n"
    "}\n"
    "\n"
    "fn demo() {\n"
    "    c := Context.{ 3 }\n"
    "    a := Allocator.{ 4 }\n"
    "    r := Raw.{ 6 }\n"
    "    xs: [..]int\n"
    "    xs.push(c.a + a.b + r.c + c_heap)\n"
    "    context.volume = 8\n"
    "    ys := context.allocator.alloc(int, 4)\n"
    "    ys[0] = context.volume\n"
    "    zs := made(3)\n"
    "    memory: Arena\n"
    "    b := memory.new(Block.{ 2 })\n"
    "    memory.restore(memory.mark())\n"
    "    _ = say(\"%lld %lld %lld %lld\\n\", xs[0], ys[0] + ys[1], zs.len, b.take(3) + b.restore(4))\n"
    "    memory.free()\n"
    "    xs.free()\n"
    "    zs.free()\n"
    "    context.allocator.free(ys)\n"
    "}\n"
    "\n"
    "demo()\n";

static const char TABLE_NAMES[] =
    "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
    "extern \"strlen\" fn c_length(s: cstring) -> u64\n"
    "\n"
    "const LENGTHS := (extern fn(n: i32) -> i32).[ strlen, main ]\n"
    "const STEPS := (extern fn(n: i32) -> i32).[ step ]\n"
    "const SCALES := (extern fn(n: f32) -> f32).[ step ]\n"
    "\n"
    "fn strlen(n: i32) -> i32 {\n"
    "    return n + 1\n"
    "}\n"
    "\n"
    "fn step(n: i32) -> i32 {\n"
    "    return n * 2\n"
    "}\n"
    "\n"
    "fn step(n: f32) -> f32 {\n"
    "    return n * 0.5\n"
    "}\n"
    "\n"
    "fn main(n: i32) -> i32 {\n"
    "    return n * 3\n"
    "}\n"
    "\n"
    "export fn main() -> i32 {\n"
    "    for run in LENGTHS {\n"
    "        _ = say(\"%d \", run(4))\n"
    "    }\n"
    "    _ = say(\"%d %g %d\\n\", STEPS[0](4), f64(SCALES[0](4)), i32(c_length(\"abc\")))\n"
    "    return 0\n"
    "}\n";

TEST_CASE(keeps_own_names)
{
    static const char *const RUNS[] = {
        "18 8 3 13\n",
    };
    static const char *const TABLE_RUNS[] = {
        "5 12 8 2 3\n",
    };
    REQUIRE(runs_alike(OWN_NAMES, RUNS, sizeof RUNS / sizeof RUNS[0]));
    REQUIRE(runs_alike(TABLE_NAMES, TABLE_RUNS, sizeof TABLE_RUNS / sizeof TABLE_RUNS[0]));
    return true;
}

static const char POINTED_VARIABLES[] =
    "import \"std/meta\"\n"
    "import \"std/os\"\n"
    "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
    "extern \"memset\" fn c_fill(to: *void, byte: i32, n: u64) -> *void\n"
    "\n"
    "struct Slider { name: string, target: *f32, step: f32 = 1 }\n"
    "struct Foe { hp: i32 = 10, path: [3]f32, aim: ?*Foe = nil }\n"
    "struct Level { gold: i32 = 7, foes: [4]Foe, scale: f32 = 2 }\n"
    "struct Panel { value: *f32 = &speed, foes: []Foe = level.foes[1..3], label: *string = &names[1] }\n"
    "struct Row { sliders: []Slider, foe: *Foe, on: fn(p: *Foe) -> i32 }\n"
    "\n"
    "const SLIDERS := Slider.[ .{ \"speed\", &speed, 0.5 }, .{ .name = \"path\", .target = &level.foes[2].path[1] }, .{ \"zoom\", &zoom, 1 } ]\n"
    "const HP := &level.foes[1].hp\n"
    "const PATH := level.foes[2].path[0..]\n"
    "const BYTES := bitcast([*]u8, &bits)\n"
    "const ROWS := Row.[ .{ SLIDERS[0..1], picked(2), fn(p) => p.hp }, .{ SLIDERS[1..], picked(3), hurt } ]\n"
    "const END := BYTES + 8\n"
    "\n"
    "fn picked(k: int) -> *Foe => &level.foes[k]\n"
    "fn hurt(p: *Foe) -> i32 {\n"
    "    p.hp -= 4\n"
    "    return p.hp\n"
    "}\n"
    "fn add(by: f32, to: *f32 = &zoom) { to.* += by }\n"
    "\n"
    "speed := 3.0\n"
    "zoom := speed / 2\n"
    "level: Level\n"
    "bits: u64 = 0x0807060504030201\n"
    "names := string.[ \"a\", \"b\" ]\n"
    "panel: Panel\n"
    "$for name, i in string.[ \"red\", \"green\" ] {\n"
    "    $(name): i32 = i32(i) * 10 + 1\n"
    "    const $(\"AT_\", name) := &$(meta.ident(name))\n"
    "}\n"
    "mark: u8 = 1\n"
    "board: [5]i32 = .[ 1, 2, 3, 4, 5 ]\n"
    "\n"
    "for s, i in SLIDERS {\n"
    "    s.target.* += s.step * f32(i + 1)\n"
    "}\n"
    "add(0.25)\n"
    "add(0.5, SLIDERS[0].target)\n"
    "HP.* -= 3\n"
    "PATH[2] = 9\n"
    "BYTES[1] = 0xFF\n"
    "AT_green.* += AT_red.*\n"
    "panel.label.* = \"changed\"\n"
    "panel.foes[0].aim = ROWS[1].foe\n"
    "_ = say(\"%g %g %g %g %d %d\\n\", f64(speed), f64(zoom), f64(level.foes[2].path[1]), f64(level.foes[2].path[2]), level.foes[1].hp, i32(bitcast(u64, &board[0]) & 15))\n"
    "_ = say(\"%llx %d %d %.*s %d\\n\", bits, red, green, i32(names[1].len), names[1].ptr, i32(END - BYTES))\n"
    "for row in ROWS {\n"
    "    _ = say(\"%d %.*s %d\\n\", i32(row.sliders.len), i32(row.sliders[0].name.len), row.sliders[0].name.ptr, row.on(row.foe))\n"
    "}\n"
    "_ = say(\"%d %d\\n\", panel.foes[0].aim!!.hp, i32(panel.foes[0].aim == &level.foes[3]))\n"
    "if os.args.len == 1 {\n"
    "    _ = c_fill(HP, 0, sizeof(i32))\n"
    "    _ = say(\"%d %d\\n\", level.foes[1].hp, i32(panel.value == SLIDERS[0].target))\n"
    "} else if os.args.len == 2 {\n"
    "    PATH[os.args.len + 1] = 1\n"
    "} else {\n"
    "    _ = say(\"%d\\n\", ROWS[0].foe.aim!!.hp)\n"
    "}\n";

TEST_CASE(points_constants_at_variables)
{
    static const char *const RUNS[] = {
        "4 4.75 2 9 7 0\n"
        "80706050403ff01 1 12 changed 8\n"
        "1 speed 10\n"
        "2 path 6\n"
        "6 1\n"
        "0 1\n",
        "4 4.75 2 9 7 0\n"
        "80706050403ff01 1 12 changed 8\n"
        "1 speed 10\n"
        "2 path 6\n"
        "6 1\n"
        "%s:60: trap: index 3 is out of bounds for a length of 3\n",
        "4 4.75 2 9 7 0\n"
        "80706050403ff01 1 12 changed 8\n"
        "1 speed 10\n"
        "2 path 6\n"
        "6 1\n"
        "%s:62: trap: unexpected nil\n",
    };
    REQUIRE(runs_alike(POINTED_VARIABLES, RUNS, sizeof RUNS / sizeof RUNS[0]));
    return true;
}

static const char SLIDER_MAIN[] =
    "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
    "\n"
    "struct Slider {\n"
    "    name: string,\n"
    "    target: *f32 = &volume,\n"
    "}\n"
    "\n"
    "const SLIDERS := Slider.[ .{ .name = \"volume\" }, .{ \"speed\", &speed }, .{ \"zoom\", &VIEW.zoom[1] } ]\n"
    "\n"
    "context {\n"
    "    scale = 3\n"
    "}\n"
    "\n"
    "fn show() {\n"
    "    for s in SLIDERS {\n"
    "        _ = say(\"%.*s %g \", i32(s.name.len), s.name.ptr, f64(s.target.*))\n"
    "    }\n"
    "    _ = say(\"%lld %lld %g\\n\", rounds, turns, f64(last))\n"
    "}\n"
    "\n"
    "rounds := 2\n"
    "speed: f32 = 1.5\n"
    "last: f32 = 0.25\n"
    "show()\n"
    "for i in 0..rounds {\n"
    "    for s in SLIDERS {\n"
    "        s.target.* += 1\n"
    "    }\n"
    "    last += turn(0.5)\n"
    "}\n"
    "show()\n"
    "_ = turn(1, SLIDERS[1].target)\n"
    "view.owner = &speed\n"
    "_ = turn(1, view.owner)\n"
    "_ = turn(1, louder)\n"
    "show()\n";

static const char SLIDER_LIBRARY[] =
    "struct View {\n"
    "    zoom: [2]f32 = .[ 3, 4 ],\n"
    "    owner: *f32 = &volume,\n"
    "}\n"
    "\n"
    "context {\n"
    "    scale: f32 = 2,\n"
    "}\n"
    "\n"
    "const VIEW := &view\n"
    "\n"
    "volume: f32 = 0.5\n"
    "view: View\n"
    "turns: int\n"
    "louder: *f32 = &volume\n"
    "\n"
    "fn turn(by: f32, what: *f32 = &volume) -> f32 {\n"
    "    what.* += by * context.scale\n"
    "    turns += 1\n"
    "    return volume\n"
    "}\n";

TEST_CASE(points_constants_across_files)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));
    setenv("CC", CHIBI_TEST_CC, 1);

    char a[64], b[64], program[64];
    snprintf(a, sizeof a, "%s/sliders.chibi", dir);
    snprintf(b, sizeof b, "%s/view.chibi", dir);
    snprintf(program, sizeof program, "%s/sliders", dir);
    bool ok = write_file(dir, "sliders.chibi", SLIDER_MAIN) && write_file(dir, "view.chibi", SLIDER_LIBRARY);

    static const char WANT[] =
        "volume 0.5 speed 1.5 zoom 4 2 0 0.25\n"
        "volume 5.5 speed 3.5 zoom 6 2 2 8.75\n"
        "volume 8.5 speed 9.5 zoom 6 2 5 8.75\n";
    ok = ok && drives_to((char *[]){ "chibi", "build", "-o", program, a, b, NULL }, 0, "", "");
    ok = ok && runs_to((char *[]){ program, NULL }, WANT, 0, 0);
    ok = ok && drives_to((char *[]){ "chibi", "build", "--release-fast", "-o", program, a, b, NULL }, 0, "", "");
    ok = ok && runs_to((char *[]){ program, NULL }, WANT, 0, 0);

    static const char *const files[] = { "sliders.chibi", "view.chibi", "sliders" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

static const char STARTED_CONTEXTS[] =
    "import \"std/os\"\n"
    "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
    "extern \"qsort\" fn c_sort(items: *void, count: u64, size: u64, order: extern fn(a: *void, b: *void) -> i32) -> void\n"
    "\n"
    "struct Level { memory: Arena, foes: [..]i32, gold: i32 = 5 }\n"
    "context { allocator = &level.memory.allocator, depth: int = 1, log: fn(n: int) -> int = same, by: *i32 }\n"
    "context {\n"
    "    depth = $twice(4)\n"
    "    log = fn(n) => n + context.depth\n"
    "    $if DEBUG { by = &step }\n"
    "}\n"
    "const DEBUG := true\n"
    "const SQUARES := squares(5)\n"
    "const START := context.depth\n"
    "\n"
    "fn same(n: int) -> int => n\n"
    "fn twice(n: int) -> int => n * 2\n"
    "fn squares(n: int) -> []int {\n"
    "    xs: [..]int\n"
    "    for i in 0..n {\n"
    "        xs.push(i * i)\n"
    "    }\n"
    "    return xs[0..]\n"
    "}\n"
    "fn order(a: *void, b: *void) -> i32 {\n"
    "    seen.push(1)\n"
    "    return bitcast(*i32, a).* - bitcast(*i32, b).*\n"
    "}\n"
    "fn early() {\n"
    "    level.foes.push(9)\n"
    "    level.gold += 1\n"
    "    count += 3\n"
    "}\n"
    "fn unset() {\n"
    "    xs: [..]int\n"
    "    xs.allocator = &later.allocator\n"
    "    xs.push(1)\n"
    "}\n"
    "fn tell() {\n"
    "    _ = say(\"%d %d %d\\n\", i32(context.depth), i32(context.log(100)), context.by.*)\n"
    "}\n"
    "\n"
    "if os.args.len == 2 {\n"
    "    unset()\n"
    "}\n"
    "early()\n"
    "early()\n"
    "level: Level\n"
    "count: int\n"
    "seen: [..]int\n"
    "step: i32 = 3\n"
    "later := Arena.{}\n"
    "tell()\n"
    "context.by = &level.gold\n"
    "context.depth += 1\n"
    "tell()\n"
    "c_sort(&level.foes[0], 2, sizeof(i32), order)\n"
    "_ = say(\"%d %d %d %d\\n\", i32(level.foes.len), level.gold, i32(count), i32(seen.len != 0))\n"
    "_ = say(\"%d %d %d\\n\", i32(seen.allocator == &level.memory.allocator), i32(level.memory.top != 0), i32(START))\n"
    "_ = say(\"%d %d\\n\", i32(SQUARES[4]), i32(squares(4)[3]))\n"
    "context = .{ .by = &level.gold }\n"
    "tell()\n";

TEST_CASE(starts_contexts)
{
    static const char *const RUNS[] = {
        "8 108 3\n"
        "9 109 7\n"
        "2 7 6 1\n"
        "1 1 8\n"
        "16 9\n"
        "8 108 7\n",
        "%s:37=<[..]T>:27: trap: an allocator was used before it was set up\n",
    };
    REQUIRE(runs_alike(STARTED_CONTEXTS, RUNS, sizeof RUNS / sizeof RUNS[0]));
    return true;
}

static const char COLUMN_CONSTANTS[] =
    "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
    "\n"
    "struct Row { x: f32, on: bool, tag: string, n: u16 }\n"
    "struct Level { rows: @soa [2]Row, view: ?@soa []Row }\n"
    "\n"
    "const PLAIN := Row.[ .{ 1, true, \"a\", 1 }, .{ 2, false, \"bc\", 2 }, .{ 3, true, \"d\", 3 } ]\n"
    "const FIXED: @soa [2]Row = .[ .{ 1.5, true, \"x\", 7 }, .{ 2.5, false, \"yy\", 8 } ]\n"
    "const LEVELS := Level.[ .{ .rows = FIXED, .view = nil }, .{ .rows = .[ .{ 5, true, \"l\", 1 }, .{ 6, true, \"m\", 2 } ], .view = .[ .{ 7, false, \"v\", 3 } ] } ]\n"
    "const EMPTY: @soa []Row = .[]\n"
    "const SUM := total(FIXED[0..]) * 10 + total(LEVELS[1].view!!)\n"
    "const LAST := FIXED.tag[1]\n"
    "\n"
    "fn total(rows: @soa []Row) -> int {\n"
    "    n := 0\n"
    "    for row in rows {\n"
    "        n += int(row.n) + row.tag.len\n"
    "    }\n"
    "    return n\n"
    "}\n"
    "\n"
    "fn show(rows: @soa []Row) {\n"
    "    for row in rows {\n"
    "        _ = say(\"%g%s%.*s%d \", f64(row.x), (if row.on then \"+\" else \"-\").ptr, i32(row.tag.len), row.tag.ptr, i32(row.n))\n"
    "    }\n"
    "    _ = say(\"%d\\n\", i32(rows.len))\n"
    "}\n"
    "\n"
    "fn copy() {\n"
    "    rows: @soa [3]Row = PLAIN\n"
    "    rows.n[1] = 50\n"
    "    show(rows[0..])\n"
    "    pair := FIXED\n"
    "    pair[0] = .{ 9, false, \"nine\", 9 }\n"
    "    show(pair[0..])\n"
    "    part: ?@soa []Row = PLAIN\n"
    "    if part {\n"
    "        show(part[1..])\n"
    "    }\n"
    "}\n"
    "\n"
    "show(PLAIN)\n"
    "show(FIXED[0..])\n"
    "show(EMPTY)\n"
    "for &level in LEVELS {\n"
    "    show(level.rows[0..])\n"
    "    show(level.view ?\? EMPTY)\n"
    "}\n"
    "copy()\n"
    "_ = say(\"%d %.*s\\n\", i32(SUM), i32(LAST.len), LAST.ptr)\n";

TEST_CASE(keeps_columns_in_constants)
{
    static const char *const RUNS[] = {
        "1+a1 2-bc2 3+d3 3\n"
        "1.5+x7 2.5-yy8 2\n"
        "0\n"
        "1.5+x7 2.5-yy8 2\n"
        "0\n"
        "5+l1 6+m2 2\n"
        "7-v3 1\n"
        "1+a1 2-bc50 3+d3 3\n"
        "9-nine9 2.5-yy8 2\n"
        "2-bc2 3+d3 2\n"
        "184 yy\n",
    };
    REQUIRE(runs_alike(COLUMN_CONSTANTS, RUNS, sizeof RUNS / sizeof RUNS[0]));
    return true;
}

static const char THREAD_ARENAS[] =
    "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
    "\n"
    "extern fn pthread_create(thread: *u64, options: ?*u8, run: extern fn(job: *Job) -> ?*u8, job: *Job) -> i32\n"
    "\n"
    "extern fn pthread_join(thread: u64, result: ?*u8) -> i32\n"
    "\n"
    "extern \"qsort\" fn c_sort(first: *Item, n: u64, size: u64, order: extern fn(a: *Item, b: *Item) -> i32)\n"
    "\n"
    "struct Level { memory: Arena }\n"
    "\n"
    "struct Job {\n"
    "    context: Context\n"
    "    count: int\n"
    "    step: fn(n: int) -> int = double\n"
    "    next: ?*Job\n"
    "    sum: int\n"
    "    places: [4]?*Arena\n"
    "    depths: [4]int\n"
    "    strays: int\n"
    "    on_heap: bool\n"
    "}\n"
    "\n"
    "struct Item { key: i32, job: *Job }\n"
    "\n"
    "context {\n"
    "    allocator = &level.memory.allocator\n"
    "    depth: int = 1\n"
    "}\n"
    "\n"
    "level: Level\n"
    "mine: Arena\n"
    "\n"
    "fn squares(n: int) -> []int {\n"
    "    xs := context.temp.array(int)\n"
    "    for i in 0..n {\n"
    "        xs.push(i * i)\n"
    "    }\n"
    "    return xs[0..]\n"
    "}\n"
    "\n"
    "fn total(n: int) -> int {\n"
    "    sum := 0\n"
    "    for x in squares(n) {\n"
    "        sum += x\n"
    "    }\n"
    "    return sum\n"
    "}\n"
    "\n"
    "fn double(n: int) -> int => 2 * n\n"
    "\n"
    "fn note(job: *Job, k: int) {\n"
    "    job.places[k] = context.temp\n"
    "    job.depths[k] = context.depth\n"
    "}\n"
    "\n"
    "fn order(a: *Item, b: *Item) -> i32 {\n"
    "    a.job.strays += int(context.temp != a.job.places[0])\n"
    "    difference := context.temp.new(i32)\n"
    "    difference.* = a.key - b.key\n"
    "    return difference.*\n"
    "}\n"
    "\n"
    "fn sorted(job: *Job) -> bool {\n"
    "    items := Item.[ .{ 3, job }, .{ 1, job }, .{ 2, job } ]\n"
    "    c_sort(&items[0], 3, sizeof(Item), order)\n"
    "    return items[0].key == 1 and items[1].key == 2 and items[2].key == 3\n"
    "}\n"
    "\n"
    "fn work(job: *Job) -> ?*u8 {\n"
    "    note(job, 0)\n"
    "    job.on_heap = context.allocator == c_heap\n"
    "\n"
    "    thread: u64\n"
    "    if job.next {\n"
    "        _ = pthread_create(&thread, nil, RUNS[job.strays], job.next)\n"
    "    }\n"
    "\n"
    "    for _ in 0..300 {\n"
    "        job.sum += job.step(job.count)\n"
    "        context.temp.reset()\n"
    "    }\n"
    "    job.sum += int(sorted(job))\n"
    "\n"
    "    context = job.context\n"
    "    note(job, 1)\n"
    "    {\n"
    "        context = .{ .temp = &mine, .depth = 8 }\n"
    "        note(job, 2)\n"
    "    }\n"
    "    context = .{}\n"
    "    note(job, 3)\n"
    "\n"
    "    if job.next {\n"
    "        _ = pthread_join(thread, nil)\n"
    "    }\n"
    "    return nil\n"
    "}\n"
    "\n"
    "fn plain(job: *Job) -> ?*u8 {\n"
    "    job.sum = job.count + 1\n"
    "    return nil\n"
    "}\n"
    "\n"
    "const RUNS := (extern fn(job: *Job) -> ?*u8).[ work, plain ]\n"
    "\n"
    "own := context.temp\n"
    "context.depth = 5\n"
    "jobs: [5]Job\n"
    "for &job, i in jobs {\n"
    "    job.* = .{ .context = context, .count = 10 * (i + 1), .step = if i == 2 then double else total }\n"
    "}\n"
    "for i in 0..3 {\n"
    "    jobs[i].next = &jobs[i + 1]\n"
    "}\n"
    "\n"
    "for run, i in RUNS {\n"
    "    thread: u64\n"
    "    _ = pthread_create(&thread, nil, run, &jobs[4 * i])\n"
    "    _ = pthread_join(thread, nil)\n"
    "}\n"
    "\n"
    "for job in jobs {\n"
    "    shared := 0\n"
    "    for other in jobs {\n"
    "        shared += int(job.places[0] == other.places[0])\n"
    "    }\n"
    "    kept := int(job.places[1] == job.places[0]) + int(job.places[3] == job.places[0])\n"
    "    _ = say(\"%lld %d %d %lld\", job.sum, shared, job.places[0] == own, kept)\n"
    "    _ = say(\" %d %d %lld\", job.places[2] == &mine, job.on_heap, job.strays)\n"
    "    for depth in job.depths {\n"
    "        _ = say(\" %lld\", depth)\n"
    "    }\n"
    "    _ = say(\"\\n\")\n"
    "}\n"
    "\n"
    "here := Job.{ .context = context }\n"
    "here.places[0] = own\n"
    "_ = say(\"%d %lld \", sorted(&here), here.strays)\n"
    "_ = say(\"%lld %d\\n\", total(4), context.temp == own)\n"
    "context.temp.free()\n";

TEST_CASE(gives_threads_arenas)
{
    static const char *const RUNS[] = {
        "85501 1 0 2 1 1 0 1 5 8 1\n"
        "741001 1 0 2 1 1 0 1 5 8 1\n"
        "18001 1 0 2 1 1 0 1 5 8 1\n"
        "6162001 1 0 2 1 1 0 1 5 8 1\n"
        "51 1 0 2 0 0 0 0 0 0 0\n"
        "1 0 14 1\n",
    };
    REQUIRE(runs_alike(THREAD_ARENAS, RUNS, sizeof RUNS / sizeof RUNS[0]));
    return true;
}

static const char THREAD_STARTS[] =
    "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
    "\n"
    "extern fn pthread_create(thread: *u64, options: ?*u8, run: extern fn(found: *Found) -> ?*u8, found: *Found) -> i32\n"
    "\n"
    "extern fn pthread_join(thread: u64, result: ?*u8) -> i32\n"
    "\n"
    "struct Found { allocator: ?*Allocator, place: ?*void }\n"
    "\n"
    "context { allocator = &pool.allocator }\n"
    "\n"
    "pool: Arena\n"
    "\n"
    "fn work(found: *Found) -> ?*u8 {\n"
    "    found.* = .{ context.allocator, place() }\n"
    "    return nil\n"
    "}\n"
    "\n"
    "here: Found\n"
    "there: Found\n"
    "_ = work(&here)\n"
    "thread: u64\n"
    "_ = pthread_create(&thread, nil, work, &there)\n"
    "_ = pthread_join(thread, nil)\n"
    "_ = say(\"%d %d\", here.allocator == &pool.allocator, there.allocator == c_heap)\n"
    "_ = say(\" %d\\n\", here.place != there.place)\n"
    "\n";

TEST_CASE(starts_contexts_of_threads)
{
    static const char *const PLACES[] = { "fn place() -> ?*void => context.temp\n", "fn place() -> ?*void => nil\n" };
    static const char *const RUNS[] = { "1 1 1\n", "1 1 0\n" };
    for (u32 k = 0; k < sizeof RUNS / sizeof RUNS[0]; k++) {
        char text[4096];
        snprintf(text, sizeof text, "%s%s", THREAD_STARTS, PLACES[k]);
        REQUIRE(runs_alike(text, &RUNS[k], 1));
    }
    return true;
}

static const char SIGNATURES[] =
    "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
    "\n"
    "extern \"labs\" fn size(n: int) -> int\n"
    "\n"
    "context { depth: int = 1 }\n"
    "\n"
    "struct Pair { a: int, b: int }\n"
    "\n"
    "struct Mixed { n: int, x: f64 }\n"
    "\n"
    "struct Big { a: int, b: int, c: int }\n"
    "\n"
    "fn show(a: int, b: int, c: int, d: int, e: int) {\n"
    "    touch()\n"
    "    _ = say(\"%lld%lld%lld%lld%lld \", a, b, c, d, e)\n"
    "}\n"
    "\n"
    "fn rises(a: int, b: int, c: int, d: int, p: Pair, m: Mixed, x: f64, y: f64, z: f32) {\n"
    "    show(a, b, c, d, context.depth)\n"
    "    _ = say(\"%lld%lld%lld %g %g %g %g\\n\", p.a, p.b, m.n, m.x, x, y, f64(z))\n"
    "}\n"
    "\n"
    "fn falls(a: int, b: int, c: int, d: int, e: int, m: Mixed, x: f64, y: f64, z: f32) {\n"
    "    show(a, b, c, d, e)\n"
    "    _ = say(\"%lld %g %g %g %g\\n\", m.n, m.x, x, y, f64(z))\n"
    "}\n"
    "\n"
    "fn stays(a: Big, b: int, c: int, d: int, p: Pair, x: int, y: int) -> int {\n"
    "    show(a.a, a.b, a.c, b, c)\n"
    "    _ = say(\"%lld%lld%lld%lld%lld\\n\", d, p.a, p.b, x, y)\n"
    "    return a.c * y\n"
    "}\n"
    "\n"
    "export fn chibi_test_touch(n: int) -> int {\n"
    "    touch()\n"
    "    return n\n"
    "}\n"
    "\n"
    "fn run() {\n"
    "    c_rises: extern fn(a: int, b: int, c: int, d: int, p: Pair, m: Mixed, x: f64, y: f64, z: f32) = rises\n"
    "    c_falls: extern fn(a: int, b: int, c: int, d: int, e: int, m: Mixed, x: f64, y: f64, z: f32) = falls\n"
    "    c_size: extern fn(n: int) -> int = size\n"
    "    c_stays: extern fn(a: Big, b: int, c: int, d: int, p: Pair, x: int, y: int) -> int = stays\n"
    "\n"
    "    rises(1, 2, 3, 4, .{ 5, 6 }, .{ 7, 0.5 }, 1.5, 2.5, 3.5)\n"
    "    c_rises(1, 2, 3, 4, .{ 5, 6 }, .{ 7, 0.5 }, 1.5, 2.5, 3.5)\n"
    "    c_falls(1, 2, 3, 4, 5, .{ 6, 0.5 }, 1.5, 2.5, 3.5)\n"
    "    _ = say(\"%lld %lld\\n\", c_size(-4), c_stays(.{ 1, 2, 3 }, 4, 5, 6, .{ 7, 8 }, 9, 1))\n"
    "}\n"
    "\n";

TEST_CASE(moves_arguments_from_c)
{
    static const char *const STARTS[] = {
        "fn touch() {\n}\nrun()\n",
        "fn touch() {\n}\ncontext.depth = 2\nrun()\n",
        "fn touch() {\n    context.temp.reset()\n}\nrun()\n",
    };
    static const char *const RUNS[] = {
        "12341 567 0.5 1.5 2.5 3.5\n"
        "12341 567 0.5 1.5 2.5 3.5\n"
        "12345 6 0.5 1.5 2.5 3.5\n"
        "12345 67891\n"
        "4 3\n",
        "12342 567 0.5 1.5 2.5 3.5\n"
        "12341 567 0.5 1.5 2.5 3.5\n"
        "12345 6 0.5 1.5 2.5 3.5\n"
        "12345 67891\n"
        "4 3\n",
        "12341 567 0.5 1.5 2.5 3.5\n"
        "12341 567 0.5 1.5 2.5 3.5\n"
        "12345 6 0.5 1.5 2.5 3.5\n"
        "12345 67891\n"
        "4 3\n",
    };
    for (u32 k = 0; k < sizeof RUNS / sizeof RUNS[0]; k++) {
        char text[4096];
        snprintf(text, sizeof text, "%s%s", SIGNATURES, STARTS[k]);
        REQUIRE(runs_alike(text, &RUNS[k], 1));
    }
    return true;
}

static const char BYTE_VIEWS[] =
    "import \"std/os\"\n"
    "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
    "\n"
    "struct Packet { bytes: [16]u8, n: int }\n"
    "struct Foe { hp: int, gold: int, scale: f32, near: [2]f32 }\n"
    "struct Reader { at: [*]u8, pos: int }\n"
    "\n"
    "fn field(p: *Packet, n: int) -> int {\n"
    "    sum := 0\n"
    "    for i in 1..n {\n"
    "        bitcast(*u32, &p.bytes[0]).* = u32(i)\n"
    "        sum += int(p.bytes[0])\n"
    "    }\n"
    "    return sum\n"
    "}\n"
    "fn local(n: int) -> int {\n"
    "    sum := 0\n"
    "    b: [4]u8\n"
    "    for i in 1..n {\n"
    "        bitcast(*u32, &b[0]).* = u32(i)\n"
    "        sum += int(b[0])\n"
    "    }\n"
    "    return sum\n"
    "}\n"
    "fn header(n: int) -> int {\n"
    "    sum := 0\n"
    "    room: [8]u64\n"
    "    b := bitcast([*]u8, &room)\n"
    "    for i in 1..n {\n"
    "        b[8] = u8(i)\n"
    "        sum += bitcast(*Foe, b).gold\n"
    "    }\n"
    "    return sum\n"
    "}\n"
    "fn cursor(p: *Foe, n: int) -> int {\n"
    "    sum := 0\n"
    "    z := bitcast([*]u8, p)\n"
    "    for i in 1..n {\n"
    "        bitcast(*i32, z).* = i32(i)\n"
    "        z = z + 4\n"
    "        sum += p.gold\n"
    "    }\n"
    "    return sum\n"
    "}\n"
    "fn number(p: *Foe, n: int) -> int {\n"
    "    sum := 0\n"
    "    for i in 1..n {\n"
    "        bitcast(*i32, bitcast(u64, p) + 8).* = i32(i)\n"
    "        sum += p.gold\n"
    "    }\n"
    "    return sum\n"
    "}\n"
    "fn reader(p: *Foe, n: int) -> int {\n"
    "    sum := 0\n"
    "    r: Reader = .{ bitcast([*]u8, p), 8 }\n"
    "    for i in 1..n {\n"
    "        bitcast(*i32, r.at + r.pos).* = i32(i)\n"
    "        sum += p.gold\n"
    "    }\n"
    "    return sum\n"
    "}\n"
    "fn skip(z: [*]u8, n: int) -> [*]u8 => z + n\n"
    "fn put(z: [*]u8, v: i32) { bitcast(*i32, z).* = v }\n"
    "fn helper(p: *Foe, n: int) -> int {\n"
    "    sum := 0\n"
    "    for i in 1..n {\n"
    "        put(skip(bitcast([*]u8, p), 8), i32(i))\n"
    "        sum += p.gold\n"
    "    }\n"
    "    return sum\n"
    "}\n"
    "fn erased(p: *Foe, n: int) -> int {\n"
    "    sum := 0\n"
    "    any: *void = p\n"
    "    for i in 1..n {\n"
    "        bitcast(*[2]int, any)[1] = i\n"
    "        sum += p.gold\n"
    "    }\n"
    "    return sum\n"
    "}\n"
    "fn walked(p: *Foe, n: int) -> int {\n"
    "    sum := 0\n"
    "    all := bitcast([*]f32, &p.scale)\n"
    "    for i in 1..n {\n"
    "        all[2] = f32(i)\n"
    "        sum += int(p.near[1])\n"
    "    }\n"
    "    return sum\n"
    "}\n"
    "fn advance(z: *[*]u8) { z.* = z.* + 8 }\n"
    "fn lent(p: *Foe, n: int) -> int {\n"
    "    sum := 0\n"
    "    z := bitcast([*]u8, p)\n"
    "    advance(&z)\n"
    "    for i in 1..n {\n"
    "        bitcast(*i32, z).* = i32(i)\n"
    "        sum += p.gold\n"
    "    }\n"
    "    return sum\n"
    "}\n"
    "\n"
    "packet: Packet\n"
    "foe: Foe\n"
    "n := os.args.len + 3\n"
    "_ = say(\"%lld %lld %lld \", field(&packet, n), local(n), header(n))\n"
    "_ = say(\"%lld \", cursor(&foe, n))\n"
    "_ = say(\"%lld %lld %lld \", number(&foe, n), reader(&foe, n), helper(&foe, n))\n"
    "_ = say(\"%lld %lld %lld\\n\", erased(&foe, n), walked(&foe, n), lent(&foe, n))\n";

TEST_CASE(rereads_memory_seen_as_bytes)
{
    static const char *const RUNS[] = {
        "6 6 6 3 6 6 6 6 6 6\n",
    };
    REQUIRE(runs_alike(BYTE_VIEWS, RUNS, sizeof RUNS / sizeof RUNS[0]));
    return true;
}

static const char MADE_TYPES[] =
    "import \"std/os\"\n"
    "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
    "\n"
    "fn View(xs: []int, p: *int) -> type {\n"
    "    return struct { items: [xs.len]u8, first: *int = &xs[0], at: *int = p, all: []int = xs }\n"
    "}\n"
    "const A := View(speeds[0..], &speeds[1])\n"
    "const B := View(others[0..], &others[1])\n"
    "fn Holds(p: *int) -> type { return struct { x: int = p.*, at: *int = p } }\n"
    "fn made(n: int) -> type {\n"
    "    v := c_heap.new(int)\n"
    "    v.* = n\n"
    "    return Holds(v)\n"
    "}\n"
    "const ONE := made(1)\n"
    "const TWO := made(2)\n"
    "fn Small(a: i8, b: ?int, c: u128, d: f32) -> type {\n"
    "    return struct { a: int = int(a), b: int = b ?\? 7, c: u64 = u64(c >> 64), d: f32 = d }\n"
    "}\n"
    "const NONE := Small(-3, nil, 1, 1.5)\n"
    "const ZERO := Small(-3, 0, 18446744073709551617, -0.5)\n"
    "\n"
    "fn bump(k: $T) -> T {\n"
    "    total += int(k)\n"
    "    return k\n"
    "}\n"
    "\n"
    "speeds := int.[ 1, 2, 3 ]\n"
    "others := int.[ 1, 2, 3 ]\n"
    "_ = bump(3)\n"
    "a: A\n"
    "b: B\n"
    "a.first.* = 10\n"
    "b.first.* = 20\n"
    "a.at.* = 30\n"
    "b.at.* = 40\n"
    "_ = say(\"%lld %lld %lld %lld %lld %lld\\n\", speeds[0], others[0], speeds[1], others[1], a.all[1], b.all[0])\n"
    "one: ONE\n"
    "two: TWO\n"
    "_ = say(\"%lld %lld %lld %lld\\n\", one.x, two.x, one.at.*, two.at.*)\n"
    "none: NONE\n"
    "zero: ZERO\n"
    "_ = say(\"%lld %lld %llu %g\\n\", none.a, none.b, none.c, f64(none.d))\n"
    "_ = say(\"%lld %lld %llu %g\\n\", zero.a, zero.b, zero.c, f64(zero.d))\n"
    "total := 100\n"
    "_ = bump(i32(os.args.len))\n"
    "_ = say(\"%lld\\n\", total)\n";

TEST_CASE(makes_types_from_variables)
{
    static const char *const RUNS[] = {
        "10 20 30 40 30 20\n"
        "1 2 1 2\n"
        "-3 7 0 1.5\n"
        "-3 0 1 -0.5\n"
        "101\n",
    };
    REQUIRE(runs_alike(MADE_TYPES, RUNS, sizeof RUNS / sizeof RUNS[0]));
    return true;
}

static const char PAST_ENDS[] =
    "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
    "\n"
    "extern \"malloc\" fn alloc(n: u64) -> ?[*]u8\n"
    "\n"
    "struct Span {\n"
    "    at: [*]int,\n"
    "    end: [*]int,\n"
    "}\n"
    "\n"
    "struct Bytes {\n"
    "    at: [*]u8,\n"
    "    end: [*]u8,\n"
    "}\n"
    "\n"
    "const DAYS := int.[ 31, 28, 31 ]\n"
    "const MONTHS := int.[ 7, 8, 9, 10, 11 ]\n"
    "const WORD := \"chibi\"\n"
    "const LETTERS: [16]u8 = 65\n"
    "const FIRST: [*]int = &DAYS\n"
    "const SPAN: Span = .{ FIRST, FIRST + 3 }\n"
    "const BYTES: Bytes = .{ WORD.ptr, WORD.ptr + 5 }\n"
    "const SIXTEEN: [*]u8 = &LETTERS\n"
    "const FULL: Bytes = .{ SIXTEEN, SIXTEEN + 16 }\n"
    "\n"
    "fn boxed() -> [3]Span {\n"
    "    first := bitcast([*]int, alloc(16)!!)\n"
    "    second := bitcast([*]int, alloc(32)!!)\n"
    "    third := bitcast([*]int, alloc(48)!!)\n"
    "    for i in 0..6 {\n"
    "        third[i] = 50 + i\n"
    "    }\n"
    "    first[0] = 1\n"
    "    second[3] = 4\n"
    "    return .[ .{ first, first + 2 }, .{ second, second + 4 }, .{ third, third + 6 } ]\n"
    "}\n"
    "\n"
    "const BOXED := boxed()\n"
    "const LOCAL: [2]Span = $blk: {\n"
    "    xs: [4]int = .[ 3, 4, 5, 6 ]\n"
    "    ys: [2]int = .[ 7, 8 ]\n"
    "    break blk Span.[ .{ &xs, xs[0..].ptr + 4 }, .{ &ys, ys[0..].ptr + 2 } ]\n"
    "}\n"
    "\n"
    "fn steps(s: Span) -> i32 {\n"
    "    p := s.at\n"
    "    n: i32 = 0\n"
    "    while p != s.end and n < 1000 {\n"
    "        p += 1\n"
    "        n += 1\n"
    "    }\n"
    "    return n\n"
    "}\n"
    "\n"
    "fn letters(s: Bytes) -> i32 {\n"
    "    p := s.at\n"
    "    n: i32 = 0\n"
    "    while p != s.end and n < 1000 {\n"
    "        p += 1\n"
    "        n += 1\n"
    "    }\n"
    "    return n\n"
    "}\n"
    "\n"
    "boxes := BOXED\n"
    "last := boxes[2].end - 1\n"
    "locals := LOCAL\n"
    "_ = say(\"%d %d %d\\n\", steps(SPAN), letters(BYTES), letters(FULL))\n"
    "_ = say(\"%d %d %d\\n\", steps(boxes[0]), steps(boxes[1]), steps(boxes[2]))\n"
    "_ = say(\"%d %d\\n\", steps(locals[0]), steps(locals[1]))\n"
    "_ = say(\"%ld %ld %ld\\n\", boxes[1].at[3], last[0], locals[1].at[1])\n";

TEST_CASE(keeps_ends_of_arrays)
{
    static const char *const RUNS[] = {
        "3 5 16\n"
        "2 4 6\n"
        "4 2\n"
        "4 55 8\n",
    };
    REQUIRE(runs_alike(PAST_ENDS, RUNS, sizeof RUNS / sizeof RUNS[0]));
    return true;
}

static const char MOVED_CHECKS[] =
    "import \"std/os\"\n"
    "\n"
    "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
    "\n"
    "struct Body {\n"
    "    hits: []int,\n"
    "    next: ?*Body,\n"
    "}\n"
    "\n"
    "struct World {\n"
    "    bodies: []Body,\n"
    "    first: ?*Body,\n"
    "    step: int,\n"
    "    total: int,\n"
    "}\n"
    "\n"
    "fn count(w: *World, how: int, i: int) {\n"
    "    if how == 0 {\n"
    "        for k in 0..4 {\n"
    "            b := &w.bodies[i]\n"
    "            w.total += b.hits[k]\n"
    "        }\n"
    "    } else if how == 1 {\n"
    "        for k in 0..4 {\n"
    "            j := i / w.step\n"
    "            w.total += w.bodies[j].hits[k]\n"
    "        }\n"
    "    } else if how == 2 {\n"
    "        for k in 0..4 {\n"
    "            some := w.bodies[i..9]\n"
    "            w.total += some[0].hits[k]\n"
    "        }\n"
    "    } else if how == 3 {\n"
    "        for k in 0..4 {\n"
    "            b := w.first!!\n"
    "            w.total += b.hits[k]\n"
    "        }\n"
    "    } else {\n"
    "        k := 0\n"
    "        while k <\n"
    "            w.total / w.step {\n"
    "            b := &w.bodies[i]\n"
    "            k += b.hits[k]\n"
    "        }\n"
    "    }\n"
    "    _ = say(\"done\\n\")\n"
    "}\n"
    "\n"
    "hits := int.[ 1, 2, 3, 4 ]\n"
    "bodies := Body.[ .{ .hits = hits[0..] }, .{ .hits = hits[0..] } ]\n"
    "w := World.{ .bodies = bodies[0..] }\n"
    "count(&w, os.args.len - 1, 2)\n";

TEST_CASE(moved_checks_keep_lines)
{
    static const char *const RUNS[] = {
        "%s:20: trap: index 2 is out of bounds for a length of 2\n",
        "%s:25: trap: division by zero\n",
        "%s:30: trap: a range can't end at 9 with a length of 2\n",
        "%s:35: trap: unexpected nil\n",
        "%s:40: trap: division by zero\n",
    };
    REQUIRE(runs_alike(MOVED_CHECKS, RUNS, sizeof RUNS / sizeof RUNS[0]));
    return true;
}

TEST_CASE(builds_programs)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));
    setenv("CC", CHIBI_TEST_CC, 1);

    char a[64], b[64], program[64], overflow[128];
    snprintf(a, sizeof a, "%s/a.chibi", dir);
    snprintf(b, sizeof b, "%s/%s", dir, ODD_NAME);
    snprintf(program, sizeof program, "%s/it's a program", dir);
    snprintf(overflow, sizeof overflow, "x\n%s:6: trap: integer overflow\n", b);
    bool ok = write_file(dir, "a.chibi", FIB_MAIN) && write_file(dir, ODD_NAME, FIB);

    ok = ok && drives_to((char *[]){ "chibi", "build", a, "-o", program, b, NULL }, 0, "", "");
    ok = ok && runs_to((char *[]){ program, "hello", "91", NULL }, "hello\n4660046610375530309\n", 3, 0);
    ok = ok && runs_to((char *[]){ program, "zero", "0", NULL }, "zero\n0\n", 3, 0);
    ok = ok && runs_to((char *[]){ program, "x", "92", NULL }, overflow, 0, SIGABRT);

    ok = ok && drives_to((char *[]){ "chibi", "build", "--release-fast", a, "-o", program, b, NULL }, 0, "", "");
    ok = ok && runs_to((char *[]){ program, "x", "92", NULL }, "x\n7540113804746346429\n", 3, 0);
    ok = ok && runs_to((char *[]){ program, "hello", "91", NULL }, "hello\n4660046610375530309\n", 3, 0);

    static const char *const files[] = { "a.chibi", ODD_NAME, "it's a program" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

TEST_CASE(builds_top_level_code)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));
    setenv("CC", CHIBI_TEST_CC, 1);

    char a[64], b[64], program[64];
    snprintf(a, sizeof a, "%s/top.chibi", dir);
    snprintf(b, sizeof b, "%s/library.chibi", dir);
    snprintf(program, sizeof program, "%s/top", dir);
    bool ok = write_file(dir, "top.chibi", TOP_MAIN) && write_file(dir, "library.chibi", TOP_LIBRARY);

    char line[128];
    snprintf(line, sizeof line, "#line 4 \"%s\"\nCHIBI_FN int32_t p_main(void *ctx, int32_t argc, uint8_t * argv)\n", a);
    Drive d = drive((char *[]){ "chibi", "c", a, b, NULL });
    ok = ok && d.status == 0 && strstr(d.out, line) != NULL;
    release(&d);

    char assign[64];
    snprintf(assign, sizeof assign, "%s/assign.chibi", dir);
    ok = ok && write_file(dir, "assign.chibi", "import \"std/os\"\nos.args[\n    0] = os.args[0]\n");
    snprintf(line, sizeof line, "#line 2 \"%s\"\nCHIBI_FN int32_t p_main(void *ctx, int32_t argc, uint8_t * argv)\n", assign);
    d = drive((char *[]){ "chibi", "c", assign, NULL });
    ok = ok && d.status == 0 && strstr(d.out, line) != NULL;
    release(&d);

    ok = ok && drives_to((char *[]){ "chibi", "build", "-o", program, a, b, NULL }, 0, "", "");
    ok = ok && runs_to((char *[]){ program, NULL }, "end\n", 0, 0);
    ok = ok && runs_to((char *[]){ program, "ab", "cde", NULL }, "ab\ncde\nend\n", 23, 0);
    ok = ok && runs_to((char *[]){ program, "x", NULL }, "x\nend\n", 11, 0);

    static const char *const files[] = { "top.chibi", "library.chibi", "assign.chibi", "top" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

TEST_CASE(builds_generated_top_level_code)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));
    setenv("CC", CHIBI_TEST_CC, 1);

    char a[64], b[64], only[64], program[64];
    snprintf(a, sizeof a, "%s/generated.chibi", dir);
    snprintf(b, sizeof b, "%s/library.chibi", dir);
    snprintf(only, sizeof only, "%s/only.chibi", dir);
    snprintf(program, sizeof program, "%s/generated", dir);
    bool ok = write_file(dir, "generated.chibi", GENERATED_MAIN) && write_file(dir, "library.chibi", GENERATED_LIBRARY) && write_file(dir, "only.chibi", GENERATED_ONLY);

    ok = ok && drives_to((char *[]){ "chibi", "build", "-o", program, a, b, NULL }, 0, "", "");
    ok = ok && runs_to((char *[]){ program, NULL }, "6 60\n106 7\nparsed 9\n", 0, 0);
    ok = ok && finishes_as((char *[]){ "chibi", "run", only, NULL }, true, "1\n2\n", 0, 0);

    static const char *const files[] = { "generated.chibi", "library.chibi", "only.chibi", "generated" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

TEST_CASE(runs_programs)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));

    char main_path[64], trap[64], library[64], math[64], dead_main[64], unloaded[64], want[256], divided[128];
    snprintf(main_path, sizeof main_path, "%s/main.chibi", dir);
    snprintf(trap, sizeof trap, "%s/trap.chibi", dir);
    snprintf(library, sizeof library, "%s/library.chibi", dir);
    snprintf(math, sizeof math, "%s/math.chibi", dir);
    snprintf(dead_main, sizeof dead_main, "%s/dead_main.chibi", dir);
    snprintf(unloaded, sizeof unloaded, "%s/unloaded.chibi", dir);
    bool ok = write_file(dir, "main.chibi", RUN_MAIN) && write_file(dir, "trap.chibi", RUN_TRAP) && write_file(dir, "library.chibi", FIB) &&
              write_file(dir, "math.chibi", RUN_MATH) && write_file(dir, "dead_main.chibi", RUN_DEAD_MAIN) && write_file(dir, "unloaded.chibi", RUN_UNLOADED);

    ok = ok && finishes_as((char *[]){ "chibi", "run", main_path, NULL }, true, "hi\nhi\n", 1, 0);
    ok = ok && finishes_as((char *[]){ "chibi", "run", main_path, "a", "b", NULL }, true, "hi\nhi\na\nhi\nb\nhi\n", 3, 0);
    ok = ok && finishes_as((char *[]){ "chibi", "run", trap, NULL }, true, "before\nafter\n", 156, 0);
    snprintf(divided, sizeof divided, "before\n%s:5: trap: division by zero\n", trap);
    ok = ok && finishes_as((char *[]){ "chibi", "run", trap, "x", NULL }, true, divided, 0, SIGABRT);
    snprintf(want, sizeof want, "chibi: the program has no code at the top level of %s and no `export fn main`\n", library);
    ok = ok && finishes_as((char *[]){ "chibi", "run", library, NULL }, true, want, 1, 0);
    ok = ok && finishes_as((char *[]){ "chibi", "run", math, NULL }, true, "", 29, 0);
    ok = ok && finishes_as((char *[]){ "chibi", "run", dead_main, NULL }, true, "", 5, 0);
    snprintf(want, sizeof want, "%s:2:8: `chibi_no_such` isn't in libc or libm, the only libraries that `chibi run` loads; `chibi build` links others, as in `-- -lname`\n", unloaded);
    ok = ok && finishes_as((char *[]){ "chibi", "run", unloaded, NULL }, true, want, 1, 0);

    static const char *const files[] = { "main.chibi", "trap.chibi", "library.chibi", "math.chibi", "dead_main.chibi", "unloaded.chibi" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

static const char RUN_AT_EXIT[] =
    "extern \"atexit\" fn at_exit(run: extern fn()) -> i32\n"
    "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
    "\n"
    "calls: int\n"
    "\n"
    "export fn say_calls() {\n"
    "    calls += 1\n"
    "    _ = say(\"call %lld\\n\", calls)\n"
    "}\n"
    "\n"
    "_ = at_exit(say_calls)\n"
    "_ = at_exit(say_calls)\n"
    "_ = say(\"done\\n\")\n"
    "return 7\n";

TEST_CASE(runs_exit_handlers)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));

    char source[64];
    snprintf(source, sizeof source, "%s/exits.chibi", dir);
    ends_process = true;
    bool ok = write_file(dir, "exits.chibi", RUN_AT_EXIT) &&
              finishes_as((char *[]){ "chibi", "run", source, NULL }, true, "done\ncall 1\ncall 2\n", 7, 0);
    ends_process = false;

    static const char *const files[] = { "exits.chibi" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

#define WILD_POINTER "the pointer was never set, reaches too far, or leads to something that was freed or moved\n"

static const char DEEP_CALLS[] =
    "import \"std/os\"\n"
    "extern fn chibi_test_calls_deep(f: extern fn(i32) -> i32)\n"
    "fn deep(n: int) -> int => deep(n + 1) + 1\n"
    "fn wide(n: int) -> int { xs: [99999]int; xs[n & 63] = n; xs[1] += wide(n + 1); return xs[n & 63] }\n"
    "export fn again(n: i32) -> i32 { chibi_test_calls_deep(again)\n"
    "    return n }\n"
    "export fn once(n: i32) -> i32 => n\n"
    "n := int(os.args.len)\n"
    "if n == 1 { _ = deep(n) }\n"
    "if n == 2 { _ = wide(n) }\n"
    "if n == 3 { _ = again(once(1)) }\n"
    "bitcast(*int, u64(0x1000)).* = n\n";

void chibi_test_calls_deep(int32_t (*f)(int32_t));

__attribute__((no_sanitize("function", "address"))) void
chibi_test_calls_deep(int32_t (*f)(int32_t))
{
    volatile char bytes[20000];
    size_t at = (uintptr_t)f % sizeof bytes;
    bytes[at] = 1;
    bytes[at] = (char)f(bytes[at]);
}

static bool
runs_under_rosetta(void)
{
#ifdef __APPLE__
    int translated = 0;
    size_t size = sizeof translated;
    return sysctlbyname("sysctl.proc_translated", &translated, &size, NULL, 0) == 0 && translated;
#else
    return false;
#endif
}

TEST_CASE(names_full_stacks)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));

    char source[64], want[256];
    snprintf(source, sizeof source, "%s/deep.chibi", dir);
    bool ok = write_file(dir, "deep.chibi", DEEP_CALLS);
    for (int k = 0; k < 3 && !runs_under_rosetta(); k++) {
        snprintf(want, sizeof want, "%s:%d: trap: the stack is full\n", source, 3 + k);
        ok = finishes_as((char *[]){ "chibi", "run", source, k > 0 ? "x" : NULL, k > 1 ? "x" : NULL, NULL }, true, want, 0, SIGABRT) && ok;
    }
    snprintf(want, sizeof want, "%s:12: trap: no access to 0x1000; " WILD_POINTER, source);
    ok = finishes_as((char *[]){ "chibi", "run", source, "x", "x", "x", NULL }, true, want, 0, SIGSEGV) && ok;

    static const char *const files[] = { "deep.chibi" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

static const char CALLED_TRAPS[] =
    "import \"std/os\"\n"
    "\n"
    "extern fn qsort(base: [*]int, n: u64, size: u64, order: extern fn(a: *int, b: *int) -> i32)\n"
    "extern fn strlen(text: [*]u8) -> u64\n"
    "extern fn abort()\n"
    "extern \"snprintf\" fn put(out: [*]u8, size: u64, format: cstring, ..) -> i32\n"
    "\n"
    "limits := int.[1, 2, 3]\n"
    "\n"
    "fn limit(n: int) -> int {\n"
    "    return limits[n]\n"
    "}\n"
    "\n"
    "fn wide(a: int, b: int, c: int, d: int, e: int, f: int, g: int, h: f32) -> int {\n"
    "    room: [2000]int\n"
    "    room[a] = limit(a + b + c + d + e + f + g + int(h))\n"
    "    return room[a]\n"
    "}\n"
    "\n"
    "fn ordered(xs: []int) {\n"
    "    sort(xs, fn(a: int, b: int) -> bool { return limit(a) < limit(b) })\n"
    "}\n"
    "\n"
    "export fn by_limit(a: *int, b: *int) -> i32 {\n"
    "    return i32(limit(a.*) - limit(b.*))\n"
    "}\n"
    "\n"
    "fn c_ordered(xs: []int) {\n"
    "    qsort(xs.ptr, u64(xs.len), 8, by_limit)\n"
    "}\n"
    "\n"
    "fn down(n: int) -> int {\n"
    "    return if n == 0 then limit(7) else down(n - 1) + 1\n"
    "}\n"
    "\n"
    "fn measure(text: [*]u8) -> int {\n"
    "    return int(strlen(text)) + 1\n"
    "}\n"
    "\n"
    "fn stop(n: int) -> int {\n"
    "    abort()\n"
    "    return n\n"
    "}\n"
    "\n"
    "fn read(p: *int) -> int {\n"
    "    return p.*\n"
    "}\n"
    "\n"
    "fn total(n: int) -> int {\n"
    "    sum := 0\n"
    "    for i in 0..n {\n"
    "        sum += read(bitcast(*int, u64(0x12000) * u64(i + 1)))\n"
    "    }\n"
    "    return sum\n"
    "}\n"
    "\n"
    "fn same(a: string, b: string) -> bool {\n"
    "    return a == b\n"
    "}\n"
    "\n"
    "fn digits(n: int) -> int {\n"
    "    text: [16]u8\n"
    "    _ = put(text[0..].ptr, 16, \"%d\", i32(n))\n"
    "    return if n == 0 then int(text[0]) else digits(n - 1) + int(text[0])\n"
    "}\n"
    "\n"
    "fn greet(name: [*]u8) -> i32 {\n"
    "    text: [16]u8\n"
    "    return put(text[0..].ptr, 16, \"hello %s\", name)\n"
    "}\n"
    "\n"
    "fn sort_by(xs: []int, order: extern fn(a: *int, b: *int) -> i32) {\n"
    "    qsort(xs.ptr, u64(xs.len), 8, order)\n"
    "}\n"
    "\n"
    "xs := int.[5, 7, 1, 3]\n"
    "n := os.args.len\n"
    "if n == 1 { _ = wide(1, 2, 3, 4, 5, 6, 7, 8.0) }\n"
    "if n == 2 { ordered(xs[0..]) }\n"
    "if n == 3 { c_ordered(xs[0..]) }\n"
    "if n == 4 { _ = down(30) }\n"
    "if n == 5 { _ = measure(bitcast([*]u8, u64(0x12340))) }\n"
    "if n == 6 { _ = stop(n) }\n"
    "if n == 7 { _ = total(n) }\n"
    "if n == 8 { _ = same(\"slime\", bitcast([*]u8, u64(0x12340))[0:5]) }\n"
    "if n == 9 { _ = measure(bitcast([*]u8, u64(n - 1))) }\n"
    "if n == 10 { _ = digits(60); _ = greet(bitcast([*]u8, u64(0x12340))) }\n"
    "if n == 11 { _ = digits(60); sort_by(xs[0..], bitcast(extern fn(a: *int, b: *int) -> i32, u64(0x12340))) }\n"
    "if n == 12 { halt() }\n"
    "\n"
    "extern fn chibi_test_stops()\n"
    "\n"
    "fn halt() {\n"
    "    chibi_test_stops()\n"
    "}\n";

void chibi_test_stops(void);

void
chibi_test_stops(void)
{
    __builtin_trap();
}

#ifdef __x86_64__
#define TRAP_SIGNAL SIGILL
#else
#define TRAP_SIGNAL SIGTRAP
#endif

typedef struct TracedRun {
    int signal;
    const char *want;
} TracedRun;

static const TracedRun TRACED_RUNS[] = {
    { SIGABRT, "@:11: trap: index 36 is out of bounds for a length of 3\n"
               "    @:16 in wide\n"
               "    @:78\n" },
    { SIGABRT, "@:11: trap: index 7 is out of bounds for a length of 3\n"
               "    @:21 in ordered.fn1\n"
               "    @:21 in ordered\n"
               "    @:79\n" },
    { SIGABRT, "@:11: trap: index 5 is out of bounds for a length of 3\n"
               "    @:25 in by_limit\n" },
    { SIGABRT, "@:11: trap: index 7 is out of bounds for a length of 3\n"
               "    @:33 in down\n"
               "    @:33 in down\n"
               "    @:33 in down\n"
               "    @:33 in down\n"
               "    @:33 in down\n"
               "    @:33 in down\n"
               "    @:33 in down\n"
               "    @:33 in down\n"
               "    (16 more)\n"
               "    @:33 in down\n"
               "    @:33 in down\n"
               "    @:33 in down\n"
               "    @:33 in down\n"
               "    @:33 in down\n"
               "    @:33 in down\n"
               "    @:33 in down\n"
               "    @:81\n" },
    { SIGSEGV, "@:37: trap: no access to 0x12340; " WILD_POINTER
               "    @:82\n" },
    { SIGABRT, "@:41: trap: C's `abort` was called here\n"
               "    @:83\n" },
    { SIGSEGV, "@:46: trap: no access to 0x12000; " WILD_POINTER
               "    @:52 in total\n"
               "    @:84\n" },
    { SIGSEGV, "@:58: trap: no access to 0x12340; " WILD_POINTER
               "    @:85\n" },
    { SIGSEGV, "@:37: trap: unexpected nil\n"
               "    @:86\n" },
    { SIGSEGV, "@:69: trap: no access to 0x12340; " WILD_POINTER
               "    @:87\n" },
    { SIGSEGV, "@:73: trap: no access to 0x12340; " WILD_POINTER
               "    @:88\n" },
    { TRAP_SIGNAL, "@:94: trap: C code stopped the program here\n"
                   "    @:89\n" },
};

static void
put_paths(char *out, const char *text, const char *path)
{
    size_t length = strlen(path);
    for (; *text; text++) {
        if (*text == '@') {
            memcpy(out, path, length);
            out += length;
        } else {
            *out++ = *text;
        }
    }
    *out = 0;
}

TEST_CASE(names_callers)
{
    enum { NRUNS = sizeof TRACED_RUNS / sizeof TRACED_RUNS[0] };
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));

    char source[64], want[2048];
    snprintf(source, sizeof source, "%s/callers.chibi", dir);
    bool ok = write_file(dir, "callers.chibi", CALLED_TRAPS);
    char *args[3 + NRUNS] = { "chibi", "run", source };
    for (u32 k = 0; k < NRUNS; k++) {
        put_paths(want, TRACED_RUNS[k].want, source);
        ok = finishes_as(args, true, want, 0, TRACED_RUNS[k].signal) && ok;
        args[3 + k] = "x";
    }

    static const char *const files[] = { "callers.chibi" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

int32_t chibi_test_exits(int32_t status);
int32_t chibi_test_calls_then_aborts(int32_t (*f)(int32_t));
int32_t chibi_test_fills_stack(int32_t n);
int32_t chibi_test_aborts_under_lock(void);

int32_t
chibi_test_exits(int32_t status)
{
    exit(status);
}

__attribute__((no_sanitize("function"))) int32_t
chibi_test_calls_then_aborts(int32_t (*f)(int32_t))
{
    f(0);
    abort();
}

int32_t
chibi_test_fills_stack(int32_t n)
{
    volatile char bytes[256];
    bytes[n & 255] = 1;
    return n < 0 ? 0 : chibi_test_fills_stack(n + 1) + bytes[n & 255];
}

static _Atomic bool stderr_kept;

static void *
keep_stderr(void *arg)
{
    flockfile(stderr);
    stderr_kept = true;
    while (stderr_kept) {
        pause();
    }
    return arg;
}

int32_t
chibi_test_aborts_under_lock(void)
{
    sigset_t others;
    sigfillset(&others);
    sigdelset(&others, SIGABRT);
    pthread_sigmask(SIG_BLOCK, &others, NULL);

    pthread_t thread;
    pthread_create(&thread, NULL, keep_stderr, NULL);
    while (!stderr_kept) {
        usleep(100);
    }
    abort();
}

static const char FILLS_STACK[] =
    "extern fn chibi_test_fills_stack(n: i32) -> i32\n"
    "const FULL := chibi_test_fills_stack(0)\n";

static const char RAISES[] =
    "extern fn raise(sig: i32) -> i32\n"
    "extern fn puts(text: cstring) -> i32\n"
    "const FIRST := raise(2)\n"
    "_ = puts(if FIRST == 0 then \"ran\" else \"wrong\")\n";

TEST_CASE(names_c_calls_that_end_the_compiler)
{
    static const struct {
        const char *text, *want;
        int code, signal;
    } PROGRAMS[] = {
        { "extern fn puts(text: cstring) -> i32\n"
          "extern fn remque(link: ?*u8)\n"
          "fn unlinked(n: int) -> int {\n"
          "    _ = puts(\"unlinking\")\n"
          "    remque(nil)\n"
          "    return n\n"
          "}\n"
          "const COUNT := unlinked(3)\n"
          "_ = puts(\"ran\")\n",
          "unlinking\n%1$s:5:5: `remque` crashed while computing `COUNT` at %1$s:8:7\n", 1, 0 },
        { "extern fn puts(text: cstring) -> i32\n"
          "extern fn exit(status: i32)\n"
          "fn small(n: i32) -> i32 {\n"
          "    if n > 3 {\n"
          "        _ = puts(\"too large\")\n"
          "        exit(0)\n"
          "    }\n"
          "    return n\n"
          "}\n"
          "struct Unknown { $for k in 1.5 { size: int } }\n"
          "const SIZES := i32.[small(3), small(4)]\n",
          "too large\n"
          "%1$s:6:9: `exit` would end the compiler, so compile-time code can't call it, needed for `SIZES` at %1$s:11:7\n"
          "%1$s:10:28: `$for` goes over a range, an array or a `string`, not `untyped float`\n", 1, 0 },
        { "extern fn dlopen(path: ?*u8, mode: i32) -> *u8\n"
          "extern fn dlsym(library: *u8, name: cstring) -> ?extern fn(i32) -> i32\n"
          "fn raised(n: i32) -> i32 {\n"
          "    f := dlsym(dlopen(nil, 1), \"raise\")!!\n"
          "    return f(n)\n"
          "}\n"
          "const NONE := raised(0)\n"
          "const EIGHT := raised(8)\n",
          "%1$s:5:5: the C function behind this pointer crashed while computing `EIGHT` at %1$s:8:7\n", 1, 0 },
        { "extern fn dlopen(path: ?*u8, mode: i32) -> *u8\n"
          "extern fn dlsym(library: *u8, name: cstring) -> ?extern fn(i32)\n"
          "fn left(n: i32) -> i32 {\n"
          "    dlsym(dlopen(nil, 1), \"exit\")!!(n)\n"
          "    return n\n"
          "}\n"
          "const ZERO := left(0)\n",
          "%1$s:4:5: the C function behind this pointer ended the compiler while computing `ZERO` at %1$s:7:7\n", 1, 0 },
        { "extern fn chibi_test_exits(status: i32) -> i32\n"
          "const LEFT := chibi_test_exits(0)\n",
          "%1$s:2:7: `chibi_test_exits` ended the compiler while computing `LEFT` at %1$s:2:7\n", 1, 0 },
        { "extern fn raise(sig: i32) -> i32\n"
          "extern fn qsort(from: *u8, count: u64, size: u64, order: extern fn(*u8, *u8) -> i32)\n"
          "fn order(a: *u8, b: *u8) -> i32 {\n"
          "    if a.* == 4 or b.* == 4 {\n"
          "        _ = raise(6)\n"
          "    }\n"
          "    return i32(a.*) - i32(b.*)\n"
          "}\n"
          "fn least(xs: [3]u8) -> u8 {\n"
          "    ys := xs\n"
          "    qsort(&ys[0], 3, 1, order)\n"
          "    return ys[0]\n"
          "}\n"
          "const ONE := least(.[ 2, 1, 3 ])\n"
          "const TWO := least(.[ 2, 3, 4 ])\n",
          "%1$s:5:11: `raise` crashed while computing `TWO` at %1$s:15:7\n", 1, 0 },
        { "extern fn abort()\n"
          "extern fn execv(path: cstring, args: ?*u8) -> i32\n"
          "fn small(n: i32) -> i32 {\n"
          "    if n == 4 { abort() }\n"
          "    if n == 5 { _ = execv(\"/bin/true\", nil) }\n"
          "    return n\n"
          "}\n"
          "const FOUR := small(3) + small(4)\n"
          "const FIVE := small(5)\n"
          "const SIX: i32 = small(6) + 1.5\n",
          "%1$s:4:17: `abort` would end the compiler, so compile-time code can't call it, needed for `FOUR` at %1$s:8:7\n"
          "%1$s:5:19: `execv` would end the compiler, so compile-time code can't call it, needed for `FIVE` at %1$s:9:7\n"
          "%1$s:10:27: 1.5 does not fit in `i32`; convert the other side first, as in `f32(x)`\n", 1, 0 },
        { "extern fn fork() -> i32\n"
          "extern fn abort()\n"
          "extern fn exit(status: i32)\n"
          "extern fn _exit(status: i32)\n"
          "extern fn chibi_test_calls_then_aborts(f: extern fn(i32) -> i32) -> i32\n"
          "extern fn waitpid(child: i32, status: *i32, options: i32) -> i32\n"
          "extern fn puts(text: cstring) -> i32\n"
          "fn same(n: i32) -> i32 => n\n"
          "fn ended(how: i32) -> i32 {\n"
          "    child := fork()\n"
          "    if child == 0 {\n"
          "        if how == 0 { _exit(7) }\n"
          "        if how == 1 { exit(8) }\n"
          "        if how == 2 { abort() }\n"
          "        _ = chibi_test_calls_then_aborts(same)\n"
          "    }\n"
          "    status: i32 = 0\n"
          "    _ = waitpid(child, &status, 0)\n"
          "    return status & 0xFF7F\n"
          "}\n"
          "const ENDED := i32.[ ended(0), ended(1), ended(2), ended(3) ]\n"
          "_ = puts(if ENDED == i32.[ 7 << 8, 8 << 8, 6, 6 ] then \"ended\" else \"wrong\")\n",
          "ended\n", 0, 0 },
        { "extern fn chibi_test_aborts_under_lock() -> i32\n"
          "const LOCKED := chibi_test_aborts_under_lock()\n",
          "", 0, SIGALRM },
        { "extern fn raise(sig: i32) -> i32\n"
          "const FIRST := raise(2)\n",
          "%1$s:2:7: `raise` hadn't returned yet while computing `FIRST` at %1$s:2:7\n", 0, SIGINT },
        { "extern fn dlopen(path: ?*u8, mode: i32) -> *u8\n"
          "extern fn dlsym(library: *u8, name: cstring) -> ?extern fn(i32) -> i32\n"
          "const LAST := dlsym(dlopen(nil, 1), \"raise\")!!(15)\n",
          "%1$s:3:7: the C function behind this pointer hadn't returned yet while computing `LAST` at %1$s:3:7\n", 0, SIGTERM },
        { "extern fn chibi_test_calls_then_aborts(f: extern fn(i32) -> i32) -> i32\n"
          "level: i32 = 3\n"
          "fn above(n: i32) -> i32 => n + level\n"
          "fn highest() -> i32 {\n"
          "    return $(chibi_test_calls_then_aborts(above))\n"
          "}\n",
          "%1$s:3:25: `level` gets its value when the program runs, so compile-time code can't use it, needed for `$` at %1$s:5:12\n", 1, 0 },
        { "extern \"strlen\" fn length(at: u64) -> u64\n"
          "const LENGTH := length(4096)\n",
          "%1$s:2:7: `length` crashed while computing `LENGTH` at %1$s:2:7\n", 1, 0 },
        { "extern \"memset\" fn fill(at: u64, byte: i32, n: u64) -> ?*u8\n"
          "fn filled(at: u64) -> bool {\n"
          "    return fill(at, 65, 8) != nil\n"
          "}\n"
          "const FILLED := filled(4096)\n",
          "%1$s:3:5: `fill` crashed while computing `FILLED` at %1$s:5:7\n", 1, 0 },
        { "extern fn getenv(name: cstring) -> ?cstring\n"
          "extern fn puts(text: cstring) -> i32\n"
          "extern fn setenv(name: cstring, value: cstring, replace: i32) -> i32\n"
          "extern fn strdup(text: cstring) -> ?[*]u8\n"
          "extern fn strlen(text: [*]u8) -> u64\n"
          "extern fn free(p: ?[*]u8)\n"
          "extern fn malloc(n: u64) -> ?[*]u8\n"
          "extern fn realloc(p: ?[*]u8, n: u64) -> ?[*]u8\n"
          "extern fn memcpy(to: [*]u8, from: [*]u8, n: u64) -> [*]u8\n"
          "extern fn memset(to: [*]u8, byte: i32, n: u64) -> [*]u8\n"
          "extern fn memcmp(a: [*]u8, b: [*]u8, n: u64) -> i32\n"
          "fn copied() -> bool {\n"
          "    _ = setenv(\"CHIBI_WORD\", \"spider\", 1)\n"
          "    word := bitcast([*]u8, getenv(\"CHIBI_WORD\")!!)\n"
          "    n := strlen(word)\n"
          "    kept := malloc(n)!!\n"
          "    _ = memcpy(kept, word, n)\n"
          "    other := strdup(\"spider\")!!\n"
          "    same := memcmp(other, kept, n) == 0\n"
          "    _ = memset(other, 65, 1)\n"
          "    differs := memcmp(kept, other, n) != 0\n"
          "    other = realloc(other, n * 100)!!\n"
          "    free(other)\n"
          "    return same and differs and n == 6 and kept[0..6] == \"spider\"\n"
          "}\n"
          "const COPIED := copied()\n"
          "_ = puts(if COPIED then \"copied\" else \"wrong\")\n",
          "copied\n", 0, 0 },
        { "extern fn abs(x: i32) -> i32\n"
          "extern fn abort()\n"
          "extern fn puts(text: cstring) -> i32\n"
          "const THREE := abs(-3)\n"
          "if THREE == 3 {\n"
          "    abort()\n"
          "}\n"
          "_ = puts(\"ran\")\n",
          "%s:6: trap: C's `abort` was called here\n", 0, SIGABRT },
        { "extern fn abs(x: i32) -> i32\n"
          "extern fn exit(status: i32)\n"
          "extern fn puts(text: cstring) -> i32\n"
          "extern fn signal(sig: i32, handler: ?extern fn(i32)) -> ?extern fn(i32)\n"
          "const THREE := abs(-3)\n"
          "_ = puts(if signal(15, nil) == nil then \"leaving\" else \"handled\")\n"
          "exit(THREE)\n",
          "leaving\n", 3, 0 },
    };
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));

    char source[64], want[512];
    snprintf(source, sizeof source, "%s/called.chibi", dir);
    void (*outer)(int) = signal(SIGINT, SIG_DFL);
    bool ok = true;
    for (size_t k = 0; k < sizeof PROGRAMS / sizeof PROGRAMS[0]; k++) {
        snprintf(want, sizeof want, PROGRAMS[k].want, source);
        ok = write_file(dir, "called.chibi", PROGRAMS[k].text) && finishes_as((char *[]){ "chibi", "run", source, NULL }, true, want, PROGRAMS[k].code, PROGRAMS[k].signal) && ok;
    }

    if (!runs_under_rosetta()) {
        snprintf(want, sizeof want, "%1$s:2:7: `chibi_test_fills_stack` filled the stack while computing `FULL` at %1$s:2:7\n", source);
        ok = write_file(dir, "called.chibi", FILLS_STACK) && finishes_as((char *[]){ "chibi", "run", source, NULL }, true, want, 1, 0) && ok;
    }

    signal(SIGINT, SIG_IGN);
    ok = write_file(dir, "called.chibi", RAISES) && finishes_as((char *[]){ "chibi", "run", source, NULL }, true, "ran\n", 0, 0) && ok;
    signal(SIGINT, outer);

    static const char *const files[] = { "called.chibi" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

TEST_CASE(calls_math_functions)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));
    setenv("CC", CHIBI_TEST_CC, 1);

    char source[64], program[64];
    snprintf(source, sizeof source, "%s/waves.chibi", dir);
    snprintf(program, sizeof program, "%s/waves", dir);
    bool ok = write_file(dir, "waves.chibi", MATH_MAIN) && write_file(dir, "header.chibi", MATH_H_MAIN) && write_file(dir, "wrong.chibi", MATH_H_WRONG);

    ok = ok && finishes_as((char *[]){ "chibi", "run", source, NULL }, true, MATH_OUT, 0, 0);
    ok = ok && drives_to((char *[]){ "chibi", "build", source, "-o", program, "--", "-O0", NULL }, 0, "", "");
    ok = ok && runs_to((char *[]){ program, NULL }, MATH_OUT, 0, 0);
    ok = ok && drives_to((char *[]){ "chibi", "build", "--release-fast", source, "-o", program, NULL }, 0, "", "");
    ok = ok && runs_to((char *[]){ program, NULL }, MATH_OUT, 0, 0);

    static const char *const targets[] = { "x86_64-linux", "arm64-linux", "arm64-macos", "x86_64-windows" };
    for (u32 k = 0; ok && k < sizeof targets / sizeof targets[0]; k++) {
        Drive d = drive((char *[]){ "chibi", "c", "--target", (char *)targets[k], source, NULL });
        ok = d.status == 0 && d.err_len == 0 && strstr(d.out, "(int32_t)30189");
        release(&d);
    }

    char header[64], wrong[64], want[256];
    snprintf(header, sizeof header, "%s/header.chibi", dir);
    snprintf(wrong, sizeof wrong, "%s/wrong.chibi", dir);
    ok = ok && finishes_as((char *[]){ "chibi", "run", header, NULL }, true, MATH_H_OUT, 0, 0);
    snprintf(want, sizeof want, "%s:4:16: `[2]f32` and `f64` don't mix without a conversion\n%s:5:19: `f64` is not an array, so an array literal can't build it\n", wrong, wrong);
    ok = ok && drives_to((char *[]){ "chibi", "c", wrong, NULL }, 1, "", want);

    static const char *const files[] = { "waves.chibi", "waves", "header.chibi", "wrong.chibi" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

TEST_CASE(passes_literals)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));
    setenv("CC", CHIBI_TEST_CC, 1);

    char source[64], program[64];
    snprintf(source, sizeof source, "%s/literals.chibi", dir);
    snprintf(program, sizeof program, "%s/literals", dir);
    bool ok = write_file(dir, "literals.chibi", LITERALS_MAIN);

    ok = ok && finishes_as((char *[]){ "chibi", "run", source, NULL }, true, LITERALS_OUT, 0, 0);
    ok = ok && drives_to((char *[]){ "chibi", "build", source, "-o", program, NULL }, 0, "", "");
    ok = ok && runs_to((char *[]){ program, NULL }, LITERALS_OUT, 0, 0);

    static const char *const files[] = { "literals.chibi", "literals" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

TEST_CASE(passes_functions)
{
    static const char *const PROGRAMS[][2] = {
        { FUNCTIONS_MAIN, FUNCTIONS_OUT },
        { FUNCTIONS_KEPT, FUNCTIONS_KEPT_OUT },
        { FUNCTION_LITERALS_MAIN, FUNCTION_LITERALS_OUT },
        { CAPTURED_LOCALS_MAIN, CAPTURED_LOCALS_OUT },
        { SHARED_LOCALS_MAIN, SHARED_LOCALS_OUT },
    };
    static char *const FLAGS[] = { "-O0", "-O2" };
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));
    setenv("CC", CHIBI_TEST_CC, 1);

    char source[64], program[64];
    snprintf(source, sizeof source, "%s/functions.chibi", dir);
    snprintf(program, sizeof program, "%s/functions", dir);
    bool ok = true;
    for (size_t k = 0; ok && k < sizeof PROGRAMS / sizeof PROGRAMS[0]; k++) {
        const char *want = PROGRAMS[k][1];
        ok = write_file(dir, "functions.chibi", PROGRAMS[k][0]);
        ok = ok && finishes_as((char *[]){ "chibi", "run", source, NULL }, true, want, 0, 0);
        for (size_t f = 0; ok && f < sizeof FLAGS / sizeof FLAGS[0]; f++) {
            ok = drives_to((char *[]){ "chibi", "build", source, "-o", program, "--", FLAGS[f], NULL }, 0, "", "");
            ok = ok && runs_to((char *[]){ program, NULL }, want, 0, 0);
        }
        ok = ok && drives_to((char *[]){ "chibi", "build", "--release-fast", source, "-o", program, NULL }, 0, "", "");
        ok = ok && runs_to((char *[]){ program, NULL }, want, 0, 0);
    }

    static const char *const files[] = { "functions.chibi", "functions" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

TEST_CASE(traps_on_caller_lines)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));
    setenv("CC", CHIBI_TEST_CC, 1);

    char source[64], program[64], want[128];
    snprintf(source, sizeof source, "%s/grow.chibi", dir);
    snprintf(program, sizeof program, "%s/grow", dir);
    snprintf(want, sizeof want, "%s:4: trap: the list is empty\n", source);
    bool ok = write_file(dir, "grow.chibi", RUN_GROWABLE);

    ok = ok && finishes_as((char *[]){ "chibi", "run", source, NULL }, true, "", 3, 0);
    ok = ok && finishes_as((char *[]){ "chibi", "run", source, "x", NULL }, true, want, 0, SIGABRT);
    ok = ok && drives_to((char *[]){ "chibi", "build", source, "-o", program, NULL }, 0, "", "");
    ok = ok && runs_to((char *[]){ program, NULL }, "", 3, 0);
    ok = ok && runs_to((char *[]){ program, "x", NULL }, want, 0, SIGABRT);

    static const char *const files[] = { "grow.chibi", "grow" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

TEST_CASE(keeps_values_over_cold_calls)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));
    setenv("CC", CHIBI_TEST_CC, 1);

    char source[64], program[64];
    snprintf(source, sizeof source, "%s/cold.chibi", dir);
    snprintf(program, sizeof program, "%s/cold", dir);
    bool ok = write_file(dir, "cold.chibi", BUILD_COLD);

    ok = ok && drives_to((char *[]){ "chibi", "build", source, "-o", program, NULL }, 0, "", "");
    ok = ok && runs_to((char *[]){ program, NULL }, "", 31, 0);

    static const char *const files[] = { "cold.chibi", "cold" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

TEST_CASE(traps_on_constant_writes)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));

    char source[64], copy[64], want[160], copied[160];
    snprintf(source, sizeof source, "%s/poke.chibi", dir);
    snprintf(copy, sizeof copy, "%s/copy.chibi", dir);
    snprintf(want, sizeof want, "before\n%s:6: trap: a write to constant data, which is read-only\n", source);
    snprintf(copied, sizeof copied, "%s:5: trap: a write to constant data, which is read-only\n", copy);
    bool ok = write_file(dir, "poke.chibi", RUN_CONSTANT_WRITE) && write_file(dir, "copy.chibi", RUN_CONSTANT_COPY);

    ok = ok && finishes_as((char *[]){ "chibi", "run", source, NULL }, true, want, 0, SIGABRT);
    ok = ok && aborts_with((char *[]){ "chibi", "run", copy, NULL }, copied);

    static const char *const files[] = { "poke.chibi", "copy.chibi" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

TEST_CASE(builds_release_fast)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));
    setenv("CC", CHIBI_TEST_CC, 1);
    char a[64], b[64], program[64], checked[64], failed[192];
    snprintf(a, sizeof a, "%s/main.chibi", dir);
    snprintf(b, sizeof b, "%s/rf.chibi", dir);
    snprintf(failed, sizeof failed, "3074457347765742287\n4\n3\n10\n1\n10\n%s:51: trap: assertion failed\n", b);
    snprintf(program, sizeof program, "%s/rf", dir);
    snprintf(checked, sizeof checked, "%s/rd", dir);
    bool ok = write_file(dir, "main.chibi", RELEASE_FAST_MAIN) && write_file(dir, "rf.chibi", RELEASE_FAST_GRID);
    ok = ok && drives_to((char *[]){ "chibi", "build", "--release-fast", a, b, "-o", program, "--", "-fsanitize=undefined", "-fno-sanitize-recover=all", NULL }, 0, "", "");
    ok = ok && runs_to((char *[]){ program, "-1", "7", NULL }, "15372286730238842187\n33554174\n4294967301\n327958\n0\n2\n6\n18446744073709551523\n124000001466\n", 3, 0);
    ok = ok && drives_to((char *[]){ "chibi", "build", a, b, "-o", checked, "--", "-fsanitize=undefined", "-fno-sanitize-recover=all", NULL }, 0, "", "");
    ok = ok && runs_to((char *[]){ checked, "1", "1", NULL }, failed, 0, SIGABRT);
    static const char *const files[] = { "main.chibi", "rf.chibi", "rf", "rd" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

TEST_CASE(names_programs)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));

    char a[64], b[64], out[64], program[64], home[4096] = "";
    snprintf(a, sizeof a, "%s/a.chibi", dir);
    snprintf(b, sizeof b, "%s/b.chibi", dir);
    snprintf(out, sizeof out, "%s/out", dir);
    snprintf(program, sizeof program, "%s/out/a", dir);
    bool ok = write_file(dir, "a.chibi", FIB_MAIN) && write_file(dir, "b.chibi", FIB) &&
              mkdir(out, 0700) == 0 && getcwd(home, sizeof home) && chdir(out) == 0;

    ok = ok && drives_to((char *[]){ "chibi", "build", a, b, "--", "-O0", NULL }, 0, "", "");
    ok = chdir(home) == 0 && ok;
    ok = ok && runs_to((char *[]){ program, "hi", "10", NULL }, "hi\n55\n", 3, 0);

    static const char *const files[] = { "a.chibi", "b.chibi", "out/a", "out" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

TEST_CASE(builds_for_target)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));
    setenv("CC", CHIBI_TEST_CC, 1);

    char source[64], program[64];
    snprintf(source, sizeof source, "%s/t.chibi", dir);
    snprintf(program, sizeof program, "%s/t", dir);
    bool ok = write_file(dir, "t.chibi", TARGET_MAIN);

    ok = ok && drives_to((char *[]){ "chibi", "build", "-o", program, source, "--", "-O0", NULL }, 0, "", "");
    int code = 2 + 10 * (TARGET_OS_HOST - NAME_LINUX) + (TARGET_ARCH_HOST - NAME_ARM64);
    ok = ok && runs_to((char *[]){ program, NULL }, "", code, 0);

    char host[32];
    snprintf(host, sizeof host, "%s-%s", TARGET_WORDS[TARGET_ARCH_HOST - NAME_LINUX], TARGET_WORDS[TARGET_OS_HOST - NAME_LINUX]);
    remove(program);
    ok = ok && drives_to((char *[]){ "chibi", "build", "--target", host, "-o", program, source, NULL }, 0, "", "");
    ok = ok && runs_to((char *[]){ program, NULL }, "", code, 0);

    static const char *const files[] = { "t.chibi", "t" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

static bool
writes_for_target(const char *source, const char *target, const char *want)
{
    Drive d = drive((char *[]){ "chibi", "c", "--target", (char *)target, (char *)source, NULL });
    bool ok = d.status == 0 && d.err_len == 0 && strstr(d.out, want);
    if (!ok) {
        fprintf(stderr, "driver test: chibi c --target %s %s\n%s%s", target, source, d.err, d.out);
    }
    release(&d);
    return ok;
}

TEST_CASE(writes_c_for_target)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));

    char fold[64], source[64], host[32], want[256];
    snprintf(fold, sizeof fold, "%s/fold.chibi", dir);
    snprintf(source, sizeof source, "%s/t.chibi", dir);
    snprintf(host, sizeof host, "%s-%s", TARGET_WORDS[TARGET_ARCH_HOST - NAME_LINUX], TARGET_WORDS[TARGET_OS_HOST - NAME_LINUX]);
    bool ok = write_file(dir, "fold.chibi", TARGET_FOLD) && write_file(dir, "t.chibi", TARGET_MAIN);

    ok = ok && drives_to((char *[]){ "chibi", "c", "--target", "x86_64-linux", "-o", "/dev/null", fold, NULL }, 0, "", "");
    snprintf(want, sizeof want, "%s:1:48: 256 does not fit in `u8`\n", fold);
    ok = ok && drives_to((char *[]){ "chibi", "c", "--target", "arm64-linux", fold, NULL }, 1, "", want);
    ok = ok && drives_to((char *[]){ "chibi", "c", "--target", "arm64-macos", fold, NULL }, 1, "", want);
    snprintf(want, sizeof want, "%s:2:48: 256 does not fit in `u8`\n", fold);
    ok = ok && drives_to((char *[]){ "chibi", "c", "--target", "x86_64-windows", fold, NULL }, 1, "", want);

    static const char *const unknown[] = { "linux-arm64", "arm64", "arm64-", "-linux", "arm-linux", "x86_64-arm64", "arm64-linux-gnu", "x86-64-linux" };
    for (u32 k = 0; k < sizeof unknown / sizeof unknown[0]; k++) {
        snprintf(want, sizeof want, "chibi: unknown target %s; a target is an arch and an OS, such as arm64-linux\n", unknown[k]);
        ok = ok && drives_to((char *[]){ "chibi", "c", "--target", (char *)unknown[k], fold, NULL }, 1, "", want);
    }

    ok = ok && writes_for_target(source, "arm64-linux", "\n#ifndef __linux__\n#error \"chibi wrote this C for target_os linux\"\n#endif\n\n#ifndef __aarch64__\n#error \"chibi wrote this C for target_arch arm64\"\n#endif\n");
    ok = ok && writes_for_target(source, "x86_64-windows", "\n#ifndef _WIN32\n#error \"chibi wrote this C for target_os windows\"\n#endif\n\n#ifndef __x86_64__\n#error \"chibi wrote this C for target_arch x86_64\"\n#endif\n");
    ok = ok && writes_for_target(source, "arm64-macos", "\n#ifndef __APPLE__\n#error \"chibi wrote this C for target_os macos\"\n#endif\n");

    Drive plain = drive((char *[]){ "chibi", "c", source, NULL });
    Drive named = drive((char *[]){ "chibi", "c", "--target", host, source, NULL });
    ok = ok && plain.status == 0 && named.status == 0 && plain.out_len == named.out_len &&
         memcmp(plain.out, named.out, plain.out_len) == 0;
    release(&plain);
    release(&named);

    static const char *const files[] = { "fold.chibi", "t.chibi" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

TEST_CASE(links_c)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));

    char source[64], object[64], twice[64], program[64], command[256];
    snprintf(source, sizeof source, "%s/twice.c", dir);
    snprintf(object, sizeof object, "%s/twice.o", dir);
    snprintf(twice, sizeof twice, "%s/twice.chibi", dir);
    snprintf(program, sizeof program, "%s/twice", dir);
    snprintf(command, sizeof command, CHIBI_TEST_CC " -c -o '%s' '%s'", object, source);
    bool ok = write_file(dir, "twice.c", TWICE_C) && write_file(dir, "twice.chibi", TWICE) && system(command) == 0;

    ok = ok && drives_to((char *[]){ "chibi", "build", "-o", program, twice, "--", object, NULL }, 0, "", "");
    ok = ok && runs_to((char *[]){ program, "a", "b", NULL }, "", 6, 0);

    static const char *const files[] = { "twice.c", "twice.o", "twice.chibi", "twice" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

static const char HUD_SCORE[] =
    "package score\n"
    "\n"
    "pub export \"hud_*\" hits: i32 = 3\n"
    "pub export \"hud_*\" best: [2]i32 = .[ 40, 50 ]\n"
    "pub export \"hud_*\" shown: *i32 = &best[1]\n";

static const char HUD[] =
    "import \"score\"\n"
    "extern \"printf\" fn say(format: cstring, ..) -> i32\n"
    "\n"
    "score.hits += 1\n"
    "_ = say(\"%d %d %g\\n\", score.hits, score.shown.*, scale)\n"
    "\n"
    "export \"hud_scale\" scale: f64 = 1.5\n";

static const char HUD_C[] =
    "#include <stdint.h>\n"
    "\n"
    "extern int32_t hud_hits, hud_best[2], *hud_shown;\n"
    "extern double hud_scale;\n"
    "\n"
    "__attribute__((constructor)) static void\n"
    "set_up(void)\n"
    "{\n"
    "    hud_hits *= 10;\n"
    "    hud_shown -= 1;\n"
    "    hud_best[0] += 2;\n"
    "    hud_scale *= 2;\n"
    "}\n";

TEST_CASE(shares_variables_with_c)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));

    char folder[64], source[64], program[64], hud[64];
    snprintf(folder, sizeof folder, "%s/score", dir);
    snprintf(source, sizeof source, "%s/hud.c", dir);
    snprintf(program, sizeof program, "%s/hud", dir);
    snprintf(hud, sizeof hud, "%s/hud.chibi", dir);
    bool ok = mkdir(folder, 0700) == 0 && write_file(dir, "score/score.chibi", HUD_SCORE) && write_file(dir, "hud.chibi", HUD) && write_file(dir, "hud.c", HUD_C);

    ok = ok && finishes_as((char *[]){ "chibi", "run", hud, NULL }, true, "4 50 1.5\n", 0, 0);
    ok = ok && drives_to((char *[]){ "chibi", "build", "-o", program, hud, NULL }, 0, "", "") && runs_to((char *[]){ program, NULL }, "4 50 1.5\n", 0, 0);
    ok = ok && drives_to((char *[]){ "chibi", "build", "-o", program, hud, "--", source, NULL }, 0, "", "") && runs_to((char *[]){ program, NULL }, "31 42 3\n", 0, 0);

    static const char *const files[] = { "score/score.chibi", "score", "hud.chibi", "hud.c", "hud" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

#ifdef __x86_64__
#define BASELINE " -march=x86-64-v2"
#else
#define BASELINE ""
#endif

#ifdef __linux__
#define LIBM " -Wl,--as-needed -lm"
#else
#define LIBM ""
#endif

TEST_CASE(reports_compiler_failure)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));

    enum { CAP = 1 << 15 };
    char *text = malloc(CAP);
    int n = snprintf(text, CAP, "%s", ENTRY);
    for (int k = 0; k < 400; k++) {
        n += snprintf(text + n, CAP - (size_t)n, "fn g%d(x: int) -> int {\n    return x + %d\n}\n", k, k);
    }
    bool ok = write_file(dir, "big.chibi", text);
    free(text);

    char big[64], program[64], want[512];
    snprintf(big, sizeof big, "%s/big.chibi", dir);
    snprintf(program, sizeof program, "%s/big", dir);
    snprintf(want, sizeof want, "chibi: the C compiler failed: " CHIBI_TEST_CC " -std=c11 -O2 -w --param=vect-max-version-for-alias-checks=100" BASELINE " -o '%s' -x c - -x none '-fno-such-flag' 'it'\\''s'" LIBM "\n", program);

    int saved = dup(2);
    int null = open("/dev/null", O_WRONLY);
    dup2(null, 2);
    Drive d = drive((char *[]){ "chibi", "build", "-o", program, big, "--", "-fno-such-flag", "it's", NULL });
    dup2(saved, 2);
    close(saved);
    close(null);
    if (ok && (d.status != 1 || d.out_len != 0 || strcmp(d.err, want) != 0)) {
        fprintf(stderr, "driver test: a failing C compiler gave %d and\n%s  want 1 and\n%s", d.status, d.err, want);
        ok = false;
    }
    release(&d);

    static const char *const files[] = { "big.chibi", "big" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

TEST_CASE(reports_errors)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));

    char never[64];
    snprintf(never, sizeof never, "%s/never", dir);
    bool ok = true;
    const char *names[sizeof BAD_FILES / sizeof BAD_FILES[0]];
    for (u32 k = 0; k < sizeof BAD_FILES / sizeof BAD_FILES[0]; k++) {
        const BadFile *f = &BAD_FILES[k];
        names[k] = f->name;
        ok = ok && (!f->text || write_file(dir, f->name, f->text));

        char path[96], want[256];
        snprintf(path, sizeof path, "%s/%s", dir, f->name);
        snprintf(want, sizeof want, f->error, dir);
        ok = ok && drives_to((char *[]){ "chibi", "build", "-o", never, path, NULL }, 1, "", want);
        ok = ok && (f->build_only || drives_to((char *[]){ "chibi", "c", path, NULL }, 1, "", want));
    }

    char entry[96], code[96], want[256];
    snprintf(entry, sizeof entry, "%s/entry.chibi", dir);
    snprintf(code, sizeof code, "%s/code.chibi", dir);
    ok = ok && write_file(dir, "entry.chibi", ENTRY) && write_file(dir, "code.chibi", CODE);
    snprintf(want, sizeof want, "%s:1:11: the program starts with the code at the top level of `%s`, so it can't declare `main`\n", entry, code);
    ok = ok && drives_to((char *[]){ "chibi", "build", "-o", never, entry, code, NULL }, 1, "", want);
    ok = ok && drives_to((char *[]){ "chibi", "build", "-o", never, code, entry, NULL }, 1, "", want);

    for (u32 k = 0; ok && k < sizeof BAD_ARGS / sizeof BAD_ARGS[0]; k++) {
        char want[768];
        snprintf(want, sizeof want, "%s%s", BAD_ARGS[k].error, BAD_ARGS[k].usage ? USAGE : "");
        ok = drives_to((char **)BAD_ARGS[k].args, 1, "", want);
    }

    remove(entry);
    remove(code);
    remove(never);
    remove_files(dir, names, sizeof names / sizeof names[0]);
    REQUIRE(ok);
    return true;
}

TEST_CASE(finds_layouts_to_try)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));

    bool ok = true;
    const char *names[sizeof HINTS / sizeof HINTS[0]];
    for (u32 k = 0; k < sizeof HINTS / sizeof HINTS[0]; k++) {
        const Hints *h = &HINTS[k];
        names[k] = h->name;
        ok = ok && write_file(dir, h->name, h->program);

        char path[96], want[8192];
        snprintf(path, sizeof path, "%s/%s", dir, h->name);
        snprintf(want, sizeof want, h->want, dir);
        ok = ok && drives_to((char *[]){ "chibi", "hints", path, NULL }, h->status, h->status ? "" : want, h->status ? want : "");
    }

    remove_files(dir, names, sizeof names / sizeof names[0]);
    REQUIRE(ok);
    return true;
}

TEST_CASE(counts_what_runs)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));

    bool ok = true;
    const char *names[sizeof COUNTED / sizeof COUNTED[0] + 2];
    for (u32 k = 0; k < sizeof COUNTED / sizeof COUNTED[0]; k++) {
        const Hints *h = &COUNTED[k];
        names[k] = h->name;
        ok = ok && write_file(dir, h->name, h->program);

        char path[96], want[8192];
        snprintf(path, sizeof path, "%s/%s", dir, h->name);
        snprintf(want, sizeof want, h->want, dir);
        ok = ok && finishes_as((char *[]){ "chibi", "hints", "--run", path, "one", "two", NULL }, true, want, h->status, 0);
    }

    char leaves[96], traps[96], want[1024], trap[256];
    snprintf(leaves, sizeof leaves, "%s/leaves.chibi", dir);
    snprintf(traps, sizeof traps, "%s/traps.chibi", dir);
    snprintf(want, sizeof want, HINTS_AT_EXIT, dir);
    snprintf(trap, sizeof trap, "%s:7: trap: index 1000 is out of bounds for a length of 1000\n", traps);
    names[sizeof COUNTED / sizeof COUNTED[0]] = "leaves.chibi";
    names[sizeof COUNTED / sizeof COUNTED[0] + 1] = "traps.chibi";
    ok = ok && write_file(dir, "leaves.chibi", LEAVES) && write_file(dir, "traps.chibi", TRAPS);
    ends_process = true;
    ok = ok && finishes_as((char *[]){ "chibi", "hints", "--run", leaves, NULL }, true, want, 3, 0) &&
         aborts_with((char *[]){ "chibi", "hints", "--run", traps, NULL }, trap);
    ends_process = false;

    remove_files(dir, names, sizeof names / sizeof names[0]);
    REQUIRE(ok);
    return true;
}

TEST_CASE(writes_c)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));

    char a[64], b[64], c[64], pair[64];
    snprintf(a, sizeof a, "%s/a.chibi", dir);
    snprintf(b, sizeof b, "%s/b.chibi", dir);
    snprintf(c, sizeof c, "%s/p.c", dir);
    snprintf(pair, sizeof pair, "%s/pair.chibi", dir);
    bool ok = write_file(dir, "a.chibi", FIB_MAIN) && write_file(dir, "b.chibi", FIB) &&
              write_file(dir, "pair.chibi", PAIR);

    Drive d = drive((char *[]){ "chibi", "c", a, b, NULL });
    const char *runtime = strstr(d.out, "\nchibi_trap(int kind, const char *file, int line, ...)\n");
    const char *lines = strstr(d.out, "\n#line ");
    char adapter[160];
    snprintf(
        adapter,
        sizeof adapter,
        "\n#line 21 \"%s\"\nint32_t chibi_p_adapter_main(int32_t s0, uint8_t * s1) { return ",
        a
    );
    ok = ok && d.status == 0 && d.err_len == 0 &&
         strncmp(d.out, "#include <stdint.h>\n", 20) == 0 &&
         strstr(d.out, "\nCHIBI_FN int64_t p_fib(void *ctx, int64_t n)\n") &&
         runtime && lines && runtime < lines && strstr(d.out, adapter);
    ok = ok && drives_to((char *[]){ "chibi", "c", "-o", c, a, b, NULL }, 0, "", "");

    FILE *f = fopen(c, "r");
    char *text = calloc(d.out_len + 2, 1);
    size_t n = f ? fread(text, 1, d.out_len + 1, f) : 0;
    ok = ok && n == d.out_len && memcmp(text, d.out, n) == 0;
    if (f) {
        fclose(f);
    }
    free(text);
    release(&d);

    FILE *t = fopen("test/hello.txt", "r");
    char want[8192];
    size_t m = t ? fread(want, 1, sizeof want - 1, t) : 0;
    want[m] = '\0';
    if (t) {
        fclose(t);
    }
    ok = ok && m > 0 && drives_to((char *[]){ "chibi", "tokens", "test/hello.chibi", NULL }, 0, want, "");
    ok = ok && drives_to((char *[]){ "chibi", "c", "--layouts", pair, NULL }, 0, PAIR_LAYOUTS, "");

    static const char *const files[] = { "a.chibi", "b.chibi", "p.c", "pair.chibi" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

TEST_CASE(imports_c_headers)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));
    setenv("CC", CHIBI_TEST_CC, 1);

    char shapes[64], names_path[64], shapes_named[64], renamed[64], program[64], area[64], area_main[64], no_import[64], two_imports[64], want[256], system_path[64], layouts[64], records[64], records_c[64], command[256];
    snprintf(shapes, sizeof shapes, "%s/shapes.chibi", dir);
    snprintf(names_path, sizeof names_path, "%s/names.chibi", dir);
    snprintf(shapes_named, sizeof shapes_named, "%s/shapes_named.chibi", dir);
    snprintf(renamed, sizeof renamed, "%s/renamed.chibi", dir);
    snprintf(program, sizeof program, "%s/shapes", dir);
    snprintf(area, sizeof area, "%s/area.chibi", dir);
    snprintf(area_main, sizeof area_main, "%s/area_main.chibi", dir);
    snprintf(no_import, sizeof no_import, "%s/no_import.chibi", dir);
    snprintf(two_imports, sizeof two_imports, "%s/two_imports.chibi", dir);
    snprintf(want, sizeof want, "%s:1:6: unknown name `sh`\n", no_import);
    snprintf(system_path, sizeof system_path, "%s/system.chibi", dir);
    snprintf(layouts, sizeof layouts, "%s/layouts.c", dir);
    snprintf(records, sizeof records, "%s/records.chibi", dir);
    snprintf(records_c, sizeof records_c, "%s/records.c", dir);
    snprintf(command, sizeof command, CHIBI_TEST_CC IMPORT_TARGET " -std=gnu11 -w -fsyntax-only -ferror-limit=0 '%s'", layouts);
    bool ok = write_file(dir, "shapes.h", SHAPES_H) && write_file(dir, "shapes.chibi", SHAPES) && write_file(dir, "area.chibi", AREA) &&
              write_file(dir, "area_main.chibi", AREA_MAIN) && write_file(dir, "no_import.chibi", NO_IMPORT) && write_file(dir, "system.h", SYSTEM_H) &&
              write_file(dir, "system.chibi", SYSTEM) && write_file(dir, "broken.h", "#error broken on purpose\n") && write_file(dir, "vectors.h", VECTORS_H) && write_file(dir, "open.h", OPEN_H) &&
              write_file(dir, "mistakes.h", MISTAKES_H) &&
              write_file(dir, "count.h", "#include <stdio.h>\n#define SH_COUNT 7\n") && write_file(dir, "two_imports.chibi", TWO_IMPORTS) &&
              write_file(dir, "names.chibi", NAMES) && write_file(dir, "renamed.chibi", RENAMED) && write_file(dir, "one.h", "int one(void);\n") &&
              write_file(dir, "records.h", RECORDS_H) && write_file(dir, "records.c", RECORDS_C) && write_file(dir, "records.chibi", RECORDS);

    size_t line = strlen(SHAPES_IMPORT);
    char *text = malloc(sizeof SHAPES_NAMED + sizeof SHAPES);
    memcpy(text, SHAPES_NAMED, sizeof SHAPES_NAMED);
    strcat(text, SHAPES + line);
    ok = ok && write_file(dir, "shapes_named.chibi", text);
    free(text);

    ok = ok && finishes_as((char *[]){ "chibi", "run", shapes, NULL }, true, SHAPES_OUT, 0, 0);
    ok = ok && drives_to((char *[]){ "chibi", "build", "-o", program, shapes, NULL }, 0, "", "");
    ok = ok && runs_to((char *[]){ program, NULL }, SHAPES_OUT, 0, 0);
    ok = ok && finishes_as((char *[]){ "chibi", "run", names_path, NULL }, true, "42 9 66051 16 42 9\n", 0, 0);
    ok = ok && finishes_as((char *[]){ "chibi", "run", shapes_named, NULL }, true, SHAPES_OUT, 0, 0);
    ok = ok && finishes_as((char *[]){ "chibi", "run", renamed, NULL }, true, "renamed\nInit 42 4 258 5 6 2\n", 0, 0);
    ok = ok && drives_to((char *[]){ "chibi", "build", "-o", program, area_main, area, NULL }, 0, "", "");
    ok = ok && runs_to((char *[]){ program, NULL }, "8 7\n", 0, 0);
    ok = ok && drives_to((char *[]){ "chibi", "c", "-o", "/dev/null", no_import, area, NULL }, 1, "", want);
    ok = ok && finishes_as((char *[]){ "chibi", "run", two_imports, NULL }, true, "42 7\n", 0, 0);
    ok = ok && drives_to((char *[]){ "chibi", "build", "-o", program, records, "--", records_c, NULL }, 0, "", "");
    ok = ok && runs_to((char *[]){ program, NULL }, RECORDS_OUT, 0, 0);
    ok = ok && drives_to((char *[]){ "chibi", "c", "--layouts", "-o", layouts, system_path, NULL }, 0, "", "");
    ok = ok && system(command) == 0;

    const char *names[sizeof BAD_IMPORTS / sizeof BAD_IMPORTS[0]];
    for (u32 k = 0; k < sizeof BAD_IMPORTS / sizeof BAD_IMPORTS[0]; k++) {
        const BadImport *f = &BAD_IMPORTS[k];
        names[k] = f->name;
        ok = ok && write_file(dir, f->name, f->text);

        char path[96], want[4096];
        snprintf(path, sizeof path, "%s/%s", dir, f->name);
        snprintf(want, sizeof want, f->error, dir);
        ok = ok && drives_to((char *[]){ "chibi", "c", path, NULL }, 1, "", want);
    }

    static const char *const files[] = { "shapes.h", "shapes.chibi", "shapes", "area.chibi", "area_main.chibi", "no_import.chibi", "system.h", "system.chibi", "layouts.c", "broken.h", "vectors.h", "open.h", "mistakes.h", "count.h", "two_imports.chibi", "names.chibi", "shapes_named.chibi", "renamed.chibi", "one.h", "records.h", "records.c", "records.chibi" };
    for (u32 k = 0; k < sizeof files / sizeof files[0]; k++) {
        char path[96];
        snprintf(path, sizeof path, "%s/%s", dir, files[k]);
        remove(path);
    }
    remove_files(dir, names, sizeof names / sizeof names[0]);
    REQUIRE(ok);
    return true;
}

static const char INSPECTED_H[] =
    "typedef struct Window Window;\n"
    "typedef enum { COLOR_RED, COLOR_BLUE = 4 } Color;\n"
    "typedef struct {\n"
    "    int hp;\n"
    "    float speed[2];\n"
    "    const char *name;\n"
    "    Window *window;\n"
    "    Color color;\n"
    "    int (*act)(Window *window, int how);\n"
    "} Foe;\n"
    "typedef union {\n"
    "    int whole;\n"
    "    float part;\n"
    "} Raw;\n";

static const char INSPECTOR[] =
    "import \"std/meta\"\n"
    "import \"std/os\"\n"
    "const h := import \"inspect.h\"\n"
    "extern fn printf(format: [*]u8, ..) -> i32\n"
    "\n"
    "struct Slot {\n"
    "    foe: h.Foe,\n"
    "    raw: h.Raw,\n"
    "    next: ?*Slot,\n"
    "    kind: type,\n"
    "    other: ?type,\n"
    "}\n"
    "\n"
    "const SAVED := type.[Slot, h.Foe, h.Raw, *h.Window, int]\n"
    "\n"
    "fn text(s: string) {\n"
    "    _ = printf(\"%.*s\", i32(s.len), s.ptr)\n"
    "}\n"
    "\n"
    "fn show(t: type) {\n"
    "    text(meta.type_name(t))\n"
    "    _ = printf(\" %lld %lld\", sizeof(t), alignof(t))\n"
    "    for f in meta.fields(t) {\n"
    "        _ = printf(\" %s:\", f.name.ptr)\n"
    "        text(meta.type_name(f.type))\n"
    "        _ = printf(\"@%lld\", f.offset)\n"
    "    }\n"
    "    _ = printf(\"\\n\")\n"
    "}\n"
    "\n"
    "fn wrong(how: int) -> int {\n"
    "    t := SAVED[how]\n"
    "    if how == 1 {\n"
    "        return sizeof(meta.elem(t))\n"
    "    }\n"
    "    if how == 2 {\n"
    "        return meta.fields(SAVED[how + 1]).len\n"
    "    }\n"
    "    if how == 3 {\n"
    "        text(meta.type_name(meta.elem(t)))\n"
    "        return sizeof(meta.elem(t))\n"
    "    }\n"
    "    return alignof(t)\n"
    "}\n"
    "\n"
    "for t in SAVED[0..3] {\n"
    "    show(t)\n"
    "}\n"
    "_ = printf(\"%lld\\n\", wrong(os.args.len))\n";

#define INSPECTED \
    "Slot 88 8 foe:Foe@0 raw:Raw@48 next:?*Slot@56 kind:type@64 other:?type@72\n" \
    "Foe 48 8 hp:i32@0 speed:[2]f32@4 name:?cstring@16 window:?*Window@24 color:u32@32 act:?extern fn(?*Window, i32) -> i32@40\n" \
    "Raw 4 4 whole:i32@0 part:f32@0\n"

TEST_CASE(inspects_types)
{
    static const char *const RUNS[] = {
        INSPECTED "%s:34: trap: this type has no element type, or the program keeps no record of it\n",
        INSPECTED "%s:37: trap: this type has no fields, or the program keeps no record of it\n",
        INSPECTED "Window%s:41: trap: this type has no size, or the program keeps no record of it\n",
        INSPECTED "8\n",
    };
    static const char *const UNCHECKED[] = { INSPECTED "0\n", INSPECTED "0\n", INSPECTED "Window0\n", INSPECTED "8\n" };
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));
    setenv("CC", CHIBI_TEST_CC, 1);

    char source[64], checked[64], fast[64], want[1024];
    snprintf(source, sizeof source, "%s/inspect.chibi", dir);
    snprintf(checked, sizeof checked, "%s/checked", dir);
    snprintf(fast, sizeof fast, "%s/fast", dir);
    bool ok = write_file(dir, "inspect.h", INSPECTED_H) && write_file(dir, "inspect.chibi", INSPECTOR);
    ok = ok && drives_to((char *[]){ "chibi", "build", source, "-o", checked, NULL }, 0, "", "");
    ok = ok && drives_to((char *[]){ "chibi", "build", "--release-fast", source, "-o", fast, NULL }, 0, "", "");

    static char *const ARGS[] = { "x", "x", "x" };
    for (u32 k = 0; ok && k < sizeof RUNS / sizeof RUNS[0]; k++) {
        char *run_args[7] = { "chibi", "run", source }, *checked_args[5] = { checked }, *fast_args[5] = { fast };
        memcpy(&run_args[3], ARGS, k * sizeof ARGS[0]);
        memcpy(&checked_args[1], ARGS, k * sizeof ARGS[0]);
        memcpy(&fast_args[1], ARGS, k * sizeof ARGS[0]);
        int signal = strstr(RUNS[k], "trap") ? SIGABRT : 0;
        snprintf(want, sizeof want, RUNS[k], source);
        ok = finishes_as(run_args, true, want, 0, signal) && runs_to(checked_args, want, 0, signal) && runs_to(fast_args, UNCHECKED[k], 0, 0);
    }

    static const char *const files[] = { "inspect.h", "inspect.chibi", "checked", "fast" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

static const char SHOWS_VALUES[] =
    "import \"std/meta\"\n"
    "import \"std/os\"\n"
    "const h := import \"inspect.h\"\n"
    "extern fn printf(format: [*]u8, ..) -> i32\n"
    "\n"
    "enum Mood: u8 { calm, angry = 4 }\n"
    "union Act: u8 { wait, hit: int, follow: *Boss }\n"
    "struct Flags: u8 { alive: bool, level: u4, lean: i3 }\n"
    "struct Boss {\n"
    "    name: string,\n"
    "    foe: h.Foe,\n"
    "    mood: Mood,\n"
    "    flags: Flags,\n"
    "    act: Act,\n"
    "    seen: [..]int,\n"
    "    next: ?*Boss,\n"
    "}\n"
    "\n"
    "fn text(s: string) {\n"
    "    _ = printf(\"%.*s\", i32(s.len), s.ptr)\n"
    "}\n"
    "\n"
    "fn show_fields(v: any) {\n"
    "    text(\"{\")\n"
    "    for f in meta.fields(v.type) {\n"
    "        text(\" \")\n"
    "        text(f.name)\n"
    "        text(\":\")\n"
    "        if meta.kind(v.type) == .packed {\n"
    "            show(meta.number(v, f))\n"
    "        } else {\n"
    "            show(meta.field(v, f))\n"
    "        }\n"
    "    }\n"
    "    text(\" }\")\n"
    "}\n"
    "\n"
    "fn show(v: any) {\n"
    "    kind := meta.kind(v.type)\n"
    "    m := meta.member(v)\n"
    "    if v.type == string {\n"
    "        text(meta.pointer(string, v).*)\n"
    "    } else if v.type == cstring {\n"
    "        _ = printf(\"%s\", meta.pointer(cstring, v).*)\n"
    "    } else if v.type == f32 {\n"
    "        _ = printf(\"%g\", f64(meta.pointer(f32, v).*))\n"
    "    } else if m != nil {\n"
    "        text(m.name)\n"
    "        if m.type != void {\n"
    "            text(\" \")\n"
    "            show(meta.field(v, m))\n"
    "        }\n"
    "    } else if kind in .{.bool, .int, .enum} {\n"
    "        _ = printf(\"%lld\", meta.number(v))\n"
    "    } else if kind in .{.array, .slice, .growable} {\n"
    "        text(\"[\")\n"
    "        for i in 0..meta.count(v) {\n"
    "            text(if i > 0 then \" \" else \"\")\n"
    "            show(meta.item(v, i))\n"
    "        }\n"
    "        text(\"]\")\n"
    "    } else if kind in .{.pointer, .optional} {\n"
    "        t := meta.target(v)\n"
    "        if t == nil {\n"
    "            text(\"nil\")\n"
    "        } else if meta.kind(t.type) == .struct and kind == .pointer {\n"
    "            text(\"&\")\n"
    "            text(meta.type_name(t.type))\n"
    "        } else {\n"
    "            show(t)\n"
    "        }\n"
    "    } else if kind in .{.struct, .packed} {\n"
    "        show_fields(v)\n"
    "    } else {\n"
    "        text(\"?\")\n"
    "    }\n"
    "}\n"
    "\n"
    "fn show_all(vs: ..any) {\n"
    "    for v in vs {\n"
    "        show(v)\n"
    "        text(\" \")\n"
    "    }\n"
    "    text(\"\\n\")\n"
    "}\n"
    "\n"
    "fn set(target: any, name: string, n: int) -> bool {\n"
    "    v := meta.target(target)!!\n"
    "    for f in meta.fields(v.type) {\n"
    "        if f.name == name {\n"
    "            meta.set_number(v, f, n)\n"
    "            return true\n"
    "        }\n"
    "    }\n"
    "    return false\n"
    "}\n"
    "\n"
    "fn wrong(how: int, v: any) {\n"
    "    if how == 2 {\n"
    "        _ = meta.pointer(f32, v)\n"
    "    }\n"
    "    if how == 3 {\n"
    "        _ = set(v, \"mood\", 3)\n"
    "    }\n"
    "    if how == 4 {\n"
    "        _ = meta.count(v)\n"
    "    }\n"
    "}\n"
    "\n"
    "boss: Boss = .{\n"
    "    .name = \"Ada\", .foe = .{ .hp = 3, .speed = .[ 0.5, 2.0 ], .name = \"bob\", .window = nil, .color = 4, .act = nil }, .mood = .calm,\n"
    "    .flags = .{ .alive = true, .level = 9, .lean = -2 }, .act = .{ .hit = 7 }, .seen = .[], .next = nil,\n"
    "}\n"
    "other := boss\n"
    "boss.seen.push(5)\n"
    "boss.seen.push(6)\n"
    "boss.next = &other\n"
    "other.act = .{ .follow = &boss }\n"
    "show_all(boss, \"and\", other.act, 5, 2.5, .{ .at = 1, .on = true })\n"
    "show_all(set(&boss.foe, \"hp\", -8), set(&boss, \"mood\", 4), set(&boss.flags, \"lean\", 3), set(&boss, \"luck\", 1))\n"
    "show_all(boss.foe.hp, boss.mood, boss.flags, &boss, Mood.angry)\n"
    "wrong(os.args.len, &boss)\n"
    "show_all(boss.mood)\n";

#define SHOWN \
    "{ name:Ada foe:{ hp:3 speed:[0.5 2] name:bob window:nil color:4 act:nil } mood:calm flags:{ alive:1 level:9 lean:-2 } act:hit 7 seen:[5 6] " \
    "next:&Boss } and follow &Boss 5 2.5 { at:1 on:1 } \n" \
    "1 1 1 0 \n" \
    "-8 angry { alive:1 level:9 lean:3 } &Boss angry \n"

TEST_CASE(shows_any_value)
{
    static const char *const RUNS[] = {
        SHOWN "angry \n",
        SHOWN "%s:100: trap: this value has another type\n",
        SHOWN "%s:91: trap: this value can't hold that number\n",
        SHOWN "%s:106: trap: this value has no number of elements\n",
    };
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));
    setenv("CC", CHIBI_TEST_CC, 1);

    char source[64], checked[64], fast[64], want[1024];
    snprintf(source, sizeof source, "%s/show.chibi", dir);
    snprintf(checked, sizeof checked, "%s/checked", dir);
    snprintf(fast, sizeof fast, "%s/fast", dir);
    bool ok = write_file(dir, "inspect.h", INSPECTED_H) && write_file(dir, "show.chibi", SHOWS_VALUES);
    ok = ok && drives_to((char *[]){ "chibi", "build", source, "-o", checked, NULL }, 0, "", "");
    ok = ok && drives_to((char *[]){ "chibi", "build", "--release-fast", source, "-o", fast, NULL }, 0, "", "");

    static char *const ARGS[] = { "x", "x", "x" };
    for (u32 k = 0; ok && k < sizeof RUNS / sizeof RUNS[0]; k++) {
        char *run_args[7] = { "chibi", "run", source }, *checked_args[5] = { checked }, *fast_args[5] = { fast };
        memcpy(&run_args[3], ARGS, k * sizeof ARGS[0]);
        memcpy(&checked_args[1], ARGS, k * sizeof ARGS[0]);
        memcpy(&fast_args[1], ARGS, k * sizeof ARGS[0]);
        int signal = strstr(RUNS[k], "trap") ? SIGABRT : 0;
        snprintf(want, sizeof want, RUNS[k], source);
        ok = finishes_as(run_args, true, want, 0, signal) && runs_to(checked_args, want, 0, signal) && runs_to(fast_args, RUNS[0], 0, 0);
    }

    static const char *const files[] = { "inspect.h", "show.chibi", "checked", "fast" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

static const char PRINTS_VALUES[] =
    "import \"std/meta\"\n"
    "import \"std/os\"\n"
    "\n"
    "extern \"printf\" fn c_print(format: cstring, ..) -> i32\n"
    "\n"
    "enum Mood: u8 { calm, angry, _ }\n"
    "struct Spot { x: f32, y: f32 }\n"
    "struct Flags: u8 { alive: bool, level: u7 }\n"
    "union Act: u8 { idle, walk: Spot, say: string }\n"
    "struct Foe { name: string, hp: int, at: Spot, mood: Mood, best: ?int, seen: []int, act: Act, flags: Flags, next: ?*Foe }\n"
    "const LoadError := error.{ missing, broken }\n"
    "\n"
    "json: [..]u8\n"
    "rows: @soa [..]Spot\n"
    "big: [300]u16\n"
    "seen := int.[1, 2]\n"
    "boss := Foe.{ .name = \"Ada\", .hp = -7, .at = .{ 0.5, 2.0 }, .mood = .angry, .best = nil, .seen = seen[0..], .act = .idle, .flags = .{ .alive = true, .level = 9 }, .next = nil }\n"
    "foe := Foe.{ .name = \"B\\\"b\\\"\", .hp = 40, .at = .{ 1.25, -3.0 }, .mood = Mood(9), .best = 3, .seen = .[], .act = .{ .walk = .{ 1.0, 0.1 } }, .flags = .{ .alive = false, .level = 2 }, .next = nil }\n"
    "\n"
    "fn load(n: int) -> LoadError!int {\n"
    "    return if n == 0 then error.missing else n\n"
    "}\n"
    "\n"
    "fn log(level: Mood, text: string, values: ..any) {\n"
    "    print(\"[{:<5}] \", level)\n"
    "    println(text, ..values)\n"
    "}\n"
    "\n"
    "fn show(name: string, value: $T) {\n"
    "    println(\"{}: {} {}\", name, value, T)\n"
    "}\n"
    "\n"
    "hook: fn(text: string, values: []any) = println\n"
    "fn through(text: string, values: ..any) {\n"
    "    hook(text, values)\n"
    "}\n"
    "\n"
    "fn twice(n: *int) -> int {\n"
    "    n.* *= 2\n"
    "    return n.*\n"
    "}\n"
    "\n"
    "print(\"hp {}, 100%\\n\", foe.hp)\n"
    "println(\"{{}} {} {} {:c} {}\", true, 'a', 0x20AC, Mood.calm)\n"
    "println(\"[{:6}] [{:<6}] [{:06}] [{:>6}] [{:6}] [{:3}]\", foe.hp, foe.hp, boss.hp, \"é\", foe.name, 12345)\n"
    "println(\"{:x} {:X} {:b} {:x} {:08x} {}\", 48879, u16(48879), 10, i8(-1), foe.hp, u64(18446744073709551615))\n"
    "println(\"{} {} {} {} {:.2} {:8.3}| {:.0}\", 0.1, f64(0.1), 1.0e30, -0.0, 2.345, f64(1.0) / 3.0, 2.5)\n"
    "println(\"{1} {0} {1:>4}\", \"a\", \"b\")\n"
    "println(\"{}\", foe)\n"
    "println(\"{:.1} {}\", boss, .{ 1, \"two\", 3.5, Mood.angry })\n"
    "missed: LoadError!int = load(0)\n"
    "loaded: LoadError!int = load(3)\n"
    "println(\"{} {} {} {}\", missed, loaded, error.broken, foe.best)\n"
    "println(\"{} {} {}\", foe.act, Act.{ .say = \"hi\" }, foe.flags)\n"
    "println(\"{} {} {}\", &foe.at, format(\"{}\", .{ &foe, 1 })[0:4], format(\"{:p}\", &foe) == format(\"{}\", bitcast(*void, &foe)))\n"
    "\n"
    "rows.push(foe.at)\n"
    "rows.push(boss.at)\n"
    "big[2] = 7\n"
    "println(\"{} {} {}\", rows, seen, big[0:4])\n"
    "n := 3\n"
    "println(\"{} {} {}\", n, twice(&n), n)\n"
    "log(.calm, \"{:>4}|\", 5)\n"
    "log(Mood(7), \"nothing\")\n"
    "show(\"list\", seen[0..])\n"
    "show(\"pair\", .{ 1, true })\n"
    "\n"
    "late := \"{} {:.1} {x} {} {9}\"\n"
    "println(late, 1, 0.25)\n"
    "log(.angry, late)\n"
    "json.print(\"{{ \\\"name\\\": \\\"{}\\\", \", foe.name)\n"
    "json.println(\"\\\"hp\\\": {} }}\", foe.hp)\n"
    "print(string(json[0..]))\n"
    "text := format(\"{}/{}\", foe.hp, 50)\n"
    "_ = c_print(\"%s\\n\", text.ptr)\n"
    "println(\"{}\", text.len)\n"
    "through(\"from a value {}\", 1)\n"
    "const FOLDED := $(format(\"part{}\", 3))\n"
    "println(FOLDED)\n"
    "eprint(\"{}\\n\", os.args.len)\n"
    "eprintln(\"done\")\n";

TEST_CASE(prints_values)
{
    static const char WANT[] =
        "hp 40, 100%\n"
        "{} true 97 € calm\n"
        "[    40] [40    ] [-00007] [     é] [B\"b\"  ] [12345]\n"
        "beef BEEF 1010 ff 00000028 18446744073709551615\n"
        "0.1 0.1 1e30 0 2.35    0.333| 2\n"
        "b a    b\n"
        "{ .name = \"B\\\"b\\\"\", .hp = 40, .at = { .x = 1.25, .y = -3 }, .mood = Mood(9), .best = 3, .seen = [], .act = { .walk = { .x = 1, .y = 0.1 } }, .flags = { .alive = false, .level = 2 }, .next = nil }\n"
        "{ .name = \"Ada\", .hp = -7, .at = { .x = 0.5, .y = 2.0 }, .mood = .angry, .best = nil, .seen = [1, 2], .act = .idle, .flags = { .alive = true, .level = 9 }, .next = nil } { 1, \"two\", 3.5, .angry }\n"
        "missing 3 broken 3\n"
        "{ .walk = { .x = 1, .y = 0.1 } } { .say = \"hi\" } { .alive = false, .level = 2 }\n"
        "{ .x = 1.25, .y = -3 } { 0x true\n"
        "[{ .x = 1.25, .y = -3 }, { .x = 0.5, .y = 2 }] [1, 2] [0, 0, 7, 0]\n"
        "3 6 6\n"
        "[calm ]    5|\n"
        "[Mood(7)] nothing\n"
        "list: [1, 2] []int\n"
        "pair: { 1, true } (int, bool)\n"
        "1 0.2 {x} {} {9}\n"
        "[angry] {} {:.1} {x} {} {9}\n"
        "{ \"name\": \"B\"b\"\", \"hp\": 40 }\n"
        "40/50\n"
        "5\n"
        "from a value 1\n"
        "part3\n"
        "1\n"
        "done\n";
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));
    setenv("CC", CHIBI_TEST_CC, 1);

    char source[64], checked[64], fast[64];
    snprintf(source, sizeof source, "%s/prints.chibi", dir);
    snprintf(checked, sizeof checked, "%s/checked", dir);
    snprintf(fast, sizeof fast, "%s/fast", dir);
    bool ok = write_file(dir, "prints.chibi", PRINTS_VALUES);
    ok = ok && drives_to((char *[]){ "chibi", "build", source, "-o", checked, NULL }, 0, "", "");
    ok = ok && drives_to((char *[]){ "chibi", "build", "--release-fast", source, "-o", fast, NULL }, 0, "", "");
    ok = ok && finishes_as((char *[]){ "chibi", "run", source, NULL }, true, WANT, 0, 0);
    ok = ok && runs_to((char *[]){ checked, NULL }, WANT, 0, 0) && runs_to((char *[]){ fast, NULL }, WANT, 0, 0);

    static const char *const files[] = { "prints.chibi", "checked", "fast" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

static const char NAMED_TYPES[] =
    "import \"std/meta\"\n"
    "\n"
    "fn tree($T: type) -> type {\n"
    "    return struct { kids: []branch(T), value: T }\n"
    "}\n"
    "\n"
    "fn branch($T: type) -> type {\n"
    "    return struct { node: *tree(T), weight: f32 }\n"
    "}\n"
    "\n"
    "fn shape($T: type) -> type {\n"
    "    return union: u8 { leaf: T, pair: [2]*shape(T) }\n"
    "}\n"
    "\n"
    "fn list($T: type) -> type {\n"
    "    made := struct { next: ?*list(T), value: T }\n"
    "    return made\n"
    "}\n"
    "\n"
    "fn kept(value: code) -> code {\n"
    "    return $code {\n"
    "        {\n"
    "            const Kept := struct { value: int }\n"
    "            println(\"{} {}\", meta.type_name(Kept), Kept.{ $value })\n"
    "        }\n"
    "    }\n"
    "}\n"
    "\n"
    "fn names($T: type) {\n"
    "    const Pair := struct { a: T, b: T }\n"
    "    println(\"{} {}\", meta.type_name(Pair), Pair.{ 1, 2 })\n"
    "}\n"
    "\n"
    "fn sizes() {\n"
    "    $for T in type.[u8, int] {\n"
    "        const Box := struct { value: T }\n"
    "        println(\"{} {}\", meta.type_name(Box), sizeof(Box))\n"
    "    }\n"
    "}\n"
    "\n"
    "leaf := tree(int).{ .value = 7 }\n"
    "root := tree(int).{ .[.{ &leaf, 0.5 }], 1 }\n"
    "println(\"{}\", root.kids[0].node.value)\n"
    "\n"
    "one := shape(int).{ .leaf = 4 }\n"
    "two := shape(int).{ .pair = .[&one, &one] }\n"
    "if two is .pair {\n"
    "    println(\"{}\", two.pair[1].*)\n"
    "}\n"
    "\n"
    "last := list(u8).{ nil, 1 }\n"
    "first := list(u8).{ &last, 2 }\n"
    "println(\"{} {}\", first.next!!.value, meta.type_name(list(u8)))\n"
    "\n"
    "$kept(5)\n"
    "$kept(6)\n"
    "names(int)\n"
    "names(f32)\n"
    "sizes()\n";

TEST_CASE(names_made_types)
{
    static const char *const RUNS[] = {
        "7\n"
        "{ .leaf = 4 }\n"
        "1 struct { next: ?*struct { … }, value: u8 }\n"
        "Kept { .value = 5 }\n"
        "Kept { .value = 6 }\n"
        "names(int).Pair { .a = 1, .b = 2 }\n"
        "names(f32).Pair { .a = 1, .b = 2 }\n"
        "Box 1\n"
        "Box 8\n",
    };
    REQUIRE(runs_alike(NAMED_TYPES, RUNS, sizeof RUNS / sizeof RUNS[0]));
    return true;
}

static const char LINKED_TYPES[] =
    "struct Tree($T: type) { kids: [..]Branch(T), value: T }\n"
    "struct Branch($T: type) { node: Tree(T), weight: f32 }\n"
    "\n"
    "struct Scene { nodes: [..]Node(Scene), last: []?Light, hits: int }\n"
    "struct Node($T: type) { scene: *T, name: string, on_hit: ?fn(hit: Hit(T)) -> bool }\n"
    "struct Hit($T: type) { node: Node(T), at: f32 }\n"
    "struct Light { scene: Scene, spot: (Hit(Scene), f32) }\n"
    "\n"
    "struct Row { cells: [](Cell(u8), int), width: int }\n"
    "struct Cell($T: type) { value: T, row: (Row, T) }\n"
    "\n"
    "fn deck($T: type) -> type { return struct { cards: []card(T), owner: T } }\n"
    "fn card($T: type) -> type { return struct { deck: ?deck(T), rank: int } }\n"
    "\n"
    "fn plant(value: $T) -> Tree(T) { return .{ .value = value } }\n"
    "fn plant(name: string) -> int { return name.len }\n"
    "\n"
    "fn sum(tree: *Tree($T)) -> T {\n"
    "    total := tree.value\n"
    "    for &branch in tree.kids {\n"
    "        total += sum(&branch.node)\n"
    "    }\n"
    "    return total\n"
    "}\n"
    "\n"
    "root := plant(1)\n"
    "root.kids.push(.{ plant(2), 0.5 })\n"
    "root.kids.push(.{ plant(3), 0.25 })\n"
    "root.kids[1].node.kids.push(.{ plant(4), 2 })\n"
    "println(\"{} {} {}\", sum(&root), root.kids[1].node.kids[0].weight, plant(\"oak\"))\n"
    "\n"
    "scene := Scene.{}\n"
    "scene.nodes.push(.{ &scene, \"door\", fn(hit) => hit.at > 0.5 })\n"
    "hit := Hit(Scene).{ scene.nodes[0], 0.75 }\n"
    "opens := hit.node.on_hit\n"
    "if opens != nil {\n"
    "    hit.node.scene.hits += int(opens(hit))\n"
    "}\n"
    "println(\"{} {} {}\", scene.hits, hit.node.name, sizeof(Light))\n"
    "\n"
    "hand := card(string).{ .deck = .{ .[], \"ada\" }, .rank = 3 }\n"
    "hands := card(string).[hand, .{ .rank = 4 }]\n"
    "all := deck(string).{ hands[0..], \"bob\" }\n"
    "owned := all.cards[0].deck\n"
    "if owned != nil {\n"
    "    println(\"{} {}\", owned.owner, all.cards[1].rank)\n"
    "}\n"
    "\n"
    "row := Row.{ .width = 3 }\n"
    "cells: [1](Cell(u8), int) = .[.{ .{ 7, .{ row, 8 } }, 9 }]\n"
    "row.cells = cells[0..]\n"
    "cell, count := row.cells[0]\n"
    "inner, last := cell.row\n"
    "println(\"{} {} {}\", inner.width, last, count)\n";

TEST_CASE(links_types)
{
    static const char *const RUNS[] = {
        "10 2 3\n"
        "1 door 104\n"
        "ada 4\n"
        "3 8 9\n",
    };
    REQUIRE(runs_alike(LINKED_TYPES, RUNS, sizeof RUNS / sizeof RUNS[0]));
    return true;
}

static const char LEAVES_WITH_ERRORS[] =
    "import \"std/os\"\n"
    "\n"
    "extern fn printf(format: [*]u8, ..) -> i32\n"
    "\n"
    "const LoadError := error.{ missing, broken }\n"
    "\n"
    "fn load(n: int) -> LoadError!int {\n"
    "    if n == 1 {\n"
    "        return error.missing\n"
    "    }\n"
    "    return if n == 2 then error.broken else n\n"
    "}\n"
    "\n"
    "defer catch e => {\n"
    "    _ = printf(\"failed: %d\\n\", i32(e == error.broken))\n"
    "}\n"
    "defer _ = printf(\"done\\n\")\n"
    "\n"
    "n := try load(os.args.len - 1)\n"
    "_ = printf(\"loaded %d\\n\", i32(n))\n"
    "for i in 0..2 {\n"
    "    defer _ = printf(\"round %d\\n\", i32(i))\n"
    "    if n + i == 4 {\n"
    "        return error.too_far\n"
    "    }\n"
    "}\n"
    "if n == 5 {\n"
    "    return 7\n"
    "}\n"
    "_ = try load(n - 4)\n"
    "_ = printf(\"end\\n\")\n";

TEST_CASE(leaves_with_an_error)
{
    static const struct {
        const char *want;
        const char *trace;
        int code;
    } RUNS[] = {
        { "loaded 0\nround 0\nround 1\nend\ndone\n", "", 0 },
        { "done\nfailed: 0\n%s:19: error: missing\n", "    %s:9 in load\n", 1 },
        { "done\nfailed: 1\n%s:19: error: broken\n", "    %s:11 in load\n", 1 },
        { "loaded 3\nround 0\nround 1\ndone\nfailed: 0\n%s:24: error: too_far\n", "", 1 },
        { "loaded 4\nround 0\ndone\nfailed: 0\n%s:24: error: too_far\n", "", 1 },
        { "loaded 5\nround 0\nround 1\ndone\n", "", 7 },
        { "loaded 6\nround 0\nround 1\ndone\nfailed: 1\n%s:30: error: broken\n", "    %s:11 in load\n", 1 },
    };
    enum { NRUNS = sizeof RUNS / sizeof RUNS[0] };
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));
    setenv("CC", CHIBI_TEST_CC, 1);

    char source[64], checked[64], fast[64], want[256], traced[256];
    snprintf(source, sizeof source, "%s/leave.chibi", dir);
    snprintf(checked, sizeof checked, "%s/checked", dir);
    snprintf(fast, sizeof fast, "%s/fast", dir);
    bool ok = write_file(dir, "leave.chibi", LEAVES_WITH_ERRORS);
    ok = ok && drives_to((char *[]){ "chibi", "build", source, "-o", checked, NULL }, 0, "", "");
    ok = ok && drives_to((char *[]){ "chibi", "build", "--release-fast", source, "-o", fast, NULL }, 0, "", "");

    char *run_args[NRUNS + 3] = { "chibi", "run", source }, *checked_args[NRUNS + 1] = { checked }, *fast_args[NRUNS + 1] = { fast };
    for (u32 k = 0; ok && k < NRUNS; k++) {
        int n = snprintf(want, sizeof want, RUNS[k].want, source);
        memcpy(traced, want, (size_t)n);
        snprintf(traced + n, sizeof traced - (size_t)n, RUNS[k].trace, source);
        ok = finishes_as(run_args, true, traced, RUNS[k].code, 0) && runs_to(checked_args, traced, RUNS[k].code, 0) && runs_to(fast_args, want, RUNS[k].code, 0);
        run_args[k + 3] = checked_args[k + 1] = fast_args[k + 1] = "x";
    }

    static const char *const files[] = { "leave.chibi", "checked", "fast" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

static const char RISING_ERRORS[] =
    "import \"std/os\"\n"
    "\n"
    "extern fn printf(format: [*]u8, ..) -> i32\n"
    "\n"
    "fn open(n: int) -> !int {\n"
    "    if n < 0 {\n"
    "        return error.missing\n"
    "    }\n"
    "    return n\n"
    "}\n"
    "\n"
    "fn retry(n: int) -> !int {\n"
    "    return open(n) catch e => again: {\n"
    "        for k in 1..300 {\n"
    "            _ = open(-k) catch 0\n"
    "        }\n"
    "        x := open(n + 2) catch {\n"
    "            return e\n"
    "        }\n"
    "        break again x\n"
    "    }\n"
    "}\n"
    "\n"
    "fn clean() {\n"
    "    _ = printf(\"clean %d\\n\", i32(open(-1) catch 5))\n"
    "}\n"
    "\n"
    "fn load(n: int) -> !string {\n"
    "    defer clean()\n"
    "    if try retry(n) > 3 {\n"
    "        return error.too_big\n"
    "    }\n"
    "    return \"level\"\n"
    "}\n"
    "\n"
    "fn count(n: int) -> !int {\n"
    "    if n == 0 {\n"
    "        level := try load(-4)\n"
    "        return level.len\n"
    "    }\n"
    "    return count(n - 1)\n"
    "}\n"
    "\n"
    "fn find(n: int) -> !int {\n"
    "    return open(n) catch error.denied\n"
    "}\n"
    "\n"
    "fn store(n: int) -> !void {\n"
    "    kept: error!int = count(n)\n"
    "    _ = try kept\n"
    "}\n"
    "\n"
    "fn each(xs: []int, visit: fn(x: int) -> error!int) -> !int {\n"
    "    total := 0\n"
    "    for x in xs {\n"
    "        total += try visit(x)\n"
    "    }\n"
    "    return total\n"
    "}\n"
    "\n"
    "defer _ = printf(\"done\\n\")\n"
    "\n"
    "name := load(-3) catch \"none\"\n"
    "_ = printf(\"%s\\n\", name.ptr)\n"
    "\n"
    "switch os.args.len {\n"
    "    1 => {\n"
    "        _ = try count(20)\n"
    "    }\n"
    "    2 => {\n"
    "        try store(0)\n"
    "    }\n"
    "    3 => {\n"
    "        xs := int.[1, 2, 9]\n"
    "        _ = try each(xs[0..], fn(x: int) -> error!int {\n"
    "            text := try load(x)\n"
    "            return text.len\n"
    "        })\n"
    "    }\n"
    "    4 => {\n"
    "        return error.missing\n"
    "    }\n"
    "    5 => {\n"
    "        _ = count(0) catch try find(-1)\n"
    "    }\n"
    "    _ => {\n"
    "        n := count(1) catch e => {\n"
    "            _ = open(-5) catch 1\n"
    "            return e\n"
    "        }\n"
    "        _ = printf(\"%d\\n\", i32(n))\n"
    "    }\n"
    "}\n";

static char *
put_with_path(char *to, const char *text, const char *path)
{
    for (; *text; text++) {
        if (*text == '@') {
            to = stpcpy(to, path);
        } else {
            *to++ = *text;
        }
    }
    *to = 0;
    return to;
}

TEST_CASE(traces_an_error)
{
    static const struct {
        const char *out;
        const char *trace;
    } RUNS[] = {
        { "clean 5\nnone\nclean 5\ndone\n@:68: error: missing\n",
          "    @:7 in open\n"
          "    @:18 in retry\n"
          "    @:30 in load\n"
          "    @:38 in count\n"
          "    @:41 in count\n"
          "    @:41 in count\n"
          "    @:41 in count\n"
          "    @:41 in count\n"
          "    (8 more)\n"
          "    @:41 in count\n"
          "    @:41 in count\n"
          "    @:41 in count\n"
          "    @:41 in count\n"
          "    @:41 in count\n"
          "    @:41 in count\n"
          "    @:41 in count\n"
          "    @:41 in count\n" },
        { "clean 5\nnone\nclean 5\ndone\n@:71: error: missing\n",
          "    @:50 in store\n" },
        { "clean 5\nnone\nclean 5\nclean 5\nclean 5\ndone\n@:75: error: too_big\n",
          "    @:31 in load\n"
          "    @:76 in main.fn1\n"
          "    @:56 in each\n" },
        { "clean 5\nnone\ndone\n@:81: error: missing\n", "" },
        { "clean 5\nnone\nclean 5\ndone\n@:84: error: denied\n",
          "    @:45 in find\n"
          "  while handling error: missing\n"
          "    @:7 in open\n"
          "  while handling error: missing\n"
          "    @:7 in open\n"
          "    @:18 in retry\n"
          "    @:30 in load\n"
          "    @:38 in count\n" },
        { "clean 5\nnone\nclean 5\ndone\n@:89: error: missing\n",
          "    @:7 in open\n"
          "    @:18 in retry\n"
          "    @:30 in load\n"
          "    @:38 in count\n"
          "    @:41 in count\n" },
    };
    enum { NRUNS = sizeof RUNS / sizeof RUNS[0] };
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));
    setenv("CC", CHIBI_TEST_CC, 1);

    char source[64], checked[64], fast[64], want[4096];
    snprintf(source, sizeof source, "%s/rise.chibi", dir);
    snprintf(checked, sizeof checked, "%s/checked", dir);
    snprintf(fast, sizeof fast, "%s/fast", dir);
    bool ok = write_file(dir, "rise.chibi", RISING_ERRORS);
    ok = ok && drives_to((char *[]){ "chibi", "build", source, "-o", checked, NULL }, 0, "", "");
    ok = ok && drives_to((char *[]){ "chibi", "build", "--release-fast", source, "-o", fast, NULL }, 0, "", "");

    char *run_args[NRUNS + 3] = { "chibi", "run", source }, *checked_args[NRUNS + 1] = { checked }, *fast_args[NRUNS + 1] = { fast };
    for (u32 k = 0; ok && k < NRUNS; k++) {
        char *end = put_with_path(want, RUNS[k].out, source);
        ok = runs_to(fast_args, want, 1, 0);

        put_with_path(end, RUNS[k].trace, source);
        ok = ok && finishes_as(run_args, true, want, 1, 0) && runs_to(checked_args, want, 1, 0);
        run_args[k + 3] = checked_args[k + 1] = fast_args[k + 1] = "x";
    }

    static const char *const files[] = { "rise.chibi", "checked", "fast" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

TEST_CASE(imports_c_bodies)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));
    setenv("CC", CHIBI_TEST_CC, 1);

    char bodies[64], bad_bodies[64], clashing[64], twins_first[64], twins_second[64], handles[64], packages[64], arithmetic[64], program[64], want[4096];
    snprintf(bodies, sizeof bodies, "%s/bodies.chibi", dir);
    snprintf(bad_bodies, sizeof bad_bodies, "%s/bad_bodies.chibi", dir);
    snprintf(clashing, sizeof clashing, "%s/clashing.chibi", dir);
    snprintf(twins_first, sizeof twins_first, "%s/twins_first.chibi", dir);
    snprintf(twins_second, sizeof twins_second, "%s/twins_second.chibi", dir);
    snprintf(handles, sizeof handles, "%s/handles.chibi", dir);
    snprintf(packages, sizeof packages, "%s/packages.chibi", dir);
    snprintf(arithmetic, sizeof arithmetic, "%s/arithmetic.chibi", dir);
    snprintf(program, sizeof program, "%s/bodies", dir);
    snprintf(want, sizeof want, BAD_BODIES_ERRORS, dir);
    bool ok = write_file(dir, "bodies.h", BODIES_H) && write_file(dir, "bodies.chibi", BODIES) && write_file(dir, "bad_bodies.chibi", BAD_BODIES) &&
              write_file(dir, "first.h", FIRST_H) && write_file(dir, "second.h", SECOND_H) && write_file(dir, "clashing.chibi", CLASHING) &&
              write_file(dir, "twins_first.chibi", TWINS_FIRST) && write_file(dir, "twins_second.chibi", TWINS_SECOND) &&
              write_file(dir, "handles.chibi", HANDLES) && write_file(dir, "packages.h", PACKAGES_H) && write_file(dir, "packages.chibi", PACKAGES) &&
              write_file(dir, "arithmetic.chibi", C_ARITHMETIC);

    ok = ok && finishes_as((char *[]){ "chibi", "run", bodies, NULL }, true, BODIES_OUT, 0, 0);
    ok = ok && drives_to((char *[]){ "chibi", "build", "--release-fast", "-o", program, bodies, NULL }, 0, "", "");
    ok = ok && runs_to((char *[]){ program, NULL }, BODIES_OUT, 0, 0);
    ok = ok && finishes_as((char *[]){ "chibi", "run", clashing, NULL }, true, CLASHING_OUT, 0, 0);
    ok = ok && finishes_as((char *[]){ "chibi", "run", twins_first, NULL }, true, TWINS_OUT, 0, 0);
    ok = ok && finishes_as((char *[]){ "chibi", "run", twins_second, NULL }, true, TWINS_OUT, 0, 0);
    ok = ok && finishes_as((char *[]){ "chibi", "run", handles, NULL }, true, "", 42, 0);
    ok = ok && finishes_as((char *[]){ "chibi", "run", packages, NULL }, true, "", 84, 0);
    ok = ok && finishes_as((char *[]){ "chibi", "run", arithmetic, NULL }, true, C_ARITHMETIC_OUT, 0, 0);
    ok = ok && drives_to((char *[]){ "chibi", "c", bad_bodies, NULL }, 1, "", want);

    static const char *const files[] = { "bodies.h", "bodies.chibi", "bodies", "bad_bodies.chibi", "first.h", "second.h", "clashing.chibi", "twins_first.chibi", "twins_second.chibi", "handles.chibi", "packages.h", "packages.chibi", "arithmetic.chibi" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

static char
next_char(char c)
{
    return (char)(c + 1);
}

static int
times_char(char c, int n)
{
    return c * n;
}

TEST_CASE(passes_c_chars)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));
    setenv("CC", CHIBI_TEST_CC, 1);

    char chars[64], chars_c[64], program[64], want[256];
    snprintf(chars, sizeof chars, "%s/chars.chibi", dir);
    snprintf(chars_c, sizeof chars_c, "%s/chars.c", dir);
    snprintf(program, sizeof program, "%s/chars", dir);
    bool ok = write_file(dir, "chars.h", CHARS_H) && write_file(dir, "lib.h", CHARS_C) && write_file(dir, "chars.chibi", CHARS) &&
              write_file(dir, "chars.c", "#include \"chars.h\"\n#include \"lib.h\"\n");

    char c = (char)226;
    struct ch_hooks hooks = { next_char, times_char };
    int called = ch_call(&hooks, 226);
    int swapped = ch_swap(&hooks, c);
    snprintf(want, sizeof want, "%d %d %d %d\n%d %d %d\n", ch_value(c), (u8)ch_make(226), ch_total(c, 3, 5, 6), ch_apart(3, 4, (char)200), called, swapped, ch_call(&hooks, 226));

    ok = ok && finishes_as((char *[]){ "chibi", "run", chars, NULL }, true, want, 0, 0);
    ok = ok && drives_to((char *[]){ "chibi", "build", "-o", program, chars, "--", chars_c, "-O2", NULL }, 0, "", "");
    ok = ok && runs_to((char *[]){ program, NULL }, want, 0, 0);
    ok = ok && drives_to((char *[]){ "chibi", "build", "--release-fast", "-o", program, chars, "--", chars_c, NULL }, 0, "", "");
    ok = ok && runs_to((char *[]){ program, NULL }, want, 0, 0);

    static const char *const files[] = { "chars.h", "lib.h", "chars.c", "chars.chibi", "chars" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

TEST_CASE(passes_nil_to_c)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));
    setenv("CC", CHIBI_TEST_CC, 1);

    char nils[64], nils_c[64], bad[64], program[64], want[4096];
    snprintf(nils, sizeof nils, "%s/nils.chibi", dir);
    snprintf(nils_c, sizeof nils_c, "%s/nils.c", dir);
    snprintf(bad, sizeof bad, "%s/bad_nils.chibi", dir);
    snprintf(program, sizeof program, "%s/nils", dir);
    snprintf(want, sizeof want, BAD_NILS_ERRORS, dir);
    bool ok = write_file(dir, "nils.h", NILS_H) && write_file(dir, "lib.h", NILS_C) && write_file(dir, "nils.chibi", NILS) && write_file(dir, "bad_nils.chibi", BAD_NILS) &&
              write_file(dir, "shapes.h", SHAPES_H) && write_file(dir, "nils.c", "#include <stdarg.h>\n#include \"nils.h\"\n#include \"lib.h\"\n");

    ok = ok && finishes_as((char *[]){ "chibi", "run", nils, NULL }, true, NILS_OUT, 0, 0);
    ok = ok && drives_to((char *[]){ "chibi", "build", "-o", program, nils, "--", nils_c, NULL }, 0, "", "");
    ok = ok && runs_to((char *[]){ program, NULL }, NILS_OUT, 0, 0);
    ok = ok && drives_to((char *[]){ "chibi", "build", "--release-fast", "-o", program, nils, "--", nils_c, "-O2", NULL }, 0, "", "");
    ok = ok && runs_to((char *[]){ program, NULL }, NILS_OUT, 0, 0);
    ok = ok && drives_to((char *[]){ "chibi", "c", bad, NULL }, 1, "", want);

    static const char *const files[] = { "nils.h", "lib.h", "nils.c", "nils.chibi", "nils", "bad_nils.chibi", "shapes.h" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

TEST_CASE(ends_in_c)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));
    setenv("CC", CHIBI_TEST_CC, 1);

    char ends[64], ends_c[64], bad[64], lost[64], back[64], back_c[64], program[64], want[1024], trap[128], asked[128];
    char cut[64], none[64], want_cut[256], want_none[1024];
    snprintf(ends, sizeof ends, "%s/ends.chibi", dir);
    snprintf(ends_c, sizeof ends_c, "%s/ends.c", dir);
    snprintf(bad, sizeof bad, "%s/bad_ends.chibi", dir);
    snprintf(lost, sizeof lost, "%s/lost.chibi", dir);
    snprintf(back, sizeof back, "%s/back.chibi", dir);
    snprintf(back_c, sizeof back_c, "%s/back.c", dir);
    snprintf(program, sizeof program, "%s/ends", dir);
    snprintf(want, sizeof want, BAD_ENDS_ERRORS, dir);
    snprintf(trap, sizeof trap, "%s/lost.chibi:4: trap: unreachable code reached\n", dir);
    snprintf(cut, sizeof cut, "%s/cut.chibi", dir);
    snprintf(none, sizeof none, "%s/no_ends.chibi", dir);
    snprintf(want_cut, sizeof want_cut, "%s:29:1: the function can reach its end without returning a value of type `i32`\n", cut);
    snprintf(want_none, sizeof want_none, NO_ENDS_ERRORS, dir);
    snprintf(asked, sizeof asked, "3\nasked 5\n%s/back.chibi:4: trap: unreachable code reached\n", dir);
    bool ok = write_file(dir, "ends.h", ENDS_H) && write_file(dir, "lib.h", ENDS_C) && write_file(dir, "ends.chibi", ENDS) && write_file(dir, "bad_ends.chibi", BAD_ENDS) &&
              write_file(dir, "lost.h", LOST_H) && write_file(dir, "lost.chibi", LOST) && write_file(dir, "back.c", BACK_C) && write_file(dir, "back.chibi", BACK) &&
              write_file(dir, "cut.h", CUT_H) && write_file(dir, "cut.chibi", CUT) && write_file(dir, "no_ends.chibi", NO_ENDS) &&
              write_file(dir, "ends.c", "#include <stdio.h>\n#include <stdlib.h>\n#include \"ends.h\"\n#include \"lib.h\"\n");

    static const char ENDS_OUT[] = "five 1\n1\nstop 5\nfour\n";
    ok = ok && finishes_as((char *[]){ "chibi", "run", ends, NULL }, true, ENDS_OUT, 5, 0);
    ok = ok && drives_to((char *[]){ "chibi", "build", "-o", program, ends, "--", ends_c, NULL }, 0, "", "");
    ok = ok && runs_to((char *[]){ program, NULL }, ENDS_OUT, 5, 0);
    ok = ok && drives_to((char *[]){ "chibi", "build", "--release-fast", "-o", program, ends, "--", ends_c, "-O2", NULL }, 0, "", "");
    ok = ok && runs_to((char *[]){ program, NULL }, ENDS_OUT, 5, 0);
    ok = ok && drives_to((char *[]){ "chibi", "c", bad, NULL }, 1, "", want);
    ok = ok && drives_to((char *[]){ "chibi", "c", cut, NULL }, 1, "", want_cut);
    ok = ok && drives_to((char *[]){ "chibi", "c", none, NULL }, 1, "", want_none);
    ok = ok && aborts_with((char *[]){ "chibi", "run", lost, NULL }, trap);

    ok = ok && drives_to((char *[]){ "chibi", "build", "-o", program, back, "--", back_c, NULL }, 0, "", "");
    ok = ok && runs_to((char *[]){ program, NULL }, asked, 0, SIGABRT);

    static const char *const files[] = { "ends.h", "lib.h", "ends.c", "ends.chibi", "ends", "bad_ends.chibi", "lost.h", "lost.chibi", "back.c", "back.chibi", "cut.h", "cut.chibi", "no_ends.chibi" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

TEST_CASE(reads_bracket_attributes)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));
    setenv("CC", CHIBI_TEST_CC, 1);

    char header[64], source[64], want[2048], error[512];
    snprintf(header, sizeof header, "%s/brackets.h", dir);
    snprintf(source, sizeof source, "%s/brackets.chibi", dir);
    snprintf(want, sizeof want, BRACKETS_OUT, dir);
    snprintf(error, sizeof error,
             "%1$s:12:36: this call has no value, because its function returns nothing; a call that never returns, such as `exit(1)`, could stand here\n"
             "%1$s:13:35: this call has no value, because its function returns nothing; a call that never returns, such as `exit(1)`, could stand here\n",
             source);
    bool ok = write_file(dir, "brackets.h", BRACKETS_H) && write_file(dir, "brackets.chibi", BRACKETS);
    ok = ok && drives_to((char *[]){ "chibi", "c-header", "--target", "x86_64-linux", header, NULL }, 0, want, BRACKETS_ERR);
    ok = ok && drives_to((char *[]){ "chibi", "c", source, NULL }, 1, "", error);

    static const char *const files[] = { "brackets.h", "brackets.chibi" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

TEST_CASE(leaves_out_altered_enums)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));
    setenv("CC", CHIBI_TEST_CC, 1);

    char header[64], want[1024];
    snprintf(header, sizeof header, "%s/altered.h", dir);
    snprintf(want, sizeof want, ALTERED_OUT, dir);
    bool ok = write_file(dir, "altered.h", ALTERED_H);
    ok = ok && drives_to((char *[]){ "chibi", "c-header", "--target", "x86_64-linux", header, NULL }, 0, want, ALTERED_ERR);

    static const char *const files[] = { "altered.h" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

TEST_CASE(writes_c_headers)
{
    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));
    setenv("CC", CHIBI_TEST_CC, 1);

    char include[64], shape_h[64], unit_h[64], stream_h[64], shape[64], main_path[64], written_c[64], program[64], want[4096];
    snprintf(include, sizeof include, "%s/include", dir);
    snprintf(shape_h, sizeof shape_h, "%s/shape.h", include);
    snprintf(unit_h, sizeof unit_h, "%s/unit.h", include);
    snprintf(stream_h, sizeof stream_h, "%s/stream.h", include);
    snprintf(shape, sizeof shape, "%s/shape.chibi", dir);
    snprintf(main_path, sizeof main_path, "%s/main.chibi", dir);
    snprintf(written_c, sizeof written_c, "%s/written.c", dir);
    snprintf(program, sizeof program, "%s/written", dir);
    bool ok = mkdir(include, 0700) == 0 && write_file(include, "unit.h", WRITTEN_UNIT_H) && write_file(include, "shape.h", WRITTEN_SHAPE_H) &&
              write_file(include, "stream.h", WRITTEN_STREAM_H) && write_file(dir, "written.c", WRITTEN_C) && write_file(dir, "main.chibi", WRITTEN_MAIN);

    snprintf(want, sizeof want, WRITTEN_SHAPE, dir);
    ok = ok && drives_to((char *[]){ "chibi", "c-header", "--target", "x86_64-linux", shape_h, NULL }, 0, want, WRITTEN_SHAPE_ERR);
    snprintf(want, sizeof want, WRITTEN_NAMES, dir);
    ok = ok && drives_to((char *[]){ "chibi", "c-header", "WH_ROUND", "wh_point", "--target", "x86_64-linux", shape_h, "wh_side", "WH_LIMIT", NULL }, 0, want, "");
    ok = ok && drives_to((char *[]){ "chibi", "c-header", "--target", "x86_64-linux", shape_h, "wh_log", "wh_area", "WH_NAME", NULL }, 1, "", WRITTEN_REFUSED);
    ok = ok && drives_to((char *[]){ "chibi", "c-header", shape_h, "wh_none", "WH_SHAPE_H", NULL }, 1, "", "chibi: `wh_none` isn't declared\nchibi: `WH_SHAPE_H` is a macro that doesn't stand for a value\n");
    ok = ok && drives_to((char *[]){ "chibi", "c-header", "chibi_missing.h", NULL }, 1, "", "chibi: 'chibi_missing.h' file not found\n");

    Drive d = drive((char *[]){ "chibi", "c-header", "-o", shape, shape_h, stream_h, unit_h, NULL });
    ok = ok && d.status == 0 && d.out_len == 0;
    release(&d);
    ok = ok && drives_to((char *[]){ "chibi", "build", "-o", program, main_path, shape, "--", written_c, NULL }, 0, "", "");
    ok = ok && runs_to((char *[]){ program, NULL }, "7\n49\n66\n8\n56\n324\n", 0, 0);

    static const char *const files[] = { "include/unit.h", "include/shape.h", "include/stream.h", "include", "written.c", "main.chibi", "shape.chibi", "written" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

static bool
damage_entries(const char *entries, off_t size)
{
    glob_t found;
    if (glob(entries, 0, NULL, &found) != 0) {
        return false;
    }

    bool ok = found.gl_pathc != 0;
    for (size_t k = 0; ok && k < found.gl_pathc; k++) {
        int fd = open(found.gl_pathv[k], O_RDWR);
        off_t at = lseek(fd, -2, SEEK_END);
        char byte;
        ok = size ? ftruncate(fd, size) == 0 : pread(fd, &byte, 1, at) == 1 && pwrite(fd, &(char){ (char)(byte ^ 1) }, 1, at) == 1;
        close(fd);
    }
    globfree(&found);
    return ok;
}

static bool
caches_to(const char *dir, const char *want, int clang_runs)
{
    char program[96], log[96];
    snprintf(program, sizeof program, "%s/cached.chibi", dir);
    snprintf(log, sizeof log, "%s/log", dir);
    remove(log);
    bool ok = finishes_as((char *[]){ "chibi", "run", program, NULL }, true, want, 0, 0);

    struct stat s;
    int runs = stat(log, &s) == 0 ? (int)s.st_size / 4 : 0;
    if (runs != clang_runs) {
        fprintf(stderr, "driver test: clang ran %d times, want %d\n", runs, clang_runs);
        ok = false;
    }
    return ok;
}

TEST_CASE(caches_c_imports)
{
    enum { CLOCK_TICK = 20000 };

    char dir[] = "/tmp/chibi-d-XXXXXX";
    REQUIRE(mkdtemp(dir));
    setenv("CC", CHIBI_TEST_CC, 1);
    static const char *const folders[] = { "cache/chibi/c", "cache/chibi", "cache", "bin", "inc", "first" };
    char inside[6][64], entries[96], clang[96], depth[96], paths[160], twice[96], first[96], program[96];
    for (u32 k = 0; k < 6; k++) {
        snprintf(inside[k], sizeof inside[k], "%s/%s", dir, folders[k]);
    }
    snprintf(entries, sizeof entries, "%s/[0-9a-f]*", inside[0]);
    snprintf(clang, sizeof clang, "%s/clang", inside[3]);
    snprintf(depth, sizeof depth, "%s/depth.h", inside[4]);
    snprintf(paths, sizeof paths, "%s:%s", inside[5], inside[4]);
    snprintf(twice, sizeof twice, "%s/twice.chibi", dir);
    snprintf(first, sizeof first, "%s/first.chibi", inside[5]);
    snprintf(program, sizeof program, "%s/twice", dir);
    bool ok = mkdir(inside[3], 0700) == 0 && mkdir(inside[4], 0700) == 0 && mkdir(inside[5], 0700) == 0;

    char *old_path = strdup(getenv("PATH"));
    char *old_cpath = getenv("CPATH") ? strdup(getenv("CPATH")) : NULL;
    size_t cap = 2 * strlen(old_path) + 256;
    char *text = malloc(cap);
    snprintf(text, cap, "#!/bin/sh\necho run >> '%s/log'\nPATH='%s'\nexec clang \"$@\"\n", dir, old_path);
    ok = ok && write_file(inside[3], "clang", text) && chmod(clang, 0700) == 0;
    snprintf(text, cap, "%s:%s", inside[3], old_path);
    setenv("PATH", text, 1);
    setenv("CPATH", paths, 1);
    setenv("XDG_CACHE_HOME", inside[2], 1);
    free(text);

    ok = ok && write_file(dir, "cached.chibi", CACHED) && write_file(inside[4], "cached.h", CACHED_H) && write_file(inside[4], "depth.h", "#define CACHED_DEPTH 10\n");
    usleep(CLOCK_TICK);
    ok = ok && caches_to(dir, "12\n", 2) && caches_to(dir, "12\n", 0);

    ok = ok && write_file(inside[4], "depth.h", "#define CACHED_DEPTH 20\n");
    usleep(CLOCK_TICK);
    ok = ok && caches_to(dir, "22\n", 2) && caches_to(dir, "22\n", 0);

    ok = ok && damage_entries(entries, 0) && caches_to(dir, "22\n", 2) && caches_to(dir, "22\n", 0);
    ok = ok && damage_entries(entries, 10) && caches_to(dir, "22\n", 2) && caches_to(dir, "22\n", 0);

    struct timeval now;
    gettimeofday(&now, NULL);
    now.tv_sec += 3600;
    ok = ok && utimes(depth, (struct timeval[]){ now, now }) == 0 && caches_to(dir, "22\n", 2) && caches_to(dir, "22\n", 2);
    ok = ok && utimes(depth, NULL) == 0;
    usleep(CLOCK_TICK);
    ok = ok && caches_to(dir, "22\n", 2) && caches_to(dir, "22\n", 0);

    ok = ok && write_file(inside[5], "cached.h", CACHED_H) && write_file(inside[5], "depth.h", "#define CACHED_DEPTH 30\n");
    usleep(CLOCK_TICK);
    ok = ok && caches_to(dir, "32\n", 2) && caches_to(dir, "32\n", 0);

    int here = open(".", O_RDONLY);
    ok = ok && chdir(inside[5]) == 0 && write_file(dir, "cached.h", CACHED_H) && write_file(dir, "depth.h", "#define CACHED_DEPTH 40\n");
    usleep(CLOCK_TICK);
    ok = ok && caches_to(dir, "42\n", 2) && caches_to(dir, "42\n", 0);
    ok = ok && write_file(dir, "twice.chibi", CACHED_TWICE) && write_file(inside[5], "first.chibi", CACHED_FIRST);
    ok = ok && drives_to((char *[]){ "chibi", "build", "-o", program, twice, first, NULL }, 0, "", "") && runs_to((char *[]){ program, NULL }, "41 31\n", 0, 0);
    ok = fchdir(here) == 0 && ok;
    close(here);

    setenv("PATH", old_path, 1);
    setenv("XDG_CACHE_HOME", "/dev/null", 1);
    if (old_cpath) {
        setenv("CPATH", old_cpath, 1);
    } else {
        unsetenv("CPATH");
    }
    free(old_path);
    free(old_cpath);

    glob_t left;
    snprintf(entries, sizeof entries, "%s/*", inside[0]);
    if (glob(entries, 0, NULL, &left) == 0) {
        for (size_t k = 0; k < left.gl_pathc; k++) {
            remove(left.gl_pathv[k]);
        }
        globfree(&left);
    }
    static const char *const files[] = { "bin/clang", "inc/cached.h", "inc/depth.h", "first/cached.h", "first/depth.h", "first/first.chibi", "cached.h", "depth.h", "cached.chibi", "twice.chibi", "twice", "log", "cache/chibi/c", "cache/chibi", "cache", "bin", "inc", "first" };
    remove_files(dir, files, sizeof files / sizeof files[0]);
    REQUIRE(ok);
    return true;
}

#endif

TEST_SUITE(driver_tests)
{
#ifdef CHIBI_TEST_CC
    setenv("XDG_CACHE_HOME", "/dev/null", 1);
    RUN_TEST_CASE(builds_programs);
    RUN_TEST_CASE(finds_lists_again);
    RUN_TEST_CASE(shows_numbers_in_traps);
    RUN_TEST_CASE(passes_context);
    RUN_TEST_CASE(keeps_linked_constants);
    RUN_TEST_CASE(runs_own_allocators);
    RUN_TEST_CASE(runs_arenas);
    RUN_TEST_CASE(runs_arenas_unchecked);
    RUN_TEST_CASE(fills_new_memory);
    RUN_TEST_CASE(keeps_own_names);
    RUN_TEST_CASE(points_constants_at_variables);
    RUN_TEST_CASE(points_constants_across_files);
    RUN_TEST_CASE(starts_contexts);
    RUN_TEST_CASE(keeps_columns_in_constants);
    RUN_TEST_CASE(gives_threads_arenas);
    RUN_TEST_CASE(starts_contexts_of_threads);
    RUN_TEST_CASE(moves_arguments_from_c);
    RUN_TEST_CASE(rereads_memory_seen_as_bytes);
    RUN_TEST_CASE(makes_types_from_variables);
    RUN_TEST_CASE(keeps_ends_of_arrays);
    RUN_TEST_CASE(moved_checks_keep_lines);
    RUN_TEST_CASE(builds_top_level_code);
    RUN_TEST_CASE(builds_generated_top_level_code);
    RUN_TEST_CASE(runs_programs);
    RUN_TEST_CASE(runs_exit_handlers);
    RUN_TEST_CASE(names_full_stacks);
    RUN_TEST_CASE(names_callers);
    RUN_TEST_CASE(names_c_calls_that_end_the_compiler);
    RUN_TEST_CASE(calls_math_functions);
    RUN_TEST_CASE(passes_literals);
    RUN_TEST_CASE(passes_functions);
    RUN_TEST_CASE(traps_on_caller_lines);
    RUN_TEST_CASE(keeps_values_over_cold_calls);
    RUN_TEST_CASE(traps_on_constant_writes);
    RUN_TEST_CASE(builds_release_fast);
    RUN_TEST_CASE(names_programs);
    RUN_TEST_CASE(builds_for_target);
    RUN_TEST_CASE(writes_c_for_target);
    RUN_TEST_CASE(links_c);
    RUN_TEST_CASE(shares_variables_with_c);
    RUN_TEST_CASE(reports_compiler_failure);
    RUN_TEST_CASE(reports_errors);
    RUN_TEST_CASE(finds_layouts_to_try);
    RUN_TEST_CASE(counts_what_runs);
    RUN_TEST_CASE(writes_c);
    RUN_TEST_CASE(imports_c_headers);
    RUN_TEST_CASE(inspects_types);
    RUN_TEST_CASE(shows_any_value);
    RUN_TEST_CASE(prints_values);
    RUN_TEST_CASE(names_made_types);
    RUN_TEST_CASE(links_types);
    RUN_TEST_CASE(leaves_with_an_error);
    RUN_TEST_CASE(traces_an_error);
    RUN_TEST_CASE(imports_c_bodies);
    RUN_TEST_CASE(passes_c_chars);
    RUN_TEST_CASE(passes_nil_to_c);
    RUN_TEST_CASE(ends_in_c);
    RUN_TEST_CASE(reads_bracket_attributes);
    RUN_TEST_CASE(leaves_out_altered_enums);
    RUN_TEST_CASE(writes_c_headers);
    RUN_TEST_CASE(caches_c_imports);
#endif
}
