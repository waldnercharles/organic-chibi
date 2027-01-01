# The SDL3 binding

`import "vendor:sdl3"` will be the first library that ships with chibi. This sheet holds what is left to settle before it is built, and the rules its generator follows. What was decided before is in [c-headers.md](c-headers.md): the binding is generated and people's edits are merged into it (section 7), NULL is judged from SDL's source, then its docs, then by a person (section 8), and a failed call returns an error wherever it leaves nothing to return (E-D, section 8).

## Summary

- **A trial works.** On 2026-12-31 a binding of 16 functions, written by hand in the style below, ran against libSDL3 3.4.20 with SDL's dummy video driver: it opened a window, read its size, drew, and read events.
- **SDL fills a chibi tagged union directly.** `SDL_Event` has the layout that chibi gives a tagged union, so `switch e in event { … }` needs no copy (section 4).
- **Two questions are open,** both about the language: how a package names the library it needs (section 2), and whether a call may drop a C function's status (section 3).

## 1. What a game writes

cel-shooter declares its SDL functions by hand today:

```chibi
if !SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD) {
    _ = printf("SDL_Init: %s\n", SDL_GetError())
    return 1
}
window := SDL_CreateWindow("cel-shooter", 1280, 960, SDL_WINDOW_RESIZABLE)!!
renderer := SDL_CreateRenderer(window, nil)!!

event: SDL_KeyEvent = undefined
while SDL_PollEvent(&event) {
    if event.type == SDL_EVENT_QUIT {
        running = false
    } else if event.type == SDL_EVENT_KEY_DOWN and event.scancode == .escape {
        running = false
    }
}
```

With the binding, inside a function that returns an error:

```chibi
const sdl := import "vendor:sdl3"

if !sdl.Init(.{ .video = true, .gamepad = true }) {
    return error.sdl
}
defer sdl.Quit()

window := try sdl.CreateWindow("cel-shooter", 1280, 960, .{ .resizable = true })
defer sdl.DestroyWindow(window)
renderer := try sdl.CreateRenderer(window)
w, h := try sdl.GetWindowSize(window)

event: sdl.Event = undefined
while sdl.PollEvent(&event) {
    switch e in event {
        .quit => running = false
        .key_down => if e.scancode == .escape {
            running = false
        }
        _ => {}
    }
}
```

`e` has the fields of a key event only where the event is one. Today `event.scancode` compiles for every event and reads other bytes.

## 2. Which library a package needs

A binding knows that it needs SDL3, but it has no way to say so. Each program that uses it must pass `-- -lSDL3` to `chibi build`, and `chibi run` can't run it at all, because it loads only libc and libm.

- **L-A: a line in the package.**
  ```chibi
  package sdl3

  link "SDL3"

  pub extern "SDL_*" {
      fn Quit()
  }
  ```
- **L-B: a name on the block of C functions,** as Odin's `foreign lib { … }`. An import of a header has no such block, so it needs an option as well.
  ```chibi
  pub extern "SDL_*" in "SDL3" {
      fn Quit()
  }

  const sdl := import("SDL3/SDL.h", .prefix = "SDL_", .link = "SDL3")
  ```
- **L-C: the build program,** as [syntax-options-effects.md](syntax-options-effects.md) section 10a recommended before there were packages. Every program that uses a library names it, and a program without build code can't use one.
  ```chibi
  game.link("SDL3")
  ```
- **L-D: flags,** as today.

| | L-A: a line | L-B: on the block | L-C: build program | L-D: flags |
|---|---|---|---|---|
| Who writes it | the binding's author, once | the binding's author, for each block | each program's author | whoever runs `chibi` |
| `chibi run game` | works | works | works where build code runs it | can't work |
| An imported header | the same line | an option of the import | the same call | the same flag |
| Prior art | Clang's module maps, D, Crystal | Odin, Jai, Rust | Zig | C, C3's `-l` |

Clang's [module maps](https://clang.llvm.org/docs/Modules.html#link-declaration) have this very line: `link "SDL3"` "specifies a library or framework against which a program should be linked if the enclosing module is imported". D writes [`pragma(lib, "SDL3")`](https://dlang.org/spec/pragma.html#lib), Crystal [`@[Link("SDL3")]`](https://crystal-lang.org/reference/latest/syntax_and_semantics/c_bindings/lib.html) on a `lib`, Rust [`#[link(name = "SDL3")]`](https://doc.rust-lang.org/reference/items/external-blocks.html#the-link-attribute) on an `extern` block, and Odin [`foreign import lib "system:SDL3"`](https://odin-lang.org/docs/overview/#foreign-system).

**Recommendation: L-A.** It is one line, in the place where someone knows the library, and it serves a hand-written binding and an imported header alike. The line would work like this:

- `chibi run` loads the library before it starts the program, so its functions also work in compile-time code. `chibi build` passes it to the C compiler.
- A library counts only if the program uses a C function that the same package declares or imports. C3's [`@link`](https://c3-lang.org/language-common/attributes/) has the same rule. Importing a package for its types then needs no library.
- The line stands at the top level of any file, and `$if` may go around it: `$if target_os == .windows { link "winmm" }`.
- A string with a `/` names a file beside the source, as in `link "./libbox3d.a"`.
- **The version in the file's name is found, not written.** Fedora and Debian put `libSDL3.so` into a development package, and the library itself is `libSDL3.so.0`. Since a binding replaces the headers, chibi would use `libSDL3.so.0` if it finds no `libSDL3.so`. Python's [`find_library`](https://github.com/python/cpython/blob/3.14/Lib/ctypes/util.py) looks it up in the loader's list the same way.

L-A doesn't cascade: a program that imports the package writes nothing.

## 3. A status that nobody reads

E-D lets a call that only acts keep C's `bool`, and its example in c-headers.md wrote `sdl.RenderClear(renderer)` on a line of its own. That example doesn't compile. Since 2026-11-14 a value can't be dropped silently, so a frame reads:

```chibi
_ = sdl.SetRenderDrawColor(renderer, 0, 0, 0, 255)
_ = sdl.RenderClear(renderer)
_ = sdl.RenderTexture(renderer, texture, nil, nil)
_ = sdl.RenderPresent(renderer)
```

265 of SDL3's functions are of this kind. cel-shooter drops 15 of their results today, next to 86 of `printf` and `snprintf` and 14 of `memcpy`.

- **D-A: `_ =` on each call,** as today.
- **D-B: a mark on the declaration** says that its result may be dropped. The caller writes `sdl.RenderClear(renderer)`, or `if !sdl.RenderClear(renderer) { … }` to look.
  ```chibi
  extern "SDL_*" {
      fn Init(flags: InitFlags) -> bool
      @discardable fn RenderClear(renderer: *Renderer) -> bool
  }
  ```
- **D-C: any C function's result may be dropped.** A raw import gets it too, so `printf("…")` needs no `_ =`. Dropping `malloc(100)` says nothing either.

| | D-A: `_ =` | D-B: a mark | D-C: every C function |
|---|---|---|---|
| `sdl.RenderClear(renderer)` | error | compiles | compiles |
| `sdl.Init(.{})`, unchecked | error | error, since the binding leaves it unmarked | compiles, and the next call fails |
| chibi's own functions | no change | may use the mark | no change |
| Prior art | Zig | C3's `@maydiscard`, Swift's `@discardableResult` | Swift's C imports |

When Swift began to warn about dropped results, it exempted C from the start: its importer adds `@discardableResult` "to all non-Void imported declarations", except those C marks `warn_unused_result` ([SE-0047](https://github.com/swiftlang/swift-evolution/blob/main/proposals/0047-nonvoid-warn.md)).

**Recommendation: D-B.** The rule of 2026-11-14 stays for everything else, and the binding decides once which results are worth a look. The mark stays on the declaration, so it doesn't cascade: a function that calls `RenderClear` and returns nothing needs no mark of its own.

## 4. Rules the generator follows

These are Claude's choices, for the owner to change. Counts are for SDL 3.4.22 unless section 8 of c-headers.md is named.

| C | The binding | How many |
|---|---|---|
| `SDL_Window *SDL_CreateWindow(const char *title, int w, int h, SDL_WindowFlags flags)` | `fn CreateWindow(title: cstring, w: i32, h: i32, flags: WindowFlags = .{}) -> !*Window` | 161 pointers that are NULL on failure (section 8) |
| `bool SDL_GetWindowSize(SDL_Window *window, int *w, int *h)` | `fn GetWindowSize(window: *Window) -> !(i32, i32)` | 100 (section 8) |
| `SDL_RenderLines(renderer, const SDL_FPoint *points, int count)` | `fn RenderLines(renderer: *Renderer, points: []FPoint) -> bool` | 66 pointers with a count, without SDL's copies of C's functions |
| `SDL_JoystickID *SDL_GetGamepads(int *count)` | `fn GetGamepads() -> ![]JoystickID`, and the caller frees it as in C: `sdl.free(pads.ptr)` | 25 |
| `#define SDL_WINDOW_RESIZABLE …` on a `Uint64` | `struct WindowFlags: u64 { …, resizable: bool = false, … }` | 15 types |
| `SDL_SCANCODE_ESCAPE` | `Scancode.escape`, an open enum | 96 enums, 1,172 members |
| `typedef Uint32 SDL_WindowID` | `enum WindowID: u32 { none = 0, _ }`, so a window's ID isn't a joystick's | 15 types |

- **Enum members** are in lower case without the prefix that all members share. A member that would start with a digit gets a `_`, as `Scancode._1`; there are 31. Keywords are fine as they are: `Scancode.return`.
- **Events.** SDL's events start with a 32-bit type and a reserved 32-bit word, and the rest, from `timestamp` on, starts at byte 8. chibi's tagged union with a `u32` tag puts its payload at byte 8 as well. Each of SDL's event structs names its types in a comment, as `SDL_EventType type; /**< SDL_EVENT_KEY_DOWN or SDL_EVENT_KEY_UP */`, so the generator can write the union's members. SDL writes 128 bytes, so the union must have them too: `SDL_EVENT_ENUM_PADDING` gets a member of 120 bytes. Unknown events and a program's own reach the `_` arm.
- **Padding.** Flag types have gaps between their bits, and some structs have fields such as `padding1`. A field named `_` will be padding: it takes room, is zero, can't be read or set, isn't printed, and may appear any number of times. This extends the rule that `_` "binds any number of times and is never read". Until now `_` was an ordinary field name that a struct could use once.
- **Left out:** what chibi has itself, such as SDL's copies of C's string, memory and math functions.

## 5. Where `vendor:` is on disk

`vendor:sdl3` is the folder `vendor/sdl3` beside the compiler's executable, or in the nearest folder above it, so `build/chibi` finds the repository's own. Zig finds its library [the same way](https://github.com/ziglang/zig/blob/0.15.2/src/introspect.zig#L74-L95), and Odin takes `vendor/` in `ODIN_ROOT`, the folder of its executable. The files are ordinary chibi files that a reader can open and an editor can jump to, which a copy inside the executable wouldn't be.

## 6. How it is made and checked

- `scripts/` gets a chibi program that reads SDL's headers through the compiler's own package `c_import` and SDL's source for the evidence on NULL, and writes the binding.
- The repository keeps the generator's last output beside the binding. On a new SDL release the program runs again and carries people's edits over one declaration at a time (B-D).
- `make sdl-layouts` checks the binding against the headers, which CI downloads: every function exists and takes what C takes, and every struct has clang's size and offsets.

## 7. Holes

- A program that wants another copy of a library, such as a static SDL of its own, can't turn a package's `link` line off. The build program could, once it is built.
- `chibi c` writes C and links nothing, so whoever compiles its output passes `-lSDL3`, as they pass `-lm` today.
- `chibi run` can't load a static library.
- A program's own events have types that SDL hands out at run time, so they reach the `_` arm, where the union can't tell that they carry a `UserEvent`. The binding needs a helper that looks at the type.
