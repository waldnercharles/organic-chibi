# Functions that keep copies of locals

Written 2026-12-29 for the owner's decision. A literal passed to a `$` parameter uses its caller's locals and ends with the call ([function-values.md](function-values.md) section 11). A timer, a tween or an event handler runs after the function that set it up has returned, so what it needs must be stored with it. The owner called that option "tempting" on 2026-12-29 and asked whether it is more powerful than the one now built. Neither contains the other: the built one changes the caller's own locals, and this one keeps copies for later.

**Decided 2026-12-29 (owner): option 1,** and later perhaps option 2 (built 2026-12-31), but not option 3: "1 makes sense for now. I wouldn't mind 2, but, would prefer to avoid 3 if possible. (Mostly because I don't like the necessity of specifying [grenade].)" The text below is the sheet as the owner read it.

**Recommendation: option 1, a library of 20 lines that works today.** Add option 3, `fn[32](…)`, once the game holds enough stored functions to show what they need. No program written with option 1 breaks then.

## 1. Three cases from a game

- **A timer.** A grenade explodes after half a second. It needs the grenade.
- **A tween.** A door opens over half a second. It needs the door and its height at both ends, and is given a time from 0 to 1.
- **An event.** When a boss dies, a gate opens and gold drops. It needs the gate and the amount, and is given the boss.

Three neighbours need none of this. A button in an immediate-mode interface runs its code in place: `if button("Buy") { buy(item) }`. An enemy's state is a plain `fn` from a table. A loop, or a job that ends before its caller goes on, takes a literal with the caller's locals.

cel-shooter has no stored function yet. Its one timer is a counter, `w.cooldown`.

## 2. The options

**Option 1: a library, and nothing new in the language.** The caller passes the data and a function that takes it:

```chibi
fn throw(grenade: int) {
    after(0.5, grenade, fn(g) { explode(g) })
}

struct Slide { door: int, from: f32, to: f32 }

fn open(door: int) {
    tween(0.5, Slide.{ door, doors[door], 3.0 }, fn(s, t) { doors[s.door] = lerp(s.from, s.to, t) })
}

struct Reward { gate: int, gold: int }

fn arm(boss: *Enemy, gate: int, gold: int) {
    on_death(boss, Reward.{ gate, gold }, fn(r, e) { open(r.gate); drop(e.at, r.gold) })
}
```

The library keeps the data as bytes beside one pointer. `T` is known where the bytes are written and where they are read, so nothing can be read as the wrong type:

```chibi
struct Stored($A: type) {
    run: fn(data: *u8, a: A),
    data: [4]u64,
}

fn stored(data: $T, $run: fn(data: T, a: $A)) -> Stored(A) where sizeof(T) <= 32 {
    s: Stored(A) = undefined
    s.run = fn(p, a) { run(bitcast(*T, p).*, a) }
    bitcast(*T, &s.data).* = data
    return s
}

fn call(s: Stored($A), a: A) {
    copy := s
    copy.run(bitcast(*u8, &copy.data), a)
}

fn tween(length: f32, data: $T, $step: fn(data: T, t: f32)) {
    tweens.push(Tween.{ now, length, stored(data, step) })
}
```

A constant can hold a stored function too, as in a table of what each item does. If its data may hold a pointer, a string or a function, the bytes must say so, `data: [4]Word` with `union Word { n: u64, p: ?*u8 }`, because a constant can't keep an address as a number ([allocators.md](allocators.md) section 9).

A function that already takes the value goes by its name: `after(0.5, grenade, explode)`. Two or more values need a struct with a name, and the literal's parameter can't have the name of the local it stands for (`g`, not `grenade`).

**Option 2: structs without a name** (built 2026-12-31, with the rules of that date in [decisions.md](../decisions.md)). `.{ … }` for a `$T` makes a struct type from its fields, as Zig does for `anytype`: "the result location does not include a type, and so Zig infers the type" ([manual](https://ziglang.org/documentation/0.14.0/#Anonymous-Struct-Literals)). When this was written it was an error, "the type of this literal isn't known here".

```chibi
tween(0.5, .{ .door = door, .from = doors[door], .to = 3.0 }, fn(s, t) { doors[s.door] = lerp(s.from, s.to, t) })
```

It would also serve functions that print or log any list of values.

**Option 3: `fn[32](…)`, a function with room for 32 bytes of copies.** The literal lists the locals it copies, as in C++ and V ([V's manual](https://docs.vlang.io/functions-2.html#closures)):

```chibi
fn after(seconds: f32, run: fn[32]()) { … }
fn tween(length: f32, step: fn[32](t: f32)) { … }

after(0.5, fn[grenade]() { explode(grenade) })
tween(0.5, fn[door, from, to](t) { doors[door] = lerp(from, to, t) })
boss.on_death = fn[gate, gold](e) { open(gate); drop(e.at, gold) }
```

The value is 40 bytes, a pointer and the copies. Nothing is allocated or freed. A plain `fn(…)` stays one pointer and converts to it. C++ game and audio libraries have the same type with the same limit: EASTL's [`fixed_function`](https://raw.githubusercontent.com/electronicarts/EASTL/master/include/EASTL/fixed_function.h), which refuses a larger one while compiling ("local buffer is not large enough to hold the callable object"), SG14's [`inplace_function`](https://raw.githubusercontent.com/WG21-SG14/SG14/master/SG14/inplace_function.h), whose default is 32 bytes, and JUCE's [`FixedSizeFunction`](https://raw.githubusercontent.com/juce-framework/JUCE/master/modules/juce_core/containers/juce_FixedSizeFunction.h), which "will never allocate".

**Option 4: copies in allocated memory.** A value is two pointers and holds any number of locals, and something must free the copies: `after` once it has run, `on_death` when the boss goes away. Go, Swift and V have a runtime that does. It needs the context's allocator, which chibi doesn't have yet.

| | 1. Library | 2. Unnamed structs | 3. `fn[32](…)` | 4. Allocated |
|---|---|---|---|---|
| New in the language | nothing | a type made from a literal | a second kind of function type, and lists in literals | the same, and an owner for the copies |
| At the call | the values, and a struct for two or more | the values with names | a list of locals | a list of locals |
| Function with other parameters | one more function in the library, such as `on_death` | the same | any type | any type |
| Room | 32 bytes, or as the library says | the same | as the type says | any |
| Memory to free | none | none | none | each value |

A fifth way needs no function at all. With tagged unions, `after(0.5, .{ .explode = grenade })` stores what to do as data, and one `switch` does it. Such an action can be saved with the game and sent over a network, which no stored function can. Each new kind of action adds a case to the `switch`. chibi's tagged unions are decided and not built.

## 3. What to watch for

- **A copied pointer can outlive what it points at.** All options share this with any struct that holds a pointer. Copying an enemy's index and generation in place of its address avoids it.
- **A stored function can add another while it runs.** If the list of timers then moves, copies inside the list would move under it. The library's `call` copies the value first. With option 3 the compiler would read the copies once, when the call starts.
- **A hot reload changes the code but not the stored bytes.** If an edit changes `Slide`, or the list `fn[door, from, to]`, a stored tween has the old layout. The reload step has to keep the old code for old values, or drop them. An edit changes a list more often than a struct.
- **Changing a copy doesn't reach the caller.** In C++ a copy can't be changed unless the literal says `mutable`; GDScript allows it and warns, since "a lambda cannot reassign an outer local variable" ([GDScript](https://docs.godotengine.org/en/stable/tutorials/scripting/gdscript/gdscript_basics.html#lambda-functions)). In chibi it would be an error.

## 4. Why option 1 first

It covers the three cases today, checked and without allocation. What option 3 saves is the struct with a name and the second mention of each value. Its price is a second kind of function type, which every reader of chibi has to learn: `fn()` holds a pointer, `fn[32]()` holds copies, and a literal without a list means the caller's own locals.

Ten stored functions in the game would show how many values they copy, whether 32 bytes are enough, and whether tagged unions take their place because the game wants to save them. Of the compiler's work, the list of a literal's locals is there already, from the step just built. The type, its conversions, constants and calls would be new, in the checker, both backends and compile-time code.

If you'd rather have option 3 now, these are the rules I'd build:

1. `fn[32](t: f32)` is a type wherever a type goes. The number is the room in bytes, a multiple of 8.
2. `fn[a, b](t) { … }` copies `a` and `b` when its line runs. The copies are read-only.
3. More than fits is an error that lists each copy and its size. A smaller room converts to a larger one.
4. A plain function converts to it. It never converts to a plain `fn` or an `extern fn`.
5. Copying a value copies its bytes. `==` doesn't compare them, and `?fn[32]()` can be `nil`.
6. A literal without a list keeps today's meaning, so using a local in one that is stored stays an error, which then names the list.

## 5. Checked

The code of option 1, with a scene that runs the three cases, gives the same output in `chibi run` and in GCC's and clang's `--release-fast` builds on 2026-12-29. Data over 32 bytes is an error ("its `where` clause is false"), and so is a stored literal that uses a local. Options 2 to 4 were designs then. Option 2 gives the same output since 2026-12-31.
