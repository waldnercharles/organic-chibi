# Function values

Written 2026-12-28 for the owner's review. The roadmap's step lets a local, a parameter or a field hold a chibi function, and lets a function literal stand anywhere a value goes, as in `sort(names, fn(a, b) => a < b)` (owner, 2026-12-07: "Yes, absolutely."). This sheet asks two questions and lists the rules that follow from earlier decisions.

**Decided 2026-12-29 (owner):** question 1 is B, "At least B. C also seems tempting. Is it more powerful than B?", and question 2 is B, "Yes, agreed". The sheet had recommended A for question 1. C would come as a second kind of function type; its options, with cases from a game, are in [stored-functions.md](stored-functions.md).

**Built so far:** structs over 16 bytes go by address (section 8), and functions are values in every place that holds one (section 9). Literals take their types from their place, `$` parameters take functions, and a dot call that could mean a field or a function is an error (section 10). A literal passed to a `$` parameter uses the caller's locals (section 11).

## 1. The questions in short

| Question | Options | Recommendation | Decided |
|---|---|---|---|
| 1. May a function literal use the locals around it? | **A.** No. A function takes what it needs as parameters, and a value is one pointer. **B.** Only in a literal passed to a `$` parameter, which can't be stored. **C.** Yes, by copying the locals it lists; a value is two pointers and something must free the copies. | **A.** B can follow later without breaking a program. | **B**, and options for C later. |
| 2. May a literal leave out its parameters' types where the place already gives them? | **A.** No: `fn(a: string, b: string) -> bool => a < b`. **B.** Yes: `fn(a, b) => a < b`. | **B.** | **B.** |

## 2. What worked before this step

Tried with small programs on e3fdf17, 2026-12-28:

- A chibi function converts to an `extern fn(…)` type by its name, as an argument, a field, a local with a type or a `return`. The value can be called, compared and made optional. The call goes through an adapter with C's convention and gives the function a default context, not the caller's.
- A chibi `fn(…)` type can't hold anything. `f := twice`, `f: fn(int) -> int = twice` and a parameter `f: fn(int) -> int` are errors.
- A function literal is a value only as the whole value of a top-level `const`, where it declares a function. The parser already accepts `fn(a, b) => a < b` without types.
- `[2]extern fn(int) -> int.[twice, thrice]`, a table of functions, is an error, in a constant and in a local.
- With a field `on_click: extern fn(int) -> int` and a function `on_click(b: Button, x: int) -> int`, `b.on_click(3)` calls the field without a word. The Methods row of 2026-11-11 asks for an error.

The compiler calls `qsort` eight times with four comparison functions that cast `*u8` back to the real type. cel-shooter's own sources hold no callback and no sort yet.

## 3. What other languages do

| Language | A value holds | Locals in a literal | Literal's parameter types | A field and a function with one name |
|---|---|---|---|---|
| Odin | one pointer, `nil` by default ([overview](https://odin-lang.org/docs/overview/#procedure-type)) | no: "some form of automatic memory management is required" ([FAQ](https://odin-lang.org/docs/faq/#does-odin-have-closures)) | written | no functions called with a dot |
| C3 | one pointer | no | taken from the place: `apply(x, fn (i) => i * i)` ([functions](https://c3-lang.org/language-fundamentals/functions/)) | error where the method is declared ([#1638](https://github.com/c3lang/c3c/issues/1638)) |
| Zig | one pointer, `*const fn` | no; a `context` parameter instead | written | error where it is declared, since 0.14 ([notes](https://ziglang.org/download/0.14.0/release-notes.html#Fields-and-Declarations-Cannot-Share-Names)) |
| Jai (community sources) | one pointer | no; macros take code instead | taken from the place | no functions called with a dot |
| Rust | one pointer for `fn`; each closure has its own type | yes, and the borrow checker watches them | taken from the place | the field needs parentheses: `(x.callable)()` ([reference](https://doc.rust-lang.org/reference/expressions/field-expr.html)) |
| Go | one pointer to a block with the code's address and the locals ([runtime](https://github.com/golang/go/blob/master/src/runtime/runtime2.go)) | yes, the collector frees them | written; dropping them has been discussed since 2017 in about 1,000 comments ([#21498](https://github.com/golang/go/issues/21498)) | error where the method is declared ([spec](https://go.dev/ref/spec#Method_declarations)) |
| Swift | pointer and data | yes, reference counted; a parameter's closure can't outlive the call unless marked `@escaping` ([closures](https://docs.swift.org/swift-book/documentation/the-swift-programming-language/closures/)) | taken from the place | error |
| D | one pointer for `function`, two for `delegate` ([spec](https://dlang.org/spec/function.html#closures)) | yes, in a `delegate`; the collector frees them | taken from the place | the field wins |
| Nim | one pointer for `nimcall`, "two machine words" for `closure` ([manual](https://nim-lang.org/docs/manual.html#types-procedural-type)) | yes, in a `closure` | written; the `=>` of [`sugar`](https://nim-lang.org/docs/sugar.html) takes them from the place | not checked here |
| V | one pointer to a small stub | yes, copied, from an explicit list: `fn [i] () int { return i }` ([docs](https://docs.vlang.io/functions-2.html#closures)) | written | not checked here |
| Kotlin | an object | yes; a lambda passed to an `inline fun` costs nothing and "can only be called inside inline functions or passed as inlinable arguments" ([docs](https://kotlinlang.org/docs/inline-functions.html)) | taken from the place | both allowed |

The four languages closest to chibi (Odin, C3, Zig, Jai) store one pointer and refuse locals. The languages that allow locals everywhere own the memory for them through a collector or reference counts. Three allow them only where nothing can be stored: Kotlin's `inline fun`, C3's trailing macro blocks and Jai's `for_expansion`.

## 4. Question 1: may a literal use the locals around it?

The example: every enemy near the player loses `damage` health, and the caller wants to know how many were hit. Both `damage` and `hits` are locals of the caller.

**A. No.** The function takes a value of any type and hands it on. `D` is learned from the argument, so nothing is cast:

```rust
fn near(xs: []Enemy, at: Vec2, r: f32, data: $D, visit: fn(e: *Enemy, data: D)) { … }

hit := Hit.{ .damage = 3 }
near(enemies[0..], player.at, 4.0, &hit, fn(e, hit) { e.hp -= hit.damage; hit.count += 1 })
```

- A value is one pointer. A struct holds it in 8 bytes, a C compiler sees an ordinary function pointer, and no memory needs an owner.
- The caller packs its locals into a struct, or passes a pointer to one of them: `sort(ids, &depth, fn(a, b, depth) => depth[a] < depth[b])`.
- A library function that wants both forms is written twice, or always takes `data`. Odin has `sort_by` and `sort_by_with_data`; in chibi both can be called `sort`.
- Using a local is an error that names the way out: "`damage` is a local of `strike`, so a function literal can't use it; pass it as a parameter".
- **A loop whose body needs the locals already works today** with a `code` parameter, which places the body where the function says, as C3's macro blocks and Jai's `for_expansion` do. `break` leaves the loop:

```rust
fn near(xs: code, x: code, r: code, body: code) -> code => $code {
    for i in 0..$(xs).len {
        e := &$(xs)[i]
        if abs(e.x - $x) < $r { $body }
    }
}

$near(enemies, player.x, 4.0, $code { e.hp -= damage; hits += 1 })
```

**B. Also in a literal passed to a `$` parameter.** Such a parameter is known while compiling (section 6, rule 7), so the function gets its own copy for this literal and the literal never becomes a value that could outlive the caller:

```rust
fn near(xs: []Enemy, at: Vec2, r: f32, $visit: fn(e: *Enemy)) { … }

near(enemies[0..], player.at, 4.0, fn(e) { e.hp -= damage; hits += 1 })
```

- The caller writes no struct, and the function has one form.
- The literal reads and writes the caller's own locals. `return` leaves the literal, not the caller.
- Such a literal can't be stored, passed to C or handed to an ordinary `fn` parameter, so a helper that passes the function on needs a `$` parameter too. This spreads through the helpers of `near`, though not to its callers.
- Every call compiles its own copy of `near`. A function used this way in 500 places is compiled 500 times.
- The compiler needs a hidden parameter for the caller's locals, keeps those locals in memory instead of registers, and forgets what it knew about them (such as "not nil") wherever the literal writes them. That is a step of its own.

**C. Yes, from an explicit list, copied.** V writes `fn [id] () { kill(id) }`, and the value could be stored for later:

```rust
after(2.0, fn[id]() { kill(id) })
```

- A stored function brings its own data, which a timer or a tween wants.
- Every value grows to 16 bytes, also those without locals.
- The copies need memory with an owner. V, Go and Swift have a runtime that frees them; chibi doesn't. The program would have to free each function value.
- After a hot reload, the stored copies have the layout of the old code.

**Recommendation: A.** It adds no memory rule and no second kind of function, `data` is checked rather than cast, and loops have `code` parameters. The part of B that matters for speed, `$` parameters that take a function, comes with A. What stays awkward with A: a caller with three locals writes a struct for them, and a stored callback keeps its data in a field beside it. If that hurts in the game, B adds locals to literals without changing a program that compiles.

**Decided 2026-12-29: B** (owner: "At least B. C also seems tempting. Is it more powerful than B?"). Neither contains the other. B reads and writes the caller's own locals and ends with the call; C keeps copies and can be called later, but a change to a copy doesn't reach the caller. C will come as its own type, so that a plain `fn` stays one pointer. Claude prefers a type that says how much room the copies get, `run: fn[16]()`, because then nothing needs freeing. The options are in [stored-functions.md](stored-functions.md) (2026-12-29).

## 5. Question 2: may a literal leave out its parameters' types?

```rust
sort(names, fn(a: string, b: string) -> bool => a < b)   // A
sort(names, fn(a, b) => a < b)                           // B
```

**A. Always written**, as in Odin, Zig and Go. The literal reads the same wherever it stands, and a wrong type is reported at the parameter.

**B. Left out where the place gives the function's type**, as in C3, Swift, Rust, C#, Kotlin and D. `sort` has already said what `less` takes. chibi takes `.{ … }`, `.name` and numbers from their place the same way, and since cc90208 also in calls of generic and overloaded functions, once the arguments before them settle the type.

- Written types stay allowed, all or none of them.
- Without a place that gives the type, as in `f := fn(a) => a * 2`, it is an error: "`a` needs a type here: `fn(a: int)`".
- The reader has to know `sort` to know what `a` is.
- In `map(xs, fn(x) => x.hp)` with `fn map(xs: []$T, f: fn(x: T) -> $U)`, the body gives `U`.

**Recommendation: B.** Go's designers put it this way after eight years: "users primarily want to not repeat the parameter types. This would provide most bang for the buck. Everything else is gravy" ([comment](https://github.com/golang/go/issues/21498#issuecomment-2941432763)).

**Decided 2026-12-29: B** (owner: "Yes, agreed").

## 6. Rules that follow, open to the owner's change

1. **One pointer.** A `fn(…)` value is 8 bytes, the address of the function's code, in every build. It is never nil; `?fn(…)` can be, and stays 8 bytes. `==` and `!=` compare which function it is.
2. **Where functions become values.** `f := twice` makes one. An overloaded name needs a place with a type, which picks the overload with exactly those parameter types; a generic function learns its types from the place too. `f := over` is an error that lists the overloads.
3. **Constants and tables hold functions**: `const THINK := fn(e: *Enemy).[ idle, chase, flee ]`, then `THINK[e.state](e)`. Compile-time code calls them too. The C import needs this for the macros that name a function ([c-headers.md](c-headers.md)).
4. **The caller's context goes along**, as in every chibi call.
5. **C's pointers stay a type of their own.** A named function or a literal converts to `extern fn(…)` through an adapter. A chibi function chosen while the program runs doesn't, because the adapter must know which function to call (the callbacks row of 2026-11-20).
6. **`b.on_click(3)`** is an error when the field `on_click` holds a function and a visible function `on_click` takes a `Button` first (the Methods row of 2026-11-11). The error gives both spellings: `(b.on_click)(3)` calls the field and `on_click(b, 3)` the function. A field that holds an optional function counts as one that holds a function, so that a nil check doesn't change what the call means. A field that can't be called, such as a number, doesn't clash: it hides the function, and the error says how to call that.
7. **A `$` parameter takes a function**, as Zig's `comptime` and Odin's `$less` do: `fn sort(xs: []$T, $less: fn(a: T, b: T) -> bool)`. The author of `sort` chooses; callers write the same. Section 7 shows what it is worth.
8. **A hot reload keeps values working.** A development build with reload gives each function a fixed entry that jumps to its newest version, as Nim's hot reload does ([nimhcr](https://github.com/nim-lang/Nim/blob/devel/lib/nimhcr.nim)), and a value holds the address of that entry. In Odin, a pointer stored in the game's memory breaks when the old library is unloaded, and Karl Zylinski advises to use "enums instead of procedure pointers" ([article](https://zylinski.se/posts/hot-reload-gameplay-code/)). How a literal is matched after an edit is decided with the reload step.
9. **Structs over 16 bytes go by address** in every chibi call, so a function's type fixes how its arguments travel (owner, 2026-12-08: "Okay."). `less(a: T, b: T)` then costs no copy for a large `T`. A `@cold` function whose value is taken uses the ordinary convention.

## 7. Measurements

A call, in ns, on the Ryzen 9 9900X with GCC 16 and clang 22 at `-O2`. "Four functions" are picked at random per item, so the processor often guesses the wrong one:

| | Direct | One pointer | Pointer and data | Table slot |
|---|---|---|---|---|
| One function | 0.75–0.81 | 0.95–1.12 | 0.94–1.14 | 1.12–1.17 |
| Four functions | | 3.7–5.6 | 3.9–5.8 | 4.0–5.8 |
| Size of a struct with two `i32` and the value | | 16 bytes | 24 bytes | 12 bytes |

How a value is stored makes no difference to a call's time, only to the size of what holds it.

A quicksort of 1,000 items, in ns per item. "Known" is what a `$less` parameter gives:

| | `qsort` | Comparison chosen while running | Named at the call, ordinary parameter | Known |
|---|---|---|---|---|
| `u32`, GCC | 12.5 | 12.1 | 12.0 | 2.8 |
| `u32`, clang | 12.5 | 13.9 | 2.9 | 3.0 |
| `u32`, `chibi run` | | 18.0 | 18.0 | 6.6 |
| 40-byte rows, GCC | 50.4 | 19.2 | 8.1 | 6.6 |
| 40-byte rows, clang | 43.8 | 13.9 | 6.2 | 5.4 |

clang makes its own copy for a comparison that is named at the call. GCC did so for the rows and not for the numbers, and `chibi run` never does. A `$` parameter makes it certain.

Visiting 1,000 enemies and changing about half of them, in ns per enemy: a function value with `data` takes 1.47 in `chibi run`, 0.61 with GCC and 0.56 with clang; a known function with a pointer to the caller's locals, as in option B, takes 1.54, 0.55 and 0.56; the loop written by hand 1.35, 0.46 and 0.56. So option B is a matter of writing, not of speed.

## 8. Large structs by address: built 2026-12-28

A chibi function now takes a struct or an array over 16 bytes as a pointer on every target. `chibi run` on arm64 did so already; C builds and `chibi run` on x86-64 copied the whole struct for each call.

**When the caller copies.** A parameter holds the value from the call (the 2026-11-19 row on parameters), so the caller copies first when something could change the original while the function runs:

```chibi
boss: Enemy

fn hit(e: Enemy, all: []Enemy) { … }

hit(enemies[i], enemies[0..])
hit(boss, enemies[0..])

e := Enemy.{ .hp = 10 }
hit(e, enemies[0..])
```

The first two calls copy: `enemies[i]` is read through a slice that `hit` can write, and `boss` is a global. The third passes the address of `e`, which nothing else can reach. The rule, the same on every target: a global, a place read through a pointer or a slice, and a variable whose address is taken anywhere in the function are copied; other variables, the caller's own parameters, constants and results aren't. Calls to C, callbacks from C and `export fn`s keep C's form.

A call in ns on the Ryzen 9 9900X, before → after. The function reads two fields and writes a global:

| | | 24 bytes | 88 bytes | 1 KB |
|---|---|---|---|---|
| A variable | GCC | 0.8 → 0.8 | 0.8 → 0.8 | 0.8 → 0.8 |
| | clang | 4.6 → 0.8 | 4.7 → 1.0 | 14.1 → 0.8 |
| | `chibi run` | 1.4 → 1.0 | 2.5 → 1.1 | 15.9 → 1.0 |
| Read through a pointer, so copied | GCC | 0.8 → 0.8 | 0.8 → 0.8 | 0.8 → 0.8 |
| | clang | 0.8 → 1.0 | 1.0 → 1.0 | 12.3 → 6.1 |
| | `chibi run` | 1.4 → 1.0 | 2.6 → 1.6 | 15.7 → 9.1 |
| A parameter passed on to a second function | GCC | 0.8 → 0.8 | 1.2 → 0.8 | 6.2 → 0.8 |
| | clang | 6.5 → 1.6 | 6.5 → 1.8 | 26.4 → 1.6 |
| | `chibi run` | 2.9 → 2.0 | 5.7 → 2.0 | 33.3 → 2.0 |
| `s = turn(s, i)` | GCC | 8.0 → 5.7 | 8.0 → 8.0 | 31.8 → 23.1 |
| | clang | 6.8 → 5.7 | 10.2 → 8.4 | 32.8 → 13.7 |
| | `chibi run` | 9.9 → 6.5 | 10.7 → 7.0 | 43.2 → 30.1 |

**The C differs by compiler.** GCC gets the parameter as `const T *restrict`, and it then passes only the fields that the function reads. clang gets `const T name[static restrict 1]`, which tells it that the pointer is valid, so it can read a field once before a loop.

clang also gets a copy at the call for a struct of up to 128 bytes. It keeps a variable's fields in registers only while no call takes the variable's address, so without a copy this loop writes every `hit` to memory, though few calls happen:

```chibi
for s in spheres {
    hit := trace(ray, s)
    if hit.ok {
        on_hit(hit)
    }
}
```

The loop takes 0.8 ns per sphere with the copy, as before this step, and 1.3 ns without it for 32 bytes or 1.8 ns for 64. clang removes the copy itself where it gains nothing. GCC doesn't, and there a copy would turn 2.4 ns into 7.1 for a struct that was just built, so GCC gets the address.

**The compiler's own speed.** Compiling the compiler to C takes the same instructions (−0.03%). On the timing corpus the four phases take 0.3% more instructions per line (2,431.2 → 2,438.0) and 1.1% fewer cycles (quartiles −2.9% to +0.7%, with other programs running).

**What it costs.**

- A debugger shows such a parameter of a C build as a pointer. `chibi run` still shows the struct.
- A C build on arm64 passes a struct of three or four `f64` by address, where C's convention has registers for it. `chibi run` on arm64 keeps the registers.
- `s = turn(s, i)` still goes through a hidden variable, because the function reads `s` while it writes the result. GCC takes 12 ns for 256 bytes there, up from 8.3.
- ~~A global is copied even when the function never writes it.~~ Small functions that only read get the address since 2026-12-29, as the next paragraph says.

**Functions that only read (2026-12-29).** `if nearer(foes[i], foes[best])` copied both foes, because the slice could reach them, although `nearer` only compares two numbers. The three backends now look into the called function. It gets the address of the original when it can't write anything: it has up to 64 instructions, writes only its own variables, and calls only functions of the same kind and C's math functions. A function that writes a global or through a pointer, calls C or a function value, or calls itself still gets a copy where the first rule asks for one.

| ns | 24 bytes | 64 bytes | 200 bytes |
|---|---|---|---|
| `chibi run`: `if nearer(foes[i], foes[best]) { best = i }`, per round | 2.1 → 1.5 | 2.4 → 1.5 | 5.1 → 1.5 |
| GCC: merge sort by one field, per item of 1,000 | 25.6 → 15.5 | 26.2 → 17.0 | 58 → 37 |

clang removes the copies of small structs itself, and it still gets them up to 128 bytes, for the reason above. The scan runs once per function; compiling the compiler takes 0.04% more instructions.

**One limit is gone.** A callback from C that takes structs of several KB was an error in `chibi run` on x86-64 and works now.

## 9. Functions as values: built 2026-12-29

```chibi
struct Enemy {
    hp: i32,
    mood: Mood,
    on_hit: ?fn(e: *Enemy, damage: i32),
}

const THINK := fn(e: *Enemy).[ idle, chase, flee ]

fn hit(e: *Enemy, damage: i32) {
    e.hp -= damage
    if e.on_hit != nil { e.on_hit(e, damage) }
}

fn area(w: f32, h: f32) -> f32 => w * h
fn area(r: f32) -> f32 => r * r * PI

fn bigger(a: $T, b: T) -> T => if a > b then a else b
fn apply(f: fn(a: int, b: int) -> int, x: int) -> int => f(x, 10)

e := Enemy.{ .hp = 10, .mood = .chase, .on_hit = shout }
THINK[int(e.mood)](&e)

measure: fn(r: f32) -> f32 = area
most := apply(bigger, 4)
pick := if e.hp > 5 then chase else flee
pick(&e)
```

Locals, parameters, fields, globals, constants, tables, `[..]T`, `@soa` columns, defaults and results hold functions, in `chibi run`, in C builds and at compile time. A value is one pointer, 8 bytes, and so is `?fn(…)`.

**The type.** `fn(e: *Enemy, damage: i32)` and `fn(*Enemy, i32)` are one type.

- A `..int` parameter counts as the `[]int` it is inside the function.
- Defaults and the names of results aren't part of the type, so a call through a value writes every argument.
- `==` and `!=` compare which function it is. `switch` on a function is an error.

**The name is the value.** `&twice` is an error that says so. `x: int = seven` and `seven + 1` say "`seven` is a function; call it with `seven()`".

**Overloaded and generic names** need a type to pick from. The place gives it, or else the other side of `??`, `==` or `!=`: `maybe ?? area`, `measure == area`. The parameter types must be exactly the same, and the error lists the candidates. `f := area` is an error.

**Errors.** A function type names its errors, `fn(x: int) -> error.{ Small }!int`, or takes any, `fn(x: int) -> error!int`; `fn(x: int) -> !int` is an error, because a type has no body to infer them from (the errors row of 2026-11-10). A function fits if the type's set holds all its errors, also when the program chooses it while running. A function that can't fail doesn't fit a type that can, because the caller would read an error that the function never wrote. Write a function that calls it.

**C.** A chibi function's name fits an `extern fn(…)` type, as before. A value chosen at run time doesn't, and a C function doesn't fit a chibi `fn(…)`, because it takes no context; each error names the way around. Where one arm of an `if` or `switch` names a chibi function and another holds a C pointer, the result is the C pointer's type.

**Outside a function,** a constant can hold a function or a table of them, and calling one there runs it at compile time: `const AREA := MEASURE[1](2.0)`. Defaults, array lengths and enum values need `$` before the call, `[$slots(4)]int`.

**Reading a type where a body could follow.** In the head of an `if`, `while`, `for` or `switch`, the `{` after `fn(…)` starts the block, and in the patterns of a `switch` `fn(int) => …` is a type and its arm. A literal there needs parentheses.

**The compiler's own speed.** Compiling the compiler to C takes 0.08% fewer instructions, and over 20 shuffled function orders the four phases of the benchmark take as many cycles as before (−0.03% ± 0.13%). A first version tested constants for a function's name inside `operand_ir`, which every operand goes through, and checking took 1.3% more cycles. Constants have a function of their own now.

**What it doesn't do:**

- `m ?? (if c then twice else area)` with an overloaded or generic `area` needs a type on the place, as a struct literal does there.
- `THINK[1](&e)`, with a constant index, stays a call through the table in `chibi run`. GCC and clang turn it into a direct call.
- `bitcast(u64, twice)` in compile-time code gives a number that means nothing in the program.
- A function that returns `code`, used as a run-time value, is reported at its `$code` and not where it is used.

## 10. Literals: built 2026-12-29

```chibi
struct Foe { hp: int, speed: f32 }

struct Button {
    clicks: int,
    on_click: ?fn(b: *Button, x: int) = nil,
}

struct Pool($T: type, $free: ?fn(x: *T) = nil) {
    items: [4]T,
    n: int,
}

fn sort(xs: []$T, $less: fn(a: T, b: T) -> bool) { … }
fn best(xs: []$T, f: fn(x: T) -> $U) -> U { … }

const EASE := (fn(t: f32) -> f32).[ fn(t) => t, fn(t) => t * t, fn(t) => t * (2.0 - t) ]

sort(foes[0..], fn(a, b) => a.hp < b.hp)
top := best(foes[0..], fn(f) => f.speed * 2.0)

button.on_click = fn(b, x) { b.clicks += x }
pool: Pool(int, fn(x) { freed += x.* })
```

A literal is a function without a name. It stands wherever a value does, in `chibi run`, in C builds and at compile time, and C takes it as a callback like a named function.

**Types.** The place gives the types of the parameters and the result: a variable, a field, a parameter, a result or an array of functions, also through `if`, `switch` and `??`. A literal writes all its parameters' types or none of them. In a call, the arguments before the literal settle its types, so a parameter that takes a function belongs after the values it works on:

```chibi
fn later(x: $T, f: fn(x: T) -> T) -> T => f(x)
fn sooner(f: fn(x: $T) -> T, x: T) -> T => f(x)

later(3, fn(x) => x + 1)
sooner(fn(x: int) => x + 1, 3)
```

Without the `int`, the last line says "nothing here gives `x` a type; write one, as in `x: int`". In `best`, the literal's body gives `U`.

**Locals.** A literal reads constants, functions, types and the variables at the top level. It uses a local of the function around it only as the argument of a `$` parameter (section 11). The literal's own parameters and locals can't have the name of a local around it, as in any inner block (the shadowing row of 2026-11-12).

**`$` parameters.** `sort` is compiled once per `$less`, and `less(a, b)` in it is a direct call. An optional one is `nil` by default, and `$if free != nil` leaves its call out. Structs take functions the same way.

**Defaults.** `fn sort(xs: []$T, less: fn(a: T, b: T) -> bool = fn(a, b) => a < b)` also sorts structs without a `<`, as long as the call passes `less`: the default is checked where a call uses it.

**Overloads.** Among functions of one name, a named function or a literal fits a parameter of its own type best. Next comes a parameter it has to convert to, an `extern fn` or a function type with more errors, and that still beats a parameter that a number literal converts to. A function chosen while the program runs needs the parameter's exact type. `12b036f` had refused the conversions there.

**A field and a function with one name.** `b.on_click(3)` is an error: "`on_click` is a field of `Button` and a function that takes one; write `(x.on_click)(…)` to call the field or `on_click(x, …)` to call the function".

**Results.** `fn(x) => log(x)` may end in a call that returns nothing, and so may `fn go(x: int) => log(x)`. `return log(x)` stays an error.

**Names.** Debuggers and the C output call a literal `strike.fn1`, after the function around it, and one inside that `strike.fn1.fn1`.

**The compiler's own speed.** A table of 40,000 literals compiles in 0.02 s, and 40,000 calls that each make a copy through a `$` parameter in 0.08 s. Compiling the compiler to C takes 0.05% more instructions than before literals. Over 20 shuffled function orders the four phases take 0.3% more cycles (+0.29% ± 0.12%), all of it in checking (+1.1% ± 0.3%, and +0.4% ± 0.3% in an earlier run with other orders). A `return` inside the checker's main loop had cost 2.9% there: clang then expects the loop to end early and stops inlining the calls in it.

**What it doesn't do:**

- A literal can't call itself or be generic. Declare a function for either.
- A macro that holds a literal can't be used inside another use of itself, because the literal's parameter would have the name of one around it.
- A literal doesn't recognize a local whose name `$` makes, as `$(meta.ident("t_", $k))`. The name is unknown there, or means a top-level declaration of that name without a word.
- `$(fn(x: int) => x)(3)` applies the `$` to the literal alone. `$((fn(x: int) => x)(3))` makes the call at compile time.
- An error in the default literal of a generic struct doesn't name the use that made the copy.

## 11. Literals that use the caller's locals: built 2026-12-29

```chibi
fn near(enemies: []Enemy, at: Vec2, radius: f32, $visit: fn(e: *Enemy)) {
    for i in 0..enemies.len {
        if distance(enemies[i].at, at) < radius {
            visit(&enemies[i])
        }
    }
}

fn strike(enemies: []Enemy, at: Vec2, damage: int) -> int {
    hits := 0
    near(enemies, at, 4.0, fn(e) { e.hp -= damage; hits += 1 })
    return hits
}

fn closest(enemies: []Enemy, at: Vec2) -> ?*Enemy {
    best: ?*Enemy = nil
    near(enemies, at, 10.0, fn(e) {
        if best == nil or distance(at, e.at) < distance(at, best.at) {
            best = e
        }
    })
    return best
}
```

A literal passed to a `$` parameter reads and writes the locals of the function around it, as a block at its place would. A parameter or a loop's variable stays read-only.

**How it works.** The literal becomes a function that takes those locals as extra parameters, and so does the copy of `near` made for it. The checker prints them after a `;`:

```
fn strike.fn1(e: *Enemy; damage: int, hits: *int) -> void
fn near($visit = strike.fn1)(enemies: []Enemy, at: Vec2, radius: f32; damage: int, hits: *int) -> void
```

A local that the literal changes goes by pointer, and most others by value. Nothing is allocated or stored. This is [lambda lifting](https://en.wikipedia.org/wiki/Lambda_lifting), a term of Thomas Johnsson's from around 1982. It "requires all call sites to be adjusted" and "does not introduce a closure". A `$` parameter names its function while compiling, so all call sites are known.

**Handing it on.** The called function may pass the literal to another `$` parameter, by name or from a literal of its own:

```chibi
fn alive(enemies: []Enemy, at: Vec2, radius: f32, $visit: fn(e: *Enemy)) {
    near(enemies, at, radius, fn(e) {
        if e.hp > 0 {
            visit(e)
        }
    })
}
```

It may also be the argument of a `$visit: ?fn(e: *Enemy) = nil`, be compared (`if visit != nothing`), stand in a `defer`, and run at compile time.

**It is never a value.** A `fn(…)` value is one pointer and has no room for locals, so nothing can keep such a literal beyond the call:

| Code in `strike` or `near` | Error |
|---|---|
| `f := fn(e: *Enemy) { e.hp -= damage }`, a field, an ordinary `fn` parameter, the `$` parameter of a struct | "`damage` is a local of `strike`, so only a `$` parameter of a function can take this literal; a function value has no room for locals" |
| an `extern fn` parameter | "`damage` is a local of `strike`, so this literal can't be an `extern fn`; a function pointer has no room for locals" |
| `f := visit` in `near` | "`visit` uses `damage`, a local of its caller, so it can only be called or passed to a `$` parameter; a function value has no room for locals" |

**Leaving it.** `return` ends the literal, not the function around it, and `break` and `continue` can't leave it either. Code given to a macro can: in `$each(enemies, $code { if e.hp > least { return e.hp } })` the `return` leaves the caller, and a `break` would end the macro's loop. A function that may stop early takes a literal that says so:

```chibi
fn until(enemies: []Enemy, $stop: fn(e: *Enemy) -> bool) {
    for i in 0..enemies.len {
        if stop(&enemies[i]) {
            return
        }
    }
}
```

**Nil checks.** A check on a local before the call holds in the literal, as long as no literal of that call assigns the local and nothing in the function takes its address. Changing what it points to or holds is fine:

```chibi
if best != nil {
    near(enemies, at, 4.0, fn(e) { best.hp += e.hp })
}
```

Otherwise the literal checks for itself. A check on a field, such as `me.target != nil`, doesn't reach into a literal: "check it in the literal, or check a copy in a local before the call". After the call, a check on a local ends if a literal assigned it.

**Macros.** `$code(n)` in a literal hands the caller's `n` to a macro, which may change it. A macro may also name a local of its caller without being given it. If it then changes that local or takes its address, a literal of the function may have a copy of the old value. The compiler reports that: "placed code changes `n` or takes its address, and a function literal uses `n` too; pass it to the macro as `$code(n)`".

**What it costs.** Time per enemy for 1,000 enemies, the literal's version and the loop written by hand:

| Nanoseconds: literal / by hand | GCC | clang | `chibi run` |
|---|---|---|---|
| closest enemy, copied to a `?Enemy` of 104 bytes | 0.52 / 0.51 | 0.52 / 0.52 | 2.51 / 0.95 |
| closest enemy, two fields kept in a `?Small` | 0.52 / 0.56 | 0.79 / 0.53 | 2.51 / 1.01 |
| closest enemy, kept as a `?*Enemy` | 0.52 / 0.52 | 0.50 / 0.48 | 2.34 / 0.99 |
| two sums | 0.57 / 0.57 | 0.39 / 0.39 | 2.74 / 0.68 |

The C columns are `--release-fast`. The 0.79 comes from where the loop lies in memory: clang writes the same instructions for both, and in its checked build the two change places (0.52 / 0.79).

Compiling the compiler takes 0.10% more instructions (390.78 to 391.18 million). A program with 40,000 such literals takes 0.09 s to C, and one literal that checks and changes 40,000 optional locals takes 0.45 s.

**What it doesn't do:**

- A literal that uses locals can't have a name, as in `f := fn(e: *Enemy) { hits += 1 }`. It is written where it is passed.
- The rules on addresses go by name. With `&p` or `$code(p)` anywhere in the function, a check on any local called `p` doesn't hold in literals.
- Once a literal has changed a struct, a check on one of the struct's fields ends at every later call, as after `&s`.
- An optional struct that holds an array always goes by pointer. A check on one of its fields ends at every call, in the literal and after it.
- A debugger shows a local that went by pointer as a pointer.
- `chibi run` doesn't put the literal's code in place of the call, so each call costs time there.
- Copies that hand on more and more locals stop with an error at 1,000 locals.

## 12. Order of work

1. Structs over 16 bytes by address: built (section 8).
2. Functions as values: built (section 9).
3. Literals that take their parameters' types from the place, `$` parameters that take a function, and the dot-call error: built (section 10).
4. Literals passed to a `$` parameter use the caller's locals (option B of section 4): built (section 11).
5. Options for functions that keep copies (option C), with cases from the game: written, in [stored-functions.md](stored-functions.md).
6. The refactor: built. A generic `sort` replaced the compiler's eight `qsort` calls and their casts, and one hash index, whose lookup takes a literal with the caller's locals, replaced nine hand-written tables.
7. The context holds an allocator, and `[..]T` uses it (owner, 2026-12-09). The options are in [allocators.md](allocators.md).

The compiler's `sort` against `qsort`, in ns per item (least of 12 runs, Ryzen 9900X). It sorts runs of 16 by insertion and then merges them, keeps equal items in their order, and takes no memory for 16 items or fewer:

| Items | GCC: `sort` | `qsort` | clang: `sort` | `qsort` |
|---|---|---|---|---|
| 16 random `u32` | 5.7 | 16.8 | 6.0 | 17.0 |
| 1,000 random `u32` | 22.7 | 43.9 | 14.3 | 44.7 |
| 65,536 random `u32` | 39.8 | 70.3 | 22.4 | 71.7 |
| 1,000 sorted `u32` | 1.0 | 8.4 | 1.0 | 9.0 |
| 1,000 random structs of 40 bytes | 33.3 | 88.1 | 26.7 | 90.0 |

## 13. Not verified

- Jai's behaviour comes from community sources.
- The Nim and V cells marked "not checked here", and the last column for Swift, D and Kotlin, which is from memory.
- Whether other versions of GCC make the copy that GCC 16 left out.
