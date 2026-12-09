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
  - Swift, Rust's bindgen and D translate only object-like macros whose tokens form a literal or a simple expression. Go's cgo asks the C compiler.
  - Zig turns a declaration it can't translate into a `@compileError`, which is the same idea as chibi's stub.
- **Decided 2026-12-08:**
  - A declarations-only reader in the compiler reads clang's preprocessed C (R-C). That reader later becomes chibi's own header parser.
  - Misses are cached per user, and a command writes a translation to commit (K-A). The curated libraries ship translations made this way.
  - A written `*void` is C's untyped pointer. Any pointer converts to it implicitly, and back only through `bitcast`. `*T` with `T = void` in generic code is a different type with no spelling.
  - The import drops a prefix it names, as Odin's `link_prefix` does: `sdl.Init`, `sdl.Window`.
  - The curated libraries read as if written in chibi, as Odin's `vendor:` bindings read as Odin. `?` is the exception: a pointer is `*T` unless NULL means something to the library.
- **Odin writes its SDL3 bindings by hand, and keeping them right has a cost.** About 21 of the 117 commits to `vendor/sdl3` fixed wrong declarations, 7 of them about which pointers may be nil (section 7).
- **SDL3's docs and source together settle most pointers.** Of 1,494 pointer parameters, the docs say 314 accept NULL, and the source rejects NULL for 596 of the 1,168 the docs don't mention. Of 264 pointer results, 161 are NULL on failure and 55 are NULL to mean "none" (section 8).
- **Still open, with recommendations:**
  - How the curated bindings are made: by hand, starting from the import's draft, with a check against the headers in the tests (B-B, section 7).
  - What a raw import assumes about NULL: parameters `*T`, and results and fields `?*T`, unless the header says otherwise (section 8).
  - Whether failures become chibi errors: errors for the 161 pointer results that are NULL on failure, and C's `bool` elsewhere (E-B, section 8).
  - Macros in raw imports: clang expands every object-like macro, and the import keeps each one whose expansion is a constant (M-B). The curated libraries write function-like macros as typed chibi functions (section 4).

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
- **D.** ImportC "is designed to compile C files after they have been first run through the C preprocessor", with D's own C parser ([spec](https://dlang.org/spec/importc)).
  - A `#define` of a literal becomes `enum COLOR = 0x123456;` ([spec change](https://github.com/dlang/dlang.org/pull/3771/files)).
  - A constant defined as an expression failed to import ([bug 23513](https://issues.dlang.org/bugs/23513/)).
  - For function-like macros, Walter Bright would rather fail than translate wrongly ([forum](https://forum.dlang.org/post/ktpksrciioczzrmigbhs@forum.dlang.org)).
- **Swift.** ClangImporter imports object-like macros "that use literals for string, floating-point, or integer values, or use operators like +, -, >, and == between literals or previously defined macros" ([Apple](https://developer.apple.com/documentation/swift/using-imported-c-macros-in-swift)). `(unsigned char)78` didn't import ([forum](https://forums.swift.org/t/bug-limitation-in-clang-importer-with-typecast-defines/39421)).
- **Rust's bindgen.** It turns simple object-like macros into constants through its `cexpr` evaluator. It doesn't expand function-like macros, an issue open since 2017 ([#753](https://github.com/rust-lang/rust-bindgen/issues/753)), because it "doesn't include a reimplementation of the C preprocessor" ([LWN](https://lwn.net/Articles/992693/)).
- **Go's cgo.** It asks gcc for the `#define`s in use and takes simple ones directly. It classifies other names by compiling probe code and reading the errors and the DWARF debug info ([gcc.go](https://go.googlesource.com/go/+/HEAD/src/cmd/cgo/gcc.go)). The DWARF route has broken on how gcc and clang encode unsigned constants ([#39136](https://golang.org/issue/39136)).
- **Odin** doesn't import headers. Its `vendor:` bindings are written by hand and ship with the compiler; section 7 has what `vendor:sdl3` uses and what keeping it right has cost. **Jai** (unverified) doesn't import headers either: generators built on libclang write bindings ahead of time, and projects commit them.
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

**Recommendation: M-B.**
- A function-like macro becomes a stub whose error says to write it in chibi.
- An SDL2 name such as `SDL_APP_LOWMEMORY` becomes a stub whose error names its `…_renamed_…` expansion.
- Empty macros and attributes are skipped.

A constant's type follows chibi's own rule for literals. A suffix or a cast gives a type: `0x00000020u` becomes `const SDL_INIT_VIDEO: u32 = 0x20`, `0x0000000000000001UL` a `u64` on 64-bit Linux, and `1.0f` an `f32`. An unsuffixed literal stays untyped, so `SDL_ALPHA_OPAQUE` (255) fits a `u8` field. A string becomes an untyped string constant, which passes as a `cstring`.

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

**In the curated libraries, people write the macros (2026-12-08).** A person writes each macro worth keeping as a typed chibi function, as Odin's `vendor:sdl3` has 98 procedures with bodies, such as `AUDIO_BITSIZE :: proc "c" (x: AudioFormat) -> Uint16`. The person picks the parameter and result types, so no call is refused for mixing types and nothing overflows where C would have widened; the person checks that no caller relied on a second evaluation; and a `const` runs the call while compiling. None of the three differences remains, and the 61 empty, attribute, string and statement macros need no binding. The import's first draft (section 7) can still translate the 79 single-use macros for that person to type and check. M-B against M-C then matters only for raw imports, where nobody reviews the translation, and M-B stays the recommendation there.

## 5. Where the cache lives

A hit has to be found without running clang. The cache entry keeps a manifest: the header's name, the target, the defines, clang's version, and the 110 files clang read, each with its size, modification time and hash. A build re-checks those files, and hashes one again only when its size or time has changed, as Zig's cache and ccache's direct mode do. A new header placed earlier on the include path goes unnoticed until the next miss, which is the same limit Zig and ccache accept.

| | K-A: per user | K-B: per project | K-C: committed beside the source |
|---|---|---|---|
| Where | `$XDG_CACHE_HOME/chibi/c`, by default `~/.cache/chibi/c`, as Zig's global cache and Go's `GOCACHE` | `.chibi-cache/` in the project, as Zig's `.zig-cache` | a `.chibi` file in the project, checked in |
| SDL3 translated | once per machine, target and set of defines | once per project | once, by whoever commits it |
| Needs clang | on a miss | on a miss | no |
| Stale when the headers change | never: the manifest catches it | never | until someone re-runs it |

**Decided 2026-12-08: K-A, with the command below** (owner: "I think the cache is still useful for disparate libraries the user may want"). The curated libraries of 2026-11-27 ship translations made with it, as Odin's `vendor:` ships its bindings with the compiler.

**Recommendation: K-A**, plus a command that writes a translation for committing. For example, `chibi c-header SDL3/SDL.h -o src/sdl.chibi` writes the same declarations as an ordinary chibi file, which the source then imports like any other. The roadmap's refactor needs this, because building chibi must not need clang once the compiler's own `extern fn` lists become imports. The committed file is plain chibi, with no special lookup.

## 6. How C's declarations appear in chibi

| C | chibi | Why, and what else was considered |
|---|---|---|
| Names | the import drops a prefix it names (decided 2026-12-08): `sdl.Init`, `sdl.INIT_VIDEO`, `sdl.Window` | The owner chose Odin's example. Odin's `vendor:sdl3` binds `Init` to `SDL_Init` with `@(link_prefix="SDL_")` on its foreign blocks. It also turns flags into bit sets (`InitFlags :: distinct bit_set[InitFlag; Uint32]`) and event types into an enum used as `.QUIT`, which is curation by hand, not translation ([sdl3_init.odin](https://raw.githubusercontent.com/odin-lang/Odin/master/vendor/sdl3/sdl3_init.odin), [sdl3_events.odin](https://raw.githubusercontent.com/odin-lang/Odin/master/vendor/sdl3/sdl3_events.odin)). Zig and cgo keep C's names, so C documentation and search still apply. Dropping a prefix needs an `extern fn` whose name differs from its symbol, which glibc's `__asm__` names need anyway. SDL's key codes start with `SDLK_`, so dropping `SDL_` leaves `sdl.SDLK_ESCAPE` unless the curated binding renames them |
| `int`, `long`, `char`, `size_t` and other C integers | the target's sizes: `long` is `i64` on Linux and macOS and `i32` on Windows | The translation differs per target, which the cache key already includes |
| `T *` | in the curated libraries, `*T` unless NULL means something to the library (decided 2026-12-08); in a raw import, parameters `*T`, and results and fields `?*T`, unless the header says otherwise (open) | Section 8 has the evidence and the defaults. `*T` converts to `?*T` without a cast. Headers state nullability with clang's `_Nonnull` and `_Nullable`, common in Apple's SDKs and absent from SDL3, and with GCC's `nonnull` attribute, which appears 170 times in the four glibc headers. Clang's API notes give Swift nullability per parameter and result in a file beside the header ([API notes](https://clang.llvm.org/docs/APINotes.html)). [adopt-or-settle.md](adopt-or-settle.md) 2.5 recommended `?[*]T` for pointers to numbers; out-parameters such as `SDL_GetWindowSize(window, &w, &h)` would then need a conversion, since `*i32` doesn't convert to `?[*]i32` (tested). Zig made a separate C pointer type, `[*c]T`, nullable and indexable, and Swift and Kotlin have their own third kinds; deciding each pointer's kind avoids one |
| `const char *` | `?cstring` | String literals and `cstring` values pass as they are (tested). A `char *` buffer becomes `?[*]u8` |
| `void *` | `*void` (decided 2026-12-08), or `?*void` by the rules above; a raw import's `void *` parameters are `?*void` | A written `*void` is C's untyped pointer: no dereference, no indexing, and no deducing a generic's `T` from it. Any pointer converts to it implicitly, and back only with `bitcast`, which checks alignment. SDL3 writes `void *` 261 times. 39 of its 70 `void *` parameters are `userdata`, which SDL passes on and never dereferences. The hand-written bindings use `?[*]u8`, so every caller needs a `bitcast` |
| A struct with no body, as `SDL_Window` | an empty struct, `struct SDL_Window {}`, as Odin's `Window :: struct {}` | SDL3 has 41 such handles. The hand-written bindings use `*u8`, so a window passed where a renderer is expected compiles. With empty structs it is an error today: "`*SDL_Window` and `?*SDL_Renderer` don't mix without a conversion" (tested). A value `x: SDL_Window` and `sizeof(SDL_Window)` also compile, with size 0. Forbidding them would be Zig's `opaque {}`, a language addition this step doesn't need |
| A struct or union with a body | a chibi struct or union, which already has C's layout | Bitfields and flexible array members become stubs until a header needs them; SDL3 has neither |
| `enum` | in a raw import, its C integer type, as `const SDL_EventType := u32`, with each constant an untyped integer constant; in the curated libraries, an open enum, as `enum EventType: u32 { quit = 0x100, …, _ }` | In a raw import, `e.type == SDL.SDL_EVENT_QUIT` must compile with `type` a `Uint32` field. `u32 == i32` doesn't (tested), and a chibi enum would need a conversion at every such comparison. The curated binding declares the fields that hold one as that enum, so `e.type == .quit` compiles, as Odin's `.QUIT` does, and the `_` admits values a later SDL adds |
| Flags, as `SDL_INIT_VIDEO` | in a raw import, constants; in the curated libraries, a packed struct, as `struct InitFlags: u32 { timer: bool, unused: u3, audio: bool, video: bool, … }`, so `sdl.Init(.{ .video = true })` | Odin's `vendor:sdl3` uses `bit_set` 20 times. A packed struct's literal folds to one constant, and `flags.video` reads one bit |
| A function pointer | an `extern fn` type | chibi already calls through `extern fn` values (2026-12-03) |
| `...` | chibi's `..` | It is already built for C calls |
| `static inline` functions | stubs, for now | They have no symbol to bind to. Translating their bodies needs `translate/`'s statement code; SDL3 has 15 |
| `__asm__("__isoc99_fscanf")` | the `extern fn` binds to that symbol | chibi needs a way to give an `extern fn` a symbol other than its name |
| `_Static_assert` | checked against chibi's layout while importing | This checks the translation for free |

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

**Recommendation: B-B.** The binding stays ordinary chibi that people shape freely, as Odin's does, and tools take over the two costs Odin pays by hand: typing the first version, and noticing when it's wrong. The check runs in the test suite and whenever a library is updated:
- It fails when an `extern fn` names no C function, or passes its arguments or result differently from C, and when a struct's size, alignment or field offsets differ from clang's, which the layout test of section 3 already compiles.
- It lists each pointer whose `*T` or `?*T` contradicts the evidence of section 8, for a person to confirm.
- It lists the declarations the header has and the binding lacks, each with a draft.

B-C keeps people's edits smaller, a notes file instead of a whole binding, but a binding then uses only what the notes format can say, and its helpers live in a second file. Vulkan is the one curated library worth generating outright: its registry, `vk.xml`, already records which pointers are optional and which parameter holds an array's length.

## 8. Which pointers may be NULL

Measured 2026-12-08 on SDL 3.4.0's headers and source. A script read each function's `\param` and `\returns` comments and found its definition in `src/` for 1,256 of the 1,271 documented functions. It sorted each comment by its wording ("may be NULL", "NULL to …", "if non-NULL", "may not be NULL"), and each definition by how it treats the pointer. SDL rejects NULL with `CHECK_PARAM(invalid)` (567 uses), which asserts in debug configurations and returns an error otherwise, and with `CHECK_WINDOW_MAGIC` and its kin (about 340 uses); a test such as `if (w)` accepts it. Both sorts are heuristic, so the counts are approximate.

| Docs say | Pointer parameters | Source accepts NULL | Source rejects NULL | Both | Source doesn't check | No body found |
|---|---|---|---|---|---|---|
| NULL is allowed | 314 | 162 | 5 | 3 | 142 | 2 |
| nothing | 1,168 | 119 | 596 | 20 | 398 | 35 |
| NULL isn't allowed | 12 | 0 | 3 | 0 | 9 | 0 |

- **Where both speak, they agree.** Of the 314 parameters documented as accepting NULL, the source rejects 5, and those comments describe what the pointer receives: `SDL_CreateWindowAndRenderer`'s `window` is "a pointer filled with the window, or NULL on error".
- **The source settles most of what the docs leave out.** It rejects NULL for 596 of the 1,168 undocumented parameters, which become `*T`. It accepts NULL for 119, mostly functions such as `SDL_DestroyAsyncIOQueue` that ignore NULL, as `free` does; a person decides whether those take `?*T`.
- **About 400 parameters need one more step.** The function passes the pointer on, or dereferences it without a check. Following the call one level settles many, and a person settles the rest.
- **About 113 of the 314 are outputs,** as `SDL_GetWindowSize`'s `w` and `h` ("a pointer filled in with the width of the window, may be NULL"). A binding that returns outputs as results has no `?` there.

Of 264 functions that return a pointer, 161 return NULL on failure, 55 return NULL to mean "none" (`SDL_GetCurrentAudioDriver` returns "NULL if no driver has been initialized"), and 48 never return NULL. In all, 615 functions report failure through `SDL_GetError()`, 365 of them with a `bool`.

**Other bindings as evidence.**
- Odin's `vendor:sdl3` writes `Maybe(^T)` 49 times.
- SDL3-CS records outputs, references and arrays, not nullability. C#'s `ref` and `out` can't be null, so it marks `SDL_GetWindowSize`'s `w` and `h` as `Out` although SDL accepts NULL there.
- Zig's `std.c` declares libc by hand: `fopen` returns `?*FILE` and `getenv` `?[*:0]u8`, and 25 of its 324 functions return an optional pointer.
- For glibc, the headers' `nonnull` attributes are the main evidence, with 170 uses in four headers.

Reading another binding as evidence is fine. Copying its data into chibi's repository would be vendoring, which needs the owner's notice first.

**Defaults.**
- **The curated libraries:** `*T`, unless the docs or the source give NULL a meaning. A person decides each case the evidence flags.
- **A raw import (open):** parameters `*T` unless the header says NULL is allowed, results and fields `?*T` unless the header says they're never NULL, and `void *` parameters `?*void`, because libraries pass them on. A header says so through `_Nullable` and `_Nonnull`, GCC's `nonnull` and `returns_nonnull`, and, if the reader keeps comments (`clang -E -C`), comments such as SDL's. Each default fails safe. A parameter wrongly marked `*T` costs a compile error where a caller needs `nil`, and the fix is to commit the translation and edit it. A result wrongly marked `*T` would let a NULL through unchecked.

**Failures (open).** C reports failure through a result: SDL3's 161 pointer results are NULL on failure, and its 365 `bool` results are `false`. chibi has errors (`-> !T`, `try`, `catch`), so a curated binding can return one instead, `error.sdl`, with the message from `sdl.GetError()` as in C:

```chibi
window := try sdl.CreateWindow("cel-shooter", 1280, 720, .{ .resizable = true })
sdl.RenderClear(renderer)
```

| | E-A: C's results, as Odin | E-B: errors where a pointer result fails | E-C: errors for every failure |
|---|---|---|---|
| `CreateWindow` returns | `?*Window` | `!*Window` | `!*Window` |
| `RenderClear` returns | `bool` | `bool` | `!void`, so every call needs `try` or `catch` |
| Pointer results with `?` | 216 | 55, where NULL means "none" | 55 |
| Wrappers in the binding | none | 161 | 615 |

**Recommendation: E-B.** `?` then means "none" and an error means "failed", and a render loop doesn't need `try` on every line. Each wrapper is a short chibi function that the C backend inlines.

## 9. What gets built first

1. `*void`, the reader and the declarations it needs for glibc and SDL3 on x86-64 and arm64 Linux, and the layout test against clang.
2. Macros (M-B).
3. The cache (K-A) and the command that writes a translation.
4. The curated SDL3 binding, made the way the owner chooses in section 7, with the evidence of section 8.
5. The refactor.
   - cel-shooter's `src/sdl.chibi` gives way to the curated binding, `src/libc.chibi` becomes an import, and the C program that checks their offsets by hand goes.
   - The compiler's and the scripts' `extern fn` lists become committed translations.
