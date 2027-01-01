#define _GNU_SOURCE

#include "../../test/c/jit.h"
#include "../../test/c/lexer.h"
#include "../../test/c/parser.h"
#include "../../test/backend_programs.h"
#include "../../test/ir_reference.h"

#include <assert.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ucontext.h>

typedef struct
{
    Arena arena;
    Lexer lx;
    ParsedFile file;
    Checker c;
    Native n;
} Program;

typedef int64_t I2(void *, int64_t, int64_t);

static _Alignas(16) uint8_t CONTEXT[1024];
static sigjmp_buf trap_jump;
static volatile sig_atomic_t trap_kind;
static u32 agreed, refused, failed, skipped;
static u32 jit_flags;

static const char *const X64_PROGRAMS[] = {
    "fn many_locals(a: int, b: int) -> int {\n"
    "    x1 := a + 1\n"
    "    x2 := b + 2\n"
    "    x3 := a - b\n"
    "    x4 := a + b\n"
    "    x5 := 7\n"
    "    x6 := 0\n"
    "    x7 := 0\n"
    "    for i in 0..b {\n"
    "        x6 += x1 + i\n"
    "        x7 += x2 * i\n"
    "        x5 = x5 + x3 - x4\n"
    "    }\n"
    "    return x1 + x2 + x3 + x4 + x5 + x6 + x7\n"
    "}\n",

    "fn mix(a: int, b: int, c: int, d: int, e: int, f: int, g: int, h: int) -> "
    "int {\n"
    "    return a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + 8 * h\n"
    "}\n"
    "fn many_args(a: int, b: int) -> int {\n"
    "    return mix(a, b, a + b, a - b, 1, 2, b, a) + mix(b, a, 3, 4, 5, 6, 7, "
    "8)\n"
    "}\n"
    "fn loop_calls(a: int, b: int) -> int {\n"
    "    total := 0\n"
    "    for i in 0..b {\n"
    "        total += mix(i, a, b, i, 1, 1, 1, i)\n"
    "    }\n"
    "    return total\n"
    "}\n"
    "fn live_across(a: int, b: int) -> int {\n"
    "    x := a * 3\n"
    "    y := b * 5\n"
    "    z := mix(a, b, 1, 2, 3, 4, 5, 6)\n"
    "    w := mix(b, a, x, y, z, 1, 2, 3)\n"
    "    return x + y + z + w\n"
    "}\n",

    "fn depth(n: int) -> int {\n"
    "    if n <= 0 {\n"
    "        return 0\n"
    "    }\n"
    "    return 1 + depth(n - 1)\n"
    "}\n"
    "fn fib(n: int) -> int {\n"
    "    if n < 2 {\n"
    "        return n\n"
    "    }\n"
    "    return fib(n - 1) + fib(n - 2)\n"
    "}\n"
    "fn recurse(a: int, b: int) -> int {\n"
    "    return depth(b) * 100 + depth(a) + fib(b) * 10000 + fib(a & 15)\n"
    "}\n",

    "fn small_math(a: int, b: int) -> int {\n"
    "    x: i16 = i16(a * 1000)\n"
    "    y: i16 = i16(b * 1000)\n"
    "    z: u8 = u8(b & 255)\n"
    "    w: i32 = i32(a) * i32(b) * 100000\n"
    "    return int(x + y) + int(z *% 3) + int(w)\n"
    "}\n"
    "fn small_wrap(a: int, b: int) -> int {\n"
    "    x: u8 = u8(a & 255)\n"
    "    y: u8 = u8(b & 255)\n"
    "    p: i8 = i8(a & 127) -% i8(b & 127)\n"
    "    return int(x -% y) * 1000 + int(p) + int(x *% y)\n"
    "}\n"
    "fn unsigned32(a: int, b: int) -> int {\n"
    "    x: u32 = u32(a & 0xFFFF)\n"
    "    y: u32 = u32(b & 0xFFFF)\n"
    "    return int(x * y) + int(x - y)\n"
    "}\n"
    "fn u32_mul(a: int, b: int) -> int {\n"
    "    x: u32 = u32(a & 0xFFFFF) * 4096\n"
    "    y: u32 = u32(b & 0xFFF)\n"
    "    return int(x * y)\n"
    "}\n"
    "fn u64_mul(a: int, b: int) -> int {\n"
    "    x: u64 = u64(a & 0xFFFFFFFFFF) * 0x1000000\n"
    "    y: u64 = u64(b & 0xFFFF) * 0x10000000\n"
    "    z := x * y\n"
    "    live := u64(a & 7) + u64(b & 7)\n"
    "    return int(z & 0x7FFFFFFFFFFFFFFF) + int(live * u64(b & 3))\n"
    "}\n"
    "fn mul_pressure(a: int, b: int) -> int {\n"
    "    p := u64(a & 15) + 1\n"
    "    q := u64(b & 15) + 2\n"
    "    r := u64(a & 3) + 3\n"
    "    s := u64(b & 3) + 4\n"
    "    t := (p + q) + (r * s) * (p * q + (q * s) * (r + (p * s)))\n"
    "    return int(t + p * q * r * s)\n"
    "}\n"
    "fn narrowing(a: int, b: int) -> int {\n"
    "    x: i8 = i8(a * 10)\n"
    "    y: u16 = u16(b * 6000)\n"
    "    z: i32 = i32(a * 200000000)\n"
    "    return int(x) + int(y) + int(z)\n"
    "}\n",

    "fn compares(a: int, b: int) -> int {\n"
    "    n := 0\n"
    "    if a < b {\n"
    "        n += 1\n"
    "    }\n"
    "    if a <= b {\n"
    "        n += 2\n"
    "    }\n"
    "    if a > b {\n"
    "        n += 4\n"
    "    }\n"
    "    if a >= b {\n"
    "        n += 8\n"
    "    }\n"
    "    if a == b {\n"
    "        n += 16\n"
    "    }\n"
    "    if a != b {\n"
    "        n += 32\n"
    "    }\n"
    "    p := a < b\n"
    "    q := u32(b & 7) > u32(a & 7)\n"
    "    if p == q {\n"
    "        n += 64\n"
    "    }\n"
    "    if a & 4 == 0 {\n"
    "        n += 128\n"
    "    }\n"
    "    return n\n"
    "}\n"
    "fn value_if(a: int, b: int) -> int {\n"
    "    x := if a > b then a - b else b - a\n"
    "    y := if a == 0 then 100 else if b == 0 then 200 else 300\n"
    "    return x * 1000 + y\n"
    "}\n",

    "fn deep(a: int, b: int) -> int {\n"
    "    return ((a + 1) * (b + 2) + (a + 3) * (b + 4)) * ((a + 5) * (b + 6) + "
    "(a + 7) * (b + 8)) +\n"
    "           ((a - 1) * (b - 2) + (a - 3) * (b - 4)) * ((a - 5) * (b - 6) - "
    "(a - 7) * (b - 8)) +\n"
    "           (((a + b) * (a - b) + (a + 2) * (b + 3)) * ((a + 4) - (b + 5) "
    "* (a + 6)))\n"
    "}\n"
    "fn big_constants(a: int, b: int) -> int {\n"
    "    x := a + 0x123456789\n"
    "    y := b * 0x10000000\n"
    "    z := a & 0xFFFFFFFF00\n"
    "    return x + y - z - 0x7FFFFFFFFFFF\n"
    "}\n",

    "import \"std/mem\"\n"
    "fn pointers(a: int, b: int) -> int {\n"
    "    x := a\n"
    "    y := b\n"
    "    p := &x\n"
    "    q := &y\n"
    "    mem.prefetch(p)\n"
    "    mem.prefetch(q)\n"
    "    p.* = p.* + q.*\n"
    "    q.* = 3\n"
    "    return x * 10 + y\n"
    "}\n"
    "fn nested(a: int, b: int) -> int {\n"
    "    total := 0\n"
    "    outer: for i in 0..b {\n"
    "        for j in 0..a {\n"
    "            if j > i {\n"
    "                continue outer\n"
    "            }\n"
    "            if i + j > 15 {\n"
    "                break outer\n"
    "            }\n"
    "            total += i * j\n"
    "        }\n"
    "    }\n"
    "    return total\n"
    "}\n",
    "fn div64(a: int, b: int) -> int {\n"
    "    x := a *% 0x1234_5678_9ABC_DEF1\n"
    "    q := x / 3 +% x / 7 +% x / 10 +% x / 641 +% x / 1_000_000_007 +% x / 0x1_0000_0001\n"
    "    n := x / -3 +% x / -7 +% x / -16 +% x / 16 +% x / 1 +% x / 2 +% x / 0x4000_0000_0000_0000\n"
    "    r := x % 3 +% x % 16 +% x % -7 +% x % 1_000_000_007 +% x % 1 +% x % 0x1_0000_0000\n"
    "    return q +% n *% 3 +% r *% 5\n"
    "}\n"
    "fn udiv64(a: int, b: int) -> int {\n"
    "    x := bitcast(u64, a *% 0x1234_5678_9ABC_DEF1)\n"
    "    q := x / 3 +% x / 7 +% x / 10 +% x / 641 +% x / 0x8000_0000_0000_0001 +% x / 16\n"
    "    r := x % 3 +% x % 7 +% x % 16 +% x % 1_000_000_007 +% x % 0x1_0000_0000\n"
    "    return bitcast(int, q +% r *% 3 +% x / 0x8000_0000_0000_0000)\n"
    "}\n"
    "fn vdiv64(a: int, b: int) -> int {\n"
    "    x := a *% 0x1234_5678_9ABC_DEF1\n"
    "    return x / b +% x % b *% 7\n"
    "}\n"
    "fn vudiv64(a: int, b: int) -> int {\n"
    "    x := bitcast(u64, a *% 0x1234_5678_9ABC_DEF1)\n"
    "    y := bitcast(u64, b *% 0x10001)\n"
    "    return bitcast(int, x / y +% x % y *% 7)\n"
    "}\n"
    "fn min64(a: int, b: int) -> int {\n"
    "    m := (a & 1) - 0x7FFF_FFFF_FFFF_FFFF - 1\n"
    "    return m / b\n"
    "}\n"
    "fn min64_rem(a: int, b: int) -> int {\n"
    "    m := (a & 1) - 0x7FFF_FFFF_FFFF_FFFF - 1\n"
    "    return m % b\n"
    "}\n"
    "fn minus_one(a: int, b: int) -> int {\n"
    "    m := a - 0x7FFF_FFFF_FFFF_FFFF + 2\n"
    "    return m % -1 +% m / -1\n"
    "}\n"
    "fn minus_one_rem(a: int, b: int) -> int {\n"
    "    m := a - 0x7FFF_FFFF_FFFF_FFFF + 2\n"
    "    return m % -1 +% b\n"
    "}\n"
    "fn div32(a: int, b: int) -> int {\n"
    "    x := i32((a *% 0x1E37_79B9_7F4A_7C15) >> 33)\n"
    "    q := x / 3 +% x / 7 +% x / -7 +% x / 16 +% x / -16 +% x / 641 +% x / 0x4000_0000\n"
    "    r := x % 3 +% x % 16 +% x % -7 +% x % 0x4000_0000 +% x / i32(b | 1) +% x % i32(b | 1)\n"
    "    return int(q +% r *% 3)\n"
    "}\n"
    "fn udiv32(a: int, b: int) -> int {\n"
    "    x := u32((a *% 0x1E37_79B9_7F4A_7C15) & 0xFFFF_FFFF)\n"
    "    q := x / 3 +% x / 7 +% x / 10 +% x / 641 +% x / 0x8000_0001 +% x / 16 +% x / 3_000_000_000\n"
    "    r := x % 3 +% x % 16 +% x % 0x8000_0000 +% x % 3_000_000_000 +% x / u32(b & 0xFF | 1)\n"
    "    return int(q +% r *% 3 +% x % u32(b & 0xFF | 1))\n"
    "}\n"
    "fn vdiv32(a: int, b: int) -> int {\n"
    "    x := i32((a *% 0x1E37_79B9_7F4A_7C15) >> 33)\n"
    "    y := u32((a *% 0x1E37_79B9_7F4A_7C15) & 0xFFFF_FFFF)\n"
    "    return int(x / i32(b)) +% int(x % i32(b)) *% 7 +% int(y / u32(b & 0xFF)) +% int(y % u32(b & 0xFF))\n"
    "}\n"
    "fn min32(a: int, b: int) -> int {\n"
    "    m := i32(a & 1) - 2147483647 - 1\n"
    "    return int(m / i32(b))\n"
    "}\n"
    "fn min32_rem(a: int, b: int) -> int {\n"
    "    m := i32(a & 1) - 2147483647 - 1\n"
    "    return int(m % i32(b))\n"
    "}\n"
    "fn div8(a: int, b: int) -> int {\n"
    "    x := i8(((a *% 37) & 255) - 128)\n"
    "    y := u8((a *% 37) & 255)\n"
    "    q := x / 3 +% x / -3 +% x / 16 +% x / -16 +% x % 7 +% x % 16 +% x % -5 +% x / i8(b | 1)\n"
    "    u := y / 3 +% y / 16 +% y % 10 +% y % 16 +% y / 255 +% y % u8(b & 255 | 1)\n"
    "    return int(q) +% int(u) *% 1000\n"
    "}\n"
    "fn vdiv8(a: int, b: int) -> int {\n"
    "    x := i8(((a *% 37) & 255) - 128)\n"
    "    y := u8((a *% 37) & 255)\n"
    "    return int(x / i8(b)) +% int(x % i8(b)) *% 1000 +% int(y / u8(b & 255)) *% 7\n"
    "}\n"
    "fn div16(a: int, b: int) -> int {\n"
    "    x := i16(((a *% 4099) & 0xFFFF) - 0x8000)\n"
    "    y := u16((a *% 4099) & 0xFFFF)\n"
    "    q := x / 3 +% x / -7 +% x / 256 +% x % 1000 +% x % 256 +% x / i16(b | 1)\n"
    "    u := y / 3 +% y / 7 +% y / 1024 +% y % 1000 +% y % u16(b & 255 | 1)\n"
    "    return int(q) +% int(u) *% 100000\n"
    "}\n",

    "import \"std/bits\"\n"
    "fn shifts64(a: int, b: int) -> int {\n"
    "    x := a *% 0x1234_5678_9ABC_DEF1\n"
    "    u := bitcast(u64, x)\n"
    "    p := x << 3 +% x >> 5 +% x >> 63 +% bitcast(int, u >> 7) +% bitcast(int, u >> 63) +% x << 0\n"
    "    return p +% (x << b) +% (x >> b) +% bitcast(int, u >> b)\n"
    "}\n"
    "fn shifts32(a: int, b: int) -> int {\n"
    "    x := i32((a *% 0x1E37_79B9_7F4A_7C15) >> 33)\n"
    "    u := u32((a *% 0x1E37_79B9_7F4A_7C15) & 0xFFFF_FFFF)\n"
    "    c := u8(b & 31)\n"
    "    p := x << 7 +% x >> 31 +% i32(u >> 9) +% i32(u << 13 >> 14)\n"
    "    return int(p) +% int(x << c) +% int(x >> c) +% int(u >> c) +% int(u << c) +% int(x >> i32(b))\n"
    "}\n"
    "fn shifts8(a: int, b: int) -> int {\n"
    "    x := i8(((a *% 37) & 255) - 128)\n"
    "    y := u8((a *% 37) & 255)\n"
    "    p := int(x << 3) +% int(x >> 7) +% int(y >> 2) +% int(y << 5)\n"
    "    return p +% int(x << b) +% int(x >> b) +% int(y >> b) +% int(y << b)\n"
    "}\n"
    "fn shifts16(a: int, b: int) -> int {\n"
    "    x := i16(((a *% 4099) & 0xFFFF) - 0x8000)\n"
    "    y := u16((a *% 4099) & 0xFFFF)\n"
    "    c := u32(b & 15)\n"
    "    p := int(x << 3) +% int(x >> 15) +% int(y >> 4) +% int(y << 9)\n"
    "    return p +% int(x << c) +% int(y >> c) +% int(x >> c) +% int(y << i16(b))\n"
    "}\n"
    "fn counts64(a: int, b: int) -> int {\n"
    "    x := (a *% 0x1234_5678_9ABC_DEF1) >> u8(b & 63)\n"
    "    u := bitcast(u64, a *% 0x1234_5678_9ABC_DEF1) >> u8(b & 63)\n"
    "    z := (a & 1) - 1\n"
    "    p := bits.trailing_zeros(x) +% bits.leading_zeros(x) *% 100 +% bits.count_ones(x) *% 10000\n"
    "    q := bits.trailing_zeros(u) +% bits.leading_zeros(u) *% 100 +% bits.count_ones(u) *% 10000\n"
    "    r := bits.trailing_zeros(z) +% bits.leading_zeros(z) *% 100 +% bits.count_ones(z) *% 10000\n"
    "    return p +% q *% 1000000 +% r *% 1000000000000\n"
    "}\n"
    "fn counts32(a: int, b: int) -> int {\n"
    "    x := i32((a *% 0x1E37_79B9_7F4A_7C15) >> 33) >> u8(b & 31)\n"
    "    u := u32((a *% 0x1E37_79B9_7F4A_7C15) & 0xFFFF_FFFF) >> u8(b & 31)\n"
    "    z := i32(a & 1) - 1\n"
    "    p := bits.trailing_zeros(x) +% bits.leading_zeros(x) *% 100 +% bits.count_ones(x) *% 10000\n"
    "    q := bits.trailing_zeros(u) +% bits.leading_zeros(u) *% 100 +% bits.count_ones(u) *% 10000\n"
    "    r := bits.trailing_zeros(z) +% bits.leading_zeros(z) *% 100 +% bits.count_ones(z) *% 10000\n"
    "    return p +% q *% 1000000 +% r *% 1000000000000\n"
    "}\n"
    "fn sub_into(a: int, b: int) -> int {\n"
    "    x := a -% (b *% 5)\n"
    "    y := i16(a & 0x7FF) - i16((b & 0x3FF) *% 3)\n"
    "    z := u32(a & 0xFFFF) -% u32((b *% 7) & 0xFFFF)\n"
    "    v := u32(a & 0xFFFF) +% u32(0xFFFFFFF0)\n"
    "    return x +% int(y) *% 1000 +% int(z) *% 1000000 +% int(v)\n"
    "}\n"
    "fn sub_ret(a: int, b: int) -> int {\n"
    "    return a -% (b *% 5)\n"
    "}\n"
    "fn sub_ret16(a: int, b: int) -> int {\n"
    "    return int(i16(a & 0x7FF) - i16((b & 0x3FF) *% 3))\n"
    "}\n"
    "fn counts8(a: int, b: int) -> int {\n"
    "    x := i8(((a *% 37) & 255) - 128) >> u8(b & 7)\n"
    "    y := u8((a *% 37) & 255) >> u8(b & 7)\n"
    "    z := i8(a & 1) - 1\n"
    "    w := i16(((a *% 4099) & 0xFFFF) - 0x8000) >> u8(b & 15)\n"
    "    v := u16((a *% 4099) & 0xFFFF) >> u8(b & 15)\n"
    "    p := bits.trailing_zeros(x) +% bits.leading_zeros(x) *% 100 +% bits.count_ones(x) *% 10000\n"
    "    q := bits.trailing_zeros(y) +% bits.leading_zeros(y) *% 100 +% bits.count_ones(y) *% 10000\n"
    "    r := bits.trailing_zeros(z) +% bits.leading_zeros(z) *% 100 +% bits.count_ones(z) *% 10000\n"
    "    s := bits.trailing_zeros(w) +% bits.leading_zeros(w) *% 100 +% bits.count_ones(w) *% 10000\n"
    "    t := bits.trailing_zeros(v) +% bits.leading_zeros(v) *% 100 +% bits.count_ones(v) *% 10000\n"
    "    return p +% q *% 1000000 +% r *% 1000000000000 +% s *% 7 +% t *% 11\n"
    "}\n",

    "fn farith(a: int, b: int) -> int {\n"
    "    x := f64(a) * 1.5 + 0.25\n"
    "    y := f64(b) - 2.0\n"
    "    w := -x * y + x - y\n"
    "    v := f32(a) * f32(0.75) - f32(b) / f32(3.0)\n"
    "    r := int(w * 100.0) +% int(v * 64.0)\n"
    "    if y != 0.0 {\n"
    "        r +%= int((x / y) * 10.0)\n"
    "    }\n"
    "    return r\n"
    "}\n"
    "fn fpressure(a: int, b: int) -> int {\n"
    "    x := f64(a) + 0.5\n"
    "    y := f64(b) - 1.5\n"
    "    z := x * y\n"
    "    w := x - y\n"
    "    s := x * 1.0 + (y * 2.0 + (z * 3.0 + (w * 4.0 + (x * 5.0 + (y * 6.0 + (z * 7.0 + (w * 8.0 + (x * 9.0 + (y * 10.0 + (z * 11.0 + w * 12.0))))))))))\n"
    "    return int(s * 4.0) +% int(x * 1000.0 + y)\n"
    "}\n"
    "fn fcompare(a: int, b: int) -> int {\n"
    "    x := f64(a) - 2.0\n"
    "    y := f64(b) - 2.0\n"
    "    n := x / y\n"
    "    r := 0\n"
    "    if x < y {\n"
    "        r += 1\n"
    "    }\n"
    "    if x <= y {\n"
    "        r += 2\n"
    "    }\n"
    "    if x > y {\n"
    "        r += 4\n"
    "    }\n"
    "    if x >= y {\n"
    "        r += 8\n"
    "    }\n"
    "    if x == y {\n"
    "        r += 16\n"
    "    }\n"
    "    if x != y {\n"
    "        r += 32\n"
    "    }\n"
    "    if n == n {\n"
    "        r += 64\n"
    "    }\n"
    "    if n != n {\n"
    "        r += 128\n"
    "    }\n"
    "    if n < 1.0 {\n"
    "        r += 256\n"
    "    }\n"
    "    if n >= 1.0 {\n"
    "        r += 512\n"
    "    }\n"
    "    e := n == n\n"
    "    f := n != x\n"
    "    g := x <= y\n"
    "    h := f32(n) == f32(x)\n"
    "    r += 1\n"
    "    if e {\n"
    "        r += 1024\n"
    "    }\n"
    "    if f {\n"
    "        r += 2048\n"
    "    }\n"
    "    if g {\n"
    "        r += 4096\n"
    "    }\n"
    "    if h {\n"
    "        r += 8192\n"
    "    }\n"
    "    return r\n"
    "}\n"
    "fn to_u64(a: int, b: int) -> int {\n"
    "    x := f64(a) * 1.0e18 + 9.0e18\n"
    "    return bitcast(int, u64(x)) +% int(f64(b) * 0.5)\n"
    "}\n"
    "fn from_u64(a: int, b: int) -> int {\n"
    "    u := bitcast(u64, a *% 0x1234_5678_9ABC_DEF1 +% b)\n"
    "    x := f64(u)\n"
    "    y := f32(u)\n"
    "    z := f32(a *% 0x1234_5678_9ABC_DEF1)\n"
    "    return int(x / 1.0e10) +% int(y / f32(1.0e10)) +% int(z / f32(1.0e10))\n"
    "}\n"
    "fn narrow_float(a: int, b: int) -> int {\n"
    "    x := (f64(a) - 2.0) / (f64(b) - 2.0)\n"
    "    s := f32(a) * f32(40.0)\n"
    "    return int(i8(x * 30.0)) +% int(u16(f64(a) * 6000.5)) +% int(i32(s * f32(1.0e7))) +% int(u32(f64(b) * 4.0e8))\n"
    "}\n"
    "fn precisions(a: int, b: int) -> int {\n"
    "    y := f32(f64(a) / 3.0)\n"
    "    z := f64(y) * 3.0\n"
    "    m := bitcast(int, -(f64(a) - f64(a)))\n"
    "    c := bitcast(int, f64(a) * 1.25) +% int(bitcast(i32, f32(b) * f32(0.75)))\n"
    "    back := bitcast(f64, c)\n"
    "    return int(z * 1000.0) +% m +% c +% (if back == back then 1 else 0)\n"
    "}\n"
    "fn sum10(a: f64, b: f64, c: f64, d: f64, e: f64, f: f64, g: f64, h: f64, i: f64, j: f64) -> f64 {\n"
    "    return a + b * 2.0 + c * 3.0 + d * 4.0 + e * 5.0 + f * 6.0 + g * 7.0 + h * 8.0 + i * 9.0 + j * 10.0\n"
    "}\n"
    "fn mixed(n: int, x: f64, m: i32, y: f32, k: int, z: f64, p: int, q: int, r: int, s: int, t: f64) -> f64 {\n"
    "    return f64(n) + x * f64(m) + f64(y) + f64(k) * z + f64(p + q * 2 + r * 3 + s * 4) + t\n"
    "}\n"
    "fn fcalls(a: int, b: int) -> int {\n"
    "    x := f64(a)\n"
    "    y := f64(b)\n"
    "    s := sum10(x, y, x + 1.0, y + 1.0, x * y, x - y, 0.5, 1.5, x / 4.0, y / 8.0)\n"
    "    m := mixed(a, x, i32(b), f32(y), b, s, 1, 2, 3, 4, 0.125)\n"
    "    return int(s * 8.0) +% int(m * 8.0)\n"
    "}\n"
    "fn fpointer(a: int, b: int) -> int {\n"
    "    x := f64(a) * 0.5\n"
    "    y := f32(b) * f32(0.25)\n"
    "    p := &x\n"
    "    q := &y\n"
    "    p.* = p.* * 3.0 + f64(q.*)\n"
    "    q.* = q.* - f32(1.0)\n"
    "    return int(x * 4.0) +% int(y * f32(4.0))\n"
    "}\n"
    "fn floop(a: int, b: int) -> int {\n"
    "    total: f64 = 0.0\n"
    "    for i in 0..(b & 7) {\n"
    "        total += if f64(i) < f64(a) then f64(i) * 0.5 else -0.25\n"
    "    }\n"
    "    return int(total * 4.0)\n"
    "}\n",

    "struct Odd { a: u8, b: u8, c: u8 }\n"
    "fn rezero_words(a: int, b: int) -> int {\n"
    "    t := 0\n"
    "    for k in 0..3 {\n"
    "        s: [7]u8\n"
    "        w: [3]u16\n"
    "        t += int(s[4]) + int(s[5]) * 10 + int(w[2]) * 100 + int(w[1]) * 1000\n"
    "        s[4] = u8(a & 255)\n"
    "        s[5] = u8(b & 255)\n"
    "        w[2] = 7\n"
    "        w[1] = u16(a & 0xFF)\n"
    "    }\n"
    "    return t\n"
    "}\n"
    "fn odd_copies(a: int, b: int) -> int {\n"
    "    x := Odd.{ u8(a & 255), u8(b & 255), 9 }\n"
    "    y := x\n"
    "    y.b +%= 1\n"
    "    z: [5]Odd\n"
    "    z[a & 3] = y\n"
    "    w := z\n"
    "    return int(w[a & 3].a) + int(w[a & 3].b) * 1000 + int(w[4].c) * 1000000 + int(y.c)\n"
    "}\n"
    "fn rows_of_three(a: int, b: int) -> int {\n"
    "    m: [9][3]i16\n"
    "    for i in 0..m.len {\n"
    "        m[i][2] = i16(i) * i16(b & 7)\n"
    "    }\n"
    "    r := m[a]\n"
    "    return int(r[2]) + int(m[8][2]) * 100\n"
    "}\n"
    "fn pick(s: []int, k: int, left: bool) -> []int {\n"
    "    if k > 100 {\n"
    "        return s\n"
    "    }\n"
    "    return if left then s[1..] else s[k..]\n"
    "}\n"
    "fn swapped_halves(a: int, b: int) -> int {\n"
    "    x: [6]int = .[1, 2, 3, 4, 5, 6]\n"
    "    t := pick(x, b & 7, a > 4)\n"
    "    return t[0] * 100 + t.len\n"
    "}\n",

    "import \"std/bits\"\n"
    "fn shift_third(a: int, b: int, c: int) -> int {\n"
    "    return (a >> (b & 7)) + c\n"
    "}\n"
    "fn shift_args(a: int, b: int) -> int {\n"
    "    return shift_third(a, b, a - b) * 3 + shift_third(b, a, 5)\n"
    "}\n"
    "fn wide_third(a: u64, b: u64, c: u64) -> int {\n"
    "    p, o := bits.mul_overflow(a, b)\n"
    "    return int(p >> 40) + (if o then 1000000 else 0) + int(b & 0xFFFF) * 10 + int(c)\n"
    "}\n"
    "fn wide_args(a: int, b: int) -> int {\n"
    "    return wide_third(bitcast(u64, a) *% 0x1234567, bitcast(u64, b), u64(a & 255))\n"
    "}\n",

    "fn wide_div(a: int, b: int) -> int {\n"
    "    x := (i128(a) << 70) +% i128(b) * 12345\n"
    "    y := (i128(b | 1) << 66) +% 7\n"
    "    q := x / y\n"
    "    r := x % y\n"
    "    u := u128(bitcast(u64, a)) << 80 | 99\n"
    "    v := (u128(bitcast(u64, b) | 1) << 65) | 5\n"
    "    return int(q) *% 1000 +% int(r & 0xFFFF) +% int(u64((u / v) & 0xFFFF)) *% 7 +% int(u64((u % v) >> 64 & 0xFF))\n"
    "}\n"
    "fn pair_wide(s: []int, x: u128, y: u128, k: int) -> int {\n"
    "    return s.len +% s[1] +% int(u64(x & 0xFF)) *% 10 +% int(u64(y >> 64) & 0xFF) *% 100 +% int(u64(y & 0xFFFF)) *% 7 +% k *% 1000\n"
    "}\n"
    "fn pair_wide_call(a: int, b: int) -> int {\n"
    "    t := int.[a +% 11, b +% 22, 3]\n"
    "    return pair_wide(t[0..], u128(bitcast(u64, a)) | 7, u128(bitcast(u64, b) *% 3) << 64 | 5, a +% b)\n"
    "}\n",
};

static void
on_trap(int sig, siginfo_t *info, void *context)
{
    (void)info;
    ucontext_t *uc = context;
    const u8 *pc = (const u8 *)(uintptr_t)uc->uc_mcontext.gregs[REG_RIP];
    bool ud1 = sig == SIGILL && pc[0] == 0x0F && pc[1] == 0xB9 && pc[2] == 0x40;
    trap_kind = ud1 ? pc[3] : 100 + sig;
    siglongjmp(trap_jump, 1);
}

static void
catch_traps(void)
{
    struct sigaction sa = { 0 };
    sa.sa_sigaction = on_trap;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGILL, &sa, NULL);
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
}

static void
fill_context(const Program *p)
{
    const Checker *c = &p->c;
    if (c->context) {
        size_t size = check_type_size(c, c->decls.type[c->context + 1]);
        assert(size <= sizeof CONTEXT);
        memcpy(CONTEXT, p->n.data + c->decls.value[c->context + 1], size);
    }
}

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

static bool
check_text(Program *p, const char *text)
{
    *p = (Program){ 0 };
    size_t len = strlen(text);
    arena_init(&p->arena);
    lexer_init(&p->lx, &p->arena, len);
    char *src = arena_alloc(&p->arena, len + LEXER_SOURCE_PADDING);
    memset(src, 0, len + LEXER_SOURCE_PADDING);
    memcpy(src, text, len);

    Tokens tokens = lexer_alloc_tokens(&p->arena, len);
    int ntokens = lexer_tokenize(&p->lx, src, tokens);
    if (ntokens <= 0) {
        return false;
    }
    Nodes nodes = parser_alloc_nodes(&p->arena, ntokens);
    Parser parser;
    int count = parser_parse(&parser, tokens, ntokens, nodes);
    if (count < 0 || parser.error) {
        return false;
    }
    p->file = (ParsedFile){ "a",   src,        tokens,
                            nodes, (u32)count, (u32)parser.top_count,
                            false, !parser.dollar_params, parser.growable, parser.names, false, false, parser.imports, 0, 0, 0, NULL, 0, 0 };
    check_init(&p->c, &p->lx.names, &p->file, 1);
    check_package(&p->c);
    return p->c.diags.len == 0;
}

static void
release_program(Program *p)
{
    native_free(&p->n);
    check_free(&p->c);
    arena_free(&p->arena);
}

static bool
takes_two_ints(const Checker *c, const IrFunc *fn)
{
    const IrSlot *slots = c->ir.code.slots.ptr + fn->first_slot;
    u32 ret = (u32)c->types.arg1[c->decls.type[fn->decl]];
    return fn->nparams == 2 && slots[0].type == TYPE_ID_I64 &&
           slots[1].type == TYPE_ID_I64 && ret == TYPE_ID_I64;
}

static bool
agree_on_grid(Program *p, const char *label, bool verbose)
{
    fill_context(p);
    IrReference ref;
    ir_reference_init(&ref, &p->c);
    bool ok = true;
    u32 tested = 0;
    for (u32 f = 0; ok && f < p->c.ir.funcs.len; f++) {
        const IrFunc *fn = &p->c.ir.funcs.ptr[f];
        if (!takes_two_ints(&p->c, fn)) {
            continue;
        }
        I2 *native = (I2 *)native_entry(&p->n, fn->decl);
        tested++;
        for (int64_t a = -3; ok && a <= 14; a++) {
            for (int64_t x = -3; ok && x <= 12; x++) {
                int64_t y = a < 14 ? a : INT64_MIN;
                u64 slots[2] = { (u64)y, (u64)x };
                u64 want = 0;
                int64_t got = 0;
                int want_trap = ir_reference_run(&ref, fn->decl, slots, &want);
                int got_trap = call_i2(native, y, x, &got);
                ok = want_trap == got_trap && (want_trap || (int64_t)want == got);
                if (!ok) {
                    Name n = names_get(&p->lx.names, p->c.decls.name[fn->decl]);
                    printf(
                        "FAIL %s: %.*s(%lld, %lld): reference %lld (trap %d), "
                        "x86-64 %lld (trap %d)\n",
                        label,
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
    if (ok && verbose) {
        printf("ok   %s: %u functions\n", label, tested);
    }
    agreed += ok ? tested : 0;
    failed += !ok;
    return ok;
}

static bool
run_text(const char *text, const char *label, bool verbose)
{
    Program p;
    if (!check_text(&p, text)) {
        release_program(&p);
        skipped++;
        return false;
    }
    if (!jit_compile(&p.n, &p.c, CONVENTION_HOST, jit_flags)) {
        if (verbose) {
            printf("no   %s: %s\n", label, p.n.error);
        }
        release_program(&p);
        return false;
    }
    agree_on_grid(&p, label, verbose);
    release_program(&p);
    return true;
}

static void
run_functions(const char *text, const char *label)
{
    size_t len = strlen(text);
    char *one = malloc(2 * len + 1);
    const char *first = strncmp(text, "fn ", 3) == 0 ? text : strstr(text, "\nfn ");
    size_t prelude = first ? (size_t)(first - text) + (first != text) : 0;
    memcpy(one, text, prelude);
    const char *at = text + prelude;
    u32 k = 0;
    while ((at = strstr(at, "fn ")) != NULL) {
        if (at != text && at[-1] != '\n') {
            at += 3;
            continue;
        }
        const char *end = strstr(at, "\n}\n");
        if (!end) {
            break;
        }
        end += 3;
        memcpy(one + prelude, at, (size_t)(end - at));
        one[prelude + (size_t)(end - at)] = 0;
        char name[128];
        snprintf(name, sizeof name, "%s.%u", label, k++);
        Program p;
        if (check_text(&p, one)) {
            if (jit_compile(&p.n, &p.c, CONVENTION_HOST, jit_flags)) {
                agree_on_grid(&p, name, false);
            } else {
                refused++;
            }
        }
        release_program(&p);
        at = end;
    }
    free(one);
}

static void
run_all(bool verbose)
{
    for (u32 k = 0; k < NBACKEND_PROGRAMS; k++) {
        char label[32];
        snprintf(label, sizeof label, "program %u", k);
        if (!run_text(BACKEND_PROGRAMS[k], label, verbose)) {
            run_functions(BACKEND_PROGRAMS[k], label);
        }
    }
    for (u32 k = 0; k < sizeof X64_PROGRAMS / sizeof X64_PROGRAMS[0]; k++) {
        char label[32];
        snprintf(label, sizeof label, "x64 program %u", k);
        if (!run_text(X64_PROGRAMS[k], label, verbose)) {
            failed++;
        }
    }
}

int
main(int argc, char **argv)
{
    bool verbose = argc > 1 && strcmp(argv[1], "-v") == 0;
    catch_traps();
    u32 features = cpu_features();
    u32 total_failed = 0;
    for (u32 pass = 0; pass < 2; pass++) {
        jit_flags = pass == 0 ? JIT_BASELINE : 0;
        agreed = failed = refused = skipped = 0;
        run_all(verbose);
        char names[64] = "x86-64-v2";
        if (pass == 1) {
            snprintf(names, sizeof names, "x86-64-v2%s%s%s%s", features & CPU_BMI1 ? " BMI1" : "",
                     features & CPU_BMI2 ? " BMI2" : "", features & CPU_LZCNT ? " LZCNT" : "",
                     features & CPU_AVX ? " AVX" : "");
        }
        printf(
            "x64 check (%s): %u functions agree with the reference, %u failed, "
            "%u refused, %u skipped\n",
            names,
            agreed,
            failed,
            refused,
            skipped
        );
        total_failed += failed;
    }
    return total_failed != 0;
}
