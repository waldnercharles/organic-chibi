# Allocators and the context

Written 2026-12-29 for the owner's decisions. Two of them came earlier: every chibi function receives a hidden context (2026-11-18), and `[..]T` takes its memory from an allocator in it once function values exist (2026-12-09). Function values are built. When this was written, the context was an empty pointer that no code could read, and every `[..]T` grew with C's `realloc`. Section 8 describes the context as built on 2026-12-30, section 9 the addresses in constants that allocators need, section 10 the allocators, section 11 the arenas, section 12 variables in constants and what the context starts with, section 13 the temporary arena, section 14 the compiler on chibi's arena, and section 15 lists that start filled in a library.

**Decided 2026-12-29 (owner): A, A and C.** "Agreed on all counts, except, I'd want 2c to be C. The user should have full control over what is in the context." So an array keeps a pointer to its allocator, an assignment to `context.allocator` lasts to the end of its block, and a program adds fields of its own to the context. The text below is the sheet as the owner read it, with Claude's recommendation of A for the third question.

Three questions were open:

1. Where does an array find its allocator? **I recommend A: the array keeps a pointer to it,** and is 32 bytes in place of 24.
2. How does code choose another allocator for a part of the program? **I recommend A: `context.allocator = …`,** which lasts to the end of the block, as in Odin.
3. What else does the context hold? **I recommend A: a temporary arena, and nothing more until something needs it.**

## 1. The example

A level's memory is freed at once, and a frame's memory once a frame. With the three recommendations:

```chibi
struct Level {
    memory: Arena,
    foes: [..]Foe,
}

fn load_level(l: *Level, path: string) {
    context.allocator = &l.memory.allocator

    text := read_file(path)
    for line in split_lines(text) {
        l.foes.push(parse_foe(line))
    }
}

fn leave_level(l: *Level) {
    l.memory.free()
    l.* = .{}
}

fn draw_frame(l: *Level) {
    seen := context.temp.array(*Foe)
    for i in 0..l.foes.len {
        if on_screen(&l.foes[i]) {
            seen.push(&l.foes[i])
        }
    }
    sort(seen, fn(a, b) => a.depth < b.depth)
    …
}
```

`read_file`, `split_lines` and `parse_foe` may come from a library that has never heard of arenas. What they allocate still lands in the level's arena, and `leave_level` frees all of it, without a list of what there was. The main loop calls `context.temp.reset()` after each frame, which frees `seen`.

cel-shooter has the small case already. `film_build_grain` takes three buffers with `malloc`, casts each one and frees it with a `defer`. With this it writes `shared := context.temp.alloc(f32, n)` and is done.

## 2. Question 1: where does an array find its allocator?

**A. The array keeps it.** `[..]T` gets a fourth field, a pointer to its allocator. An array that has none takes the context's when it first needs memory, and stays with it. Odin, Jai and C3 keep it in the array too. Theirs are 40 bytes, because an allocator is two pointers there: Odin's [`Raw_Dynamic_Array`](https://github.com/odin-lang/Odin/blob/74db646d3732928a0c15389a53e55ae153494d79/base/runtime/core.odin#L569-L574), Jai's `Resizable_Array` ("takes up 40 bytes", [community book](https://github.com/Ivo-Balbaert/The_Way_to_Jai/blob/7cb2ea307ddb8594c84770c328462090093c5d43/book/18A_Arrays.md)), C3's [`List`](https://github.com/c3lang/c3c/blob/dc53bc306e3d2b98449329364ab5fe5fb65df074/lib/std/collections/list.c3#L19-L25). chibi's would be one pointer, as in C++'s `std::pmr::vector`, which is 32 bytes too.

**B. The buffer keeps it,** in 16 bytes in front of the elements. The array stays at 24 bytes, and an empty one costs nothing. C code that is handed `xs.ptr` can't free it, because `malloc` returned another address, and an empty array has no place to say which allocator it should use.

**C. Every call names it,** as in Zig: `l.foes.push(a, foe)`. Zig made this its default in 0.15, since "having an extra field is more complicated than not having an extra field" ([notes](https://ziglang.org/download/0.15.1/release-notes.html#ArrayList-make-unmanaged-the-default)). `read_file`, `split_lines` and `parse_foe` then each need a parameter for it, and so does everything that calls them. This cascades, and it is one reason why Go put its arenas on hold: "for an API to make use of arenas, it must accept an additional argument: the arena to allocate into. There are far too many APIs that would need to be updated" ([Go](https://github.com/golang/go/discussions/70257)).

| | A. In the array | B. In the buffer | C. At each call |
|---|---|---|---|
| Size of `[..]T` | 32 bytes | 24, and 16 more per buffer | 24 |
| Library code in an arena | works | works | only with a parameter all the way down |
| Choosing the allocator of an empty array | `xs.allocator = a` | not possible | each call |
| C can free `xs.ptr` | yes, from the C heap | no | yes, from the C heap |
| Pushing with the wrong allocator | not possible | not possible | corrupts memory |

I left out two more. An array that always used the context's allocator of the moment would hand arena memory to `realloc` as soon as two parts of a program differ. An allocator in the type, as in Rust's `Vec<T, A>`, cascades through every signature that takes an array.

**What A costs.** Growing and freeing go through a pointer in place of straight to `realloc` and `free`, about half a nanosecond each. In ns per list, for a function that builds a list of `u32`, sums it and frees it (GCC / clang, `--release-fast`, Ryzen 9900X; the arena is reset after every 64 lists):

| Numbers in the list | Today | A, C heap | A, arena | B, C heap | B, arena |
|---|---|---|---|---|---|
| 4 | 9.2 / 8.0 | 10.4 / 8.5 | 8.8 / 7.2 | 10.4 / 8.9 | 8.9 / 7.3 |
| 16 | 38.5 / 35.6 | 34.7 / 37.1 | 15.3 / 13.4 | 34.6 / 35.2 | 15.1 / 13.0 |
| 50 | 66.9 / 60.0 | 59.0 / 67.6 | 29.1 / 31.1 | 53.1 / 52.6 | 28.9 / 29.9 |
| 400 | 205.5 / 193.8 | 198.6 / 254.9 | 155.9 / 206.6 | 189.6 / 208.1 | 152.5 / 176.7 |

The larger array shows only in passes over very many arrays. Adding up the lengths of 16,384 arrays takes 0.19 ns each at 24, 32 and 40 bytes. With 262,144 arrays it takes 0.21, 0.26 and 0.32 ns, and with two million 0.33, 0.43 and 0.60. The compiler, built with 32-byte arrays inside, compiles itself in the same 400.0 million instructions.

## 3. Question 2: how does code choose another allocator?

**A. An assignment that lasts to the end of its block,** as in Odin. `load_level` above uses it. The function copies the context into its own frame, changes the copy and passes that to the calls that follow. The caller never sees a change, and a `return` or an error in the middle leaves nothing to undo.

Odin has one trap here, which it documents: "you can't update a context value … from within a loop" ([overview](https://odin-lang.org/docs/overview/#implicit-context-system)), since each round starts from the outer context again. The same goes for an `if`:

```chibi
if big {
    context.allocator = &huge.allocator
}
load_level(l, path)
```

The change ends at the `}`, before the call. In chibi this would be an error, because nothing after the assignment in its block can use it. The way around is `context.allocator = if big then &huge.allocator else context.allocator`.

**B. A block of its own,** like Jai's `push_context`:

```chibi
with context.allocator = &l.memory.allocator {
    text := read_file(path)
    …
}
```

Where the change ends is plain to see. It costs a keyword and an indent, and a value made inside must be declared outside. With A, chibi's macros give the same block without a keyword. The braces inside the `$code` end the change, since a macro's code belongs to the block it stands in (corrected 2026-12-30; the sheet had left them out):

```chibi
fn with_allocator(a: code, body: code) -> code => $code {
    {
        context.allocator = $a
        $body
    }
}

$with_allocator(&l.memory.allocator, $code {
    text := read_file(path)
    …
})
```

**C. A function that takes a literal:** `using(&l.memory.allocator, fn() { … })`. Only this one built-in function could change the context. `return`, `break` and `continue` can't leave the literal.

| | A. To the end of the block | B. A block | C. A literal |
|---|---|---|---|
| New in the language | an assignment with a scope | a statement and a keyword | a built-in function |
| `return` from inside | works | works | ends only the literal |
| Easy to miss | where it ends | nothing | nothing |
| Can build the others | yes, as macros | no | no |

## 4. Question 3: what else does the context hold?

**A. `allocator` and `temp`.** `temp` is an arena for memory that lasts until the program resets it, which a game does once a frame. Each thread has its own. Odin's `context.temp_allocator` and Jai's `temporary_storage` are the same thing, and so is C3's `tmem`, in a thread-local, since C3 has no context.

**B. Odin's list:** also a logger, a handler for failed assertions, a random generator, and a pointer and a number for the program's use ([core.odin](https://github.com/odin-lang/Odin/blob/74db646d3732928a0c15389a53e55ae153494d79/base/runtime/core.odin#L539-L551)). chibi has no logger or random generator yet that these could hold.

**C. Fields that the program adds,** like Jai's `#add_context`:

```chibi
context {
    log: Log = .{ .write = write_to_stderr },
    clip: Rect,
}
```

An immediate-mode interface would keep its style and clip rectangle there, and a log its file. Functions then have inputs that no signature shows, and two libraries can want the same field name.

A function that C calls, such as SDL's audio callback, gets the default context of its thread, so changes don't reach it. This holds for all three.

I recommend A because B and C can be added later without breaking a program. The log of the standard library would be the first case that needs one of them.

## 5. What I'd build

1. `context` names the function's context. It needs no import, and your own declaration of that name comes first, as with the math functions. It can be read, copied and assigned, whole or by field. `&context` is an error, since the copy ends with its block; copy it into a variable that lives long enough.
2. An allocator is one function, like Lua's [`lua_Alloc`](https://www.lua.org/manual/5.4/manual.html#lua_Alloc). It is given the old memory, its size and the size wanted. A size of 0 frees. When it finds no memory it returns `nil`, and the program traps, as now. Memory is aligned to 16 bytes, which is enough for every chibi type.
   ```chibi
   struct Allocator {
       run: fn(a: *Allocator, old: ?[*]u8, had: u64, want: u64) -> ?[*]u8,
   }
   ```
   A type of your own starts with an `Allocator` field, and its function casts `a` to that type. This keeps an allocator at one pointer. Zig gave this form up in 0.9 for two reasons: LLVM can't turn such calls into direct ones, and copying the field out of its struct breaks the cast ([article](https://pithlessly.github.io/allocgate.html)). In chibi only growing and freeing would go through the pointer, and code that knows its arena calls it directly. The copy stays a mistake one can make.
3. Three allocators come with chibi: the C heap, which the context starts with; `Arena`, which takes blocks from the C heap; and one that counts what isn't freed, for finding leaks.
4. Every allocator has `a.new(T)`, `a.alloc(T, n)`, `a.array(T)` and `a.free(p)`, for a `*T`, a `[]T` and an empty `[..]T`. `new` and `alloc` fill in the type's defaults, as declaring a variable does, and `alloc_undefined(T, n)` doesn't. There is no plain `new(T)`: Odin has one, and its manual then has to warn "only free memory with the allocator it was allocated with".
5. An arena also has `mark()`, `restore(m)`, `reset()` and `free()`. An array that is the last thing in its arena grows in place.
6. `xs.free()` gives the memory back to the allocator that the array keeps, and the array keeps it for its next push. In an arena, freeing does nothing unless the array is the last thing in it.
7. In builds with checks, `reset` and `restore` overwrite the memory they free, so that code which still uses it fails early.
8. Compile-time code gets the same names, and its memory stays in the compiler.

Then the refactor: the compiler's own arena and its scratch arrays.

## 6. What stays open

- **An empty array takes the allocator of whoever pushes first.** If `draw_frame` sets `context.allocator` to the temporary arena, and something it calls pushes to `world.sparks` for the first time, `world.sparks` lives in memory that the next frame overwrites. If it held anything before, all is well, so the mistake can hide. Odin has the same hole. Giving long-lived arrays their memory when the program starts, with `reserve` or `xs.allocator = …`, avoids it, and so does asking for temporary memory by name, as `context.temp.array(*Foe)` does.
- **Slices and pointers don't know their allocator.** Only arrays do.
- **Marks and results don't mix.** A function that sets a mark, pushes to a caller's array in the same arena and then restores the mark frees what it just pushed. Odin's `core:os` and Ryan Fleury's scratch arenas keep two arenas per thread and pick the one that the caller doesn't use ([Fleury](https://www.rfleury.com/p/untangling-lifetimes-the-arena-allocator)). I'd wait for a case before adding that.
- **A growing array leaves its old buffers in the arena** unless it is the last thing in it, so it can use up to twice its final size until the reset.
- **A thread that a C library starts** gets its own temporary arena at its first use. Nothing frees it when the thread ends, unless the program calls `context.temp.free()`. (As built, the end of the thread frees it; section 13.)

## 7. Not verified

- Jai's behaviour comes from a community book.
- The times come from arrays written in chibi for this note, with today's `[..]T` beside them. Everything in section 5 is built (sections 8 to 14), except that the compiler's scratch arrays stay on the C heap (section 14).
- Cycles of the compiler with 32-byte arrays. Only its instructions were counted.

## 8. The context as built

Built 2026-12-30: the context and the fields that a program adds to it. `allocator` followed the same day (section 10), and `temp` a day later (section 13). The form below is Claude's choice, for the owner to change.

```chibi
struct Style { size: f32 = 16.0, bold: bool }
struct Log { write: fn(text: string), indent: int }

context {
    style: Style
    clip: Rect = .{ 0, 0, 1920, 1080 }
}

context {
    log: Log = .{ .write = to_screen }
}

fn log(text: string) {
    context.log.write(text)
}

fn label(text: string) {
    log(text)
    draw_text(text, context.style, context.clip)
}

fn panel(title: string) {
    context.clip = .{ 40, 40, 300, 200 }
    context.log.indent += 2
    context.style.size = 24.0
    label(title)
    context.style.size = 16.0
    label("Body")
}

panel("Inventory")
label("Footer")
```

`Inventory` and `Body` are drawn inside the panel's rectangle, and the log indents both by two. `Footer` gets the whole screen and no indent, though `panel` put nothing back.

**Fields.** A `context { … }` block stands at the top level of any file, and a program has as many as it likes; their fields add up. They are written like the fields of a struct, with starting values, unnamed structs, `$if`, `$for` and inserted fields. A field without a starting value starts as zero. A program can give a field that another block declares its own starting value, `allocator = &level.memory.allocator` (section 12). The type of the whole is `Context`. A program's own `context` or `Context`, also a parameter or a local, comes first, as with `max`.

**Changes.** An assignment to the context, or to any part of it, holds from there to the end of its block, in this function and in what it calls. The caller never sees it.

- The first change in a block copies the context into the function's frame, and later ones in the same block change that copy. Each round of a loop starts from the context around the loop.
- `context = other` changes all of it, except that each thread keeps its own `temp` (section 13). `context = .{ .style = big }` sets one field and gives the others their starting values.
- A deferred statement sees the context of the place where the `defer` stands.
- `$if` and a macro's code belong to the block they stand in. A macro whose change should end with it writes braces of its own.
- Only assignments change the context, so `&context.style`, `context.seen.push(3)`, `for &x in context.items` and a slice of an array in it are errors. What a pointer, a slice or a list in the context points to is written as usual: `context.foe.hp = 7`.
- A check such as `if context.foe != nil` holds through every call, because no call can change its caller's context.

| Code | The context it starts with |
|---|---|
| A function | the one its caller has at the call |
| A function literal | that of whoever calls it, not of the place where it is written |
| Top-level code | the starting values |
| `export fn`, and a function that C calls back | the starting values; on another thread, as below |
| A new thread | the starting values, but the C heap and an arena of its own (section 13); `context = job.context` takes over a copy that the job carries, except `temp` |
| Compile-time code | the starting values, except that `allocator` is the C heap (section 12), and its own changes |
| The value of a constant or a global | the starting values |

**Errors.**

- A change that nothing can see: "this change has no effect: it ends with its block, and nothing after it in the block calls a chibi function or reads the context". This catches Odin's trap of section 3 in a loop and in an `if`. The way around is one assignment outside, as in `context.depth = if deep then 9 else context.depth`. The error also comes when only C functions follow, since C gets no context.
- `fn load(path: string, limit: int = context.limit)`: "`context` is known only when code runs, and this value is fixed while compiling; read it in the code of a function instead". The same goes for the default of a field, the length of an array in a struct or a signature, `$context.limit` in a function, and `$if` at the top level.
- The same field in two blocks: "the context already has a field `depth`, declared at ui.chibi:1:11".
- A type without a zero: "`*Foe` has no zero value, so the context's field `home` needs a starting value, as in `home: *Foe = ...`".
- `&context.depth`: "the context changes only by assignment, so `&` can't point into it; copy the value to a local first, or make the field a pointer".

**What it costs.** Reading a field takes a load or two, and a loop reads the number fields it uses once ([vector-math.md](vector-math.md) section 11). A program that never changes the context doesn't pay for it. Its functions read the starting values where they lie, `chibi run` doesn't pass the context, and GCC and clang drop the parameter. That made the compiler's own code 3.8% smaller in `chibi run`, where it now runs 2.7% fewer instructions. One change anywhere in the program brings the argument back, in every call of `chibi run` and, with GCC and clang, in the functions that lead to a read. A change copies the whole context once per block. In ns for a call from a function that changes one field first, over the same call without the change (Ryzen 9900X, `--release-fast`):

| Size of the context | GCC | clang | `chibi run` |
|---|---|---|---|
| 16 bytes | 0.0 | 0.0 | 0.2 |
| 64 bytes | 0.0 | 0.0 | 0.4 |
| 128 bytes | 0.0 | 0.2 | 1.0 |
| 256 bytes | 0.8 | 1.3 | 2.3 |
| 1 KB | 3.3 | 4.2 | 7.7 |
| 4 KB | 13 | 17 | 28 |

So a context may hold a few dozen numbers and pointers, and a large table belongs behind a pointer.

**What stays open.**

- `while context.depth < 5 { context.depth += 1; step() }` never ends, because each round starts from the context around the loop.
- A default can't read the caller's context, as `allocator := context.allocator` does in Odin. `a: ?*Allocator = nil` and `a ?? context.allocator` in the body do the same.
- gdb and lldb show `context` as a variable in the functions that change it. In a function that only reads it, they show nothing.
- ~~Two libraries that want the same field name can't be used together.~~ Since 2026-12-31 each package's fields stand under its own name, as in `context.ui.style` ([packages.md](packages.md#the-other-rules)).
- A slice of an array in the context, `context.items[0..2] = 5`, can't be assigned. Copy the array to a local, change it and assign it back.

**Where the form comes from.** Jai adds single fields with [`#add_context name := value`](https://github.com/Ivo-Balbaert/The_Way_to_Jai/blob/7cb2ea307ddb8594c84770c328462090093c5d43/book/25A_Context.md) and changes them with `push_context c { … }`. Odin has a [fixed list of fields](https://github.com/odin-lang/Odin/blob/74db646d3732928a0c15389a53e55ae153494d79/base/runtime/core.odin#L539-L551), with a pointer and a number for the program's use, and assignments that last to the end of the block. chibi takes the fields from Jai and the assignments from Odin. The error for a change without effect is chibi's own.

## 9. Addresses in constants

Built 2026-12-30, as the first part of the allocators, because the context starts with the address of one. The rules are Claude's choice, for the owner to change. It is as useful to a program's own tables:

```chibi
struct Enemy { name: string, hp: int }
struct Wave { delay: f32, enemies: []Enemy }
struct Move { name: string, next: ?*Move, frames: []int }

const FIRST := Enemy.[ .{ "bat", 3 }, .{ "bat", 3 }, .{ "ogre", 20 } ]
const WAVES := Wave.[
    .{ 0, FIRST[0..2] },
    .{ 5, FIRST[0..] },
    .{ 9, .[ .{ "dragon", 200 } ] },
]

const LAND: Move = .{ "land", nil, .[ 7, 8, 9 ] }
const JUMP: Move = .{ "jump", &LAND, .[ 4, 5, 6 ] }

fn primes(most: int) -> []int {
    found: [..]int
    for x in 2..most {
        prime := true
        for p in found {
            prime = prime and x % p != 0
        }
        if prime {
            found.push(x)
        }
    }
    return found[0..]
}

const PRIMES := primes(50)
```

Two waves are slices of `FIRST`, and the third has an array of its own. `JUMP` leads to `LAND`. `PRIMES` is what the function left in its list. All of it lies in read-only memory, and nothing is copied or allocated when the program starts. Until this step, chibi refused all of these constants but `FIRST`.

**What a constant can hold.** A pointer, a `[*]T`, a `cstring`, a slice or a function, alone, as an optional, or anywhere in structs and arrays. The starting value of a global, the default of a field or a parameter and a `$` value can hold the same. A compile-time function may return a pointer, a slice or a `?int` by itself. A field read through a constant pointer is a constant too: with `const MOVE := &JUMP`, `MOVE.name` needs no load, and a call of a function that `JUMP` holds is a direct call.

**Writing.** Constants stay read-only, as decided on 2026-12-15. `JUMP.frames[0] = 1` and `FIRST[0..1] = …` are errors. A write through a pointer that the compiler can't follow stops `chibi run` with the line, and crashes a built program.

**How a result is kept.** Compile-time code runs in memory of the compiler, so everything a result leads to is copied into the program's data, and its addresses are replaced. chibi goes by types. It walks the type of the result, follows each pointer and slice, and keeps the whole block it finds there, each block once, so shared parts and circles stay what they were. Memory that was allocated as bytes gets its type from the casts that the code made on it, `bitcast(*Node, p)`. A constant list of 300,000 nodes takes `chibi run` 0.18 s, computing it included.

My first version looked at the numbers in memory instead and took each one that matched an address for a pointer. The compiler's memory began at `1 << 45`, so a computed table that held the number `1 << 45` came out wrong. That version never left my machine.

**Errors.**

- An address kept as a number, as in `const N := bitcast(u64, &FIRST)`: "this value holds an address as a number, and addresses aren't known until the program runs; keep the pointer or the function itself". Until now chibi took the address in the compiler's memory, which worked in `chibi run` and crashed the built program. Bytes that may hold an address, as in [stored-functions.md](stored-functions.md), are declared as `union Word { n: u64, p: ?*u8 }`.
- A slice of a local array that ends with its function, `return found[0..n]` with `found: [64]int`: "this value points at memory that compile-time code doesn't keep, such as a local of a function that has returned; allocate that memory, or return the value itself". The same line is a mistake at run time too. A value block may point at its own locals, `$blk: { xs: [16]int; …; break blk xs[0..] }`.
- `const Z := try load(0)`: "`try` can't leave a compile-time value; handle the error with `catch`". It had compiled without an error, and every statement that used `Z` disappeared.

**What it costs.** Compiling the compiler takes 0.3% more instructions.

**What stays open.**

- Two constants can't point at each other: "`IDLE` depends on itself through `WALK`". One compile-time function can build both and return them in one struct.
- When a function's local has ended, its address kept as a number isn't recognized.
- Compile-time code that frees C's memory twice can crash the compiler, as it would crash a program.

**Found on the way.** Fuzzing with about two million changed programs, and 294,000 programs that apply every operator to every kind of constant, also found faults of the released compiler, all fixed: a constant struct lost the strings in its optional structs; a computed result was cut short when a pointer to one of its fields came first; and the compiler crashed on a function whose paths return `0` and an array, on `const $("f", i) := fn(x: int) => …`, on a packed struct that contains itself, and on a few others.

## 10. Allocators as built

Built 2026-12-30: the allocator in the context and in every list, its methods, and the C heap. Arenas and a counting allocator followed the same day (section 11), and `context.temp` a day later (section 13). The names and rules are Claude's choice, for the owner to change.

```chibi
extern "printf" fn say(format: cstring, ..) -> i32

struct Foe {
    name: string = "bat",
    hp: int = 10,
    path: []f32,
}

struct Counted {
    allocator: Allocator = .{ count },
    blocks: int,
    bytes: int,
}

fn count(a: *Allocator, old: ?[*]u8, had: u64, want: u64) -> ?[*]u8 {
    c := bitcast(*Counted, a)
    c.blocks += int(had == 0) - int(want == 0)
    c.bytes += int(want) - int(had)
    return c_heap.run(c_heap, old, had, want)
}

struct Level {
    memory: Counted,
    foes: [..]*Foe,
}

fn load_level(l: *Level) {
    context.allocator = &l.memory.allocator
    for i in 0..3 {
        foe := context.allocator.new(Foe)
        foe.path = context.allocator.alloc(f32, 16)
        l.foes.push(foe)
    }
}

fn leave_level(l: *Level) {
    for foe in l.foes {
        l.memory.allocator.free(foe)
    }
    l.foes.free()
    _ = say("%lld blocks with %lld bytes are left\n", l.memory.blocks, l.memory.bytes)
}

level: Level
load_level(&level)
leave_level(&level)
```

This prints "3 blocks with 192 bytes are left": nothing freed the paths. `l.foes` was filled while the context held the level's allocator, so it took its memory from there, and `l.foes.free()` gave it back to the same one.

**Names.** `Allocator` is the struct of section 5, `c_heap` is the C heap, and `context.allocator` starts as `c_heap`. A program's own declaration of one of these names comes first, as with `max`. The context has the field as soon as a program uses a list, `context` or `Allocator`. Other programs compile to what they were before.

| Call | Result |
|---|---|
| `a.new(Foe)` | a `*Foe` with the type's defaults |
| `a.new(Foe.{ .hp = 3 })` | a `*Foe` with that value |
| `a.alloc(f32, n)` | a `[]f32` of n items with the type's defaults |
| `a.alloc_undefined(f32, n)` | the same, but nothing is written to it |
| `a.array(Foe)` | an empty `[..]Foe` that takes its memory from `a` |
| `a.free(p)`, `a.free(items)` | gives back what `new` or `alloc` returned |

A program may declare functions with these names too. `fn new(a: *Allocator, name: string) -> *Foe` makes `a.new("imp")` work, and `a.new(Foe)` still finds chibi's.

**Lists.** A `[..]T` is 32 bytes. It takes the context's allocator when it first needs memory and stays with it, also after `xs.free()`. `xs.allocator = a` chooses another one while the list has no memory, and after that it stops the program: "a list with memory got another allocator". `xs.allocator` can be read, and is `nil` until the list has one.

**No memory left.** An allocator returns `nil`, and the program stops with "out of memory: an allocator returned nil".

**Large values.** `p.* = .{}`, `x = .{}` and `a.new(World)` now write the starting values where they belong. They used to build the value on the stack and copy it, so a struct of 12 MB ran out of stack.

**Compile time.** Compile-time code uses the same names, and what its result leads to becomes constant data (section 9). An empty list in a constant starts like a new one when the program runs. It keeps an allocator that the code chose, unless that is the C heap.

**Errors.**

- `a.new(Node)`, where `Node` has a field `next: *Node`: "`Node` has no zero value because of its field `next`, so this needs a value".
- `a.alloc(f32, -3)`: "`alloc` and `alloc_undefined` take a count of zero or more, not -3". A count that is negative when the program runs stops it there with "a count can't be negative".
- `a.free(xs)` with a list: "a `[..]int` gives its memory back itself, as in `xs.free()`".
- `&xs.allocator`: "`&` can't point to a list's allocator, because a list may get another one only while it has no memory; copy it, or assign it to the list".
- `context { allocator: int }`: "the context already has a field `allocator`, which says where new lists take their memory; give this one another name".
- `Allocator` without a function: "`Allocator` has no zero value because of its field `run`, so this needs a value".

**What it costs.** In ns for a function that builds a list of `u32`, sums it and frees it, before this step and after it (Ryzen 9900X, `--release-fast`). "Reserved" calls `xs.reserve(n)` first:

| Numbers in the list | GCC | clang | `chibi run` |
|---|---|---|---|
| 4 | 8.9 → 9.8 | 8.1 → 9.5 | 17.1 → 20.3 |
| 50 | 56.6 → 49.4 | 49.0 → 53.0 | 167 → 181 |
| 400 | 185 → 173 | 170 → 177 | 976 → 1,002 |
| 4, reserved | 8.7 → 10.2 | 7.9 → 9.6 | 18.2 → 21.5 |
| 400, reserved | 130 → 124 | 191 → 142 | 951 → 910 |

Growing or freeing goes through the allocator's pointer, at 1 to 2 ns a call. A push into memory that is there costs what it did. Compiling the compiler takes as many instructions as before.

A loop that pushes to a list still reads number fields once ([vector-math.md](vector-math.md) section 11), except those that one of the program's allocator functions may write. chibi looks at what these functions do to find out. The same holds for loops that call an allocator's methods.

**What stays open.**

- An empty list takes the allocator of whoever pushes first (section 6).
- `p.* = .{ .hp = 3 }` and `a.new(World.{ .hp = 3 })` still build the value on the stack. For a very large struct write `w := a.new(World)` and then `w.hp = 3`.
- When an allocator has no memory for a list, the message names the line in chibi's own list code, `<[..]T>:23`, and not the push that needed it. A debugger shows the caller.
- `allocator` must be the first field of an allocator of your own, and nothing checks that. Copying the `Allocator` out of its struct breaks it, because its function then casts the wrong address.
- If a program has a function named `run` that takes a `*Allocator`, `c_heap.run(…)` could mean either, and is an error. `(c_heap.run)(…)` calls the field.

## 11. Arenas as built

Built 2026-12-30: `Arena`, and `CountingAllocator`, which counts what isn't freed. The names and rules are Claude's choice, for the owner to change.

```chibi
extern "printf" fn say(format: cstring, ..) -> i32

struct Foe {
    hp: int = 10,
    path: []f32,
}

struct Level {
    memory: Arena,
    foes: [..]*Foe,
}

fn load_level(l: *Level, n: int) {
    context.allocator = &l.memory.allocator
    for i in 0..n {
        foe := l.memory.new(Foe)
        foe.hp += i
        foe.path = l.memory.alloc(f32, 16)
        l.foes.push(foe)
    }
}

fn median_hp(l: *Level) -> int {
    before := l.memory.mark()
    defer l.memory.restore(before)

    sorted := l.memory.alloc(int, l.foes.len)
    for foe, i in l.foes {
        sorted[i] = foe.hp
    }
    sort(sorted)
    return sorted[sorted.len / 2]
}

fn leave_level(l: *Level) {
    l.memory.free()
    l.* = .{}
}

counted: CountingAllocator
level: Level
level.memory.from = &counted.allocator

load_level(&level, 1000)
_ = say("%lld\n", median_hp(&level))
_ = say("%lld blocks with %lld bytes\n", counted.blocks, counted.bytes)

leave_level(&level)
_ = say("%lld blocks are left\n", counted.blocks)
```

This prints `510`, `5 blocks with 126976 bytes` and `0 blocks are left`. The foes, their paths and the list lie in the level's arena, and `leave_level` frees them all with one call. `median_hp` borrows room for a sorted copy and gives it back.

**Calls.** An arena has the methods of section 10 and four of its own:

| Call | Result |
|---|---|
| `m := a.mark()` | remembers how much the arena holds, as an `ArenaMark` |
| `a.restore(m)` | frees everything taken since the mark |
| `a.reset()` | frees everything, for the next level or frame |
| `a.free()` | does the same, and gives the blocks back to where they came from |

`l.memory.new(Foe)` calls the arena directly. Code that works with any allocator takes a `*Allocator`, and gets `&l.memory.allocator`. As with the names of section 10, a program's own `Arena`, `ArenaMark` or `CountingAllocator` comes first.

**Blocks.** An arena is 48 bytes and starts without memory. Its first block has 4 KB, and each further one is twice as large, or larger if one allocation needs that. The blocks come from `a.from`, which starts as the C heap and can be any allocator, another arena included. `reset` and `restore` keep the largest block they free. So when each level needs as much as the last, the third one takes nothing more from the heap.

**Lists.** A list that is the last thing in its arena grows in place. Any other list moves when it grows and leaves its old memory behind until the reset. Likewise, `a.free(p)` and `xs.free()` free memory only if it is the last thing in the arena.

**Checks.** `a.restore(m)` with a mark that lies in none of the arena's blocks, such as one from another arena, stops the program at that line: "the arena doesn't hold this mark". `reset`, `restore` and `free()` fill what they free with the byte 0xDD, so code that still uses it reads nonsense, and not data that looks right. `--release-fast` leaves out both.

**Counting.** `CountingAllocator` passes each request on to its `from` and counts. `blocks` and `bytes` say what is in use, `most_bytes` is the most that `bytes` has been, and `allocations` counts every block ever taken. It can stand below an arena, as in the example, or in place of the C heap, with `context.allocator = &counted.allocator`.

**Compile time.** Arenas work in compile-time code too. Each allocation is a block of its own there, because a constant keeps only what its pointers lead to, and `mark`, `restore`, `reset` and `free()` do nothing.

**Errors.**

- `context.allocator = &l.memory`: "`*Arena` isn't `*Allocator`; point to its field `allocator`, as in `&x.allocator`". The same goes for any pointer to a struct that has a field of the type wanted.
- `a.reset` without a call: "`Arena` has no member `reset`; the function `reset` needs a call, as in `.reset()`".
- `context.scratch.new(int)`, where `scratch` is an arena in the context: "the context changes only by assignment, so `&` can't point into it; copy the value to a local first, or make the field a pointer". An arena in the context has to be a pointer.
- After `if a.block { a.reset(); … }`, a use of `a.block.size`: "`?*Arena.Block` may be nil again, because the call to `reset` at 5:7 may have changed it; check it again, or copy the value to a local before the call". An arena's calls don't end the checks on a program's own fields.

**What it costs.** In ns for each `Foe` of 32 bytes that is made, read once and freed, or for each `int` that is pushed to a list and read once (Ryzen 9900X, GCC / clang with `--release-fast` / `chibi run`):

| | 10 at a time | 1,000 at a time |
|---|---|---|
| `level.memory.new(Foe)`, then `reset` | 1.0 / 1.0 / 4.0 | 1.3 / 1.3 / 3.4 |
| the same through a `*Allocator` | 1.9 / 1.8 / 4.7 | 2.3 / 2.3 / 4.3 |
| `c_heap.new(Foe)`, and a `free` for each | 5.1 / 4.1 / 7.9 | 12.6 / 11.9 / 14.9 |
| `push` to a list in an arena | 1.3 / 1.7 / 4.6 | 0.4 / 0.4 / 2.1 |
| `push` in turn to two lists in an arena | 2.7 / 3.3 / 8.0 | 0.8 / 0.8 / 4.1 |
| `push` to a list on the C heap | 3.1 / 3.3 / 7.5 | 0.6 / 0.5 / 2.2 |

`mark`, one `new` and `restore` take 4.0, 3.1 and 12 ns together. With checks, GCC and clang need 0.1 to 0.4 ns more for each `Foe`. Loops that take memory from an arena still read the number fields of other structs once. Compiling the compiler takes as many instructions as before.

**Prior art.** [Odin's](https://github.com/odin-lang/Odin/blob/74db646d3732928a0c15389a53e55ae153494d79/base/runtime/default_temp_allocator_arena.odin), [Zig's](https://github.com/ziglang/zig/blob/0.15.1/lib/std/heap/arena_allocator.zig) and [LLVM's](https://github.com/llvm/llvm-project/blob/main/llvm/include/llvm/Support/Allocator.h) arenas are chains of blocks too, and differ in what a reset keeps. Odin and LLVM keep the first block, so each round takes the others again. Zig merges all blocks into one of the total size, which allocates in the reset. Keeping the largest block gets to a single one a round later, and a reset never allocates. Overwriting freed memory is [C3's](https://github.com/c3lang/c3c/blob/dc53bc306e3d2b98449329364ab5fe5fb65df074/lib/std/core/allocators/temp_allocator.c3) idea, for its temporary allocator. Odin also counts the open marks, which finds one that is restored twice or never. I left that out, since `defer a.restore(m)` right after the mark gets it right.

**What stays open.**

- An arena can't move once it is in use, because its lists keep pointers to it. `b := a` copies it, and both then hand out the same memory.
- One thread at a time may use an arena.
- A mark is known only by its place. If the arena was emptied further than that and filled again, the old mark passes the check, and `restore` frees what was put there since.
- Marks and results don't mix (section 6): `restore` also frees what a caller's list took from the arena since the mark.
- An arena keeps its largest block until `free()`.
- `CountingAllocator` says how much isn't freed, and not where it was taken. Odin's and C3's tracking allocators keep a table with the line of each allocation. That needs the caller's line, as the message about memory that ran out does (section 10).

## 12. Variables in constants, and what the context starts with

Built 2026-12-30. A constant can hold the address of a variable, and a program can say what the context starts with. The rules are Claude's choice, for the owner to change.

```chibi
extern "printf" fn say(format: cstring, ..) -> i32

struct Slider { label: cstring, target: *f32, step: f32 = 0.5 }
struct Sound { volume: f32 = 0.8, muted: bool }
struct Foe { hp: int = 10, speed: *f32 = &foe_speed }
struct Level { memory: Arena, foes: [..]Foe }

const SLIDERS := Slider.[
    .{ .label = "foe speed", .target = &foe_speed },
    .{ "volume", &sound.volume, 0.1 },
]

context { allocator = &level.memory.allocator }

fn drag(i: int, steps: f32) {
    slider := SLIDERS[i]
    slider.target.* += slider.step * steps
}

fn leave_level(l: *Level) {
    l.memory.free()
    l.* = .{}
}

foe_speed: f32 = 4.0
sound: Sound
level: Level

level.foes.push(.{})
level.foes.push(.{ .hp = 30, .speed = &sound.volume })
drag(0, 3.0)
drag(1, -2.0)
for slider in SLIDERS {
    _ = say("%s is %.1f\n", slider.label, f64(slider.target.*))
}
_ = say("the first foe runs at %.1f\n", f64(level.foes[0].speed.*))
leave_level(&level)
```

This prints `foe speed is 5.5`, `volume is 0.6` and `the first foe runs at 5.5`. `SLIDERS` lies in read-only memory and leads to two variables, and no code fills it when the program starts. The foes lie in the level's arena, though nothing assigned `context.allocator`.

**What a constant can point at.** A variable, a field or an element of one, or a slice of an array in one, as `foes[1..3]`. The variable may stand further down or in another file. The default of a field or a parameter can hold such an address too, as `speed` in `Foe` does, and so can the starting value of a global and what a compile-time function returns. With `best: ?int` the address is a `*?int`, and `const P: *int = &best` is an error, because `best` may be `nil`. Until this step chibi said that the variable "gets its value when the program runs, so compile-time code can't use it".

**The context's starting values.** In a `context` block, `name: T = value` declares a field, and `name = value` gives another starting value to a field that some block declares, chibi's own `allocator` included. So a library can declare a field and the program chooses its value. Top-level code, `export fn`s and functions that C calls back all start with these values; on another thread `allocator` and `temp` differ (section 13). It isn't a change of the context, so a program that does no more than this doesn't pay for passing it.

**Compile-time code** takes and compares addresses of variables and stores them in what it returns. What a variable of the file you run holds is known only at run time, so reading or writing it is an error. A variable of an imported file has a starting value, and compile-time code can read that. What it writes there is gone when the constant is computed, so the next constant starts afresh. Where the starting value of a variable writes to another variable, that loss is an error unless `$` stands before the value (2026-12-31). Lists that compile-time code fills always come from the C heap, whatever the context of the program starts with, because `level` has no arena yet.

**The order of the top-level code.** A variable without a value, as `level: Level`, gets the defaults of its type before the first statement runs. So a function that is called above the declaration can use it, and what the function did to it stays. Before, `level: Level` was a statement like any other: it undid what such a function had done, and an arena that was used above it crashed. A variable with a value still gets it when its statement runs, and holds zeros until then.

**Alignment.** A cast to a type with a larger alignment is checked, and at compile time the check now asks what is certain. `bitcast(*u64, &pair[0])` with `pair: [2]u32` is always an error, because `pair` is only sure to start at a multiple of 4. It used to depend on where the compiler had put `pair`. An array of 16 bytes or more at the top level always starts at a multiple of 16, so `bitcast(*u64, &room[8])` with `room: [64]u8` is always right. C does the same: "a local or global array variable of length at least 16 bytes … always has alignment of at least 16 bytes", which "allows the use of SSE instructions when operating on the array" ([System V ABI for x86-64](https://gitlab.com/x86-psABIs/x86-64-ABI), section 3.1.2, read 2026-12-30).

**Errors.**

- `const N := doubled()`, where the function reads `gold`: "`gold` gets its value when the program runs, so compile-time code can't use it, needed for `N` at main.chibi:3:7".
- The cast above: "this address is only sure to be a multiple of 4, and `*u64` needs more".
- `context { dept = 3 }`: "no `context` block has a field `dept`; to add one, give it a type, as in `dept: T = ...`".
- Two starting values for a field: "the context's field `depth` already gets a starting value at main.chibi:2:11".
- A computed `string` that lies in a variable: "a constant `string` can't point into the variable `name`, because its text is fixed; use a `[]u8`".
- `const P := &later` with `later := $made(3)`: "compile-time code at main.chibi:1:13 needs the type of `later` before its value is computed; write the type, as in `later: T = ...`".
- An allocator that is used before its statement has run stops the program: "an allocator was used before it was set up". `--release-fast` leaves out this check and crashes.

**What it costs.** Addresses of variables, starting values and the new rule for casts in loops made the compiler 0.29% slower in instructions. To win that back, the interpreter that runs compile-time code changed in two ways: it counts its steps once for each stretch of code without a jump, in place of once for each operation, and calls, returns and arithmetic left its main loop. Compiling the compiler now takes 1.1% fewer instructions than before the step (449.8 → 444.7 million), and the 200 files of the benchmark the same (2,450.8 and 2,451.7 a line). Compile-time code, in millions of cycles:

| | Before | Now |
|---|---|---|
| a sum over 4 million numbers | 514 | 466 |
| a table of 4,096 structs | 197 | 166 |
| a hash of a text | 418 | 329 |
| a loop over `[4]f32`s | 1,161 | 849 |
| an insertion sort of 1,000 numbers | 85 | 74 |
| `fib(27)`, which does little but call itself | 110 | 120 |

Arenas and lists take the times of section 11. The check for an allocator that isn't set up can't be measured, and neither can the alignment of arrays.

**What stays open.**

- A type whose default points at a variable of that type is an error, as `struct Node { parent: *Node = &root }` with `root: Node`: "`Node` depends on itself through `root`". So are two globals of an imported file that point at each other. A statement such as `root.parent = &root` does it.
- The address of a C global can't be a constant.
- A function value in a variable with a value is `nil` until the variable's statement runs, and calling it earlier crashes without a message.
- `xs.len` and `sizeof(xs)` aren't constants for a variable `xs`.
- Whether a constant's own address fits a larger alignment, as in `bitcast(*u64, &PAIR[0])` with a constant `PAIR`, still depends on where chibi puts it. An unrelated constant can turn it into an error.
- Compile-time code that touches a variable reserves 12 GB of addresses in place of 4 GB. No memory lies behind them, but a limit such as `ulimit -v` counts them.

**Prior art.** C calls this an [address constant](https://en.cppreference.com/w/c/language/constant_expression.html), "plus or minus an integer constant expression", and allows it wherever an object with static storage gets its value. In Rust a `static` may [refer to and read other statics](https://doc.rust-lang.org/reference/items/static-items.html), and "when reading from mutable statics, they read the initial value of that static", as compile-time code does here for an imported file; [writing one is not allowed](https://doc.rust-lang.org/reference/const_eval.html). In [Odin](https://odin-lang.org/docs/overview/) the context has "default values for its parameters which is decided in the package runtime", and `context.allocator` starts as the C heap; a program changes it in `main`, and each function that C calls sets up a context by itself.

## 13. The temporary arena as built

Built 2026-12-31: `context.temp`, an arena for memory that goes all at once, as after a frame. Each thread has its own. The rules are Claude's choice, for the owner to change.

```chibi
extern "printf" fn say(format: cstring, ..) -> i32
extern fn pthread_create(thread: *u64, options: ?*void, run: extern fn(mix: *Mix) -> ?*void, mix: *Mix) -> i32
extern fn pthread_join(thread: u64, result: ?*void) -> i32

struct Foe {
    x: f32,
    hp: int,
}

struct Mix {
    volume: f32,
    peak: f32,
}

fn draw_frame(foes: []Foe) {
    seen := context.temp.array(*Foe)
    for &foe in foes {
        if foe.x < 1920.0 {
            seen.push(foe)
        }
    }
    sort(seen, fn(a, b) => a.x < b.x)
    for foe in seen {
        _ = say("%g ", f64(foe.x))
    }
}

fn mix_audio(mix: *Mix) -> ?*void {
    samples := context.temp.alloc(f32, 512)
    for &sample, i in samples {
        sample.* = mix.volume * f32(i % 64)
    }
    for sample in samples {
        mix.peak = max(mix.peak, sample)
    }
    context.temp.reset()
    return nil
}

foes := Foe.[ .{ 900.0, 10 }, .{ 2500.0, 20 }, .{ 300.0, 30 } ]
mix := Mix.{ .volume = 0.5 }
audio: u64
_ = pthread_create(&audio, nil, mix_audio, &mix)

for frame in 0..3 {
    draw_frame(foes[0..])
    context.temp.reset()
}

_ = pthread_join(audio, nil)
_ = say("peak %g\n", f64(mix.peak))
```

This prints `300 900 300 900 300 900 peak 31.5`. `draw_frame` and `mix_audio` run at the same time on two threads. Each takes its memory from the arena of its own thread, so neither waits for the other or writes over its memory.

**Use.** `context.temp` is a `*Arena` with all the calls of section 11. Nothing resets it by itself. The main loop does it once a frame, and a function that C calls does it before it returns, as `mix_audio` does.

**Threads.** chibi starts no threads, so a chibi function runs on another thread only when C calls it there. The first such call sets up a context for that thread. Its `temp` is a new arena, its `allocator` is the C heap, and all other fields have their starting values. Later calls on the thread find the same arena again, and the end of the thread frees it.

`allocator` is the C heap there even if the program says `context { allocator = &level.memory.allocator }`, because only one thread at a time may use an arena. If your own allocator works on several threads, set it in the function that C calls.

**Assigning the whole context.** A program often hands a new thread a copy of its context, and the thread says `context = job.context`. This takes over every field except `temp`. If both threads used one arena, each would write over what the other put there. `context = .{ .depth = 8 }` and `context, n = f()` leave `temp` as it is too. To use another arena, name the field: `context.temp = &mine`, or `context = .{ .temp = &mine }`.

**Your own `temp`.** If the program declares a field `temp` in a `context` block, chibi adds none, so yours can have any type. `context { temp = &mine }` keeps chibi's field and lets the main thread start with `mine`.

**What it costs.** On the main thread `context.temp` is the address of a plain variable, so `context.temp.new(Foe)` takes as long as `level.memory.new(Foe)`.

A function that C calls first has to find the context of its thread. chibi follows the calls of each such function, also through function values, and leaves this step out if nothing there reads `temp`, or `allocator` where the program chose its starting value. One call by C's `lfind`, in ns on a Ryzen 9900X:

| The function | GCC | clang | `chibi run` |
|---|---|---|---|
| reads neither | 1.1 | 1.1 | 1.1 |
| reads `context.temp` | 3.0 | 3.2 | 4.5 |
| makes an `int` in it | 3.3 | 3.3 | 7.5 |

If one function needs the step, all functions of the program get the address of their context as an argument, as after a change (section 8).

A program that uses `context.temp` compiles chibi's arenas with it, which takes 0.14 ms. So does one that makes the names of members at compile time, as in `foe.$(name)`, or calls `parse`, because `temp` may be among those names. The compiler does the former, and compiling it takes 0.2% more instructions.

**What stays open.**

- What lies in a thread's arena is gone when the thread ends, so a result for another thread needs memory from elsewhere.
- `job.context.temp`, read from the copy, is the other thread's arena.
- Only a literal directly behind the `=` can name `temp`. In `context = if quick then .{ .temp = &mine } else saved` the thread keeps its arena.
- `context = saved` doesn't undo an earlier change of `temp` in the same block.
- If the program's own field `temp` points at an arena, all threads share that arena.
- chibi can't follow a function value that a union or a cast pointer gives out as another type. If a function that C calls reaches `context.temp` only this way, it gets the arena of the main thread.
- A signal handler that uses `context.temp` calls `malloc`, which isn't allowed in one.
- Windows will need another way to find a thread's context.

**Prior art.** Odin's `context.temp_allocator` is an arena for each thread as well, in a [thread-local variable](https://github.com/odin-lang/Odin/blob/5f6251cd1d65340d6c94088ab07a8076108ce817/base/runtime/core_builtin.odin#L59), and its first block has 4 MB. When a program hands a new thread a context, Odin puts the thread's own arena into it: "Without this, the thread will use the same temp allocator state as the parent thread, and thus, bork it up" ([thread.odin](https://github.com/odin-lang/Odin/blob/5f6251cd1d65340d6c94088ab07a8076108ce817/core/thread/thread.odin#L616-L620)). The program then has to free that arena itself. C3's `tmem` is "a thread local arena allocator" ([temp_allocator.c3](https://github.com/c3lang/c3c/blob/d8101a75d215356da4b8e46f4b5374aafeb7215f/lib/std/core/allocators/temp_allocator.c3#L11-L15)), whose memory ends with a block, `@pool() { … }`. In Odin each function that C calls sets up its context by hand. That chibi does it, and only where a function needs it, is its own.

## 14. The compiler on chibi's arena

Since 2026-12-31 the compiler takes its memory from chibi's own `Arena`. Until then it had one in src/arena.chibi, written before chibi had any. Source texts, tokens, nodes and names lie in it, and `free()` gives them back together.

```chibi
old:  names := bitcast([*]Name, arena_alloc(arena, u64(cap) * sizeof(Name), alignof(Name)))
new:  names := arena.alloc_undefined(Name, int(cap))
```

The new line gives a slice, so builds with checks also check the indices into it. src/arena.chibi went from 150 lines to 34: the calls that the C tests make, and the allocator below.

**Running out of memory.** `--release-fast` leaves out the check for memory that ran out (section 10), but the compiler should say so and exit, as the owner chose on 2026-11-23. Its arena therefore takes its blocks from an allocator of the compiler's own:

```chibi
fn run_heap(a: *Allocator, old: ?[*]u8, had: u64, want: u64) -> ?[*]u8 {
    p := c_heap.run(c_heap, old, had, want)
    if !p and want != 0 {
        _ = fputs("chibi: out of memory\n", c_stderr())
        exit(1)
    }
    return p
}

const HEAP: Allocator = .{ run_heap }
```

Only a new block goes through it, so this costs nothing. A list of the compiler that runs out of memory still crashes the released compiler without a message, as before.

**Apple chips.** The owner had noted in the old arena that `top` and the end of the block must not be neighbours: clang then loads both with one 16-byte load, which waits for the 8-byte store to `top` before it, "twice as slow on my M4". chibi's `Arena` had them side by side. They are now apart, and clang 18 writes two loads for the M1 in a loop that calls `new`. On a Ryzen 9900X, all times of section 11 are the same in both orders.

**What it costs.** Nothing: compiling the compiler takes as many instructions (+0.004%), and the most memory it holds went from 32.9 to 32.6 MB.

**Lists stay on the C heap.** Compiling the compiler makes 4,300 calls that take memory for lists and tables, and 3,400 that free it. Together they are 0.2% of its instructions, so `context.temp` could save no more than that. In return every function of the compiler would get the address of its context as an argument, because C calls some of them (section 13).

## 15. Lists that start filled in a library

Built 2026-12-31. A variable of a library file, or of a package, may start with a filled `[..]T`:

```chibi
package waves

pub struct Foe { name: string, hp: int }
pub struct Wave { delay: f32, foes: [..]Foe }

pub all: [..]Wave = .[
    .{ 0, .[ .{ "bat", 3 }, .{ "ox", 20 } ] },
    .{ 8, .[ .{ "wolf", 9 } ] },
]
```

A program uses it like any other list: `waves.all[1].foes.push(.{ "rat", 1 })`. Until now only the file you run could have such a line. Elsewhere it was an error, because no code runs there that could copy the elements to the heap.

**How it works.** No such code runs now either. The compiler puts the elements into the program's own memory, where they can be changed. The list has a pointer, a length and a capacity as usual, but no allocator. When it first needs more room, it takes new memory from `context.allocator` and copies its elements there. From then on it is a list like any other. `free()` on a list that never grew only empties it.

| | A copy when the program starts (planned 2026-12-15) | Memory of the program (built) |
|---|---|---|
| A list that the program never uses | is copied all the same | costs nothing |
| A library that C code calls, without a file that runs | needs a call that starts it | works |
| Order of the imports | decides which list is filled first | doesn't matter |
| Changing an element | the same | the same |
| The first `push` | grows the list | grows the list and copies its elements once |

**What may be in it.** Everything a starting value can hold: lists in structs, arrays, slices, optionals, unions and other lists, `@soa [..]T`, and what a function computes, as in `pub squares := first_squares(100)` or a tree that `build()` returns. Items may point at each other, also in circles.

**Slices too.** The same now holds for all memory that a starting value leads to. In a library `sizes: []int = .[ 1, 2, 3 ]` pointed at constant data, so `sizes[0] = 5` stopped the program, though the same line in the file you run worked. Now both work. Memory of a named constant, a default or a string still can't be changed, in either file.

**Rules.**

- A constant, a default and a `$` value still take only an empty list (decided 2026-12-16).
- While a list has memory, its `allocator` can't be set. That holds for every list, so also for one that starts filled. Call `free()` first, or fill a second list with `push_all`.
- A function that fills such a list while compiling must leave it on the C heap, as it does if nothing sets its `allocator`. Memory of an arena would be gone when the program starts: "a variable can't start with a `[..]int` that compile-time code filled through an allocator of its own".
- Copying the list, as in `mine := waves.all`, shares the elements, as it does for any list.

**`@soa` constants.** On the way, constants got them as well. `const FOES: @soa [2]Foe = .[ .{ 3, 1.5 }, .{ 20, 0.5 } ]` said "the checker doesn't support this yet". Now the compiler sorts the rows into columns while compiling, also for `@soa []Foe`, inside structs, and where a function takes a constant array as an `@soa []Foe`.

**What it costs.** Compiling the compiler takes 0.07% more instructions, all of it for the longer list functions. Pushing to a list takes as long as before. A new `@soa` list with eight items takes 11% less time with GCC and 18% less in `chibi run`, and as much as before with clang. One million numbers in a list compile and run in 0.4 s, 40,000 lists in a list in 0.1 s, with a compiler built for debugging.

**What stays open.** Computing 10,000 constants that each push to a different list of the same variable takes seconds, because the variable goes back to its starting value after each.

**How it was tested.** 9,000 random programs, each in three forms: with the variables in the file that runs, in a library file and in a package. All three print what a model in Python says, also through GCC, clang and the address sanitizer where I tried it. Graphs whose nodes point at each other hash the same as the same graph built when the program runs.

**Prior art.** Go does the same for a slice literal of a package's variable. The elements become a static array that the variable points at ([sched.go](https://github.com/golang/go/blob/go1.25.0/src/cmd/compile/internal/staticinit/sched.go#L382-L397)), and an `append` that needs more room copies them ([slice.go](https://github.com/golang/go/blob/go1.25.0/src/runtime/slice.go#L152-L154)). Go's garbage collector tells which memory isn't its own; here the missing allocator says so. Swift turns an array literal of constants into a variable "statically initialized and allocated in the data section" ([ObjectOutliner.swift](https://github.com/swiftlang/swift/blob/775f921729e68913f6caa56f24a78d8a3ac7711c/SwiftCompilerSources/Sources/Optimizer/FunctionPasses/ObjectOutliner.swift#L16-L36)). C++ fills a `std::vector` like this by code that runs before `main`, and leaves the order across files open. Rust refuses it.
