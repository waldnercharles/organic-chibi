# Importing C headers

Research date: 2026-12-08. Measured on the Ryzen 9 9900X with clang 22.1.8. The SDL3 headers are SDL 3.4.0's, from the copy in `~/.cache`, because Fedora's SDL3 package installs the 3.4.20 library without its headers. The glibc headers are `stdio.h`, `stdlib.h`, `math.h` and `string.h`. This sheet sets out what the roadmap's "C headers imported through clang" step leaves open. The owner put that step first in the second thread's chain on 2026-12-08 (option B).

## Summary

- **The design is decided (2026-11-09).** `const SDL := import "SDL3/SDL.h"` runs clang on a cache miss and writes ordinary chibi declarations. It caches them under the hash of every header clang read, plus the target and the defines. A declaration it can't translate becomes a stub that is an error only where code uses it.
- **`translate/` doesn't cover headers.** It translates the functions a `.c` file defines, and only the declarations they use. On SDL3 it declares no records, and a pointer to `SDL_Event` becomes `?*u8`.
- **clang's JSON is 420 times the size of the C it describes.** For `SDL3/SDL.h`, clang writes 109.6 MB of JSON in 0.18 s. The same headers preprocess to 261 KB of C in 0.01 s. The JSON holds no macros.
- **Macros hold many of SDL3's constants.** Of the 1,392 object-like macros whose names start with `SDL_`, clang's expansion turns 233 into numbers and 564 into strings. Some numbers only appear after expansion: `SDL_WINDOW_FULLSCREEN` is written `SDL_UINT64_C(0x0000000000000001)`.
- **Prior art.**
  - Zig moved translate-c onto Aro, its own C front end, and out of the language into a build-system package.
  - D's ImportC parses preprocessed C with its own parser.
  - Swift and Rust's bindgen translate only object-like macros whose tokens form a literal or a simple expression, and Go's cgo asks the C compiler. D has translated function-like macros into function templates since 2024, and Zig translates them into functions, with helpers that redo C's arithmetic.
  - Zig turns a declaration it can't translate into a `@compileError`, which is the same idea as chibi's stub.
- **Decided 2026-12-08:**
  - A declarations-only reader in the compiler reads clang's preprocessed C (R-C). That reader later becomes chibi's own header parser.
  - Misses are cached per user, and a command writes a translation to commit (K-A). The curated libraries ship translations made this way.
  - A written `*void` is C's untyped pointer. Any pointer converts to it implicitly, and back only through `bitcast`. `*T` with `T = void` in generic code is a different type with no spelling.
  - The import drops a prefix it names, as Odin's `link_prefix` does: `sdl.Init`, `sdl.Window`.
  - The curated libraries read as if written in chibi, as Odin's `vendor:` bindings read as Odin. `?` is the exception: a pointer is `*T` unless NULL means something to the library. The owner wants that judged as correctly as the evidence allows, because the same method will serve Box2D and Box3D.
- **Decided 2026-12-10:**
  - The curated bindings are generated from the headers and the evidence, and people's edits are merged into each regeneration one declaration at a time (B-D, section 7).
  - The curated libraries judge NULL from the source first, then the docs, then a person (section 8).
  - A raw import's pointer parameters are `*T`, its results and fields `?*T`, and its `void *` parameters `?*void`, unless the header says otherwise (section 8). Since 2026-12-29 such a `*T` also takes a `nil` that the call writes (section 15).
  - A failed call returns a chibi error wherever it leaves nothing to return, and a call that only acts keeps C's `bool` (E-D, section 8).
- **Odin writes its SDL3 bindings by hand, and keeping them right has a cost.** About 21 of the 117 commits to `vendor/sdl3` fixed wrong declarations, 7 of them about which pointers may be nil (section 7).
- **SDL3's docs and source together settle most pointers.** Of 1,494 pointer parameters, the docs say 230 accept NULL and 94 don't. The source rejects NULL for 605 of the 1,170 the docs don't mention, and reading what a function does with the pointer, one call deep, settles 148 more. Of 264 pointer results, 161 are NULL on failure and 55 are NULL to mean "none" (section 8, corrected the same day).
- **SDL's API changes little between releases.** From 3.4.0 to 3.4.22, eleven monthly releases, no function was added or removed. From 3.2.0 to 3.4.0, 38 functions were added and none removed (section 7).
- **Where the source shows that NULL fails, it outranks the docs.** `SDL_SetWindowShape`'s docs have said since 3.2.0 that NULL removes the shape, but a NULL failed in 3.2.0 and crashed in 3.4.0, and it works in 3.4.22 (section 8).
- **Decided 2026-12-10: a raw import turns a function-like macro into a function that computes what C computes,** with C's conversions written out (M-D, section 4). Constants come from clang's expansion of each object-like macro (M-B).
- **Decided 2026-12-15: a raw import's names follow option C.** `.prefix` takes a list and the longest prefix a name starts with comes off, a struct, union or enum tag takes its bare name unless an ordinary name has it, and two C names that the prefixes would give one name keep their C names. D, a function that names each C name, came on 2026-12-21; section 10 has its rules.
- **Built 2026-12-21: more macros.** Field results, pointer casts, `(void)x`, the comma, NULL arguments, assignments through a pointer and calls through function pointers. Section 11 has the rules and what stays unsupported.
- **Built 2026-12-21: C's struct layouts.** Packing, alignment, bitfields, unnamed members and flexible arrays keep C's size and offsets. Before, 217 structs in 46 headers came through empty, with size 0 and no message. Section 12 has the rules.
- **Built 2026-12-22: bitfields and unnamed members under C's names,** as `pair.val_i` and `inst.mask`, where the first version made up `pair.anon_0.val_i` and `inst.bits_0.mask`. chibi's own structs may hold unnamed members too.
- **Built 2026-12-22: what a header defines.** The bodies of `static` and `inline` functions, struct and array constants such as raylib's `RED`, and macros whose value is known only at run time, as `b2.B2_HUGE()`. Section 13 has the rules and the holes.
- **Built 2026-12-22: the cache.** A cached import of SDL3 adds 0.10 ms to a build, against 26 ms without the cache, and a build declares only the names the program uses. Section 5 has the rules and what goes unnoticed.
- **Built 2026-12-22: the command.** `chibi c-header -o src/box2d.chibi box2d/box2d.h` writes a header's translation as an ordinary chibi file to commit. Section 14 has the rules, the counts and the holes.
- **Built 2026-12-28: how a declaration names its C symbol,** as `extern "SDL_*" { fn Quit() }` (section 16).
- **Built 2026-12-29: `nil` for a C parameter whose header doesn't say.** Such a parameter takes a `nil` that the call writes, and still refuses a pointer that may be nil and that nobody checked (section 15). Most programs of GLFW, miniaudio and SDL need it.

## 1. What the headers hold

| | SDL3 (`SDL.h`) | glibc (4 headers) |
|---|---|---|
| Headers clang reads | 110 | 71 |
| Preprocessed C (`clang -E -P`) | 261 KB, 4,970 lines, 0.01 s | 77 KB, 1,210 lines, 0.01 s |
| clang's JSON syntax tree | 109.6 MB, 0.18 s, 80 MB of memory | 5.9 MB, 0.02 s |

SDL3's own headers declare:
- 1,252 functions, 15 of them `static inline` with bodies, such as `SDL_RectEmpty` and `SDL_PointInRect`;
- 351 typedefs;
- 165 structs and unions, with no bitfields (glibc's four headers have one);
- 96 enums and 18 static asserts.

They define 1,991 macros: 159 function-like, and the rest object-like, among them 296 `SDLK_` key codes. They write `void *` 261 times and `const char *` 349 times. They also declare 41 structs only as `typedef struct SDL_Window SDL_Window;`, with no body, as handles.

clang's expansion of the 1,392 object-like macros whose names start with `SDL_` gives:

| Expansion | Count | Example |
|---|---|---|
| A string | 564 | `SDL_HINT_RENDER_VSYNC` is `"SDL_RENDER_VSYNC"` |
| An SDL2 name that SDL3 renamed | 510 | `SDL_APP_LOWMEMORY` is `SDL_APP_LOWMEMORY_renamed_SDL_EVENT_LOW_MEMORY`, so a use fails |
| An integer literal | 130 | `SDL_INIT_VIDEO` is `0x00000020u` |
| An expression of literals | 97 | `SDL_KMOD_CTRL` is `(0x0040u \| 0x0080u)` |
| Nothing | 63 | `SDL_PRINTF_FORMAT_STRING` |
| An attribute or builtin | 11 | `SDL_DECLSPEC` is `__attribute__ ((visibility("default")))` |
| A float literal | 6 | `SDL_FLT_EPSILON` is `1.1920928955078125e-07F` |
| A cast to an SDL type | 6 | `SDL_MOUSE_TOUCHID` is `((SDL_TouchID)-1)` |
| A function name or keyword | 5 | `SDL_memcpy` is `memcpy` |

Expansion matters. `SDL_WINDOW_FULLSCREEN` is defined as `SDL_UINT64_C(0x0000000000000001)`, and only clang's expansion gives `0x0000000000000001UL` on 64-bit Linux. Likewise, `SDL_WINDOWPOS_CENTERED` goes through the function-like `SDL_WINDOWPOS_CENTERED_DISPLAY(0)`.

The preprocessed text uses these GNU extensions:

| Extension | SDL3 | glibc |
|---|---|---|
| `__attribute__` | 1,513 | 919 |
| `__restrict` | 143 | 194 |
| `__inline` | 21 | 6 |
| `__extension__` | 4 | 19 |
| `__asm__` symbol names | 7 | 7 |
| `_Float32` and friends | 5 | 13 |
| `__builtin_va_list` | 2 | 1 |

The `__asm__` names matter for linking: glibc's `fscanf` is bound to the symbol `__isoc99_fscanf`.

`translate/` ran on a file that calls `SDL_PollEvent` and `SDL_Init`. It wrote `const SDL_EVENT_QUIT := 256` and `extern fn SDL_PollEvent(event: ?*u8) -> bool`, and left `SDL_Event` undeclared. Given only the headers, it writes nothing. cel-shooter's gap 5 run stopped at an enum constant in `SDL_events.h`; this smaller file translates without stopping.

## 2. Prior art

- **Zig.** translate-c used to link libclang into the compiler. In Zig 0.16 it is based on Aro, a C front end written in Zig, according to Zig's forum and a 0.16 guide. `@cImport` is deprecated in favour of the build system's translate-c step, which is becoming a separate official package ([ziggit](https://ziggit.dev/t/is-translatec-going-to-be-removed/15042), [guide](https://www.luisllamas.es/en/zig-translate-c-tool/), [Aro](https://github.com/Vexu/arocc)).
  - A macro or declaration it can't translate becomes `@compileError("unable to translate macro: …")`, an error only where code uses it ([ziggit](https://ziggit.dev/t/stm32-hal-import/10139)).
  - Its cache manifest lists every input file with its file status and hash. A hit re-checks each listed file ([Build/Cache.zig](https://zstd-live.pages.dev/0.14.1/Build/Cache.zig.html)).
  - Translated macros lean on helpers in Zig's standard library that redo C's rules: `ArithmeticConversion(A, B)` gives C's usual arithmetic conversions, and `cast`, `div`, `rem` and `promoteIntLiteral` convert, divide and type literals as C does ([helpers.zig](https://zstd-live.pages.dev/0.15.0-master/zig/c_translation/helpers.zig.html)).
- **D.** ImportC "is designed to compile C files after they have been first run through the C preprocessor", with D's own C parser ([spec](https://dlang.org/spec/importc)).
  - A `#define` of a literal becomes `enum COLOR = 0x123456;` ([spec change](https://github.com/dlang/dlang.org/pull/3771/files)).
  - A constant defined as an expression failed to import ([bug 23513](https://issues.dlang.org/bugs/23513/)).
  - Since 2.108 (2024), a function-like macro becomes a function template: `#define ADD(a, b) a + b` becomes `auto ADD(T1, T2)(T1 a, T2 b) { return a + b; }` ([announcement](https://lists.puremagic.com/pipermail/digitalmars-d/2024-February/339549.html), [PR 16199](https://github.com/dlang/dmd/pull/16199)). The spec shows what differs from C: `ADD(1, 2) * 4` is 9 in C and 12 in D, and with `DOUBLE(x)` written `((x) + (x))`, `DOUBLE(i++)` leaves `i` at 1 in D and 2 in C ([spec](https://dlang.org/spec/importc)). D's integer arithmetic promotes and converts as C's does, so the templates compute what the macros compute. In 2023 Walter Bright had said he would rather fail than translate wrongly ([forum](https://forum.dlang.org/post/ktpksrciioczzrmigbhs@forum.dlang.org)).
- **Swift.** ClangImporter imports object-like macros "that use literals for string, floating-point, or integer values, or use operators like +, -, >, and == between literals or previously defined macros" ([Apple](https://developer.apple.com/documentation/swift/using-imported-c-macros-in-swift)). `(unsigned char)78` didn't import ([forum](https://forums.swift.org/t/bug-limitation-in-clang-importer-with-typecast-defines/39421)).
- **Rust's bindgen.** It turns simple object-like macros into constants through its `cexpr` evaluator. It doesn't expand function-like macros, an issue open since 2017 ([#753](https://github.com/rust-lang/rust-bindgen/issues/753)), because it "doesn't include a reimplementation of the C preprocessor" ([LWN](https://lwn.net/Articles/992693/)).
- **Go's cgo.** It asks gcc for the `#define`s in use and takes simple ones directly. It classifies other names by compiling probe code and reading the errors and the DWARF debug info ([gcc.go](https://go.googlesource.com/go/+/HEAD/src/cmd/cgo/gcc.go)). The DWARF route has broken on how gcc and clang encode unsigned constants ([#39136](https://golang.org/issue/39136)).
- **Odin** doesn't import headers. Its `vendor:` bindings are written by hand and ship with the compiler; section 7 has what `vendor:sdl3` uses and what keeping it right has cost. **Jai** (unverified) doesn't import headers either: generators built on libclang write bindings ahead of time, and projects commit them.
- **Nim's c2nim** turns function-like macros into templates, which expand at each call under Nim's rules. Only a subset converts, and its output is meant to be edited by hand ([gist](https://gist.github.com/Varriount/42643edc4e817f767251bd4c75d58c22), [c2nim](https://github.com/nim-lang/c2nim)).
- **SDL3-CS** generates C# from clang's output and records the intent of 565 pointer parameters by hand. **Rust's `libc` crate** is written by hand, and its `ctest` tests check it against the real headers (section 7).

## 3. Where the translation runs

On a cache miss, clang has to read the headers. The question is what chibi gets from clang, and which code turns it into declarations. Here is `SDL_CreateWindow` in each form:

```c
// preprocessed C
extern __attribute__ ((visibility("default"))) SDL_Window * SDL_CreateWindow(const char *title, int w, int h, SDL_WindowFlags flags);

// clang's JSON gives the function type as a string, still to be parsed as C
"qualType": "SDL_Window *(const char *, int, int, SDL_WindowFlags)"
```

```chibi
// what either one becomes
extern fn SDL_CreateWindow(title: ?cstring, w: i32, h: i32, flags: SDL_WindowFlags) -> ?*SDL_Window
```

| | R-A: port `translate/` | R-B: new reader of clang's JSON | R-C: new reader of preprocessed C |
|---|---|---|---|
| What clang writes for `SDL.h` | 109.6 MB of JSON, 0.18 s | the same | 261 KB of C, 0.01 s |
| Macros | a second clang run | a second clang run | the same kind of run, with the macros added |
| Who parses C | clang. Types still arrive as strings like the one above, which `translate/` parses with its own C type parser | the same | chibi: declarators, attributes, `__asm__` names and the GNU extensions above |
| What it carries | 7,035 lines built for function bodies. Headers need records, unions, enums and macros it doesn't translate | only declarations | only declarations |
| Long term | replaced by chibi's own header parser | replaced by it | becomes it: a preprocessor in chibi later replaces `clang -E` |
| Main risk | porting code that headers don't need | memory and time on large headers: Windows.h is far larger than SDL | a header construct the reader misreads, where clang would have been right |

**Recommendation: R-C.** It reads 420 times less, needs one kind of clang run for declarations and macros, and is the first half of the parser the 2026-11-09 decision plans to write anyway.

Two safeguards cover its risk:
- **Unreadable declarations become stubs.** A declaration the reader can't parse becomes a stub, so a rare construct costs one declaration, not the whole import.
- **Layouts are checked against clang in the tests.** The tests compile a C file of `offsetof` and `sizeof` assertions for every translated struct, as cel-shooter checks its hand-written bindings today. SDL3's own 18 static asserts get checked against chibi's layout too.

R-B is the safer choice if the owner prefers to keep C parsing in clang until chibi's own preprocessor exists.

**Decided 2026-12-08: R-C** (owner: "let's do R-C").

## 4. Which macros become constants

```c
#define SDL_INIT_VIDEO 0x00000020u
#define SDL_WINDOW_FULLSCREEN SDL_UINT64_C(0x0000000000000001)
#define SDL_HINT_RENDER_VSYNC "SDL_RENDER_VSYNC"
#define SDL_MOUSE_TOUCHID ((SDL_TouchID)-1)
#define SDL_BUTTON_MASK(X) (1u << ((X)-1))
```

| | M-A: the macro's own tokens | M-B: clang expands, chibi translates | M-C: M-B plus function-like macros |
|---|---|---|---|
| How | Translate a macro whose tokens are a literal or an operator expression of literals and earlier macros, as Swift, bindgen and D do | After the `#include`, write each object-like macro's name on its own line, let `clang -E` expand it, and translate any expansion that is a C constant expression (literals, operators, casts to known types, `sizeof`, enum constants) | Also translate function-like macros into generic chibi functions, as Zig does where it can |
| `SDL_INIT_VIDEO` | yes | yes | yes |
| `SDL_WINDOW_FULLSCREEN` | no, it calls a macro | yes | yes |
| `SDL_MOUSE_TOUCHID` | no, it has a cast | yes | yes |
| `SDL_BUTTON_MASK(X)` | stub | stub | `fn SDL_BUTTON_MASK(X: $T)`, which evaluates its argument once where C evaluates it on every use |
| SDL3 constants it finds | fewer than M-B; I didn't count them | 233 numbers, 564 strings and 6 casts | the same, plus some of the 159 function-like macros |

**Recommendation for constants: M-B.** M-C and the two options added on 2026-12-10 build on it, and differ only in what a function-like macro becomes.
- An SDL2 name such as `SDL_APP_LOWMEMORY` becomes a stub whose error names its `…_renamed_…` expansion.
- Empty macros and attributes are skipped.

A constant's type follows chibi's own rule for literals. A suffix or a cast gives a type: `0x00000020u` becomes `const SDL_INIT_VIDEO: u32 = 0x20`, `0x0000000000000001UL` a `u64` on 64-bit Linux, and `1.0f` an `f32`. An unsuffixed literal stays untyped, so `SDL_ALPHA_OPAQUE` (255) fits a `u8` field. A string becomes an untyped string constant, which passes as a `cstring`.

The suffix rule has a cost. `SDL_WINDOWPOS_CENTERED` expands to `(0x2FFF0000u|(0))`, so it becomes a `u32`, and `SDL_SetWindowPosition` takes `int` positions. chibi refuses a `u32` for an `i32` parameter, so a raw import writes `i32(sdl.WINDOWPOS_CENTERED)`, which compiles because the value fits (tested). Leaving suffixed constants untyped would trade this for another refusal: `flags := sdl.WINDOW_RESIZABLE` would make `flags` an `int`, which a `u64` parameter refuses (tested). The curated binding declares the position constants `i32`.

**Function-like macros under M-C.** clang's expansion of SDL3's 159 function-like `SDL_` macros, each called with placeholder arguments, gives:

| Expansion | Count | Example |
|---|---|---|
| An expression that uses each argument at most once | 79 | `SDL_AUDIO_BITSIZE(x)` is `((x) & (0xFFu))` |
| Nothing | 28 | `SDL_ACQUIRE(x)`, a thread-safety annotation |
| An expression that uses an argument more than once | 19 | `SDL_BITSPERPIXEL(format)` reads `format` three times |
| Strings built from an argument | 14 | `SDL_DLNOTE_JSON_ARRAY1(a)` |
| An attribute or a static assertion | 12 | `SDL_ALIGNED(x)` is `__attribute__((aligned(x)))` |
| Statements | 7 | `SDL_assert(x)` and `SDL_INIT_INTERFACE(iface)` |

A generic chibi function differs from such a macro in three ways:
- **It evaluates each argument once.** C pastes the argument's text at every use, so `SDL_BITSPERPIXEL(next())` calls `next` up to three times in C and once in chibi.
- **Arithmetic happens in the argument's type.** C converts `u8` operands to `int` and mixes signed and unsigned operands. A `$T` function computes in `T` and refuses mixed types. So `SDL_min(i, 2.5)` compiles in C and is an error in chibi, and `u8` arithmetic that C widens can overflow in chibi: a trap in checked builds, and a wrapped result in release-fast builds.
- **A call isn't a constant expression.** A macro gives a constant for an array size or a switch arm. A chibi call gives one in a `const`, which runs it while compiling.

M-C limited to the 79 macros that use each argument at most once removes the first difference. The second stays, and the 80 others stay stubs.

**In the curated libraries, people write the macros (2026-12-08).** A person writes each macro worth keeping as a typed chibi function, as Odin's `vendor:sdl3` has 98 procedures with bodies, such as `AUDIO_BITSIZE :: proc "c" (x: AudioFormat) -> Uint16`. The person picks the parameter and result types, so no call is refused for mixing types and nothing overflows where C would have widened; the person checks that no caller relied on a second evaluation; and a `const` runs the call while compiling. None of the three differences remains, and the 61 empty, attribute, string and statement macros need no binding. B-D's generator (section 7) writes the first draft of each, for that person to type and check. What the import itself makes of a function-like macro matters most in raw imports, where nobody reviews the translation.

**The owner on M-C (2026-12-10):** "I think my preference was originally M-C, but, can we discuss this further? What are the options and pros and cons of each?"

**Two more options.**
- **M-D: functions that compute what C computes.** The import writes out each conversion that C makes silently, through a few compile-time functions for C's rules: the integer promotions, the usual arithmetic conversions, casts that keep the bits as C's do, and wrapping arithmetic on unsigned types. A parameter whose type the body fixes, through a cast, a call to a C function or a comparison with an enum constant, takes that type; the others are generic. chibi has what this needs: a result type computed from the arguments (`-> $(…)`), functions that return types, `meta.kind`, `bitcast` and the wrapping operators. Zig's helpers are the same idea.
- **M-E: C's expression, expanded at each call.** The import keeps each function-like macro as C. A call substitutes its arguments and checks the result with C's rules, as a C compiler would. Nim's c2nim does this with templates, under Nim's rules.

**Measured on SDL 3.4.0 (2026-12-10).** A probe called each of the 159 function-like `SDL_` macros with the types its `\param` comments name, `int` where they name none, and by hand the pointers and arrays that 13 of them need. Clang compiled 88 of the calls as expressions; the earlier count's other expressions take a type or paste tokens, as `SDL_static_cast` and `SDL_UINT64_C` do. Seven of the 88 need what a function can't take: the variable itself (`SDL_zero`, `SDL_zeroa` and `SDL_arraysize`), the argument's text (`SDL_STRINGIFY_ARG`), or a `static inline` function, which has no symbol to bind (`SDL_SwapFloatBE` and the two `size_t` overflow checks). That leaves 81 macros that compute a value. Clang's syntax tree of each call shows every conversion C makes inside it:
- 18 read an argument more than once, among them `SDL_min`, `SDL_max`, the seven `SDL_ISPIXELFORMAT_` tests and `SDL_BITSPERPIXEL`. SDL's comment on `SDL_min` says it "double-evaluates both its parameters, so do not use expressions with side-effects here".
- One reads an argument only on some paths: `SDL_clamp(x, a, b)` reads `b` only when `x` isn't below `a`.
- Three convert between signed and unsigned with the types a program passes. `SDL_AUDIO_FRAMESIZE` multiplies the unsigned size of the format by the `int` channel count, which 3.4.22 fixed with casts. `SDL_WINDOWPOS_ISCENTERED` and `SDL_WINDOWPOS_ISUNDEFINED` mask an `int` position with `0xFFFF0000`, which doesn't fit an `int`, so C makes the position unsigned. SDL's own `SDL_video.c` passes them `int` positions.
- `SDL_min`, `SDL_max` and `SDL_clamp` mix types whenever their arguments do, as `SDL_min(n, 2.5)` with an `int` `n`.

**One macro, four ways.** `SDL_WINDOWPOS_ISCENTERED(X)` is `(((X)&0xFFFF0000) == 0x2FFF0000u)`, and a program asks it about `x: i32`. A window on a monitor to the left of the primary one has a negative `x`.
- M-B: a stub, whose error says to write the macro in chibi.
- M-C: `X & 0xFFFF0000 == 0x2FFF0000` with `X: i32` is refused: "4294901760 does not fit in `i32`" (tested). The conversion that makes it compile, `sdl.WINDOWPOS_ISCENTERED(u32(x))`, traps on a negative `x` with "value out of range" (tested), where C keeps the bits. The right conversion is `bitcast(u32, x)`.
- M-D: the function converts `X` as C does, with `bitcast`, so `x = -100` gives `false`, as in C.
- M-E: the expansion is checked as C, with the same result.

`SDL_min(n, 2.5)` with an `int` `n` compares and returns a `double` in C. M-C refuses it with "2.5 does not fit in `i32`" (tested), and M-D and M-E return what C returns. `SDL_min(next(), limit)` calls `next` twice in C when it returns the smaller value; M-C and M-D call it once, and M-E twice. `SDL_zero(rect)` zeroes `rect` under M-E and is a stub under the other three.

| | M-B: stubs | M-C: generic functions with chibi's arithmetic | M-D: functions with C's arithmetic | M-E: C's expression at each call |
|---|---|---|---|---|
| Prior art | Swift, bindgen, cgo | Zig, whose helpers redo part of C's rules | D since 2024, whose arithmetic is C's | Nim's c2nim, with Nim's rules |
| SDL 3.4.0's function-like macros it makes usable | none | 81 | 80; `SDL_clamp` stays a stub | 85, `SDL_zero` among them; the three that call a `static inline` function wait for those |
| Calls C accepts that chibi refuses | none to make | the position tests with an `int`, `SDL_AUDIO_FRAMESIZE` in 3.4.0, and `min`, `max` and `clamp` on mixed types | none | none |
| Results that differ from C | none | arguments read once; `clamp`'s last argument read always; `u8` arithmetic that C does in `int` can wrap, though no SDL macro does it | arguments read once, in 18 macros | none |
| In a `switch` arm or an array size | not usable | through a `const` | through a `const` | directly |
| What the compiler needs | nothing more | C expressions translated into chibi, with result types computed from the arguments | the same, plus the compile-time functions for C's rules | a checker for C's expressions inside chibi's checker |

**Recommendation: M-D.**
- It keeps what M-C offers: a raw import's macros work without anyone writing them by hand.
- It removes the difference the owner asked about on 2026-12-08. For number arguments without side effects, each function accepts what C accepts and returns what the macro computes. Reading each argument once is the difference left, and SDL's comments already tell callers not to pass arguments with side effects.
- M-C's refusals send people to the conversion that compiles, and for the position tests that conversion traps where C keeps the bits. The import knows C's rules, so its users don't need to.
- M-E matches C exactly, but it adds C's rules to chibi's checker, and a call that looks like a function call could read an argument twice or not at all.
- Under M-D a function-like macro stays a stub when it needs the variable itself, the argument's text or a type, when its body is statements, when C may skip one of its arguments (until 2026-12-22, section 11), or when it calls a `static inline` function (until 2026-12-22, section 13).
- In the curated libraries, B-D's generator types each draft from the `\param` comments, so `SDL_AUDIO_FRAMESIZE` arrives as `fn AUDIO_FRAMESIZE(x: AudioSpec) -> u32`, and a person edits less.

**Decided 2026-12-10: M-D** (owner: "Agreed.").

## 5. Where the cache lives

A hit has to be found without running clang. The cache entry keeps a manifest: the header's name, the target, the defines, clang's version, and the 110 files clang read, each with its size, modification time and hash. A build re-checks those files, and hashes one again only when its size or time has changed, as Zig's cache and ccache's direct mode do. A new header placed earlier on the include path goes unnoticed until the next miss, which is the same limit Zig and ccache accept.

| | K-A: per user | K-B: per project | K-C: committed beside the source |
|---|---|---|---|
| Where | `$XDG_CACHE_HOME/chibi/c`, by default `~/.cache/chibi/c`, as Zig's global cache and Go's `GOCACHE` | `.chibi-cache/` in the project, as Zig's `.zig-cache` | a `.chibi` file in the project, checked in |
| SDL3 translated | once per machine, target and set of defines | once per project | once, by whoever commits it |
| Needs clang | on a miss | on a miss | no |
| Stale when the headers change | never: the manifest catches it | never | until someone re-runs it |

**Decided 2026-12-08: K-A, with the command below** (owner: "I think the cache is still useful for disparate libraries the user may want"). The curated libraries of 2026-11-27 ship translations made with it, as Odin's `vendor:` ships its bindings with the compiler.

**Recommendation: K-A**, plus a command that writes a translation for committing. For example, `chibi c-header SDL3/SDL.h -o src/sdl.chibi` writes the same declarations as an ordinary chibi file, which the source then imports like any other. The roadmap's refactor needs this, because building chibi must not need clang once the compiler's own `extern fn` lists become imports. The committed file is plain chibi, with no special lookup. Built 2026-12-22 (section 14).

### How the cache works

Built 2026-12-22. An entry is one file. It holds the import's declarations as chibi text, a table that finds one by its name, what each declaration uses, and the size, inode, modification time and change time of every file clang read. A build maps the entry, checks its XXH3 checksum, asks the system for those files again (112 for SDL3, in 43 µs) and copies out the declarations it needs.

**A build declares only what the program uses.** It looks for `name.member` in the files that hold the import, and takes those declarations and everything they use, also from the program's other imports. The first version declared the whole header, and a cached SDL3 cost 1.76 ms. `chibi c --layouts` and an import with a naming function (section 10) still declare everything.

What an import adds to an empty program on one pinned core (medians of 200 runs, 20 without the cache):

| Header | Cached | Without the cache |
|---|---|---|
| `stdio.h` | 0.05 ms | 18 ms |
| `raylib.h` | 0.04 ms | 15 ms |
| `box2d/box2d.h` | 0.06 ms | 20 ms |
| `flecs.h` | 0.08 ms | 23 ms |
| `SDL3/SDL.h` | 0.10 ms | 26 ms |
| `vulkan/vulkan_core.h` | 0.11 ms | 25 ms |
| `openssl/ssl.h` | 0.19 ms | 50 ms |

A 24-line SDL3 program that uses 18 of its names takes 0.23 ms more than an empty one. The first import of a header costs 5% to 15% fewer instructions than before the cache, because a program declares less.

**What a build notices:**

| Change | How |
|---|---|
| A header that clang read, clang itself, or the compiler | its size, inode, modification time or change time differs |
| A header that now comes earlier on the include path | the paths clang would try first are in the entry as missing files |
| Another target, prefix list, `CPATH` or `C_INCLUDE_PATH`; on macOS another SDK | they are part of the entry's key |
| A damaged or half-written entry | the checksum; an entry is written to a file of its own and renamed |
| A header changed while clang ran | a file as new as the run keeps the result out of the cache, by the file system's own clock |

**Rules settled while building it:**

- **Times, not contents.** The plan was to hash a file whose time changed. A header touched without a change now costs one run of clang, about 25 ms, instead. Size and modification time alone wouldn't be enough: Fedora's headers carry their package's build date.
- **Where a header is found.** `import "x.h"` looks beside the importing file, then on clang's include path. The folder `chibi` runs in plays no part. Until then, a header in that folder won. A header from the include path has one entry, which every project of the user shares.
- **An unusable cache folder is no error.** The import then runs clang on every build, so `XDG_CACHE_HOME=/dev/null` turns the cache off.
- **Size.** An entry takes 62 KB for `stdio.h` and 923 KB for SDL3. Once a day a build deletes the entries unused for 30 days, with `find`.
- **A header that fails** is reported at its first import, and clang doesn't run again for the others.

**Taken from others.** Zig's cache compares size, inode and modification time, uses the file system's clock to distrust files that are too new, and keeps `XDG_CACHE_HOME` on macOS too (`Build/Cache.zig` of 0.17.1). ccache's direct mode also stores the include files so that a hit runs no preprocessor, protects entries with an XXH3 checksum, and doesn't notice a header that comes to exist earlier on the include path ([manual](https://ccache.dev/manual/latest.html)). Go refreshes an entry's time at most once an hour and deletes entries unused for five days ([cache.go](https://raw.githubusercontent.com/golang/go/master/src/cmd/go/internal/cache/cache.go)). Left out: Zig's and ccache's hash of a file whose times differ, and ccache's size limit.

**Holes:**

- A header that comes to exist earlier on the include path is noticed only for the header the import names, not for one that it includes.
- `__has_include` of a file that appears later, clang's configuration files, and `__DATE__` aren't noticed.
- A name made while compiling, as in `sdl.$("Get", name)`, isn't in the source, so such an import takes the whole header (built 2026-12-31). So does each import of a file that calls `parse`. A one-line program with SDL3 then compiles in 3.6 ms in place of 0.8.
- With three imports that hold two versions of a type, a new use can change which two share it (section 13), because an import shares only with the parts of the others that the program uses.

## 6. How C's declarations appear in chibi

| C | chibi | Why, and what else was considered |
|---|---|---|
| Names | the import drops a prefix it names (decided 2026-12-08): `sdl.Init`, `sdl.INIT_VIDEO`, `sdl.Window` | The owner chose Odin's example. Odin's `vendor:sdl3` binds `Init` to `SDL_Init` with `@(link_prefix="SDL_")` on its foreign blocks. It also turns flags into bit sets (`InitFlags :: distinct bit_set[InitFlag; Uint32]`) and event types into an enum used as `.QUIT`, which is curation by hand, not translation ([sdl3_init.odin](https://raw.githubusercontent.com/odin-lang/Odin/master/vendor/sdl3/sdl3_init.odin), [sdl3_events.odin](https://raw.githubusercontent.com/odin-lang/Odin/master/vendor/sdl3/sdl3_events.odin)). Zig and cgo keep C's names, so C documentation and search still apply. Dropping a prefix needs an `extern fn` whose name differs from its symbol, which glibc's `__asm__` names need anyway. SDL's key codes start with `SDLK_`, so dropping `SDL_` leaves `sdl.SDLK_ESCAPE` unless the curated binding renames them |
| `int`, `long`, `size_t` and other C integers | the target's sizes: `long` is `i64` on Linux and macOS and `i32` on Windows | The translation differs per target, which the cache key already includes |
| Plain `char` | `u8` in a function's signature, a field and a variable; C's own `i8` in the type of a function pointer and in a function with `...`, on every target but arm64 Linux, where C's `char` is unsigned and all of them are `u8` (2026-12-22) | A program's text is `u8`. But a C function relies on its caller to extend a `char` to 32 bits by its sign: with `u8` in the `extern fn`, `int as_int(char c) { return c; }` gives 226 for 226, where C gives -30. So the import writes two functions, a hidden `extern fn as_int_c(c: i8) -> i32` and `fn as_int(c: u8) -> i32 { return as_int_c(bitcast(i8, c)) }`. A function pointer has no room for a second function, so a callback is `fn(c: i8)`. A translated function whose address a C body takes gets a second version as well. Zig 0.17.1's `translate-c` writes `u8` on every target, and its program prints 226 (run on 2026-12-22). Odin's `c.char` is `u8`, "assuming -funsigned-char". Rust's `c_char` is `i8` or `u8` by target ([c_char](https://doc.rust-lang.org/std/ffi/type.c_char.html)), so its programs convert at every call |
| `T *` | in the curated libraries, `*T` unless NULL means something to the library (decided 2026-12-08); in a raw import, parameters `*T`, and results and fields `?*T`, unless the header says otherwise (decided 2026-12-10) | Section 8 has the evidence and the defaults. `*T` converts to `?*T` without a cast. Headers state nullability with clang's `_Nonnull` and `_Nullable`, common in Apple's SDKs and absent from SDL3, and with GCC's `nonnull` attribute, which appears 170 times in the four glibc headers. Clang's API notes give Swift nullability per parameter and result in a file beside the header ([API notes](https://clang.llvm.org/docs/APINotes.html)). [adopt-or-settle.md](adopt-or-settle.md) 2.5 recommended `?[*]T` for pointers to numbers; out-parameters such as `SDL_GetWindowSize(window, &w, &h)` would then need a conversion, since `*i32` doesn't convert to `?[*]i32` (tested). Zig made a separate C pointer type, `[*c]T`, nullable and indexable, and Swift and Kotlin have their own third kinds; deciding each pointer's kind avoids one |
| `const char *` | `?cstring` | String literals and `cstring` values pass as they are (tested). A `char *` buffer becomes `?[*]u8` |
| `void *` | `*void` (decided 2026-12-08), or `?*void` by the rules above; a raw import's `void *` parameters are `?*void` | A written `*void` is C's untyped pointer: no dereference, no indexing, and no deducing a generic's `T` from it. Any pointer converts to it implicitly, and back only with `bitcast`, which checks alignment. SDL3 writes `void *` 261 times. 39 of its 70 `void *` parameters are `userdata`, which SDL passes on and never dereferences. The hand-written bindings use `?[*]u8`, so every caller needs a `bitcast` |
| A struct with no body, as `SDL_Window` | a struct with no body, `struct SDL_Window` (2026-12-22; before, an empty one, `struct SDL_Window {}`, as Odin's `Window :: struct {}`) | SDL3 has 41 such handles. The hand-written bindings use `*u8`, so a window passed where a renderer is expected compiles. With empty structs it is an error today: "`*SDL_Window` and `?*SDL_Renderer` don't mix without a conversion" (tested). Since 2026-12-21 a value of such a type is an error too (section 12); Odin accepts one, and seven of its bindings took a `Window` by value until a user's program crashed (section 7) |
| A struct or union with a body | a chibi struct or union, which already has C's layout | Section 12 has the rules for packing, alignment, bitfields, unnamed members and flexible arrays |
| `enum` | in a raw import, its C integer type, as `const SDL_EventType := u32`, with each constant an untyped integer constant; in the curated libraries, an open enum, as `enum EventType: u32 { quit = 0x100, …, _ }` | In a raw import, `e.type == SDL.SDL_EVENT_QUIT` must compile with `type` a `Uint32` field. `u32 == i32` doesn't (tested), and a chibi enum would need a conversion at every such comparison. The curated binding declares the fields that hold one as that enum, so `e.type == .quit` compiles, as Odin's `.QUIT` does, and the `_` admits values a later SDL adds |
| Flags, as `SDL_INIT_VIDEO` | in a raw import, constants; in the curated libraries, a packed struct, as `struct InitFlags: u32 { timer: bool, unused: u3, audio: bool, video: bool, … }`, so `sdl.Init(.{ .video = true })` | Odin's `vendor:sdl3` uses `bit_set` 20 times. A packed struct's literal folds to one constant, and `flags.video` reads one bit |
| A function pointer | an `extern fn` type | chibi already calls through `extern fn` values (2026-12-03) |
| `...` | chibi's `..` | It is already built for C calls |
| `static` and `inline` functions with a body | a chibi function with the same body (2026-12-22, section 13); a stub until then | A `static` function has no symbol to bind to; SDL3 has 15. A plain `inline` function whose body can't be translated is an `extern fn` instead, because C requires an external definition of it somewhere, and raylib's `rcore.c` has one for each of raymath's 146 |
| Any other function with a body | an `extern fn`, as if it had none | The file that includes the header as its implementation holds the symbol |
| `__asm__("__isoc99_fscanf")` | the `extern fn` binds to that symbol | chibi needs a way to give an `extern fn` a symbol other than its name |
| `_Static_assert` | checked against chibi's layout while importing | This checks the translation for free |

**Files that aren't headers, and defines.** A path that ends in `.h` is a C header. A library that is one `.c` file, as `stb_vorbis.c`, and a header that needs a `#define` before it, as cimgui's `CIMGUI_DEFINE_ENUMS_AND_STRUCTS`, need a small header of the program's own:

```c
#define STB_VORBIS_HEADER_ONLY
#include "stb_vorbis.c"
```

With that as `vorbis.h`, `import("vorbis.h", .prefix = "stb_vorbis_")` works (tested). An import of a `.c` path says to do this since 2026-12-21. The import has no option for a define yet.

## 7. How the curated bindings are made

The owner decided on 2026-12-08 that the curated libraries read as if written in chibi: names without the library's prefix, chibi's types and features wherever they fit, and `?` only where NULL means something. The owner then asked whether writing them by hand, as Odin does, is worth its cost, and whether its benefits can be had without that cost.

**What Odin's hand-written bindings give.** On 2026-12-08, `vendor/sdl3` on Odin's master had 57 files and 7,096 lines declaring 1,273 foreign procedures. It drops `SDL_` with `link_prefix` in 80 foreign blocks and uses Odin's types throughout: 116 enums, 20 bit sets, 53 distinct types, 209 multi-pointers `[^]T` for arrays, 43 `#by_ptr` parameters, `Maybe(^T)` 49 times where SDL allows nil, and 98 procedures with bodies in place of SDL's macros.

**What they cost.** `vendor/sdl3` has 117 commits from 2025-01-22 to 2026-12-01 ([history](https://github.com/odin-lang/Odin/commits/master/vendor/sdl3)). About 21 fixed declarations that were wrong, 7 of them about which pointers may be nil. Each was found by someone whose program misbehaved:
- Until 2025-02-12, seven window functions took `window: Window`, a value of the empty struct, instead of `^Window` ([9bf0b38](https://github.com/odin-lang/Odin/commit/9bf0b38)).
- Until 2025-04-15, `SetWindowMouseRect` took `#by_ptr rect: Rect`, which can't be nil, though SDL destroys the barrier when `rect` is NULL ([990cc56](https://github.com/odin-lang/Odin/commit/990cc56)).
- On 2026-06-23, 17 months in, a commit titled "Correct numerous issues with SDL3 and add missing procedures" ([8f83598](https://github.com/odin-lang/Odin/commit/8f83598)).

**How others avoid writing everything.** SDL3-CS, the C# binding, generates its code from clang's output, through c2ffi's JSON. In `UserProvidedData.cs` it records by hand the intent of 565 pointer parameters, among them 211 outputs, 84 references, 45 arrays and 55 still unknown, changed in 38 commits from 2024-09 to 2026-01 ([file](https://github.com/flibitijibibo/SDL3-CS/blob/main/GenerateBindings/UserProvidedData.cs)). Clang's API notes set names and nullability for Swift in a file beside the headers. Rust's `libc` crate is written by hand, and its `ctest` tests compile the real headers and compare sizes, alignments, field offsets, constants and function signatures ([ctest](https://crates.io/crates/ctest)).

```c
/**
 * \param window the window that will be associated with the barrier.
 * \param rect a rectangle area in window-relative coordinates. If NULL the
 *             barrier for the specified window will be destroyed.
 */
extern SDL_DECLSPEC bool SDLCALL SDL_SetWindowMouseRect(SDL_Window *window, const SDL_Rect *rect);
```

```chibi
extern fn SetWindowMouseRect(window: *Window, rect: ?*Rect) -> bool
```

The chibi line binds `SDL_SetWindowMouseRect` through a prefix the file names once; how it names it comes with the step.

| | B-A: by hand, as Odin | B-B: by hand, checked against the headers | B-C: generated from notes, as SDL3-CS |
|---|---|---|---|
| What people edit | the binding | the binding, starting from the import's draft | a notes file, and a second file for helpers the notes can't express |
| What a binding can use | any chibi feature | any chibi feature | what the notes format can say |
| SDL3's first version | 1,271 functions typed by hand | the import's draft: prefixes dropped, enums, flags, and nullability from section 8's evidence | the generator's output |
| A new SDL release | someone reads the changelog | the check lists new and changed declarations, each with a draft | regenerate, then add the notes the generator asks for |
| Odin's `window: Window` | found by a crash | the check fails: C takes a pointer there | can't happen |
| Odin's `SetWindowMouseRect` | found by a user | the check reports that SDL's docs and source accept NULL | the notes decide, warned by the same evidence |

The first recommendation was B-B. The check it described runs in the test suite and whenever a library is updated:
- It fails when an `extern fn` names no C function, or passes its arguments or result differently from C, and when a struct's size, alignment or field offsets differ from clang's, which the layout test of section 3 already compiles.
- It lists each pointer whose `*T` or `?*T` contradicts the evidence of section 8, for a person to confirm.
- It lists the declarations the header has and the binding lacks, each with a draft.

**The owner on B-C (2026-12-08):** "I like that B-C is deterministic and can be re-run as often as SDL changes. Especially as SDL3 is in active development. It would be nice if there was a way to do B-C, but, patch the notes or something to fit chibi better, and then fix our patch whenever there's conflicts."

**B-D: generated, with people's edits merged into each regeneration.** The generator writes the whole binding from the headers and the evidence of section 8: prefixes dropped, enums, flags, nullability, and the wrappers that failures need. People edit that binding directly, in plain chibi, as in B-A and B-B. Beside it the repository keeps the generator's last output, so the difference between the two files is the patch. When SDL changes, the generator runs again, and a three-way merge carries the patch over one declaration at a time:
- A declaration nobody edited takes the new output.
- A declaration SDL didn't change keeps its edit.
- A declaration both changed is a conflict. A person settles it with the old output, the edit and the new output side by side.
- An edit that the new output also makes leaves the patch.

Copier, which generates projects from templates, updates them the same way: it regenerates from the newer template, keeps the owner's changes, and marks conflicts as `git merge` does ([docs](https://copier.readthedocs.io/en/stable/updating/)). The merge here goes by declaration rather than by line. With `git merge-file` (git 2.56.1), an edit conflicted with a declaration added on the very next line. A blank line between declarations avoided that, but an edit that the new output also made still conflicted when a declaration was added beside it. The generator knows each declaration's C name, so it can pair them instead.

**How much SDL changes.** SDL releases about once a month: 3.4.0 on 2026-01-01, then eleven patch releases up to 3.4.22 on 2026-12-01. Compared with the script of section 8:
- From 3.4.0 to 3.4.22, no function was added or removed. Two declarations gained a `const`, which chibi doesn't spell, so their translation stays the same. `SDL_CreateAudioStream`'s `src_spec` and `dst_spec` gained "May be NULL." The pen events gained two fields, two enums gained a value each, ten hints and properties were added, and a few macros changed, among them `SDL_AUDIO_FRAMESIZE`, which now multiplies as `unsigned int`.
- From 3.2.0 to 3.4.0, a year apart, 38 functions were added and none removed. Seven changed an `int` to a named type, as `SDL_HapticEffectID`.

Each change touches one declaration, so a conflict needs SDL to change a declaration that a person also edited. A binding that writes `SDL_AUDIO_FRAMESIZE` as a typed function, as Odin's does, would get a conflict there, which is where a person needs to look.

| | B-B: by hand, checked against the headers | B-C: generated from notes | B-D: generated, edits merged in |
|---|---|---|---|
| What people edit | the binding, starting from the import's draft | a notes file, and a file of helpers | the binding |
| What a binding can use | any chibi feature | what the notes format can say | any chibi feature |
| A new SDL release | the check lists new and changed declarations, and a person adds each | regenerate | regenerate: new declarations arrive, and a person settles a conflict wherever SDL changed an edited declaration |
| Runs again on every release | no | yes | yes |
| When the generator improves | nothing changes | every binding gains | every binding gains, and edits it now makes leave the patch |
| Odin's two bugs | the check reports both | can't happen; the notes decide nil | the generator gets both from the evidence, and the check lists an edit that contradicts it |

**Recommendation: B-D.** It keeps what the owner likes in B-C, a deterministic generator that runs on every release, without B-C's limit: an edit can use any chibi feature, and no notes format has to grow to express it. B-B's check stays, run on the merged binding in the tests. Vulkan's generator reads its registry, `vk.xml`, which already records which pointers are optional and which parameter holds an array's length.

**Decided 2026-12-10: B-D** (owner: "Agreed.").

## 8. Which pointers may be NULL

Measured 2026-12-08 on SDL 3.4.0's headers and source. A script read each function's `\param` and `\returns` comments and found its definition in `src/` for 1,256 of the 1,271 documented functions. It sorted each comment by its wording ("may be NULL", "NULL to …", "if non-NULL", "may not be NULL"), and each definition by how it treats the pointer. SDL rejects NULL with `CHECK_PARAM(invalid)` (567 uses), which asserts in debug configurations and returns an error otherwise, and with `CHECK_WINDOW_MAGIC` and its kin (about 340 uses); a test such as `if (w)` accepts it. Both sorts are heuristic, so the counts are approximate.

Corrected the same day: the first count read "Must not be NULL" and "NULL is not permitted!" as allowing NULL, which put 82 parameters in the wrong row, mostly those of SDL's string and memory functions, and it missed checks joined with `||`, as in `if (!queue || !outcome)`. The table below is the corrected one.

| Docs say | Pointer parameters | Source accepts NULL | Source rejects NULL | Both | Source doesn't check | No body found |
|---|---|---|---|---|---|---|
| NULL is allowed | 230 | 159 | 5 | 2 | 62 | 2 |
| nothing | 1,170 | 137 | 605 | 21 | 372 | 35 |
| NULL isn't allowed | 94 | 6 | 6 | 0 | 82 | 0 |

- **Where both speak, they mostly agree.** Of the 230 parameters documented as accepting NULL, the source rejects 5. Two of those comments describe what the pointer receives: `SDL_CreateWindowAndRenderer`'s `window` is "a pointer filled with the window, or NULL on error". The other three allow NULL only in some cases, as `SDL_MapRGB`'s `palette`, which an indexed format needs. Of the 94 documented as not accepting NULL, the source handles NULL in 6, such as `SDL_vsnprintf`'s `text`; there the docs are the narrower promise.
- **The source settles most of what the docs leave out.** It rejects NULL for 605 of the 1,170 undocumented parameters, which become `*T`. It accepts NULL for 137: 71 are outputs written only when present (`if (value) { *value = data; }` in `SDL_ReadU8`), 16 are destroy and release functions that ignore NULL, as `free` does, 10 are strings read as empty (`SDL_GetStringProperty`'s `name`), and 40 are other cases.
- **Reading what the function does with the pointer, one call deep, settles 148 of the 372 it doesn't check.** 25 are dereferenced on every path and 101 are passed to a function that rejects or dereferences them, so all 126 are `*T`: a dereference on every path means NULL crashes. 22 are passed to a function that accepts NULL. `SDL_CreateAudioStream` hands `src_spec` and `dst_spec` to `SDL_SetAudioStreamFormat`, documented as "if NULL, it is not changed", and SDL 3.4.22's docs added "May be NULL." to both.
- **The other 224 need a person, or deeper reading.** About 54 are dereferenced only on some paths, which says nothing about the others; the script's reading is roughest here, since platform `#ifdef`s and loops look like branches to it. 25 go through a backend's function pointer, so every backend counts. 78 are passed somewhere the script didn't follow, and 67 are stored or unused, as `userdata` mostly is.
- **A pointer that may be NULL only when its length is 0 becomes a slice.** `SDL_ReadStorageFile` rejects a NULL `destination` only when `length > 0` (`CHECK_PARAM(length > 0 && !destination)`). As a chibi slice, `destination: []u8`, an empty buffer needs no pointer, and `?` doesn't come up.
- **104 of the 230 are outputs,** as `SDL_GetWindowSize`'s `w` and `h` ("a pointer filled in with the width of the window, may be NULL"). With the 71 undocumented ones, 175 outputs could become results and leave the question.

Of 264 functions that return a pointer, 161 return NULL on failure, 55 return NULL to mean "none" (`SDL_GetCurrentAudioDriver` returns "NULL if no driver has been initialized"), and 48 never return NULL. In all, 615 functions report failure through `SDL_GetError()`, 365 of them with a `bool`.

**Other bindings as evidence.**
- Odin's `vendor:sdl3` writes `Maybe(^T)` on 48 of the 126 inputs SDL documents as accepting NULL, mostly rectangles and textures, and on none of the 104 outputs. It leaves 35 such inputs as plain `^T`, among them `OpenAudioDevice`'s `spec` ("Can be NULL to use reasonable defaults"). It writes `Maybe` on 4 parameters SDL documents as "may not be NULL": the rectangles of `BlitSurfaceUnchecked` and `BlitSurfaceUncheckedScaled`, which go straight to the blitter. In Odin a `^T` can be nil, so neither spelling binds a caller; in chibi a `*T` refuses `nil`, and copying Odin would refuse `GetWindowSize(window, nil, &h)`, which C and Odin accept.
- SDL3-CS records outputs, references and arrays, not nullability. C#'s `ref` and `out` can't be null, so it marks `SDL_GetWindowSize`'s `w` and `h` as `Out` although SDL accepts NULL there.
- Zig's `std.c` declares libc by hand: `fopen` returns `?*FILE` and `getenv` `?[*:0]u8`, and 25 of its 324 functions return an optional pointer.
- For glibc, the headers' `nonnull` attributes are the main evidence, with 170 uses in four headers.

Reading another binding as evidence is fine. Copying its data into chibi's repository would be vendoring, which needs the owner's notice first.

**Defaults.**
- **The curated libraries:** `*T`, unless NULL means something to the library. The owner wants that judged as correctly as the evidence allows: "I think I'd rather be as correct as possible; as I want to use this method for future libraries as well, like Box2D and Box3D" (2026-12-08). The recommendation put the docs first, and the owner put the source first (2026-12-10): "I would argue that the source should be ranked higher than docs." Decided, in this order:
  1. The source. A pointer that the function rejects or dereferences whenever it gets that far gives `*T`, whatever the docs say. A rejection that depends on another argument, as `SDL_MapRGB`'s `palette`, which only indexed formats need, leaves the question to the docs.
  2. The docs, where the source shows NULL is safe or says nothing. A documented meaning for NULL gives `?*T`. NULL that the source only tolerates, as a no-op or an empty string, stays `*T`, and so does "must not be NULL". A pointer handed to a function that documents NULL gets what that function documents.
  3. A person, for the rest, and for every pointer whose source and docs disagree, which the generator lists.

  SDL shows why the source goes first. `SDL_SetWindowShape`'s docs have said since 3.2.0 that a NULL `shape` removes the window's shape. In 3.2.0 the function passed `shape` to `SDL_ConvertSurface`, which rejected NULL, so the call failed. In 3.4.0 `SDL_ConvertSurface` passes `surface->props` on before anything checks `surface`, so the call crashes. 3.4.22 tests `shape` first and does what the docs say. Read from the source, the binding is `*Surface` for 3.4.0 and `?*Surface` for 3.4.22, and B-D's regeneration picks the change up.

  The source can mislead too, which is why it decides only where NULL fails. In SDL 3.4.0, the source and the docs disagree on 17 parameters:
  - 7 where the docs allow NULL and the source rejects it. `SDL_SetWindowShape` is the one real case. Two of `SDL_CreateWindowAndRenderer`'s comments describe what the pointer receives. The other four reject NULL only in some cases: `SDL_MapRGB`'s and `SDL_MapRGBA`'s `palette`, and the `data` of `SDL_SaveFile` and `SDL_SaveFile_IO` when the size isn't 0, which a slice settles.
  - 10 where the docs forbid NULL and the source copes. With a NULL `text`, `SDL_snprintf`, `SDL_vsnprintf` and their two wide kin return the length the output needs, as C's `snprintf` does; as slices they need no pointer. `SDL_vsnprintf`, `SDL_vswprintf` and `SDL_vasprintf` print an empty string for a NULL format, and SDL's own iconv reads a NULL encoding as the locale's, as it reads "", while the build that uses the system's `iconv_open` passes the NULL on. Those five are tolerated, so they stay `*T`. `SDL_CreatePopupWindow` stores its `parent` in a property, which accepts NULL, and `SDL_CreateWindowWithProperties` rejects it a call later, deeper than the script read.

  Under these rules, each of the 17 gets the type that matches what SDL does in that version. Outputs that become results, and pointers with a length that become slices, leave no pointer to mark. Box2D's and Box3D's headers rarely mention NULL, so there the source carries the evidence: they check their arguments with `B2_ASSERT` (759 uses in `src/`) and `B3_ASSERT` (1,050).
- **A raw import (decided 2026-12-10; owner: "Confirmed."):** parameters `*T` unless the header says NULL is allowed, results and fields `?*T` unless the header says they're never NULL, and `void *` parameters `?*void`, because libraries pass them on. A header says so through `_Nullable` and `_Nonnull`, GCC's `nonnull` and `returns_nonnull`, C's `[static 4]`, and, if the reader keeps comments (`clang -E -C`), comments such as SDL's. Each default fails safe. A parameter wrongly marked `*T` costs a compile error where a caller has a pointer that may be nil, and `?? nil` passes it anyway (section 15, built 2026-12-29; until then a `nil` was refused too). A result wrongly marked `*T` would let a NULL through unchecked. A function whose body the import translates needs no guess: its parameter is `?*T` when the body tests it for NULL (section 13).

**Failures.** C reports failure through a result: SDL3's 161 pointer results are NULL on failure, and its 365 `bool` results are `false`. chibi has errors (`-> !T`, `try`, `catch`), so a curated binding can return one instead, `error.sdl`, with the message from `sdl.GetError()` as in C. Here is the same start and frame under each option.

(Found on 2026-12-31: `sdl.RenderClear(renderer)` on a line of its own, as in E-A, E-B and E-D below, doesn't compile, because chibi doesn't drop a `bool` silently. [sdl3.md](sdl3.md) section 3 has the ways out.)

E-A returns C's results, so each create needs a check:

```chibi
fn run() -> i32 {
    if !sdl.Init(.{ .video = true }) {
        log(sdl.GetError())
        return 1
    }
    window := sdl.CreateWindow("cel-shooter", 1280, 720, .{ .resizable = true })
    if !window {
        log(sdl.GetError())
        return 1
    }
    renderer := sdl.CreateRenderer(window, nil)
    if !renderer {
        log(sdl.GetError())
        return 1
    }
    while running {
        sdl.RenderClear(renderer)
        sdl.RenderFillRect(renderer, &player)
        sdl.RenderPresent(renderer)
    }
    return 0
}
```

chibi still refuses to pass an unchecked window on, because `CreateRenderer` takes `*Window` and a `?*Window` doesn't convert to it. In chibi, E-A is long but not unsafe.

E-B makes each create one line, while `Init` and the draw calls still return `bool`:

```chibi
fn run() -> !void {
    if !sdl.Init(.{ .video = true }) {
        return error.sdl
    }
    window := try sdl.CreateWindow("cel-shooter", 1280, 720, .{ .resizable = true })
    renderer := try sdl.CreateRenderer(window, nil)
    while running {
        sdl.RenderClear(renderer)
        sdl.RenderFillRect(renderer, &player)
        sdl.RenderPresent(renderer)
    }
}
```

The caller handles the error once:

```chibi
run() catch {
    log(sdl.GetError())
    return 1
}
```

E-C puts `try` on every call that can fail, since chibi won't drop an error:

```chibi
fn run() -> !void {
    try sdl.Init(.{ .video = true })
    window := try sdl.CreateWindow("cel-shooter", 1280, 720, .{ .resizable = true })
    renderer := try sdl.CreateRenderer(window, nil)
    while running {
        try sdl.RenderClear(renderer)
        try sdl.RenderFillRect(renderer, &player)
        try sdl.RenderPresent(renderer)
    }
}
```

A frame that ignores draw failures writes `sdl.RenderClear(renderer) catch {}`. zig-gamedev's `zsdl` binds SDL3 this way: `pub fn renderClear(r: *Renderer) !void`.

Outputs separate the options too. Under E-A and E-B, `GetWindowSize` keeps C's shape, because its result already holds the `bool`. Its declaration takes `w: ?*i32, h: ?*i32`, since SDL accepts NULL there:

```chibi
w: i32 = 0
h: i32 = 0
sdl.GetWindowSize(window, &w, &h)
```

Under E-C the outputs become the result, as `w, h := try sdl.GetWindowSize(window)`, and no pointer is left to mark. Of the 175 optional outputs in section 8, 89 sit in the 51 functions that report failure with `false`, so under E-B they stay `?*T` parameters.

**E-D: errors wherever a failure leaves nothing to return.** This is E-B's own reason applied to every result: a call that gives something back, whether a pointer, an id, a count or outputs, returns an error when it fails, and a call that only acts keeps `bool`. Of the 615 functions that report failure through `SDL_GetError()`, 152 return a pointer, 98 an id, a count or a number, and 100 a `bool` with outputs; those 350 return errors. The other 265 return a `bool` and have no outputs, as `RenderClear` and `SetWindowTitle`, and keep it. The program is E-B's with one line changed: `w, h := try sdl.GetWindowSize(window)`.

Under E-B, E-C and E-D, the binding wraps each failing function, and B-D generates the wrappers:

```chibi
extern fn SDL_CreateRenderer(window: *Window, name: ?cstring) -> ?*Renderer

pub fn CreateRenderer(window: *Window, name: ?cstring) -> !*Renderer {
    renderer := SDL_CreateRenderer(window, name)
    if !renderer {
        return error.sdl
    }
    return renderer
}
```

| | E-A: C's results, as Odin | E-B: errors where a pointer result fails | E-C: errors for every failure, as zsdl | E-D: errors where nothing is left to return |
|---|---|---|---|---|
| `CreateWindow` returns | `?*Window` | `!*Window` | `!*Window` | `!*Window` |
| `GetWindowSize` returns | `bool`, with `?*i32` outputs | `bool`, with `?*i32` outputs | `!(i32, i32)` | `!(i32, i32)` |
| `Init` and `RenderClear` return | `bool` | `bool` | `!void`, so every call needs `try` or `catch` | `bool` |
| Pointer results with `?` | 216 | 55, where NULL means "none" | 55 | 55 |
| Optional outputs left as `?*T` parameters | 175 | 89 | none | none |
| Functions that B-D wraps | none | 161 | 615 | about 350 |

**Recommendation: E-D.** `?` then means "none" and an error means "failed", outputs read as results, and a render loop doesn't need `try` on every line. The rule is short to state: a call that gives something back can fail with an error, and a call that only acts returns `bool`. Each wrapper is a short chibi function that the C backend inlines. E-C is the choice if no failure may pass unnoticed. This replaces the first recommendation, E-B, which left `?` on the outputs of 51 functions such as `GetWindowSize`.

**Decided 2026-12-10: E-D** (owner: "Agreed.").

## 9. What gets built first

1. `*void`, the reader and the declarations it needs for glibc and SDL3 on x86-64 and arm64 Linux, and the layout test against clang.
2. Macros: constants (M-B), then function-like macros (M-D).
3. The cache (K-A) and the command that writes a translation.
4. The curated SDL3 binding, generated with people's edits merged in (B-D), from the evidence of section 8, with E-D's errors.
5. The refactor.
   - cel-shooter's `src/sdl.chibi` gives way to the curated binding, `src/libc.chibi` becomes an import, and the C program that checks their offsets by hand goes.
   - The compiler's and the scripts' `extern fn` lists become committed translations.

## 10. Names a function gives

On 2026-12-15 the owner chose option C of the four sent on 2026-12-11 and asked for D as well: "In theory, C could just be an implementation of D." C is built, and the roadmap row has its rules. D was built on 2026-12-21, after the owner agreed to the design below. Under D, the import calls a function the program names, once for each C name, while compiling:

```chibi
import "std/c"

fn lua_name(name: string, kind: c.Kind) -> string {
    if name == "luaL_newstate" {
        return "open"
    }
    if kind == .function and name.len > 5 and name[0:5] == "luaL_" {
        return name
    }
    return c.strip(name, "lua_", "luaL_", "LUA_", "LUAL_")
}

const lua := import("lauxlib.h", .name = lua_name)
```

`lua.open()` calls `luaL_newstate`, `lua.newstate` is `lua_newstate`, `lua.checkstack` is `lua_checkstack` beside `lua.luaL_checkstack`, and `lua.Reg` and `lua.MULTRET` are `luaL_Reg` and `LUA_MULTRET`. Under C's `.prefix = .["lua_", "luaL_", "LUA_", "LUAL_"]`, 8 names such as `newstate` could mean two functions, and each says so where it is used. Under this function, none does.

- **rust-bindgen** calls `ParseCallbacks::item_name` with the name and a kind (module, type, function or var), and `None` keeps the name ([callbacks.rs](https://github.com/rust-lang/rust-bindgen/blob/main/bindgen/callbacks.rs)).
- **odin-c-bindgen** has no function. It strips prefixes per kind, with `remove_type_prefix`, `remove_macro_prefix` and `remove_function_prefix`, and has `remove_type_suffix`, `force_ada_case_types` and a `rename` map ([README](https://github.com/karl-zylinski/odin-c-bindgen)).
- **c2nim** has `#prefix`, `#suffix` and `#mangle`, which renames by a PEG pattern ([c2nim.rst](https://github.com/nim-lang/c2nim/blob/master/doc/c2nim.rst)).

| Question | Answer | Why |
|---|---|---|
| What the function gets | the C name and its kind: `.type`, `.function`, `.variable` or `.constant` | Rules per kind, as bindgen's kind and Odin's prefixes per kind give. A tag comes as its bare tag name with `.type`, a function-like macro with `.function`, and enum and macro constants with `.constant`. |
| What it returns | the chibi name, or `""` to hide the name | `""` can't be a name, so it costs nothing as a sentinel. A curated binding can hide the libc names that SDL3's headers bring in, such as `sdl.size_t`. |
| How C is an implementation of D | `.prefix = P` gives the names that `c.strip(name, P)` gives, from the compiler's own copy of the rule | `.prefix` costs no more than today. A driver test checks that the two agree. |
| `.prefix` and `.name` together | an error | The function can call `c.strip` with the same list. |
| Clashes | the import's rules apply to what the function returns: a changed name beats an unchanged one, two changed names that meet are ambiguous, and a tag yields to an ordinary name and keeps `struct_` | One set of rules for both, so C stays an implementation of D. |
| When it runs | at each build, once for each C name, after step 3's cache | The cache key then holds no chibi code. |

**Rules settled while building it:**

- `.name` takes the name of a function: `fn(string, c.Kind) -> string`, exactly. Since 2026-12-31 the function may come from another package, as in `.name = naming.plain`, and a constant that holds one works too. An inline function isn't accepted, and an import takes one option.
- The function gets every name the import has, stubs included. A macro that is another name for a declaration has that declaration's kind.
- A result that is a chibi keyword gets a `_` after it, as with `.prefix`. Any other result that isn't a name is an error, "`SH_COUNT` can't be named `a count`: a name starts with a letter or `_` and holds only letters, digits and `_`".
- The function runs even if the program uses no member, so its errors don't depend on what the program uses. It stops at the first error, which names the C name it was given: "`traps` was naming `SH_COUNT`". Each call has the interpreter's limit of 100 million steps.
- Two files of one folder that import one header with the same function share one translation. Any other pair of imports shares each declaration that is the same in both (section 13).
- A C name that got another one says so where it is used, under `.prefix` as well: "`glfwInit` is called `Init` in this import", and "`f` hides `stdout` from this import".

**Cost.** The compiler's own process, importing SDL3 with its 5,280 names, on one pinned core (least of 15 runs, 2026-12-21):

| Import | Instructions | Cycles |
|---|---|---|
| `.prefix = "SDL_"` | 45.5 million | 19.0 million |
| a function that returns the name it gets | 50.7 million | 19.8 million |
| `c.strip` with two prefixes | 223.5 million | 48.5 million |

So `c.strip` adds 29.5 million cycles, about 5.4 ms a build at 5.4 GHz, and a call that does nothing adds 0.15 ms for all the names. `c.strip` takes 275 interpreter steps a name, most of them in slice `==`, which compares one byte a step.

The cache keeps the header's declarations but not the names. The compiler learns which declarations a program uses only once the function has run, so an import with a function declares the whole header and names it at each build. A cached SDL3 costs 2.3 ms with a function that returns the name it gets and 5.7 ms with `c.strip`, against 0.1 ms with `.prefix`. For a header of that size, the command that writes a binding is the way around: it runs the function once.

**Holes:**

- A naming function in the file you run can't read that file's variables, as no function that runs while compiling can.
- `import "std/c"` and `const c := import "stdio.h"` in one file clash, because both add the name `c`; the import needs another name there.

D doesn't cascade: only the import line names the function.

## 11. Macros beyond arithmetic

On 2026-12-15 the owner asked about the three kinds of function-like macro that M-D left as stubs, a result with a field's type, a parameter cast to a pointer, and `(void)x`: "is there anything we can do to support these? Do we need to? What do other bindings do?" The answer recommended waiting until a library needed them. On 2026-12-21 the owner chose to build them then, with the comma, the NULL rule and `((void *)0)`: "I would prefer to do this now."

| Approach | Who | Cost |
|---|---|---|
| No function-like macros: people wrap them by hand | Swift's ClangImporter reports `macro_not_imported_function_like` ([ImportMacro.cpp](https://github.com/swiftlang/swift/blob/main/lib/ClangImporter/ImportMacro.cpp)), Kotlin/Native says to "expose them manually by wrapping them" ([docs](https://kotlinlang.org/docs/native-c-interop.html)), rust-bindgen has had them open since 2017 ([#753](https://github.com/rust-lang/rust-bindgen/issues/753)) | a wrapper for each macro, in C or in the binding |
| The program declares the macro's signature, and a C compiler compiles the call | cffi in API mode: "you can directly declare them in the `cdef()` as if they were functions" ([overview](https://cffi.readthedocs.io/en/latest/overview.html)) | a C compiler at each build |
| Generic functions that accept results unlike C's | Zig gives a field result the type `@TypeOf(...)`, casts through a `cast` helper and turns a comma into a block ([tests](https://github.com/ziglang/zig/blob/0.14.0/test/translate_c.zig), [helpers.zig](https://zstd-live.pages.dev/0.15.0-master/zig/c_translation/helpers.zig.html)); D makes templates and lists where they differ from C ([spec](https://dlang.org/spec/importc.html)); c2nim makes templates, "the best one can do, but it is of course not accurate" ([c2nim.rst](https://github.com/nim-lang/c2nim/blob/master/doc/c2nim.rst)) | results that differ from C's |
| Functions only where C's meaning is kept, and a stub with its reason elsewhere | chibi (M-D) | the stubs below |

**Built 2026-12-21:**

| C | In chibi | Rule |
|---|---|---|
| `((bf)->n)` | `lua.bufflen(&b)` | The result has the field's type, which chibi infers. |
| `((T *)(p))`, `*(int *)(p)`, `*((p) + 1)`, `&(p)->x` | `sh.WORD(&n)` | A cast to a pointer takes a pointer or an integer, as C's does. |
| `((void)(x))` | `sh.UNUSED(x)` | The argument is evaluated and dropped. |
| `(puts(s), puts(t))` | `sh.BOTH("one", "two")` | Each part runs in order, and the last one is the result. |
| `lua_tolstring(L, (i), NULL)` | `lua.tostring(l, 1)` | A macro passes NULL as C does. A parameter that a macro of the same file passes NULL takes `?*T` in every call; no other binding does this, and it only widens what calls accept. NULL for a `_Nonnull` parameter stays a stub. |
| `#define VK_NULL_HANDLE ((void *)0)` | `vk.NULL_HANDLE` | It becomes `nil`, and `((struct node *)0)` a `nil` of its type. |
| `((n)->next = (m))`, `+=`, `++` | `sh.LINK(&n, &m)` | C evaluates the place once, and so does chibi. A macro that ends in an assignment returns nothing; `x++` returns a value. |
| `(ecs_os_api.now_())` | `ecs.os_now()` | A macro may call through a function pointer in a variable or a field. |
| `static const uint64_t VK_ACCESS_2_NONE = 0ULL;` | `vk.ACCESS_2_NONE` | A `static const` number or `bool` becomes a constant of its type. |
| `(((x) < (a)) ? (a) : (((x) > (b)) ? (b) : (x)))` | `sdl.clamp(x, 0, 10)` | Since 2026-12-22 a function also takes an argument that C may skip, and evaluates it. |
| `#define lua_assert(c) ((void)0)` | `lua.assert(n == 1)` | An argument the macro never uses is evaluated and dropped. |

**A translated macro reads as chibi.** `SDL_max` becomes

```chibi
fn SDL_max(x: $X, y: $Y) where c.is_number(X) and c.is_number(Y) {
    return if c.gt(x, y) then c.cast($(c.arith(X, Y)), x) else c.cast($(c.arith(X, Y)), y)
}
```

C's rules for numbers are functions of `std/c`: `c.add(a, b)` and the other operators promote and convert as C does, `c.cast(T, x)` converts as a C cast does, and `c.arith(A, B)` is the type that C computes in. A program can call them too, where it wants C's result. Until 2026-12-22 each import wrote its own copies under names no program could use. Zig's translated files call [functions of its standard library](https://zstd-live.pages.dev/0.15.0-master/zig/c_translation/helpers.zig.html) in the same way. A program that uses such a macro compiles about 0.01 ms slower than with the copies, because the compiler reads all of `std/c` for it.

**When C's rules need a field's type,** as in `(n)->in ? (n)->in : 5` or `(*(img)->f.destroy_image)(img)`, the import uses the type that every struct in the header gives a field of that name, and the function checks it: a struct whose field has another type is a compile error, never misread. If the header's structs disagree, the macro stays a stub that says its result "depends on a field's type".

**A macro that asks clang about its argument's name stays a stub,** as `SDL_HAS_BUILTIN(x)`, defined as `__has_builtin(x)`. Its expansion is 0 or 1 and has lost the argument, so a function would give one answer to every call. Where an expansion lacks an argument, the import looks for `__has_…` and `__is_…` in the macro's definition and in those of the macros it names.

**A macro that takes a name stays a stub** as well: a field's, as `LIST_NEXT(elm, field)` of `sys/queue.h`, or a struct's tag, as `TAILQ_LAST(head, headname)`. A `$field: string` parameter could carry a field's name to `elm.$(field)`, once chibi takes strings there.

**Counted** in 46 headers, for each library's own function-like macros:

| Header | Function-like macros | Functions before | Functions now |
|---|---|---|---|
| SDL 3.4.22 | 159 | 77 | 79 |
| Lua 5.4, `lauxlib.h` with `lua.h` | 69 | 33 | 54 |
| ENet | 19 | 8 | 15 |
| Box2D | 7 | 4 | 4 |
| Vulkan | 12 | 10 | 10 |
| flecs 4 | 454 | 65 | 129 |
| libpng | 51 | 25 | 36 |
| nuklear | 43 | 10 | 15 |
| stb_ds | 67 | 0 | 11 |
| X11, `Xutil.h` with `Xlib.h` | 70 | none: the import failed | 65 |
| ALSA | 118 | 16 | 45 |
| OpenSSL, `ssl.h` | 1,560 | 354 | 463 |
| all 46 | | 754 | 1,148 |

Three of ALSA's macros counted here before are stubs since structs got C's layout (section 12), because they write a field of a packed struct. They had become functions that failed when called. flecs' `ecs_map_is_init`, which reads a bitfield, was a stub with them until 2026-12-22.

A test calls 87 macros 189 times in C and in chibi, in debug and in release-fast builds, and compares every result and all the memory they change; all match. Small programs that use Lua's, ALSA's, libpng's and X11's macros print what the same programs print in C.

### What stays unsupported

Counted on 2026-12-22 in 29 headers of libraries that a game might use: SDL3, Box2D, ENet, GLFW, cgltf, Lua, stb, miniaudio, kb_text_shape, Vulkan, raylib, sokol, nuklear, flecs, PhysicsFS, OpenAL, cimgui, libpng, zlib, LZ4 and Zstandard.

| Cause | Count | Where | What could support it |
|---|---|---|---|
| A name the header doesn't declare | 620 | SDL3 600 | Nothing should. 594 are SDL2's names, which SDL3 maps to `SDL_…_renamed_…` or `…_deprecated_use_…` so that old code fails to compile. A few need a header that theirs doesn't include, as raylib's `RL_MALLOC` needs `stdlib.h`; a header of the program's own can include both. |
| `sizeof` of an argument | 127 | stb_ds 76, flecs 45 | `sizeof` of the argument's type. |
| Text or tokens built from an argument (`#x`, `##`), or a question about its name | 117 | flecs 88, SDL3 14 | Nothing in the import: a function sees the value, not the text. |
| `...` | 99 | flecs 94 | A `..` parameter, for the few that only pass the arguments on. |
| Statements | 85 | flecs 34, stb_ds 21, SDL3 10 | Little: `SDL_assert` reads the caller's file and line, and others declare variables in the caller. |
| A cast to a type passed as an argument, and other syntax a function can't take | 62 | flecs 38, as `ecs_field(it, T, i)` | A `type` parameter: `ecs.field(it, Position, 1)`. |
| `va_list` | 36 | cimgui 18, SDL3 7, flecs 6 | Nothing yet. |
| An argument that is changed, or whose address is taken | 22 | flecs 13, ENet 3 | A pointer parameter: `enet.SOCKETSET_ADD(&set, s)`. |
| `__FILE__`, atomic fences and other names that only the compiler knows | 16 | nuklear 8, SDL3 5 | A few by hand, as they come up. |
| The rest | 8 | flecs 6 | |

The 572 names that a header does declare, sorted by what a program needs:

| Group | Names | Way around today |
|---|---|---|
| flecs' and stb_ds' macros | 422 | flecs' 798 functions import, and a generic function of three lines over `ecs_field_w_size` does what `ecs_field(it, T, i)` does; `[..]T` has what stb_ds' arrays do, and chibi has no hash map yet |
| Functions that take a `va_list` | 30 | the version with `...`, as `igText` for `igTextV`; all import, and only raylib's log callback has none |
| Macros that paste names, declare things, cast to a type or read the caller's file, as `VK_DEFINE_HANDLE` and `SDL_assert` | 120 | rarely needed |

Until 2026-12-22 the list had 175 more, which a game does miss: 109 `static inline` functions, 43 struct constants, 7 macros computed at run time, all built since (section 13), and 16 macros that may skip an argument, as `SDL_clamp`.

The other 17 headers, X11, OpenSSL, ALSA, ncurses and the like, add OpenSSL's 1,377 `OBJ_…` lists of numbers.

Zig 0.17.1's `translate-c`, run on 2026-12-21, evaluates every argument of a clamp macro, unlike C, and writes a cast to a type argument as `[*c]T ++ get(it, …)`, which isn't a cast.

### Holes

- A chibi function evaluates its arguments before its body runs, so a macro such as `(a, b)` whose argument reads what an earlier part changes sees the old value. C's macro reads the new one.
- A macro that tests its pointer argument for NULL and also reads through it takes a `*T`, not a `?*T`.
- A `char` result is `u8`, or `i8` when the macro calls through a function pointer; arithmetic on it follows C.
- chibi's `u8` is both C's `char` and its `unsigned char`, so a macro that reads a `char` through its parameter takes it as unsigned: `#define NEXT(p) ((p)->c + 1)` gives 227 for a field that holds 226, where C gives -29. No macro in the 46 headers of section 13 does this.
- An error inside a macro's body points at the import's generated text, not the header.
- A macro that leaves a parenthesis open, as `stbvox_vertex_encode` in stb_voxel_render.h does, is a stub. One that opens it only through another macro fails the import, because clang then reads the rest of the macros as that one's arguments. The error names the macro; a header of the program's own can include the header and `#undef` it. Until 2026-12-22 every macro after such a one was missing without a word. Two of 281,119 macros in the system's headers and the libraries' leave one open.

**Bugs that the wider sweep found in the first version of the import**, fixed on 2026-12-21: the compiler crashed on cimgui's header, because a struct first mentioned when the table of structs was full was read after the table moved; X11's headers failed to import at all, because `!!` in a macro was written as chibi's `!!`; a macro with exactly 64 parameters never finished importing; and a C name `where` or `type` broke the import of any header with a number macro.

## 12. Struct layouts

Until 2026-12-21 a struct with bitfields, packing, an alignment of its own, an unnamed member or a flexible array came through with no fields and size 0, and nothing said so. There were 217 in 46 headers: Vulkan 67, miniaudio 57, ALSA 43, cimgui 19, ENet 18, flecs 9 and four others. C's `ma_engine` has 1,360 bytes and chibi's had none, so `ma.engine_init(nil, &engine)` wrote over whatever came after the variable.

**Built 2026-12-21.** The import computes the layout clang gives each struct for the target, from `packed`, `aligned`, `_Alignas`, `#pragma pack` with its stack and labels, bitfields and unnamed members, and writes a chibi struct with the same size and offsets. A field keeps its type wherever chibi can place it at C's offset. Bitfields sit in packed structs, and since 2026-12-22 those and C's unnamed members have no name, so a program writes what C writes. Before, the import made up `anon_0` and `bits_0` for them.

| C | chibi | Use |
|---|---|---|
| `union { int i; float f; };` in a struct, with no name | the same: `union { i: i32, f: f32 }` | `a.i` |
| `_Bool f : 1;` between other fields | an unnamed packed struct, `struct: u8 { f: bool, unused_0: u7 }` | `m.f` |
| `struct bits { unsigned a : 3; int b : 5; unsigned c : 24; };`, with bitfields and nothing else | a packed struct, `struct struct_bits: u32 { a: u3, b: i5, c: u24 }` | `b.a` |
| `char x; unsigned a : 3, b : 9;`, whose bits share no aligned integer of their own | `pad_0: [2]u8` | shifts and masks |
| `int b;` at an offset that isn't a multiple of 4 | `b: [4]u8` | `mem.unaligned_load(i32, t.b[0..].ptr)` |
| padding or alignment beyond what chibi's fields give | `pad_0: [n]u8` and `align_0: [0]u64` | none |
| `double data[];` | `data: [0]f64` | `s.data[0..].ptr[i]` |
| a pointer to a function type chibi can't write, as one that takes a `va_list` | `?*void` | `bitcast` |

The numbers start past any that the C struct uses, so a C field `pad_0` keeps its name.

**Literals** name the fields as C's do: `any.{ .tag = 1, .i = 42 }` sets the union's `i`. Naming both `.i` and `.f` is an error, because they share memory; in C the second overwrites the first. A bitfield is an integer of its own width, so `b.a = 9` is an error for `a : 3`, and a value of another type needs a conversion, as `b.a = u3(v & 7)`. A macro that reads a bitfield gives it C's promoted type, usually `i32`.

**By value.** A function that takes or returns a struct by value is a stub when C's rules for passing it could differ from those for the struct chibi writes: a struct with packing, padding between bitfields, a raised alignment, a field of size 0 or an alignment of 16. Its message is "it passes by value a struct whose layout chibi can't pass to C", and a pointer to such a struct works. No function in the 46 headers is a stub for this reason. Structs with plain bitfields or unnamed members pass by value.

**What stays without a layout:** a struct with an alignment above 16, a vector type, an `_Atomic` or complex field or `typeof`, one whose typedef gives it an alignment its size isn't a multiple of, as `typedef struct { float x, y; } v2 __attribute__((aligned(16)));`, and one under a `#pragma pack` that names a macro. In the 46 headers that is one struct: libc's `__pthread_unwind_buf_t`, 104 bytes with an alignment of 16.

**A type without a layout works only through a pointer.** That holds for these structs and for a struct the header never defines, as `SDL_Window`. A variable, a field, an element, a parameter or a result of such a type is an error, and so are `sizeof`, `p.*`, `[*]T`, `[..]T` and a literal: "`SDL_Window` works only through a pointer: the header declares it without a body", or "`struct over` works only through a pointer: it needs an alignment chibi can't give it". Before, chibi took its size to be 0. Its text is `struct SDL_Window`, a struct without a body, which any chibi code may write too since 2026-12-22 (owner: "Agreed."). Reading a field says "the members of `struct over` aren't known here: it needs an alignment chibi can't give it". C, C++, [D](https://dlang.org/spec/struct.html#opaque_struct_unions) and Zig (0.17.1, tested) refuse the same uses. The error doesn't spread: code that holds a pointer and passes it on compiles as before.

**Checked.** `chibi c --layouts` writes an assertion for each struct's size and each field's offset, and clang accepts all 26,442 for the 46 headers, those of fields inside unnamed members included, and 2,320 (x86-64) and 2,311 (arm64) for 54 glibc headers. Random structs with every kind of member, 220 runs of 60, have clang's layout on x86-64 Linux, arm64 Linux and arm64 macOS; on x86-64 their 36,870 fields read the bits C writes, and 5,683 structs pass by value to C and back. A driver test repeats each kind on CI's machines. For C's names, 6,000 random headers with 36,000 types nest unnamed structs, unions, bitfields, arrays and named records up to four deep, and one function in C and one in chibi fill, sum and pass each type; all agree, in debug builds and in `chibi run`.

### Holes

- A field kept as bytes needs `mem.unaligned_load`, because chibi can't give a field an alignment below its type's. In the 46 headers that is three fields, one of them ENet's `commands`. In glibc's it is `epoll_event.data` on x86-64, where the kernel packs the struct.
- A bitfield that shares its aligned integer with a plain field has no name, only bytes and shifts. In the 46 headers that is two, both internal: glibc's `_IO_FILE._flags2` and Dear ImGui's `ImGuiBoxSelectState.KeyMods`. An unnamed union of the plain fields and a packed struct would give them their names, but then a literal couldn't set both.
- A macro that sets a bitfield is a stub. None of the 46 headers has one.
- A macro that reads a name which is a plain field in one struct and a bitfield in another works on the plain one only.
- A `packed` struct whose fields all lie at their own alignment has that alignment in chibi and 1 in C, so a pointer that C returns to one may be less aligned than chibi's code assumes.
- Windows needs MSVC's rules for bitfields and `__declspec(align)`, which the reader skips.

## 13. Function bodies, constants and run-time macros

On 2026-12-22 the owner agreed to build the three groups that a game still missed in section 11's list: C functions whose body is in the header, struct constants such as raylib's `RED`, and macros that have a value only at run time, such as `B2_HUGE`. In the 29 headers that was 159 names, 91 of them Box2D's math functions.

| C | The import writes | Use |
|---|---|---|
| a `static` or `inline` function with a body | `fn b2Normalize(a: b2Vec2) -> b2Vec2 { … }` | `b2.b2Normalize(v)` |
| `#define RED CLITERAL(Color){ 230, 41, 55, 255 }` | `const RED: Color = .{ .r = 230, .g = 41, .b = 55, .a = 255 }` | `rl.RED` |
| `static const b2Rot b2Rot_identity = { 1.0f, 0.0f };`, and arrays | `const b2Rot_identity: b2Rot = .{ .c = 1.0, .s = 0.0 }` | `b2.b2Rot_identity` |
| `#define B2_HUGE ((100.0f * 1000.0f) * b2_lengthUnitsPerMeter)` | `fn B2_HUGE() -> f32 { return 100000.0 * b2_lengthUnitsPerMeter }` | `b2.B2_HUGE()` |
| `static float units = 1.5f;` | `units: f32 = 1.5` | `h.units += 0.5` |

```c
B2_FORCE_INLINE b2Vec2 b2Normalize( b2Vec2 a )
{
	float lengthSquared = a.x * a.x + a.y * a.y;
	if ( lengthSquared > 1000.0f * FLT_MIN )
	{
		float s = 1.0f / sqrtf( lengthSquared );
		b2Vec2 u = { s * a.x, s * a.y };
		return u;
	}
	return B2_LITERAL( b2Vec2 ){ 0.0f, 0.0f };
}
```

```chibi
fn b2Normalize(a: b2Vec2) -> b2Vec2 {
    lengthSquared := a.x * a.x + a.y * a.y
    if lengthSquared > 1.17549435e-35 {
        s := 1.0 / sqrtf(lengthSquared)
        u := b2Vec2.{ .x = s * a.x, .y = s * a.y }
        return u
    }
    return .{ .x = 0.0, .y = 0.0 }
}
```

**Prior art.** rust-bindgen writes a C file of wrappers for `static inline` functions, which the build compiles ([FAQ](https://rust-lang.github.io/rust-bindgen/faq.html)). Zig 0.17.1's `translate-c` (run on 2026-12-21) translates a body, makes a constant of a `static const` struct or a compound literal, and turns a macro that reads a variable into a function: "macro 'HUGE_' contains a runtime value, translated to function". The import takes Zig's way. A wrapper would need a C compiler at each build, even for a binding that ships with the compiler, and `chibi run` couldn't call it.

**Rules:**

- **Which functions.** Every `static` function, and every `inline` one that has a body. An unused one is neither checked nor compiled. One that can't be translated is a stub that says why, except that a plain `inline` one becomes an `extern fn`, as before.
- **Results are C's.** The text spells out a conversion only where chibi's own would give another result. Unsigned arithmetic wraps. Signed overflow, which C leaves undefined, traps in debug and release builds as chibi's own does. Nothing else traps where C code works in practice: a misaligned pointer, NULL plus an offset, or the address one past an array's end. Where clang and GCC differ, clang's result counts, because the import runs clang.
- **Pointer parameters.** `*T`; `?*T` when the body tests it for NULL or the header allows NULL; `[*]T` when the body indexes, moves or compares it. When a body hands a NULL on to a `*T` parameter, it arrives as NULL, as in C.
- **Code C never reaches.** When a condition has a known value, one arm of a `?:`, the right side of an `&&` or `||`, or one branch of an `if` never runs. The import reads that code only for its type, so it may hold what the import can't translate: on an Intel Mac, Apple's `isnan(x)` has an arm that takes a `long double`.
- **Macros without parameters.** A number, a string, a struct or an array is a constant. Anything that needs run time is a function, so a program calls it. Without the parentheses, the error says "`B2_HUGE` is a function; call it with `B2_HUGE()`". libc's `INFINITY` is one too, `c.INFINITY()`, because chibi has no constant for infinity.
- **`static` variables** belong to the import, as they belong to the C file that includes a header. One declared inside a function keeps its value between calls, and a program can't name it.
- **Names.** A local with the name of something at the top level, or of a chibi keyword, gets a `_` or a number after it.
- **Two headers in one program.** Each import has its own names. A declaration that is the same in both is shared, so a `point` from one import passes where the other's is expected, and a struct with a body in only one header has that body in both. Different declarations stay apart: raylib's `Font` is a struct and X11's is a number, and one chibi program can import both headers, which no C file can include together.
- **What clang is told.** `-D_FORTIFY_SOURCE=0`, because Apple's headers otherwise turn `memcpy` and its kin into compiler builtins. `__builtin_constant_p(x)` is 1 for a constant and 0 for anything else.

**Counted.** In the 46 headers, 961 functions with a body translate, and three don't: OpenSSL's, which take a `va_list`. To find what other headers would meet, a development build also read the `.c` files of Lua, LZ4, microui, nanovg, ENet, raylib, stb, nuklear and cgltf as headers. There 8,069 functions translate and 1,922 don't:

| Cause | Functions |
|---|---|
| It calls or uses something that isn't translated | 833 |
| Vector types, as `__m128` | 589 |
| Atomic builtins, as `__atomic_load_n` | 103 |
| Assembly | 87 |
| `goto` | 85 |
| `volatile` | 59 |
| `...` and `va_list` | 48 |
| A `case` that runs into the next | 44 |
| Syntax the reader doesn't know, as `{ [1].x = 1 }` | 25 |
| A type declared in the body | 19 |
| A `static` variable whose first value isn't a constant | 11 |
| The rest | 19 |

**Checked.** Everything here ran in debug and in release-fast builds:

- With random arguments, the functions of Box2D (90), raymath (146) and SDL3 (15) return what C returns.
- 4,159 translated functions run inside zlib, LZ4, five stb libraries, cmark, cgltf, Box2D, microui and nuklear in place of the C ones, and test programs print the same output. With its interpreter translated, Lua 5.4 passes its own test suite.
- A generator wrote 1,000 random headers of 30 functions each, and each function ran 60 times beside the C one. No result differs, plain `char` parameters, results and callbacks among them. Earlier runs met a bug in clang 22.1.8: at `-O1` and up, plain C's `(float)(uint8_t)(1u << (a & 15)) * 2.5f` gives 81920 for `a = 15`, where 0 is right.
- 104 header sets, Apple's own among them (Zig's archive has a copy), import for arm64 and x86-64 macOS, and clang accepts the output.

**Cost.** The compiler's own process, on one pinned core (least of 9 runs), before and after:

| Header | Instructions | Cycles |
|---|---|---|
| `stdio.h` | 3.3 to 3.5 million | 2.6 to 2.9 million |
| `SDL3/SDL.h` | 36.0 to 39.5 million | 16.9 to 17.2 million |
| `box2d/box2d.h` | 13.7 to 17.2 million | 6.9 to 9.4 million |
| `raymath.h`, 146 bodies | 8.7 to 19.7 million | 4.3 to 8.9 million |
| `openssl/ssl.h`, 510 bodies | 119.1 to 149.1 million | 54.7 to 66.9 million |

raymath's 146 bodies cost 0.9 ms at 5.4 GHz. The cache (section 5) removes that from every build but the first.

### Holes

- A callback with a plain `char` is `fn(c: i8)` on every target but arm64 Linux, where it is `fn(c: u8)`, and chibi has no name for C's `char` that fits both. In the 46 headers 12 function-pointer types have one, nine of them OpenAL's, beside 30 functions, which take and give `u8` everywhere.
- A `static` variable or table that starts with an address, a function, infinity or `-0.0` is a stub, because a chibi constant can't hold one. As a macro, infinity or `-0.0` is a function.
- An `extern` array without a length, as ncurses' `acs_map`, is a stub. A program can declare it with its length: `extern acs_map: [128]u32`.
- `__FILE__` in a translated body, as in an `assert`, is the header's full path on the machine that ran the import. In a file that `chibi c-header` writes, it is the path C code writes, as `box2d/math_functions.h`.
- Two imports share a declaration only with the first import that has its name. With three, the second and third may keep separate ones; a header of the program's own that includes both joins them.
- An error between two different types of one C name prints that name twice.
- A macro with the name of a function is ignored, and the function is used.
- Seven of clang's own header functions, as `_mm_getcsr`, are builtins with a declaration, so a call to one fails when linking.

## 14. The command that writes a translation

Built 2026-12-22, as decided on 2026-12-08 (section 5). `chibi c-header` writes a header's declarations as an ordinary chibi file. A project commits it and then builds without clang and without the header, and a curated binding (section 7) starts from one.

```sh
chibi c-header -o src/box2d.chibi box2d/box2d.h
chibi c-header -o src/libc.chibi stdio.h string.h printf FILE fopen strlen
chibi build src/main.chibi src/box2d.chibi src/libc.chibi
```

An argument that ends in `.h` is a header, one that ends in `/` is a folder, and any other is a C name. `--target arm64-macos` writes the file for another platform. Without `-o` the file goes to the terminal. Part of raylib's:

```chibi
// chibi c-header --target x86_64-linux raylib.h

const RAYLIB_VERSION := "6.5-dev"
const RED: Color = .{ .r = 230, .g = 41, .b = 55, .a = 255 }

struct Vector2 {
    x: f32,
    y: f32,
}

extern fn InitWindow(width: i32, height: i32, title: cstring)
```

**Prior art.** rust-bindgen writes everything a header brings in, unless an allowlist names items, which then bring what they use, or files ([allowlisting](https://rust-lang.github.io/rust-bindgen/allowlisting.html)). SWIG ignores each `#include` unless told to follow it ([preprocessor](https://www.swig.org/Doc4.2/Preprocessor.html)). Go's `x/sys/unix` keeps its generated types in one file per system and processor, as `ztypes_linux_amd64.go` ([README](https://raw.githubusercontent.com/golang/sys/master/unix/README.md)). The command takes SWIG's default, with bindgen's rule that a chosen declaration brings what it uses. Everything would be 1,954 declarations for ENet, whose own headers have 281.

**Rules:**

- **Which declarations.** With C names, those and what they use. Without, every declaration of the named headers and what those use from others, as Box2D's use `sqrtf`.
- **Which files a header stands for.** `raylib.h` stands for itself. `SDL3/SDL.h` stands for the whole folder `SDL3/`, because such a header often only includes the others. A path counts from its `include/`, so `/usr/include/png.h` is `png.h`. A folder, as `vk_video/`, adds every header below it that the others include.
- **Names.** An enum's name brings its constants and a struct's its fields. A name that isn't declared or can't be written is an error, and then the command writes nothing.
- **Types of other headers.** A number type or an enum from a header that isn't named becomes its number type: `uint32_t` is `u32`. Structs and function types come along under their names. `FILE` comes without its fields, unless a written function reads one.
- **C's names stay,** and a name that chibi can't use gets a `_`, as in `extern "in" fn in_(x: i32) -> i32` (section 16). A tag drops its `struct_`, unless C has something else of that name. A struct without a name gets its parent's and the field's, as `Foo_bar`, with a number if C has a `Foo_bar`.
- **Plain `char`** in a function is C's own type, `i8`, or `u8` on arm64 Linux. An import hides the conversion in a second function (section 6), which a file would show for each.
- **Text.** Declarations keep the header's order, and hexadecimal constants stay hexadecimal. The first line holds the command, so that it can run again.
- **What the command reports.** If something is left out, it says how many declarations it wrote, one line for each reason, and which headers beside the named ones it read. There is no cache, so each run reads the headers as they are.

**Counted.** In 28 libraries the command writes 28,422 of 29,623 declarations. SDL3 misses 647, 600 of them SDL2's names, which SDL3 blocks on purpose. raylib misses 6 of 1,041, Box2D 5 of 934 and Lua 7 of 315.

**Checked.** For four targets, x86-64 and arm64 Linux and macOS, the command wrote 341 files from the libraries' headers, glibc's and Apple's, chibi compiled each, and clang accepts the C. On x86-64 Linux 14,609 assertions about sizes, offsets and alignments hold. The translated functions of Box2D (90), raymath (146), SDL3 (15) and 360 random headers return what C returns, in debug and release-fast builds. A Lua program and one that uses ALSA, X11 and libpng print what they print over an import.

**Targets.** 13 of the 28 files are the same on all four targets, Vulkan's 17,197 lines among them. The others differ where C does: plain `char` on arm64 Linux, `stdout`, which is `__stdoutp` on macOS, and headers that ask for the platform, as SDL3's 5,700 lines do in 10 to 22. A project that ships on several platforms keeps one file for each where they differ, as Go does, and builds with the right one. A file for libc itself differs in almost every line.

### Holes

- Another name for a function, as nuklear's `#define NK_STRTOD nk_strtod`, is left out, because a constant can't hold a function yet. A program writes the function's own name. The 28 libraries have 18.
- Two files of one program that both bring `sqrtf` or `FILE` clash, because a program's files share their names. One command that names all the headers writes it once.
- A literal argument of a macro has chibi's type, not C's as in an import: `SDL_max(1, 2)` is an `int` in place of an `i32`. An `i32(1)` gives C's.
- A plain name from the system's include path, as `png.h`, doesn't report the other headers of its library, as `pngconf.h`, because nothing tells them from libc's. Given as `/usr/include/png.h`, it does.
- The header's comments aren't copied.

## 15. What a C parameter takes

**Found 2026-12-22,** when the scripts moved to an import. C's `T *` says neither whether NULL is allowed nor whether it points to one `T` or to an array. A raw import makes it `*T` (section 8), and chibi then refused two things that C programs do all the time. It still refuses the second.

Counted with libclang over the libraries' own programs, one argument at a time, against the types that `chibi c-header` writes:

| Programs | Files | Files with a refused NULL | Refused NULLs | Files with a refused array | Refused arrays |
|---|---|---|---|---|---|
| GLFW's examples and tests | 31 | 30 | 78 | 0 | 0 |
| miniaudio's examples | 23 | 22 | 77 | 1 | 1 |
| SDL 3.4.22's examples | 35 | 21 | 55 | 7 | 12 |
| raylib's examples | 227 | 32 | 49 | 8 | 21 |
| Box2D's tests and benchmarks | 26 | 6 | 14 | 10 | 35 |

GLFW's is `glfwCreateWindow(640, 480, "title", NULL, NULL)`, the call that opens a window. miniaudio's are `ma_engine_init(NULL, &engine)` and `ma_device_init(NULL, &config, &device)`, raylib's is `LoadShader(NULL, "glow.fs")`, and SDL's is mostly `SDL_RenderTexture(renderer, texture, NULL, NULL)`. Some of miniaudio's and Box2D's programs include headers that weren't there, so their counts are a floor. cel-shooter passes five NULLs in four SDL calls, as in `SDL_CreateRenderer(window, nil)`.

**Until 2026-12-29 the way around a NULL was to declare the function again.** `nil` was "never nil" there, a pointer that may be nil needed a check first, and `bitcast` traps on nil. But a program could declare the function itself beside the import, with `?` where it passed NULL:

```chibi
const sdl := import "SDL3/SDL.h"

extern fn SDL_CreateRenderer(window: *sdl.SDL_Window, name: ?cstring) -> ?*sdl.SDL_Renderer
```

That was one such line for each function, copied from the header by hand, and nothing compared it with the header again. An array has a cheaper way around, `&points[0]`.

**Tried on a copy of cel-shooter, 2026-12-22.** The import takes the place of all 125 lines of `sdl.chibi`, with four such lines for the five NULLs. 87 lines of the game changed, most of them for C's own names and types, such as `sdl.SDL_SCANCODE_UP` for `.up` and `*sdl.SDL_Renderer` for `*u8`. The game draws the same picture, and its window loop runs on SDL's dummy display. An array that C returns is `?*bool`, so `SDL_GetKeyboardState`'s is indexed through `bitcast([*]bool, keys!!)`.

### NULL

**Decided 2026-12-28 and built 2026-12-29: N-B below** (owner: "Agreed"). A header doesn't say which pointers may be NULL. This is all the import sees:

```c
SDL_Renderer *SDL_CreateRenderer(SDL_Window *window, const char *name);
```

SDL's comment says that `name` may be NULL, "to let SDL choose one", and says nothing like it about `window`. Both parameters look the same, so an import treats them the same. Until 2026-12-29 neither could be nil.

That rule caught the mistake in the first call, because `SDL_CreateWindow` returns NULL when it fails and nobody checked it. It also refused the second call, which is right:

```chibi
window := sdl.SDL_CreateWindow("game", 1280, 720, 0)
renderer := sdl.SDL_CreateRenderer(window, "vulkan")

renderer := sdl.SDL_CreateRenderer(window!!, nil)
```

- **N-A. As it was.** Both calls are errors, and the second needs a declaration of the program's own.
- **N-B. Trust a `nil` that the call writes.** Where the header says nothing, the parameter takes `nil`, an `if` with a `nil` arm, and `monitor ?? nil`, which reads "the monitor, or else nil". A pointer that may be nil and doesn't say so stays an error, so the first call is caught.
- **N-C. Never check.** Where the header says nothing, the parameter is `?*T`. Both calls compile, and the mistake shows when the program runs.

| | N-A | N-B | N-C |
|---|---|---|---|
| `nil`, `if … else nil`, `p ?? nil` | refused | passes | passes |
| A pointer that nobody checked | refused | refused | passes |
| A parameter that the header marks as never NULL | refused | refused | refused |
| Prior art | none found | none found | Swift, Kotlin/Native |

Swift imports an unannotated C pointer as "implicitly-unwrapped optional pointers, `UnsafePointer<T>!`" ([How Swift imports C APIs](https://github.com/swiftlang/swift/blob/main/docs/HowSwiftImportsCAPIs.md)). Kotlin/Native gives a C pointer parameter the type `CValuesRef<T>?`, and its guide calls `LoadCursorA(null, "cursor.bmp".cstr.ptr)` ([interop](https://kotlinlang.org/docs/native-c-interop.html)). Zig's `[*c]T` "allows address 0" ([C pointers](https://ziglang.org/documentation/master/#C-Pointers)).

**Why N-B.** It keeps the check that `*T` was chosen for on 2026-12-10 and lets a program say what it means. No code that compiled before changes.

**The rules as built (Claude's choices, for the owner to change).**

```chibi
_ = glfw.glfwCreateWindow(640, 480, "title", nil, nil)
_ = glfw.glfwCreateWindow(640, 480, "title", if full then monitor else nil, nil)
_ = glfw.glfwCreateWindow(640, 480, "title", shared ?? nil, nil)
```

- The argument says `nil` if it is `nil`, if any arm of its `if`, `switch` or labelled block does, or if it ends in `?? nil`. A variable never says it, even right after `name: ?cstring = nil`.
- An argument with such a `nil` may have other arms of type `?*T`: `if n > 1 then nil else maybe` passes `maybe` as it is.
- A pointer that may be nil gets an error that names the way through: "`?*GLFWwindow` may be nil, so it needs `!!`, `??` or a check against `nil` first; `?? nil` passes it as it is".
- A parameter that the header marks as never NULL refuses all three. Marks are `_Nonnull`, GCC's `nonnull` with or without a list of positions, on the function or on one parameter, and C's `[static 4]`, which says that the array has at least four items.
- A `void *` parameter stays `?*void`, even one that GCC's `nonnull` marks, as in glibc's `memcpy`, because programs that compile today pass such a pointer unchecked.
- `chibi run`, C builds and both development backends pass a null pointer. The function's type doesn't change, so a function pointer of the program's own made from it takes no `nil`. The function pointers that a header declares take `?*T` already.

**Checked** with the calls that failed before, in SDL 3.4.22, GLFW, raylib and miniaudio: 11 errors became none. A window loop with cel-shooter's five NULLs runs on SDL's dummy display without the four declarations. A program calls `strtol`, `time`, `realpath`, `setlocale`, `waitpid` and `sigaction` with `nil` and prints the same in `chibi run` and in clang and GCC builds.

**Holes.**
- A function that a header defines through a macro, as `#define next(w, name) next_from(w, name, 0)`, takes `nil` even if the function behind it is marked, because the macro has no marks of its own. If the macro turned into a generic function, it takes none.
- Only a function's first 32 parameters take `nil`. The longest parameter list in 16 game libraries' headers has 12.
- In nested `if`s, an error about an inner arm leaves out the hint about `?? nil`.

### Arrays

**Decided 2026-12-28.** A raw import stays strict, and a curated binding (section 7) takes a slice wherever C takes a pointer and a count. The owner's preference: "to have C functions feel like chibi functions, or for us to create wrappers where we know better."

```chibi
_ = sdl.SDL_RenderLines(renderer, &points[0], i32(points.len))

fn draw_lines(renderer: *sdl.SDL_Renderer, points: []sdl.SDL_FPoint) -> bool {
    return sdl.SDL_RenderLines(renderer, &points[0], i32(points.len))
}
```

`&points[0]` works for a parameter `*T`, and `&points` or `points.ptr` for a `[*]T`. Which of the two a parameter is depends on how the header's author wrote it, and one function can be both: `execvp` takes `char *const argv[]` in glibc and `char *const *argv` in Apple's header, so no spelling compiles on both systems. The three scripts that call `execvp` keep an `extern fn` of their own for it.

This section had recommended that a C function's `*T` also take a `[*]T` and the address of an array. Odin converts `^T` and `[^]T` into each other everywhere ([multi-pointers](https://odin-lang.org/docs/overview/#multi-pointers)), and Swift, Zig and Rust each have one pointer type for both in what they import. But `*T` would then mean "one or many" in a C function and "exactly one" in chibi's own, to save `[0]` in a call.

## 16. How a declaration names its C symbol

**Built 2026-12-28,** as S-B below, which the owner agreed to. A string after `extern` or `export` is the symbol that C uses:

```chibi
extern "SDL_Init" fn init(flags: InitFlags) -> bool

extern "SDL_*" {
    fn Quit()
    fn PollEvent(event: ?*Event) -> bool
}

extern {
    fn getpid() -> i32
    environ: [*]?cstring
}

export "SDL_AppIterate" fn iterate(state: *App) -> AppResult {
    return state.step()
}
```

Three kinds of declaration need another name than C's:

- The curated bindings (section 7), where `sdl.Init` is `SDL_Init`, for SDL3's 1,271 functions.
- C functions whose name chibi uses, as `in`.
- Functions whose header gives them another symbol. glibc's `strerror_r` is `__xpg_strerror_r`, and on Intel Macs `glob` is `glob$INODE64`.

**Rules:**

- **`*`** stands for the declared name. A string holds at most one. A single declaration may use it too, so `extern "SDL_*" fn Quit()` binds `SDL_Quit`. A block's string needs one, or all its functions would bind the same symbol.
- **A block** holds `fn` without a body and `name: type`. `pub` before it covers the whole block, and each line may have a `pub` of its own. Without a string it only saves writing `extern` on each line.
- **Where a block stands:** at the top level of a file. `$if` and `$for` go around it, since they may choose between blocks with different strings.
- **A symbol** holds letters, digits, `_`, `$` and `.`, and doesn't start with a digit.
- **`extern "C"`** is an error that says to leave the string out. Rust writes the calling convention in that place, and no library has a function named `C`.
- **Overloads** may bind different symbols, as `fn abs(x: i32)` to `abs` and `fn abs(x: i64)` to `labs`.
- **Two exports of one symbol** are an error. So are two exported functions of one name, which passed the checker before and then failed in the C compiler.

**In an import,** a name that chibi can't use gets a `_`: C's `in` is `h.in_`. If C has an `in_` as well, that one keeps its name and `in` is `h.in_2`. Until 2026-12-28 `h.in_` silently called `in` there.

**When `chibi run` can't find a function,** it now names it: "`SDL_Init` isn't in libc or libm, the only libraries that `chibi run` loads; `chibi build` links others, as in `-- -lname`".

**Exit handlers.** glibc keeps `atexit` and `at_quick_exit` out of its shared library and links them into each program, so `dlsym` finds neither. Until 2026-12-29 `chibi run` refused a program that calls `atexit`, with the wrong reason that it isn't in libc. Now the program gets the compiler's own `atexit`, and `chibi run` ends the process when the program returns, instead of freeing the program's code before its exit handlers run. `at_quick_exit` still isn't found.

The four ways that were compared:

```chibi
@symbol("SDL_Init") extern fn Init(flags: InitFlags) -> bool

extern "SDL_*" {
    fn Init(flags: InitFlags) -> bool
    fn Quit()
}

extern fn Init = SDL_Init(flags: InitFlags) -> bool

extern fn SDL_Init(flags: InitFlags) -> bool
pub const Init := SDL_Init
```

| | S-A: an attribute | S-B: a string after `extern` | S-C: an equals sign | S-D: no syntax, an alias |
|---|---|---|---|---|
| 1,271 functions | the attribute on each, or a second one for a prefix | one block, where `*` stands for the chibi name | C's name on each | two declarations for each |
| `in`, `strerror_r` | yes | yes | yes | no |
| An export | `@symbol("SDL_AppIterate") export fn iterate(…)` | `export "SDL_AppIterate" fn iterate(…)` | `export fn iterate = SDL_AppIterate(…)` | a wrapper |
| What it waits for | nothing | nothing | nothing | constants that hold a function, in the function values step |
| Prior art | Odin's `link_name`, C3, Rust | Odin's `link_prefix` for a block, Jai's `#program_export "main"` | Crystal | Zig's `zsdl` |

Sources: Odin ([Binding to C](https://odin-lang.org/news/binding-to-c/)), Rust ([external blocks](https://doc.rust-lang.org/reference/items/external-blocks.html)), Crystal ([fun](https://crystal-lang.org/reference/master/syntax_and_semantics/c_bindings/fun.html)), zsdl ([sdl3.zig](https://github.com/zig-gamedev/zsdl/blob/main/src/sdl3.zig), which has `pub const quit = SDL_Quit;`); C3 and Jai in [syntax-options-effects.md](syntax-options-effects.md) section 10b, whose option B for exports is S-B's third row.

S-B covers a single function, a whole library and an export with one form, and adds no attribute.

### Holes

- `chibi run` doesn't connect an `extern` to the program's own `export`. `chibi build` does.
- On macOS every C symbol starts with `_`, which chibi adds itself. A header that asks for a symbol without it, as `__asm__("name")`, binds the wrong one there. All 14 labels in Apple's headers have it.
