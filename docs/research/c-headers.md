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
- **Still open, with recommendations:**
  - Let clang expand every object-like macro, and keep each one whose expansion is a constant (M-B). Function-like macros under M-C would differ from C (section 4).
  - Pointers become `?*T`, or `*T` where a header says they can't be null.
  - Names: keep C's or drop a prefix, and what `*void` means.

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
- **Odin and Jai** (unverified): neither imports headers. Generators built on libclang write bindings ahead of time, and projects commit them.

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
| Names | unchanged: `SDL.SDL_Init`, `SDL.SDL_INIT_VIDEO`; or with a prefix the import names dropped: `sdl.Init`, `sdl.INIT_VIDEO`, `sdl.Window` | Zig and cgo keep C's names, so C documentation and search still apply. Odin's `vendor:sdl3` drops the prefix and binds `Init` to `SDL_Init` with `@(link_prefix="SDL_")` on its foreign blocks. It also turns flags into bit sets (`InitFlags :: distinct bit_set[InitFlag; Uint32]`) and event types into an enum used as `.QUIT`, which is curation by hand, not translation ([sdl3_init.odin](https://raw.githubusercontent.com/odin-lang/Odin/master/vendor/sdl3/sdl3_init.odin), [sdl3_events.odin](https://raw.githubusercontent.com/odin-lang/Odin/master/vendor/sdl3/sdl3_events.odin)). Dropping a prefix needs an `extern fn` whose name differs from its symbol, which glibc's `__asm__` names need anyway. SDL's key codes start with `SDLK_`, so dropping `SDL_` leaves `sdl.SDLK_ESCAPE` |
| `int`, `long`, `char`, `size_t` and other C integers | the target's sizes: `long` is `i64` on Linux and macOS and `i32` on Windows | The translation differs per target, which the cache key already includes |
| `T *` | `?*T`, or `*T` where the header says the pointer can't be null | C can pass and return null. `*T` converts to `?*T` without a cast, so a `?*T` parameter costs callers nothing, and `?` matters mostly for results and fields. Results need `!!` or a nil check, which is correct for `SDL_CreateWindow`. Headers say so in three ways, when they say it at all. clang's `_Nonnull` and `_Nullable` are common in Apple's SDKs and absent from SDL3. GCC's `nonnull` attribute appears 170 times in the four glibc headers. SDL3's comments mention NULL in 218 of 1,225 `\returns` lines, and 256 of its functions return a pointer. A notes file beside the header, as clang's API notes give Swift nullability per parameter and result without editing the header, can carry the rest for the curated libraries ([API notes](https://clang.llvm.org/docs/APINotes.html)). [adopt-or-settle.md](adopt-or-settle.md) 2.5 recommended `?[*]T` for pointers to numbers; out-parameters such as `SDL_GetWindowSize(window, &w, &h)` would then need a conversion, since `*i32` doesn't convert to `?[*]i32` (tested). Zig made a separate C pointer type, `[*c]T`, nullable and indexable. chibi would need a new pointer kind for that |
| `const char *` | `?cstring` | String literals and `cstring` values pass as they are (tested). A `char *` buffer becomes `?[*]u8` |
| `void *` | `?*void`, once the open question of what `*void` means is settled as Zig's `*anyopaque`: any pointer converts to it, and back only with `bitcast` | SDL3 writes `void *` 261 times. Until `*void` is settled, `?[*]u8`, which is what the hand-written bindings use, and every caller then needs a `bitcast` |
| A struct with no body, as `SDL_Window` | an empty struct, `struct SDL_Window {}`, as Odin's `Window :: struct {}` | SDL3 has 41 such handles. The hand-written bindings use `*u8`, so a window passed where a renderer is expected compiles. With empty structs it is an error today: "`*SDL_Window` and `?*SDL_Renderer` don't mix without a conversion" (tested). A value `x: SDL_Window` and `sizeof(SDL_Window)` also compile, with size 0. Forbidding them would be Zig's `opaque {}`, a language addition this step doesn't need |
| A struct or union with a body | a chibi struct or union, which already has C's layout | Bitfields and flexible array members become stubs until a header needs them; SDL3 has neither |
| `enum` | its C integer type, as `const SDL_EventType := u32`, with each constant an untyped integer constant | `e.type == SDL.SDL_EVENT_QUIT` must compile with `type` a `Uint32` field. `u32 == i32` doesn't (tested), and a chibi enum would need a conversion at every such comparison |
| A function pointer | an `extern fn` type | chibi already calls through `extern fn` values (2026-12-03) |
| `...` | chibi's `..` | It is already built for C calls |
| `static inline` functions | stubs, for now | They have no symbol to bind to. Translating their bodies needs `translate/`'s statement code; SDL3 has 15 |
| `__asm__("__isoc99_fscanf")` | the `extern fn` binds to that symbol | chibi needs a way to give an `extern fn` a symbol other than its name |
| `_Static_assert` | checked against chibi's layout while importing | This checks the translation for free |

## 7. What gets built first

1. The reader and the declarations it needs for glibc and SDL3 on x86-64 and arm64 Linux, and the layout test against clang.
2. Macros (M-B).
3. The cache (K-A) and the command that writes a translation.
4. The refactor.
   - cel-shooter's `src/sdl.chibi` and `src/libc.chibi` become imports, and so does the C program that checks their offsets by hand.
   - The compiler's and the scripts' `extern fn` lists become committed translations.

`*void` is the language decision this step needs first. [adopt-or-settle.md](adopt-or-settle.md) 2.5 left it open on 2026-11-11, to be settled when calls into C are built.
