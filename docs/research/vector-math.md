# Vector math for games, and loops without overlap checks

Options for the owner, written 2026-12-22 for the roadmap's step "Float vectors and `noalias`". Decided 2026-12-28: the operators work on arrays and on structs of numbers (section 3, option C), since later that day only on structs with fields named `x y z w` or `r g b a`, and the math functions need no import (section 4, option C). `noalias` stays out, and `@soa` needs no promise in its place, only a setting of GCC (section 5). The operators, the components and the conversions (section 8), the math functions (section 9) and that setting were built the same day. Loops that reach an array or a number through a pointer got faster on 2026-12-29 (section 11). The same day `simd.lt`, its siblings and `simd.select` came to every array of numbers, and `chibi run` got vector registers for floats (section 10) and smaller code for fields of local structs (section 12). Section 2 holds the measurements, which changed what this step should be.

## 1. What is decided, and what works today

Decided, from [../decisions.md](../decisions.md):
- Vectors are arrays, and operators work lane by lane on arrays of numbers (2026-11-23). A number beside an array stands for every lane.
- `==` and `!=` on two arrays give one `bool`, and a matrix `[C, R]f32` is column-major (2026-11-10).
- `T(x)` converts between a struct and an array whose fields match in order, as in `b2Vec2(v)` and `[2]f32(p)` (2026-11-10).

[adopt-or-settle.md](adopt-or-settle.md) 2.14 recommended element-wise `+`, `-`, `*` and `/` on every fixed array of numbers, and the swizzles `.xyzw` and `.rgba` on arrays of up to four. The owner agreed to "Odin-style array programming and swizzles" for old Chibi (2026-10-20), and hasn't been asked about them for the current language.

Probed at cd3779f, before section 8 was built, on `x` of the named type:

| Code | Then |
|---|---|
| `x *% 3`, `x & 7`, `x >> 1` on `[4]i32`, `[16]u8` and the other 16-byte and 64-byte arrays of integers | works, lane by lane |
| `x + 1` on `[4]i32` | "supports only the wrapping `+%`, `-%` and `*%` so far" |
| `x / 2` on `[4]i32` | "`[4]i32` doesn't support `/`" |
| `x +% 1` on `[3]u32` | "the checker doesn't support this yet" |
| `x * 2.0`, `-x`, `x == x` on `[4]f32` or `[2]f32` | "the checker doesn't support this yet" |
| `[4]f32(x)` of a `[4]i32` | "the checker doesn't support this yet" |
| `[2]f32(w)` and `W(v)` with `struct W { x: f32, y: f32 }` | "expected a value" |
| `x.x` on `[2]f32` | "`[2]f32` has no member `x`" |

## 2. What the game's loops need

The roadmap gave this step two reasons: the game's film pass, whose loops GCC didn't vectorize without a compiler flag, and math code. The measurements say that the first was a setting of the C compiler, and that float vectors are worth building for the second. All on a Ryzen 9 9900X, one core, release-fast.

### 2.1 The film pass

cel-shooter's film pass softens, grades and grains a 960×720 frame. Milliseconds per frame, same picture in every row:

| C compiler's settings | GCC 16 | clang 22 |
|---|---|---|
| `-O2`, as `chibi build` ran it until today | 14.2 | 5.8 |
| plus overlap checks before a loop | 6.1 | 5.8 |
| plus the instructions of x86-64-v2 | **4.6** | **3.9** |
| x86-64-v3 (AVX2) in place of v2 | 3.5 | 2.7 |

With GCC 13.3 in an Ubuntu 24.04 container the first row is 14.4 and the bold one 5.0. The whole game, 20 simulated seconds without a window, takes 5.0 s in place of 7.1 s with the flag its Makefile already passes, and 18.2 s without it.

GCC vectorizes at `-O2` only where it needs no check at run time ("very-cheap" in [its options](https://gcc.gnu.org/onlinedocs/gcc/Optimize-Options.html)). When a loop reads one array and writes another, GCC has to test first that the two don't overlap, so it left those loops alone. `-O3` allows the test and gives the same 6.0 ms, but takes 26% longer on the compiler's own C, where the one setting takes 0.1% longer.

Built 2026-12-22, with the bold row as the result:
- The C that chibi writes asks GCC for `vect-cost-model=dynamic`, `no-trapping-math` and `fp-contract=off`, in a pragma, so C from `chibi c` gets them too. The first allows the overlap test. The second lets GCC compute both sides of a choice between floats, without which `if v < 0.0 then 0.0 else …` keeps a loop scalar: a loop that clamps 2,880 floats went from 0.34 to 0.07 ns per element. The third keeps `a * b + c` two operations on every CPU. Clang does the first two at `-O2`, and C's own pragma already gave it the third.
- `chibi build` passes `-march=x86-64-v2` on x86-64. `chibi run` and the compiler itself already need it. [Steam's survey](https://store.steampowered.com/hwsurvey/) of November 2026 finds SSE4.2 on 97.84% of its machines and SSE2 on 97.96%, so about one x86-64 machine in 800 lacks it, and AVX2, which v3 needs, on 95.32%. A flag after `--` overrides it: `chibi build game.chibi -- -march=x86-64-v3`.

### 2.2 What a no-overlap promise adds

With the checks allowed, a promise saves only the check. The film pass with a promise on each of its 20 inner loops, in ms per frame: GCC 5.99 to 5.98, clang 5.80 to 5.40. Four small loops, by the length of a row:

| Row length | GCC | clang |
|---|---|---|
| 8 to 24 elements | 1.2 to 1.4 times as fast | up to 3 times |
| 100 and more | 0 to 20% faster | 0 to 20% faster |

Before today's setting a promise made GCC's loops 2 to 3.7 times as fast, which is what cel-shooter's gap 14 saw.

A `noalias` on parameters, as the roadmap planned it, wouldn't reach the film pass anyway: its row pointers are locals, loaded from fields.

### 2.3 Hand-written lanes against a plain loop

The antialiased edge of a disc takes a square root, a clamp and a blend per pixel. Nanoseconds per pixel:

| | GCC, v2 | GCC, v3 | clang, v2 | clang, v3 |
|---|---|---|---|---|
| as cel-shooter writes it, with C's `sqrtf` and an `if` around the blend | 3.1 | 3.1 | 1.36 | 0.58 |
| the same with a square root that GCC recognizes | 2.9 | 0.58 | 1.36 | 0.58 |
| and without the `if` | 1.47 | 0.73 | 1.12 | 0.56 |
| four lanes written by hand, in C's vector types | 1.34 | 1.32 | 1.10 | 1.08 |

Lanes written by hand gain 2% to 9% over the best plain loop at v2, and take about twice as long as it at v3, where the C compiler runs eight lanes and the hand-written code still four. What the game's loop lacks is a square root that GCC recognizes: chibi calls C's `sqrtf` through a symbol name, which clang looks through and GCC doesn't.

So float vectors won't make the film pass faster. They make the rest of the game shorter.

## 3. Question 1: which arrays take the operators

cel-shooter's `game.chibi` keeps every position as two numbers. 15 of its 35 functions take an `x` and a `y`. The one that draws a segment of a digit starts like this:

```
fn fill_segment(dst: *Image, ax: f32, ay: f32, bx: f32, by: f32, half: f32, inset: f32, …) {
    dx := bx - ax
    dy := by - ay
    len := sqrtf(dx * dx + dy * dy)
    ux := dx / len
    uy := dy / len
    nx := -uy * half
    ny := ux * half
    near := inset + half
    far := len - inset - half
    pts: [12]f32 = .[ax + ux * inset, ay + uy * inset, ax + ux * near + nx, ay + uy * near + ny,
        ax + ux * far + nx, ay + uy * far + ny, ax + ux * (len - inset), ay + uy * (len - inset),
        ax + ux * far - nx, ay + uy * far - ny, ax + ux * near - nx, ay + uy * near - ny]
```

With operators and components on `[2]f32` it becomes:

```
fn fill_segment(dst: *Image, a: [2]f32, b: [2]f32, half: f32, inset: f32, …) {
    along := math.normalize(b - a)
    side := f32.[-along.y, along.x] * half
    tip := along * inset
    near := along * (inset + half)
    pts: [6][2]f32 = .[a + tip, a + near + side, b - near + side, b - tip, b - near - side, a + near - side]
```

| Option | Arrays | `fill_segment` above | Cost |
|---|---|---|---|
| A | `[4]f32`, `[2]f64`, `[16]f32` and `[8]f64`, which fill a register, as the roadmap words it | stays as it is, or carries two unused lanes per point | the smallest change; `[2]f32` and `[3]f32` stay refused |
| **B** | every one-dimensional array of numbers, of any length | as rewritten | short arrays need padding rules in each backend, long ones a loop |
| C | B, and structs whose fields are all one number type, such as `b2Vec2` or `SDL_FPoint` | as rewritten, also for C libraries' own types | `struct Money { cents: int }` would multiply by itself without an error |

**Decided 2026-12-28: C.** Owner: "I would prefer to just support C right away." I had recommended B first, with C to follow later. `[2]f32(p)` and `b2Vec2(v)`, decided on 2026-11-10, still convert between the two.

**Narrowed the same day.** Owner, on `Money` and raylib's `Matrix`: "Do you think this is correct? I'm worried it may be bugprone." It was. Claude searched 16 C headers that games use, from raylib and SDL3 to Box2D and flecs, and found 152 structs whose fields are all one number type. 21 of them name their fields `x y z w` or `r g b a`, in that order, and all but one of those are vectors or colors. The other 131 are dates, versions, handles, rectangles, rotations and counters, where an operator compiled and gave nonsense: `date * 2` on an `SDL_DateTime` gave month 24 of the year 4052, and multiplying two of Box2D's quarter turns gave a quarter turn.

So a struct takes operators and math functions if its fields have one number type and are the first two, three or four of `x y z w` or of `r g b a`. Every struct of numbers keeps `==`, `!=` and the conversions, and the error names the way around: "`Rect` doesn't support `*`, because its fields aren't named `x y z w` or `r g b a`; use its fields, or convert it to `[4]f32`". `Rect([4]f32(r) * 0.5)` scales a rectangle. Letting more structs in later breaks no program, while letting fewer in would.

Arrays get components, as 2.14 recommended:
- `.x`, `.y`, `.z`, `.w` name the first four elements of an array of up to four numbers, and `.r`, `.g`, `.b`, `.a` name the same four. `v.x` is `v[0]`: it can be assigned and its address can be taken.
- Several letters of one set give an array: `v.xy`, `c.bgr`, `v.xxxx`. A set of different letters can be assigned: `v.xy = p` and `v.xy += d`. `v.xx = p` is an error, because it writes one element twice.

A two-dimensional `[4, 4]f32` stays outside this step. Its operators wait for the matrix questions on the roadmap's list of decided but unbuilt features.

## 4. Question 2: the math functions

A program calls C's `sqrtf` today, through an `extern fn` or `import "math.h"`. That works for one number, costs a call where the CPU has an instruction, and doesn't take an array.

| Option | How it reads | For | Against |
|---|---|---|---|
| A. Lane functions in `std/simd`, C's `math.h` for numbers | `simd.sqrt(v)`, `c.sqrtf(x)` | smallest | two names for one operation; `simd.min(a.x, b.x)` for a plain number reads oddly |
| **B. A package `std/math`** whose functions take a number or an array of them | `math.sqrt(x)`, `math.sqrt(v)`, `math.clamp(v, 0.0, 1.0)` | one name for each operation, as in WGSL and Odin's `core:math/linalg` | a new package to name and keep |
| C. Names without an import | `sqrt(x)`, `min(a, b)` | shortest | `min`, `max`, `dot` and `step` are names that programs use for their own things, and the builtins moved into packages for that reason on 2026-11-23 |

**Decided 2026-12-28: C.** Owner: "I think I prefer C actually. Is there a downside to doing it this way without the package / namespace?" I had recommended B. The downsides, with the rules of 2026-11-11 and 2026-11-12:

| In a program | What happens |
|---|---|
| A function of the same name, as `distance(a, b)` of two colors in cel-shooter's tools | It comes first. chibi's `distance` takes only the calls that it doesn't fit |
| A local of the same name | `length := length(v)` works. After that line `length` is the number, and `w.length()` still reaches the function |
| chibi adds a name later | Nothing breaks, because the program's own comes first |
| Reading `distance(a, b)` | The call doesn't show whether `distance` is the program's or chibi's |

The names stop at those that shader languages have built in, 33 functions and two constants. Everything beyond them goes into packages, and `bits.count_ones` and `simd.lookup` stay where they are. In return `(b - a).length()` and `v.normalize()` work in every file without an import. The compiler's 43 files have about 50 locals, parameters and fields with these names, and cel-shooter has one function with such a name, `distance`.

The names are [WGSL's](https://www.w3.org/TR/WGSL/) in chibi's spelling, because chibi will write shaders one day and one set of names then works in both. One differs since 2026-12-29: WGSL's `mix` is `lerp` in chibi (owner: "Yes", to "Do you want `lerp` instead?"). `mix` is the word of GLSL and WGSL alone. [HLSL](https://learn.microsoft.com/en-us/windows/win32/direct3dhlsl/dx-graphics-hlsl-lerp), Unity, Unreal, Godot, raylib and Odin say `lerp`, and cel-shooter has a hash named `mix`.

- per lane: `abs`, `sign`, `min`, `max`, `clamp`, `saturate`, `floor`, `ceil`, `round`, `trunc`, `fract`, `lerp`, `step`, `smoothstep`, `sqrt`, `inverse_sqrt`, `pow`, `exp`, `exp2`, `log`, `log2`, `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `atan2`;
- on a whole vector: `dot`, `cross`, `length`, `distance`, `normalize`;
- constants: `PI` and `TAU`.

`sqrt`, `abs`, `min`, `max`, `floor`, `ceil` and `trunc` become one to three instructions in every backend. Most of the others are one line of chibi each, such as `lerp`: `a + (b - a) * t`. `sin`, `cos`, `exp`, `log`, `pow` and their kin call the C library, one lane at a time, so their last digits can differ between Linux and macOS. A game that replays inputs on another system needs its own versions, and they can take these names' place later.

Section 9 has the rules as built.

## 5. Question 3: `noalias`

`noalias` tells the C compiler that two pointers never reach the same memory, so it can vectorize without a check. The word was planned for the film pass, which no longer needs it (section 2).

| Option | How it reads | For | Against |
|---|---|---|---|
| A. On pointer parameters, as the roadmap says | `fn soften(noalias dst: [*]u8, src: [*]u8, n: int)` | C's `restrict` and Zig's `noalias`, known to C programmers | doesn't reach pointers loaded from fields; a wrong promise is undefined behavior, and nothing can check it for a `[*]T`, which has no length |
| **B. Leave it out** until a measured loop needs it | | no way to write a wrong promise; the check costs little on long rows | rows under about 30 elements keep their check: up to 3 times slower with clang |
| C. On a loop | `@noalias for x in 0..n { … }` | reaches every pointer in the loop, as GCC's `#pragma GCC ivdep` does | the same undefined behavior |

**I recommend B.** Slices could later get a promise that checked builds verify, since a slice knows its length: two slice parameters that overlap would trap. That is the form I would propose if a loop needs one.

**`@soa` needs no promise either** (measured and built 2026-12-28). A loop over particles stored as `@soa` touches one array for each field. GCC gives up above 10 overlap checks, and a loop that updates 6 of 8 fields needs 27, so it did one particle at a time. `chibi build` now lets GCC make 100 checks, with `--param=vect-max-version-for-alias-checks=100`; clang ignores the flag and has a limit of its own. Nanoseconds per particle:

| Particles | 4 | 8 | 24 | 100 | 1,000 | 10,000 |
|---|---|---|---|---|---|---|
| GCC 16, before | 1.86 | 1.44 | 1.11 | 0.99 | 0.96 | 0.98 |
| **GCC 16, now** | 2.45 | 1.37 | 0.63 | 0.34 | 0.27 | 0.27 |
| GCC 16 with a promise | 0.78 | 0.64 | 0.35 | 0.24 | 0.24 | 0.23 |
| clang 22 | 1.89 | 1.44 | 1.10 | 0.86 | 0.31 | 0.27 |
| clang 22 with a promise | 0.76 | 0.60 | 0.36 | 0.25 | 0.23 | 0.23 |

- A promise would save little beyond that: per loop over 100 particles 10 ns with GCC and 60 with clang, and 15% of the time over 10,000. I had proposed that chibi makes it by itself, since the arrays inside one `@soa` value never overlap. C can't say just that. `restrict` also forbids reaching the same array through a second slice, which chibi allows. Clang's `__builtin_assume_separate_storage` says that the arrays come from separate allocations, and an `@soa [..]T` holds them all in one.
- The checks cost up to 9 ns before a loop. In the worst case tried, 4 rows with 14 written fields, the loop takes 30 ns in place of 10; from about 12 rows on it gains. The film pass of section 2 and the compiler's own C come out the same with and without the flag.
- GCC doesn't take this setting in a pragma, so whoever compiles the output of `chibi c` with GCC passes the flag there.

**A loop that reaches its array through a pointer** was slow until 2026-12-29. With `w: *World`, `for i in 0..w.parts.len { w.parts[i].x += w.parts[i].vx * dt }` and the other five fields took 1.46 ns per particle with GCC, 0.94 with clang and 3.98 in `chibi run`. For all the C compiler knows, each write may change the pointers inside `w`, so it read them again for every particle. chibi now reads them once, before the loop (section 11). The loop takes 0.25, 0.29 and 1.95 ns, as if a slice had been taken first with `ps := w.parts[0..]`.

C written by hand takes 0.27 ns without that, because C assumes that writing a `float` never changes a pointer. With `-fno-strict-aliasing`, which turns that rule off, it takes 1.55. The rule makes some allocators and other code that reuses memory undefined behavior, and by posts in their forums [Rust](https://users.rust-lang.org/t/are-there-type-based-strict-aliasing-rules-that-unsafe-code-must-follow/71328), [Zig](https://ziggit.dev/t/zig-compilers-behavior-in-regards-to-strict-aliasing/8659) and [Odin](https://forum.odin-lang.org/t/is-type-punning-safe-in-odin/2093) do without it. So does chibi, but for the pointers that such a loop reads.

Odin has `#no_alias` for parameters. GitHub's search finds it in four files of its library: three in the runtime, on the header of a map or a dynamic array ([core_builtin.odin](https://github.com/odin-lang/Odin/blob/master/base/runtime/core_builtin.odin), [core_builtin_soa.odin](https://github.com/odin-lang/Odin/blob/master/base/runtime/core_builtin_soa.odin), [dynamic_map_internal.odin](https://github.com/odin-lang/Odin/blob/master/base/runtime/dynamic_map_internal.odin)), and one Linux call. Its math and image packages do without.

## 6. Smaller choices

Each is an ordinary choice for you to change:
- `+`, `-`, `*`, `/` and unary `-` lane by lane, with `+=` and its kin. On integers they check each lane as they check a number, so an overflow or a division by zero in any lane traps in checked builds. `%` works on integers only. Integer division runs one lane at a time, because neither SSE nor NEON has the instruction.
- Both sides have the same type, or one is a number that converts to the lanes' type: `v * 2.0`, `2.0 * v`.
- `==` and `!=` give one `bool`, as decided. `<` on arrays is an error that names `simd.lt`.
- `simd.lt(a, b)` and its siblings on `[4]f32` give a `[4]u32` whose lanes are all ones or all zeros, as they do for integers, and `simd.select(mask, a, b)` takes `a`'s lane where the mask is set (section 10).
- `[4]f32(v)` converts each lane, with the checks that `f32(x)` has.
- Each function means what WGSL's function of that name means. `min(a, b)` is `if b < a then b else a`, one instruction on x86-64, so it gives `a` when either is a NaN. `round` takes halves to the even number, as WGSL, C# and [Unity](https://docs.unity3d.com/ScriptReference/Mathf.Round.html) do, also in one instruction, while C's `roundf` takes them away from zero: `round(2.5)` is 2, and `floor(x + 0.5)` always rounds up.
- No fused multiply-add. x86-64-v2 has no instruction for it, and C's `fmaf` then computes it in software, many times slower than `a * b + c`.
- Layout doesn't change: `[3]f32` stays 12 bytes with 4-byte alignment. In registers it takes four lanes, and the unused one never traps.

The refactor that follows each feature finds little here, because the compiler has almost no float code. cel-shooter's gaps 2 and 14 can close after this step.

## 7. Prior art

| | Operators on | Components | Comparison gives | Math on vectors |
|---|---|---|---|---|
| [Odin](https://odin-lang.org/docs/overview/#array-programming) | any fixed array of numbers, and a scalar beside one | `xyzw`, `rgba` on arrays of up to 4 ([swizzles](https://odin-lang.org/docs/overview/#swizzle-operations)) | one `bool` for `==` | `linalg.min`, `clamp`, `sqrt`, `floor` and `lerp` take a number or an array ([extended.odin](https://github.com/odin-lang/Odin/blob/master/core/math/linalg/extended.odin)) |
| [Zig](https://ziglang.org/documentation/master/#Vectors) | `@Vector(n, T)`, a type apart from arrays; no scalar beside a vector | none | a vector of `bool` | `@min`, `@sqrt` and the other builtins take either |
| [C3](https://c3-lang.org/language-common/vectors/) | vector types `float[<4>]`; a scalar widens | `xyzw`, `rgba`, and `b.xy = b.zw` | methods such as `.comp_lt(other)` | methods such as `.dot(other)`, `.length()` and `.lerp(other, t)` |
| [WGSL](https://www.w3.org/TR/WGSL/) | `vec2` to `vec4` and matrices | `xyzw`, `rgba`, never mixed; assigning several needs an extension | a vector of `bool` | each per-lane function takes a scalar or a vector |

What chibi takes: Odin's rule for arrays, WGSL's names and its rule against mixing `xy` with `rg`, C3's assignment to several components. What it leaves out: Zig's separate vector type, which the 2026-11-23 decision already ruled out, and Odin's matrix type.

## 8. The operators, as built 2026-12-28

`src/lanes.chibi` holds them. These are the rules that section 3 left open, each an ordinary choice for you to change:

- **Numbers.** A number beside an array or a struct stands for every element, on either side: `2.0 * v`, `1 << v`, `v += 1`, `v == 0.0`. It also fills an array where one is expected: `x: [3]f32 = 0.0`, and `big = 0.0` clears an array of any length in place. It fills a struct that takes operators only when written as `Vec2(0.5)`, because `draw(1.0)` for a parameter that is a `Vec2` is more likely a forgotten argument.
- **Types.** Two arrays or structs need the same type, so a `[2]f32` and a `Vec2` don't add, just as two structs with the same fields don't mix elsewhere. `%`, the bitwise operators and shifts need integers. A shift's count is one number or an array like the left side.
- **Comparisons.** `==` and `!=` give one `bool`, also for arrays of `bool`s, enums and pointers, and for structs of numbers with any field names. `<` and its kin are errors that name `simd.lt` and its kin (section 10).
- **Literals.** A literal beside an operand takes that operand's type: `p + .{ 1.0, 2.0 }`, `v in .{ .[0, 0], .[1, 1] }`. Two literals beside each other take the type expected around them, as in `a: Vec2 = .{ 1.0, 2.0 } * 2.0`.
- **Conversions.** `[3]f32(k)` converts each element of a `[3]i32`, with the checks that `f32(x)` has. `Vec2(v)`, `[2]f32(p)` and `b2Vec2(p)` copy numbers of one type in order, whatever the fields are called. Between structs of different number types there is no conversion, as decided on 2026-11-10.
- **Components.** `v.x`, `v.xy` and `v.yz` are places in memory: they can be assigned and have an address. `v.zx` and `v.xxxx` are copies when read, and `v.zx = p` writes each one. All of them are read before the first is written, so `v.yx = v.xy` swaps. An array of five or more numbers has no components.
- **Constants.** All of it also works in a constant at the top level: `const ROOM: [SIZE.x * SIZE.y]u8 = 7`.
- **Order.** An array or a struct is read where it is written, as decided on 2026-11-19: `p + bump(&p)` adds `p` from before the call.

**How they compile.** Up to 8 elements are written out one by one, which both C compilers pack into registers as they do hand-written fields. A longer array runs a loop. `x := a + b` computes into `x` itself, and in `a + (b - a) * t` the results between the operators never reach memory. `a += b` on a longer array works in place. Integer arrays of 16 and 64 bytes keep their vector registers for `+%`, `-%`, `*%`, `&`, `|`, `^` and shifts by one number, and in release-fast, where nothing is checked, for `+`, `-` and `*` too. Since 2026-12-29 `chibi run` computes floats 2 to 4 at a time (section 10), so its column below is out of date.

A loop over 1,000 particles, each with a position and a velocity, a spring and drag, in nanoseconds per particle on the Ryzen 9 9900X. The C is release-fast; `chibi run` keeps its checks:

| | clang 22 | GCC 16 | `chibi run` |
|---|---|---|---|
| 2 numbers per vector, written by field | 0.70 | 0.38 | 1.51 |
| 2 numbers, with operators | 0.70 | 0.38 | 2.07 |
| 3 numbers per vector, written by element | 0.98 | 1.09 | 2.45 |
| 3 numbers, with operators | 0.99 | 1.10 | 2.85 |

The same change stores a struct literal of up to 8 numbers straight where it goes, as in `p.* = .{ p.y, -p.x }`, without a temporary copy. Checking the bench's generated programs takes 0.1% more instructions (849.9 → 851.0 per line), and the other phases as many as before.

**Holes:**
- Field names decide, not meanings. raylib's `Quaternion` is its `Vector4` by another name, so `q * r` multiplies element by element, where `rl.QuaternionMultiply(q, r)` gives the rotation. libpng's color `{ red, green, blue }` and a `Size { w, h }` take no operators, though they could: `[2]f32` in place of the struct does, and so does a conversion there and back.
- The result of an operator on a long array lies on the stack until it is stored, so `big = big + 1.0` on 16 MB overflows it. `big += 1.0` works in place.
- `==` on arrays of strings, optionals, structs or arrays still says "the checker doesn't support this yet", and so does `==` on a struct with other fields than numbers of one type.
- `i8.[100, 1] << 3` drops bits in a function and is an error in a constant, as `i8(100) << 3` is.

**Checks.** Random programs compare every operator, component and conversion with the same thing written element by element, on 13 integer and 2 float types, in the JIT, as C with clang and GCC, in release-fast and at compile time; more than 1,700 of them agree. Two older mistakes came up on the way and are fixed: `bitcast` between odd integers kept high bits in C, and a constant that reads a 128-bit field of another constant crashed the compiler.

## 9. The math functions, as built 2026-12-28

`src/math.chibi` holds them, and `src/kinds/math.chibi` lists them. They need no import, and `x.min(y)` is `min(x, y)`.

| Function | Gives |
|---|---|
| `abs(x)`, `sign(x)` | the size of `x`; −1, 0 or 1 |
| `min(a, b)`, `max(a, b)` | the smaller, the larger; `a` when either is a NaN |
| `clamp(x, low, high)` | `min(max(x, low), high)` |
| `saturate(x)` | `clamp(x, 0, 1)` |
| `floor(x)`, `ceil(x)`, `trunc(x)` | the whole number below, above, towards zero |
| `round(x)` | the nearest whole number, and the even one between two: `round(2.5)` is 2 |
| `fract(x)` | `x - floor(x)`, so `fract(-0.25)` is 0.75 |
| `lerp(a, b, t)` | `a + (b - a) * t` |
| `step(edge, x)` | 1 where `edge <= x`, otherwise 0 |
| `smoothstep(low, high, x)` | `t * t * (3 - 2 * t)`, where `t` is `saturate((x - low) / (high - low))` |
| `sqrt(x)`, `inverse_sqrt(x)` | the square root; 1 divided by it |
| `pow(x, y)`, `exp(x)`, `exp2(x)`, `log(x)`, `log2(x)` | what C's functions give; `pow(x, 2.0)` is `x * x` |
| `sin(x)`, `cos(x)`, `tan(x)`, `asin(x)`, `acos(x)`, `atan(x)`, `atan2(y, x)` | what C's functions give |
| `dot(a, b)`, `cross(a, b)` | the products; `cross` takes three elements |
| `length(v)`, `distance(a, b)` | `sqrt(dot(v, v))`; for plain numbers `abs(x)` and `abs(a - b)` |
| `normalize(v)` | `v` divided by its length, and zero for a zero vector |
| `PI`, `TAU` | constants that fit any float type; `TAU == 2 * PI` |

The rules are Claude's choices, for the owner to change:

- **What they take.** A number, or anything the operators of section 8 take. All arguments have one type, or a plain number stands for every element: `clamp(v, 0.0, 1.0)`, `lerp(p, q, 0.5)`. `abs`, `sign`, `min`, `max`, `clamp`, `dot` and `cross` also take integers. The others take floats only: `sqrt(n)` of an `int` is an error, since the choice between `f32` and `f64` would be hidden, while `sqrt(2)` works, because a literal has no type of its own.
- **The program's function comes first.** chibi's takes only the calls that the program's function doesn't fit, counting the conversions that a call makes by itself, such as `u8` to `int`. For a generic function its parameters and its `where` decide. A function in an `$if` that isn't taken doesn't count. If neither fits, the error is about the program's function. A type or a global variable with such a name hides chibi's plain call, while `v.length()` still works.
- **Literals.** `max(v, .[0.0, 1.0])` takes the type of the argument before it, `lerp(.{ 1.0, 2.0 }, p, t)` as the first argument the type that is expected around the call. Beside a function of the program with that name, a literal takes the type of that function's parameter, as in any call, if the function takes as many arguments as the call has and the arguments before the literal fit it.
- **`if` and `switch` values** as arguments keep their own type, and only literals in their branches take one: `max(p, if fast then 2.0 else 1.0)`. Beside a function of the program they do so as long as chibi's function may take the call.
- **Checks.** `abs` of the most negative integer traps in checked builds, as `-x` does. A constant that would be infinite or NaN is an error, as in `const A := log(0.0)`. A math function never ends a check on a field, so `if node.next != nil { x = max(x, 1.0); node.next.y … }` stays valid.
- **At compile time** all of them work in constants, array lengths and functions that run then. `sin` and its kin come from the C library of the machine that compiles, also when it compiles for another one.
- **Division in `normalize`.** `v / length` gives exactly 1 or −1 for a vector along an axis. Multiplying by `1 / length` rounds twice: of the lengths 1 to 999, 135 give 0.99999994. The table below has the price.
- **Linking.** `chibi build` passes `-lm` on Linux. Whoever compiles the output of `chibi c` there passes it too.

**How they compile.** The IR gained `min`, `max`, `abs`, `sqrt`, `floor`, `ceil`, `trunc` and `round`, which are one to three instructions on x86-64-v2 and arm64. `sin` and its kin are calls, one per element. Since 2026-12-29 `chibi run` computes the others 2 to 4 floats at a time (section 10).

Nanoseconds per number or vector on the Ryzen 9 9900X, over rows of 1,000, best of 60 runs. Each cell has the function first and then the same thing by hand, written with `if` and fields or with C's function declared by `extern`. The C is release-fast:

| | clang 22 | GCC 16 | `chibi run` |
|---|---|---|---|
| `clamp(x, 0.25, 0.75)` | 0.05 / 0.05 | 0.08 / 0.07 | 0.40 / 0.67 |
| `min(x, y) + max(x, z)` | 0.08 / 0.08 | 0.08 / 0.08 | 0.83 / 1.30 |
| `lerp(p, q, 0.25)`, 3 numbers | 0.52 / 0.51 | 0.57 / 0.57 | 1.22 / 1.24 |
| `length(p)`, 3 numbers | 0.35 / 0.32 | 0.42 / 0.42 | 0.86 / 0.88 |
| `sqrt(x)`, against C's `sqrtf` | 0.21 / 0.21 | 0.21 / 1.31 | 0.84 / 0.94 |
| `sin(x)`, against C's `sinf` | 1.1 to 1.5 for both | 1.1 to 1.5 for both | 1.40 / 1.40 |
| `normalize(p)`, 3 numbers, against `p * (1 / length)` | 0.71 / 0.68 | 1.77 / 1.53 | 2.23 / 2.00 |
| the same with 2 numbers | 0.45 / 0.43 | 0.69 / 1.49 | 1.77 / 1.59 |
| the same with each field in a row of its own | 0.56 / 0.40 | 0.56 / 0.40 | 2.32 / 1.81 |

So the exact axis costs `normalize` 5% in most places and 40% in a loop that the C compiler vectorizes. A program that wants the speed there writes `v * inverse_sqrt(dot(v, v))`.

Compiling got no slower. The checker runs 847.1 instructions per line of the bench's programs in place of 851.0, and compiling the compiler itself 431.4 million in place of 439.4 million: the interpreter had grown with the new operations, and now works out the types of a function's operations once, not each time one runs.

**Holes:**
- A `.{ … }` or `.[ … ]` that comes first is typed by the program's own function of that name, if there is one: beside `fn lerp(a: Color, b: Color, t: f32)`, `lerp(.[1.0, 2.0], .[3.0, 4.0], 0.5)` is an error about `Color`. So is a later literal, where the arguments before it fit the program's function and those after it don't. A type on the literal solves it, as in `lerp(f32.[1.0, 2.0], .[3.0, 4.0], 0.5)`.
- `max(v, if on then 1.0 else w)` with an array `w` mixes a number and an array, and is an error.
- A constant can't be −0.0, so `const A := round(-0.5)` is 0, while `round(x)` of a variable gives −0.0.
- C compilers may compute `sin` and its kin in their own way, so `chibi run` and `chibi build` can differ in the last digit.
- `xs.length()` on an array of floats is the length of a vector, not `xs.len`.
- `min` and `max` take two arguments, not a row. Slices aren't taken, as with the operators.
- `dot` of an array with more than 8 elements adds one product at a time, so it doesn't vectorize: adding in another order would change the result.

**Checks.** 17,000 random programs compare the functions with a model in Python in `chibi run` and at compile time, 2,000 of them also as C with clang and GCC, with and without release-fast, and 900 others on arm64 under qemu. 38,000 programs with own functions of these names, 40 calls each, check that every call the program's function takes reaches it. The tests find every mistake planted in the code generators that changes a result, 22 of 24, and 67 of 69 planted in the rules above. One of the two left changes only the order in which declarations are looked up. The other reads unrelated numbers when a global variable has a math function's name, and no program tried shows it.

## 10. Comparing and choosing by element, and float vectors in registers, as built 2026-12-29

Owner, 2026-12-28, on this section's measurement that `chibi run` could do `[4]f32` math 1.2 to 1.7 times as fast: "I feel like we should fix this. 1.2 to 1.7 times as fast seems worth it."

```chibi
import "std/simd"

fn bounce(b: *Body, low: Vec3, high: Vec3) -> bool {
    out := simd.lt(b.pos, low) | simd.gt(b.pos, high)
    b.vel = simd.select(out, -b.vel, b.vel)
    return simd.top_bits(out) != 0
}
```

The rules are Claude's choices, for the owner to change:

- **Comparing.** `simd.eq`, `simd.ne`, `simd.lt`, `simd.le`, `simd.gt` and `simd.ge` take any array of numbers and any struct that takes operators (section 8). One side may be a number, as in `simd.lt(v, 4.0)`. They give a mask, whose elements are all ones where the comparison holds and zero elsewhere. A mask is an array of unsigned integers as wide as the elements: `[3]u32` for a `Vec3`, `[2]u64` for a `[2]f64`. For integers it has the array's own type, as since 2026-11-23.
- **Combining.** Because masks are integers, `&`, `|`, `^` and `~` work on them.
- **Choosing.** `simd.select(mask, a, b)` gives `a` where the mask is set and `b` elsewhere. `a` and `b` have one type, or one of them is a number, or both: `simd.select(mask, 1.0, 0.0)` is a `[4]f32` for a `[4]u32`. The mask needs as many elements as the values, of the same width. It chooses bit by bit, so an element of a mask that is neither all ones nor zero mixes the two values. [Zig](https://ziglang.org/documentation/0.15.1/#select), [Rust](https://github.com/rust-lang/portable-simd/blob/master/crates/core_simd/src/select.rs) and [Odin](https://github.com/odin-lang/Odin/blob/master/core/simd/simd.odin) take the mask, then the value for "yes". [WGSL](https://www.w3.org/TR/WGSL/#select-builtin) has `select(f, t, cond)`, the other way round.
- **Asking.** `simd.top_bits(mask)` packs the top bit of each element into the smallest unsigned number with room for all, so `== 0` asks whether no element is set. It took only arrays of 16 and 64 bytes, and now takes every array of up to 64 integers.
- **Literals** take their type from an argument before them, as in `simd.lt(v, .[1.0, 2.0, 3.0])`.
- **`v < w`** on arrays and vectors stays an error, because `==` gives one `bool` and this would give a mask. The error names `simd.lt`.
- All of it works in constants, too.

**How they compile.** `chibi run` now loads, computes and stores 2 to 4 `f32`s or 2 `f64`s as one vector register, and longer arrays in groups of 4 or 2. A chain of operators, math functions, comparisons, `&`, `|`, `^`, `~` and `simd.select` stays in registers from the first load to the last store. A `Vec3` is loaded as 8 bytes and 4 bytes, so nothing beyond it is read. If its fields were written one by one just before, they are loaded one by one, because a load that covers several fresh writes waits until all of them have left the store buffer. In C builds nothing changed for the operators: the C compilers use such registers by themselves (section 2.3).

Nanoseconds per vector over rows of 1,000 on the Ryzen 9 9900X, best of 300 runs, the C in release-fast:

| | `chibi run`, before | `chibi run`, now | GCC 16 | clang 22 |
|---|---|---|---|---|
| `b.pos += b.vel * dt`, `Vec2` | 0.75 | 0.33 | 0.18 | 0.22 |
| the same, `Vec3` | 0.93 | 0.46 | 0.52 | 0.47 |
| the same, `Vec4` | 0.94 | 0.38 | 0.21 | 0.19 |
| the same after `b.vel.y += g * dt`, `Vec3` | 0.94 | 0.75 | 2.60 | 0.47 |
| a spring with drag, `Vec3` | 2.86 | 1.83 | 1.09 | 1.01 |
| `normalize(p)`, `Vec3` | 2.23 | 1.38 | 1.03 | 0.68 |
| `p + turn(axis, p) * t`, where `turn` writes out a cross product | 8.37 | 3.87 | 5.60 | 0.95 |
| `lerp(p, q, t)`, `Vec4` | 1.50 | 0.57 | 0.19 | 0.20 |
| one color over another by its alpha, `Vec4` | 1.45 | 0.76 | 0.31 | 0.29 |
| a 4×4 matrix times a `Vec4` | 2.87 | 1.20 | 0.95 | 0.95 |
| a 4×4 matrix times another | 11.54 | 4.78 | 3.79 | |
| `b := bs[i]`, move `b`, `bs[i] = b`, `Vec3` | 3.73 | 3.40 | 0.47 | 0.47 |

Comparing and choosing against the same thing written with `if` and fields:

| | `chibi run` | GCC 16 | clang 22 |
|---|---|---|---|
| wrap around: `if p.x > size.x { p.x -= size.x }` and so on | 0.76 | 0.57 | 0.50 |
| `p = simd.select(simd.gt(p, size), p - size, p)`, `Vec3` | 0.98 | 0.50 | 0.42 |
| bounce off a box, by field | 1.58 | 0.75 | 0.86 |
| bounce as above, `Vec3` | 1.27 | 0.77 | 0.66 |
| the same, `Vec4` | 0.66 | 0.57 | 0.36 |
| inside a box, six comparisons and `and` | 1.80 | 0.43 | 0.51 |
| inside a box, `simd.top_bits(out) == 0`, `Vec3` | 0.75 | 1.50 | 0.44 |
| the same, `Vec4` | 0.39 | 0.38 | 0.38 |

An array or a struct of numbers that is built from fresh values now goes straight to its place in `chibi run`, which makes the machine code of the 18,600 test programs 1% smaller.

**Cost.** Compiling the compiler takes 0.4% fewer instructions than before this change, and the benchmark as many (2,441.1 per line in place of 2,442.9). A program that is all vector math compiles with 31% fewer instructions for `chibi run` and with 2.5% more to C.

**Holes:**
- `chibi run` kept a vector with a name in memory, and a struct that was copied right after single fields of it were written waited for those writes, as in the last row of the first table. Closed 2026-12-30 (section 12).
- GCC writes `simd.top_bits` of a `[3]u32` element by element, which takes 1.50 ns where six comparisons take 0.43.
- `mem.unaligned_load` and `mem.unaligned_store` don't take float arrays. `bitcast(*[4]f32, &xs[i]).*` loads four floats from the middle of a row.
- `+`, `-` and `*` on a `[3]i32` still run element by element in `chibi run`, and so do comparisons of integers in arrays that aren't 16 or 64 bytes long.

**Checks.** 5,700 random programs of vector statements print the same in `chibi run` as with the compiler before, 160 of them also as C with GCC and clang, and 560 on arm64 under qemu. 5,800 random programs with operators, comparisons, `simd.select` and `simd.top_bits` agree with a model in Python. The tests find 117 of 124 planted mistakes, and the other seven change no result today.

## 11. Loops that reach an array or a number through a pointer, as built 2026-12-29

With `w: *World`, `for i in 0..w.xs.len { w.xs[i] += w.vs[i] * w.dt }` reads the pointer and the length of both slices, and the number `w.dt`, again in every round. A C compiler can't move those reads in front of the loop: for all it knows, the write to `w.xs[i]` changes them. `src/loops.chibi` now moves them, for C builds and for `chibi run`. Nanoseconds per round, before → after, over 1,000 elements. First the pointers and lengths:

| Loop | GCC | clang | GCC, checked | clang, checked | `chibi run` |
|---|---|---|---|---|---|
| `w.xs[i] += w.vs[i] * dt`, slices or lists | 0.29 → 0.07 | 0.30 → 0.06 | 0.37 → 0.30 | 0.39 → 0.06 | 0.58 → 0.39 |
| `w.parts[i].x += w.parts[i].vx * dt` and two more, `@soa` | 0.86 → 0.15 | 0.89 → 0.15 | 0.98 → 0.57 | 1.03 → 0.15 | 1.91 → 0.96 |
| the same, a list of structs | 0.82 → 0.52 | 0.83 → 0.43 | 0.91 → 0.57 | 0.92 → 0.43 | 1.54 → 1.18 |
| `if w.alive[i] { w.xs[i] += … }` | 0.36 → 0.26 | 0.39 → 0.21 | 0.45 → 0.32 | 0.42 → 0.26 | 0.51 → 0.39 |
| `w.xs[i] += ease(w.vs[i]) * dt`, a function of the program | 0.57 → 0.15 | 0.39 → 0.10 | 0.47 → 0.35 | 0.40 → 0.10 | 1.34 → 1.15 |
| `w.xs[i] += sqrt(w.vs[i]) * dt` | 0.85 → 0.21 | 0.85 → 0.22 | 0.86 → 0.33 | 0.86 → 0.22 | 0.88 → 0.86 |
| `w.pixels[y * wide + x] = c`, `wide` a local | 0.30 → 0.04 | 0.11 → 0.03 | 0.23 → 0.25 | 0.23 → 0.22 | 0.38 → 0.37 |

Then the numbers, later the same day:

| Loop | GCC | clang | GCC, checked | clang, checked | `chibi run` |
|---|---|---|---|---|---|
| `w.pixels[y * w.w + x] = c` | 0.23 → 0.03 | 0.18 → 0.03 | 0.39 → 0.25 | 0.39 → 0.22 | 0.40 → 0.37 |
| `for &x in xs { x.* *= w.scale }` | 0.05 → 0.05 | 0.04 → 0.04 | 0.05 → 0.05 | 0.04 → 0.04 | 0.39 → 0.21 |
| `b.vel.x += w.gravity.x * w.dt` and three more, a list of structs | 0.27 → 0.26 | 0.48 → 0.29 | 0.27 → 0.26 | 0.48 → 0.39 | 1.36 → 0.97 |
| `w.cols[i].x += w.cols[i].vx * w.dt` and one more, `@soa` | 0.15 → 0.15 | 0.10 → 0.10 | 0.61 → 0.39 | 0.10 → 0.10 | 0.78 → 0.66 |
| `if p.x < w.reach { p.next = w.first; w.first = p }`, then `w.xs[i] += w.dt` | 0.47 → 0.25 | 0.50 → 0.25 | 0.56 → 0.30 | 0.57 → 0.39 | 0.65 → 0.49 |

The hand-written forms, with `xs := w.xs` and `dt := w.dt` in front of the loop, take the same times.

**The rule.** A loop reads a number, a pointer, a slice or a list's length once, before its first round, if it reaches it through a pointer or a global and nothing in the loop can write that place. `bool`s, enums and packed structs are numbers here. A number moves if it is a field, a global or an element of a fixed array at a constant index, as `m.vel[1]`. A write reaches a read if both have the same type and the last two steps of their paths can be the same:

| The loop writes | It then reads again in every round |
|---|---|
| `p.dt` | `q.dt`, since `p` and `q` may point at the same struct |
| `p.pos.x` | `q.pos.x`, and `v.x` for a `v: *Vec`, but not `q.vel.x` |
| `x.*`, for an `x: *f32` | every `f32` |
| `xs[i]`, of `f32`s | the elements of every array of `f32`s, as `m.vel[1]`, but not `w.dt` |
| `p.pos = v`, a whole struct | everything in a `pos` of that struct, and `v.x` for a `v: *Vec` |
| `p.list.push(x)` | the `list` of every such struct, but not its `other_list` |
| a field of a union, or a place whose pointer is cast on the way, as `bitcast(*Quad, &p.pos).x` | everything |
| a place of a type that a cast in the same function starts from or leads to | every place of the other types in such casts |

A variable whose address the program never takes can't be reached through a pointer, and neither can the context, whose fields are read once since 2026-12-30. Since then the fields of a `struct { … }` without a name inside another struct count like any others. The loop may call math functions, `push` and the other functions of lists, and chibi functions of up to 64 operations, whose writes then count as the loop's own.

**Casts,** as built 2026-12-30. The last row of the table is for code that sees one piece of memory as two types:

```chibi
fn unpack(b: [*]u8, n: int) -> int {
    sum := 0
    head := bitcast(*Head, b)
    at := b
    for i in 0..n {
        at[0] = u8(i)
        at = at + 1
        sum += head.count
    }
    return sum
}
```

The function casts between `u8` and `Head`, so once the loop writes a `u8`, it reads every `Head` again. `*void` and an address kept as a number count as bytes. A cast from a `*T` to a `[*]T` lets the loop reach the fields next to the first, so it counts for all of `T`. The casts and writes of each function that the loop calls count in the same way. A callback that casts its `*void` to `*World` and then uses nothing but the `World` still reads its fields once, because no second type is written. With more than 16 types in the casts of one function, its loops that write stay as they were.

The first version, of the day before, asked only whether the pointer of the write itself came from a cast, and not from bytes, `*void` or a number at all. So `for i in 0..4 { bitcast(*u32, &b[0]).* = u32(i); sum += int(b[0]) }` added up the old `b[0]` four times, in every build. Of 200 random programs with such casts, 28 gave wrong results. The planted mistakes then showed that the new rule still left out casts between two list types.

A read moves only if it was going to happen, or can't go wrong:
- A loop of no rounds reads nothing. `for i in 0..n { w.level.tiles[i] = 0 }` becomes the test `0 < n`, the reads and then the loop.
- A place that is read only in an `if`, or after a `break`, `continue` or `return`, moves only if the loop, or the few lines before it, use the struct that holds it in any case.
- A read that can trap, as `w.rows[r].cells` does for a wrong `r`, stays behind an `assert` of the program that comes first.

**What a program can notice.** Without casts, unions and threads nothing:
- **A cast made elsewhere:** a loop that writes through a pointer of another type sees the old value until it ends, the same in every build, if neither its function nor one that it calls makes the cast. That happens when a caller casts and passes both pointers, when a function returns the cast pointer, or when a table holds it that compile-time code filled. A union that holds a pointer as two types, and walking by bytes from one member of a struct to the next, hide it as well.
- **A union** of two structs, where the loop writes through a pointer to one and reads through a pointer to the other, and both pointers come from elsewhere.
- **A pointer to part of a struct:** a loop that uses one field of `*T` for certain may read others of the whole `T` early, so a `*T` has to point at a whole `T`.
- **Another thread or a signal handler:** a loop that waits for one of them to change a value, as `while !w.done { spins += 1 }`, never sees the change, unless it calls a C function in every round. In C builds that was so before, since C compilers move such reads as well.

**Holes:**
- A number that the loop itself changes, as `w.total += x`, is read and written in every round.
- An element of a slice or list at a constant index, as `w.sizes[0]`, and `x.*` for an `x: *f32` are read in every round.
- What a called function reads, as the `width` in `img.set(x, y, c)`, is read in every call.
- `chibi run` read a float vector of 2 to 4 numbers, as `w.pull * w.dt` does, in every round. Closed 2026-12-30 (section 12).
- A loop that calls a C function or a function of more than 64 operations (other than chibi's own allocators), copies a slice, or writes more than 64 different places stays as it was. A function translated from a C header may write any place through a `char *`, so a loop that does so through any pointer or array stays as well.
- A loop moves at most 64 reads, each of up to 64 operations.
- When two checks of one round fail, the trap may name the second, because its read moved in front of the loop.

**Cost.** The checker runs the pass once, after everything else. It skips each function whose loops read nothing through a pointer after a glance at its operations, 16 at a time. Compiling the compiler to C takes 0.9% more instructions for the pointers and 0.6% more for the numbers (402.8 → 405.2 million), and the benchmark's four phases take as many cycles as before (−0.13% ± 0.16% over 12 shuffled layouts). The rule for casts adds 0.04%, and two reads in one function of the compiler no longer move. The pass changes 171 loops in 142 of the compiler's functions for the pointers and 112 more for the numbers, and 33 loops of cel-shooter. Loops that write no memory and call nothing are left to the C compiler, which moves such reads itself. Programs of 40,000 loops, fields, nested structs, called functions or copied structs compile in under 0.2 s.

**Prior art.** The rule is that of Diwan, McKinley and Moss, [Type-Based Alias Analysis](https://web.cs.ucla.edu/~palsberg/tba/papers/diwan-mckinley-moss-pldi98.pdf) (PLDI 1998, read 2026-12-29), for Modula-3: `p.f` and `q.g` can only be the same place if `f` and `g` are the same field, `p.f` and `q[i]` never are, and `q^` can be either if the types fit. "For C++ programs, the rules must be more conservative to handle arbitrary pointer casts and pointer arithmetic", they write, which is why a cast in the function stops the pass here. LLVM's [`tbaa` metadata](https://llvm.org/docs/LangRef.html) says the same with "a base type, an access type and an offset", but clang and GCC can't be told through C: there "a character type may alias any other type" ([GCC's manual](https://gcc.gnu.org/onlinedocs/gcc/Optimize-Options.html)), and chibi's C reads and writes memory as characters. Go's compiler only separates pointers from numbers: "Pointers and non-pointers are disjoint" ([rewrite.go](https://github.com/golang/go/blob/master/src/cmd/compile/internal/ssa/rewrite.go), read 2026-12-29).

**Checks.** 30,000 random programs whose loops write and read the same fields in many ways, through pointers, copies, lists, unions, casts and called functions, give the same results as with a compiler without the pass, in `chibi run` and in C with GCC and clang, checked and in release-fast. So did 1,000 programs with loops over lists and `@soa` arrays, and 4,000 with wrong indexes and asserts trap where they did, except one that fails two checks in one round. The random programs found one mistake, a copy written as two numbers, and one more came to light while the tests grew: a cast behind the alignment check of a debug build. The pointers' pass as pushed that morning had a third: it took a pointer in an unnamed union for one that a number's write can't change. The test suite interprets every program as written, without the pass, and compares. It finds 59 of the 61 mistakes planted in the pass's rule; the other two only make it move less. For the rule for casts, 10,000 random programs that read and write the same memory as two types give the same results with and without the pass, and the suite finds each of the 31 mistakes planted in it.

## 12. Named vectors and structs in `chibi run`

Owner, 2026-12-29, on "In `chibi run`, named vectors still live in memory. Copying a struct right after writing its fields one by one costs 3.4 ns.": "Are we able to fix these?"

**A field's address goes into the load or store that uses it, as built 2026-12-29.** For `e.pos.y` in a local `e`, `chibi run` wrote two instructions, `lea rcx, [rsp + 44]` and `mov eax, [rcx]`. Now the offset waits beside the register and ends up in the load, store, copy or call that needs it: `mov eax, [rsp + 44]`. The same holds for a constant index, and for the start of an array that is read with a variable one. On x86-64 a constant is written straight to memory as well. An address is still computed if the program stores it, compares it or passes it to a function.

| | Before | Now |
|---|---|---|
| The compiler's own machine code in `chibi run`, x86-64 | 2,497,529 bytes | 2,262,279 bytes |
| the same in release-fast | 2,205,673 | 1,973,575 |
| on arm64 | 2,222,724 | 2,015,480 |
| on arm64 in release-fast | 2,007,492 | 1,808,104 |
| Instructions to compile a line of the compiler, all four phases, arm64 | 4,383.8 | 4,298.2 |
| the same for a line of the benchmark, x86-64 | 2,439.6 | 2,447.4 |

**What got slower.** A 4×4 matrix times a `Vec4` takes 1.42 ns in place of 1.22, and times another matrix 5.80 in place of 4.86. Both copy four floats to a local and read them one by one while the copy is still on its way to memory. On the Ryzen 9 9900X such a read takes 5 to 25% longer when its address is the stack pointer plus an offset than with any other register, and the code before used another register by accident. A copy that lives in registers, the next part, needs no such reads.

**Checks.** 54,000 random programs give the same results as with the compiler before, and so do 3,600 on arm64 under qemu. The tests find each of the 144 planted mistakes that change a result. At the end of each function the compiler now asserts that every register it handed out came back.

**A local struct becomes its fields, as built 2026-12-30.** `chibi run` kept every struct and array in memory. So `v := a * t` was stored and read back, and a struct that was changed field by field waited for those writes when it was copied. A new pass over the checked program, `src/parts.chibi`, replaces such a local by one variable per field, and the code generator keeps those in registers as it does numbers. Two to four `f32`s that are computed together, or two `f64`s, share one vector register:

```chibi
for i in 0..bs.len {
    b := bs[i]
    b.vel.y -= 9.8 * dt
    b.pos += b.vel * dt
    bs[i] = b
}
```

Here `b.pos`, `b.vel` and `b.mass` are one register each, and nothing goes through the stack. Nanoseconds per element on the Ryzen 9 9900X, best of 100 runs over 1,000 elements, `chibi run` as the median over eight positions of the code in memory, the C in release-fast:

| | `chibi run`, before | `chibi run`, now | GCC 16 | clang 22 |
|---|---|---|---|---|
| `b := bs[i]`, `b.pos += b.vel * dt`, `bs[i] = b`, `Vec3` | 3.24 | 0.75 | 0.47 | 0.47 |
| a 4×4 matrix times a `Vec4` | 1.40 | 0.75 | 0.95 | 0.95 |
| a 4×4 matrix times another | 5.71 | 3.18 | 3.79 | |
| a spring with drag, `Vec3` | 1.83 | 1.28 | 1.09 | 1.01 |
| one color over another by its alpha, `Vec4` | 0.73 | 0.56 | 0.31 | 0.29 |
| `d := Vec3.{ a, a * 0.5, 1.0 }`, `out[i] = d * dt + out[i]` | 0.79 | 0.63 | 0.38 | 0.38 |
| `p + turn(axis, p) * t`, a cross product by field | 3.93 | 3.75 | 5.60 | 0.95 |
| `b.vel.y += g * dt`, `b.pos += b.vel * dt` through a pointer, `Vec3` | 0.66 | 0.66 | 2.67 | 0.47 |

This pass leaves the other rows of section 10's first table as they are.

**What becomes registers.** A local struct or array of up to 16 numbers, pointers, `bool`s, enums, strings, slices and optionals, also when they are nested, if the program uses it by field, by constant index or whole. Such a local stays in memory if

- a function writes its result into it, as in `p := make()`. After `q := p`, `q` can be split;
- the program takes its address with `&`, indexes it with a variable, or changes it in a function literal;
- it is a parameter;
- it holds a union or a 128-bit number, or more than 64 nested members and elements, empty ones included;
- its uses cut it differently, as in `z.xy += z.zw` on a `[4]f32`, or `==` on a struct of integers, which compares eight bytes at a time;
- or splitting it costs more than it saves.

**When it pays.** The pass counts the loads and stores that go away and those that come, and multiplies each by eight for every loop around it. A struct that is only copied from one place to another gains nothing and is still copied 16 bytes at a time. A function that takes the struct needs it in memory, so its fields are written there before each call. If two fields share eight bytes, the call then reads both at once and waits about 12 cycles for the two writes, and the pass counts that too. Registers are limited: on x86-64, five numbers and pointers stay in registers across calls, and up to six float registers are free in a function without calls and none in one with calls. A field that finds no register counts as a load or store again.

**A loop reads a float vector once.** The rule of section 11 now covers vectors of 2 to 4 floats in `chibi run`: `w.pull * w.dt` loads `w.pull` before the loop if nothing in the loop can write it. A write of `w.pull.y`, of a whole `w`, or through an `x: *f32` counts. This takes the spring above from 1.47 to 1.28 ns. In a function with calls only `Vec3`s move, because no float register survives a call on x86-64, and a `Vec3` takes two instructions to load. In C builds chibi reads each float of a vector by itself, so the rule for numbers already covers them.

**What a program can notice.** `chibi run` no longer copies the bytes between fields that exist only for alignment. `chibi build` still does, but C promises nothing for them: they "take unspecified values" when a struct is stored ([C11, 6.2.6.1](https://port70.net/~nsz/c/c11/n1570.html#6.2.6.1p6)). So a program that hashes or compares a struct with such gaps byte by byte should clear it first, or go by field.

**In a debugger** a split struct looks like any other. A field that nothing reads has no place any more: gdb prints `<optimized out>`, and lldb prints 0.

**Cost.** Ordinary code compiles as before: 2,448.0 instructions a line for the benchmark's four phases, 2,447.4 before. The compiler's own sources, which hold about 3,800 local structs and arrays, take 2.4% more. About 460 of those are split, which makes the compiler's machine code in `chibi run` 0.3% smaller. The compiler that `chibi run` runs compiles itself in 90.9 ms, 91.8 before: it spends its time in lists, not in structs of numbers.

**Prior art**, read 2026-12-29:

- LLVM ([SROA.cpp](https://github.com/llvm/llvm-project/blob/main/llvm/lib/Transforms/Scalar/SROA.cpp)) cuts a local by how the program uses it, "so that regions which are merely transferred in and out of external memory remain unchanged", and turns a part into a vector if all its uses fit one. Both ideas are taken.
- GCC ([tree-sra.cc](https://github.com/gcc-mirror/gcc/blob/master/gcc/tree-sra.cc)) keeps a local whole if two uses overlap in part: "Such an access disqualifies the whole aggregate from being scalarized." Taken as well.
- .NET ([promotion.cpp](https://github.com/dotnet/runtime/blob/main/src/coreclr/jit/promotion.cpp)) decides with a cost model, three cycles for an access to the struct and half a cycle for one to a register. Taken, with counts in place of cycles and the wait for narrow writes added. Left out: it keeps a struct in registers and in memory at once and copies between them around calls.
- Go ([value.go](https://github.com/golang/go/blob/master/src/cmd/compile/internal/ssa/value.go)) decides by type alone: at most four words and four fields, and no arrays of more than one element, because "dynamic indexing is not supported on SSA variables". Not taken, since a `Vec3` with a mass is common in games.

**Holes:**
- A struct that a function returns stays in memory, and so do parameters. Splitting what calls return was estimated with the same cost model: it would split 24 more locals of the compiler and save 3% of what the pass saves today.
- In a function that calls another, float vectors stay in memory on x86-64, because no float register survives a call there.
- A copy between two structs whose floats are grouped differently, one read by field and one as a vector, goes through memory.

**Checks.** 7,200 random programs full of local structs, components, swaps, `defer`s and loops over vectors give the same results as with the compiler before, and so do 9,000 of other kinds and 1,700 on arm64 under qemu. The test suite also runs its 999 grid functions with every local split that may be split, whether it pays or not, and checks after each pass that the use counts of all variables are exact. It finds 141 of 153 planted mistakes on x86-64, where the other 12 change no result.

**An assignment reads everything before it writes, fixed 2026-12-30.** `v.yzw = v.xyz` moves three numbers one place up, so the target covers part of the source. `chibi build` uses C's `memmove`, which allows that. `chibi run` copied in pieces from the front and read numbers it had just overwritten: `1 2 3 4` became `1 1 2 2` in place of `1 1 2 3`, silently, since components were built on 2026-12-28. Two fields of a union, or two pointers from `bitcast`, could go wrong the same way.

- A copy of up to three pieces of 16, 8, 4, 2 or 1 bytes, which covers all components of numbers up to 64 bits, now loads every piece before it stores the first. That takes as many instructions as before. Go does the same for small moves ([rewrite.go](https://github.com/golang/go/blob/master/src/cmd/compile/internal/ssa/rewrite.go), `isInlinableMemmove`).
- A larger copy between two addresses that chibi can't tell apart compares them first, and copies from the back when the target starts inside the source. That adds six instructions, on arm64 eight. Copies to or from a local that nothing points to skip it, so of the compiler's 1,246 struct copies 30 have it, and its own machine code grew by 0.06%. Go calls `memmove` for arrays here and leaves partial overlap through `unsafe` alone ([ssa.go](https://github.com/golang/go/blob/master/src/cmd/compile/internal/ssagen/ssa.go), `moveWhichMayOverlap`).
- Checks: copies of 89 sizes over 30 distances in both directions give what `memmove` gives, on x86-64 and arm64. The compiler before got 1,575 of those 2,848 lines wrong.

## 13. Not verified

- How often Zig's own library uses `noalias`: the copy at hand holds only part of it.
- GCC's manual advises against its `optimize` attribute outside debugging, and the pragma works by the same mechanism. Checked instead: GCC 16.2.1 gives the same 1,328,434 bytes of code for the compiler's own C with the pragma as with the flags, and with it as the programs' compiler the test suite passes, apart from one test whose own C headers only clang reads. GCC 13.3, Ubuntu 24.04's, was tried on the film pass and two small programs.
- MSVC, which chibi doesn't target yet, has neither the pragma nor `-march`.
- Everything here ran on one CPU. arm64 has no overlap-check difference to measure with clang, and GCC on arm64 wasn't timed.
