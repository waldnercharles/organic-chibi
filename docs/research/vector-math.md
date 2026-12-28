# Vector math for games, and loops without overlap checks

Options for the owner, written 2026-12-22 for the roadmap's step "Float vectors and `noalias`". Decided 2026-12-28: the operators work on arrays and on structs of one number type (section 3, option C), and the math functions need no import (section 4, option C). `noalias` stays out, and the compiler makes the promise itself for the arrays inside one `@soa` value (section 5), which Claude proposed on 2026-12-28 and the owner may still change. The operators, the components and the conversions were built the same day (section 8); the rest isn't built yet. Section 2 holds the measurements, which changed what this step should be.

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
| C. Names without an import | `sqrt(x)`, `min(a, b)` | shortest | `min`, `max`, `dot`, `step` and `mix` are names that programs use for their own things, and the builtins moved into packages for that reason on 2026-11-23 |

**Decided 2026-12-28: C.** Owner: "I think I prefer C actually. Is there a downside to doing it this way without the package / namespace?" I had recommended B. The downsides, with the rules of 2026-11-11 and 2026-11-12:

| In a program | What happens |
|---|---|
| A function of the same name, as cel-shooter's `mix(seed, k)`, a hash | It comes first. chibi's `mix` takes only the calls that it doesn't fit |
| A local of the same name | `length := length(v)` works. After that line `length` is the number, and `w.length()` still reaches the function |
| chibi adds a name later | Nothing breaks, because the program's own comes first |
| Reading `mix(a, b)` | The call doesn't show whether `mix` is the program's or chibi's |

The names stop at those that shader languages have built in, about 35. Everything beyond them goes into packages, and `bits.count_ones` and `simd.lookup` stay where they are. In return `(b - a).length()` and `v.normalize()` work in every file without an import. The compiler's 43 files have about 50 locals, parameters and fields with these names, and cel-shooter has two functions, `mix` and `distance`.

The names are [WGSL's](https://www.w3.org/TR/WGSL/) in chibi's spelling, because chibi will write shaders one day and one set of names then works in both:

- per lane: `abs`, `sign`, `min`, `max`, `clamp`, `saturate`, `floor`, `ceil`, `round`, `trunc`, `fract`, `mix`, `step`, `smoothstep`, `sqrt`, `inverse_sqrt`, `pow`, `exp`, `exp2`, `log`, `log2`, `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `atan2`;
- on a whole vector: `dot`, `cross`, `length`, `distance`, `normalize`;
- constants: `PI` and `TAU`.

`sqrt`, `abs`, `min`, `max`, `floor`, `ceil` and `trunc` become one to three instructions in every backend. Most of the others are one line of chibi each, such as `mix`: `a + (b - a) * t`. `sin`, `cos`, `exp`, `log`, `pow` and their kin call the C library, one lane at a time, so their last digits can differ between Linux and macOS. A game that replays inputs on another system needs its own versions, and they can take these names' place later.

## 5. Question 3: `noalias`

`noalias` tells the C compiler that two pointers never reach the same memory, so it can vectorize without a check. The word was planned for the film pass, which no longer needs it (section 2).

| Option | How it reads | For | Against |
|---|---|---|---|
| A. On pointer parameters, as the roadmap says | `fn soften(noalias dst: [*]u8, src: [*]u8, n: int)` | C's `restrict` and Zig's `noalias`, known to C programmers | doesn't reach pointers loaded from fields; a wrong promise is undefined behavior, and nothing can check it for a `[*]T`, which has no length |
| **B. Leave it out** until a measured loop needs it | | no way to write a wrong promise; the check costs little on long rows | rows under about 30 elements keep their check: up to 3 times slower with clang |
| C. On a loop | `@noalias for x in 0..n { … }` | reaches every pointer in the loop, as GCC's `#pragma GCC ivdep` does | the same undefined behavior |

**I recommend B.** Slices could later get a promise that checked builds verify, since a slice knows its length: two slice parameters that overlap would trap. That is the form I would propose if a loop needs one.

**`@soa` needs a promise, and no word for it** (measured 2026-12-28). A loop over particles stored as `@soa` touches one array for each field. GCC gives up above 10 overlap checks, and a loop that updates 6 of 8 fields needs 27, so it does one particle at a time. Nanoseconds per particle:

| Particles | 8 | 24 | 100 | 1,000 | 10,000 |
|---|---|---|---|---|---|
| GCC 16 | 1.42 | 1.10 | 1.01 | 0.95 | 0.97 |
| GCC 16 with the promise | 0.59 | 0.34 | 0.24 | 0.24 | 0.26 |
| clang 22 | 1.43 | 1.09 | 0.82 | 0.30 to 0.36 | 0.27 |
| clang 22 with the promise | 0.60 | 0.35 | 0.25 | 0.22 to 0.27 | 0.23 |

The arrays inside one `@soa` value never overlap, so the compiler can make this promise itself, with nothing to write and nothing to get wrong. Tried in C: an inlined function whose parameters are `restrict` works in both compilers. `restrict` on locals does nothing, on a struct's fields little (0.76 to 0.80 ns), and `#pragma GCC ivdep` would promise too much, since it also covers one array read and written at different indexes.

Odin has `#no_alias` for parameters. GitHub's search finds it in four files of its library: three in the runtime, on the header of a map or a dynamic array ([core_builtin.odin](https://github.com/odin-lang/Odin/blob/master/base/runtime/core_builtin.odin), [core_builtin_soa.odin](https://github.com/odin-lang/Odin/blob/master/base/runtime/core_builtin_soa.odin), [dynamic_map_internal.odin](https://github.com/odin-lang/Odin/blob/master/base/runtime/dynamic_map_internal.odin)), and one Linux call. Its math and image packages do without.

## 6. Smaller choices

Each is an ordinary choice for you to change:
- `+`, `-`, `*`, `/` and unary `-` lane by lane, with `+=` and its kin. On integers they check each lane as they check a number, so an overflow or a division by zero in any lane traps in checked builds. `%` works on integers only. Integer division runs one lane at a time, because neither SSE nor NEON has the instruction.
- Both sides have the same type, or one is a number that converts to the lanes' type: `v * 2.0`, `2.0 * v`.
- `==` and `!=` give one `bool`, as decided. `<` on arrays is an error that names `simd.lt`.
- `simd.lt(a, b)` and its siblings on `[4]f32` give a `[4]u32` whose lanes are all ones or all zeros, as they do for integers, and `simd.select(mask, a, b)` takes `a`'s lane where the mask is set.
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

- **Numbers.** A number beside an array or a struct stands for every element, on either side: `2.0 * v`, `1 << v`, `v += 1`, `v == 0.0`. It also fills an array where one is expected: `x: [3]f32 = 0.0`, and `big = 0.0` clears an array of any length in place. It fills a struct only when written as `Vec2(0.5)`, because `draw(1.0)` for a parameter that is a `Vec2` is more likely a forgotten argument.
- **Types.** Two arrays or structs need the same type, so a `[2]f32` and a `Vec2` don't add, just as two structs with the same fields don't mix elsewhere. `%`, the bitwise operators and shifts need integers. A shift's count is one number or an array like the left side.
- **Comparisons.** `==` and `!=` give one `bool`, also for arrays of `bool`s, enums and pointers. `<` and its kin are errors, which name `simd.lt` where it exists.
- **Literals.** A literal beside an operand takes that operand's type: `p + .{ 1.0, 2.0 }`, `v in .{ .[0, 0], .[1, 1] }`. Two literals beside each other take the type expected around them, as in `a: Vec2 = .{ 1.0, 2.0 } * 2.0`.
- **Conversions.** `[3]f32(k)` converts each element of a `[3]i32`, with the checks that `f32(x)` has. `Vec2(v)`, `[2]f32(p)` and `b2Vec2(p)` copy numbers of one type in order. Between structs of different number types there is no conversion, as decided on 2026-11-10.
- **Components.** `v.x`, `v.xy` and `v.yz` are places in memory: they can be assigned and have an address. `v.zx` and `v.xxxx` are copies when read, and `v.zx = p` writes each one. All of them are read before the first is written, so `v.yx = v.xy` swaps. An array of five or more numbers has no components.
- **Constants.** All of it also works in a constant at the top level: `const ROOM: [SIZE.x * SIZE.y]u8 = 7`.
- **Order.** An array or a struct is read where it is written, as decided on 2026-11-19: `p + bump(&p)` adds `p` from before the call.

**How they compile.** Up to 8 elements are written out one by one, which both C compilers pack into registers as they do hand-written fields. A longer array runs a loop. `x := a + b` computes into `x` itself, and in `a + (b - a) * t` the results between the operators never reach memory. `a += b` on a longer array works in place. Integer arrays of 16 and 64 bytes keep their vector registers for `+%`, `-%`, `*%`, `&`, `|`, `^` and shifts by one number, and in release-fast, where nothing is checked, for `+`, `-` and `*` too.

A loop over 1,000 particles, each with a position and a velocity, a spring and drag, in nanoseconds per particle on the Ryzen 9 9900X. The C is release-fast; `chibi run` keeps its checks:

| | clang 22 | GCC 16 | `chibi run` |
|---|---|---|---|
| 2 numbers per vector, written by field | 0.70 | 0.38 | 1.51 |
| 2 numbers, with operators | 0.70 | 0.38 | 2.07 |
| 3 numbers per vector, written by element | 0.98 | 1.09 | 2.45 |
| 3 numbers, with operators | 0.99 | 1.10 | 2.85 |

The same change stores a struct literal of up to 8 numbers straight where it goes, as in `p.* = .{ p.y, -p.x }`, without a temporary copy. Checking the bench's generated programs takes 0.1% more instructions (849.9 → 851.0 per line), and the other phases as many as before.

**Holes:**
- Every struct whose fields are all one number type takes every operator, also where the result means nothing: `struct Money { cents: int }` multiplies by itself, and raylib's `Matrix` multiplies element by element, where `rl.MatrixMultiply(a, b)` gives the matrix product. An open enum, as in `enum EntityId: u32 { _ }`, is a number's type without arithmetic.
- The result of an operator on a long array lies on the stack until it is stored, so `big = big + 1.0` on 16 MB overflows it. `big += 1.0` works in place.
- `==` on arrays of strings, optionals, structs or arrays still says "the checker doesn't support this yet", and so does `==` on a struct with other fields than numbers of one type.
- `i8.[100, 1] << 3` drops bits in a function and is an error in a constant, as `i8(100) << 3` is.
- A literal as an argument of a generic function has no type yet: `lerp(a, .[1.0, 2.0], 0.5)` with `fn lerp(a: $T, b: T, t: f32)`. The math functions need this, so it comes with them.

**Checks.** Random programs compare every operator, component and conversion with the same thing written element by element, on 13 integer and 2 float types, in the JIT, as C with clang and GCC, in release-fast and at compile time; more than 1,700 of them agree. Two older mistakes came up on the way and are fixed: `bitcast` between odd integers kept high bits in C, and a constant that reads a 128-bit field of another constant crashed the compiler.

## 9. Not verified

- How often Zig's own library uses `noalias`: the copy at hand holds only part of it.
- GCC's manual advises against its `optimize` attribute outside debugging, and the pragma works by the same mechanism. Checked instead: GCC 16.2.1 gives the same 1,328,434 bytes of code for the compiler's own C with the pragma as with the flags, and with it as the programs' compiler the test suite passes, apart from one test whose own C headers only clang reads. GCC 13.3, Ubuntu 24.04's, was tried on the film pass and two small programs.
- MSVC, which chibi doesn't target yet, has neither the pragma nor `-march`.
- Everything here ran on one CPU. arm64 has no overlap-check difference to measure with clang, and GCC on arm64 wasn't timed.
