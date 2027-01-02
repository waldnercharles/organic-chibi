# When a list should keep its memory, and how `chibi hints` finds it

Built 2027-01-02. The owner on `[..]T` literals, 2026-12-10: "We could make this a static analysis hint if we want. Especially if we're able to detect whether it's a hot loop or not." The rule, its limits and the texts are Claude's choices, for the owner to change; the row of that date in [decisions.md](../decisions.md) holds them. [soa-hints.md](soa-hints.md) describes the rest of the command.

## 1. In use

`near.chibi` makes two lists in each round:

```
struct Foe { x: f32, y: f32, hp: int }
struct Order { steps: [..]int, foe: int }
struct World { foes: [..]Foe, orders: [..]Order, crowded: int }

fn find_crowds(world: *World) {
    for &foe in world.foes {
        near: [..]int
        defer near.free()
        for &other, k in world.foes {
            if abs(other.x - foe.x) < 5 { near.push(k) }
        }
        if near.len > 8 { world.crowded += 1 }
    }
}

fn plan(world: *World) {
    for &foe, k in world.foes {
        world.orders.push(.{ .steps = .[foe.hp, 2, 3], .foe = k })
    }
}
```

`chibi hints --run near.chibi` runs it over 100 foes and 60 frames, and then says:

```
near.chibi:7:9: try to declare `near` before the loop and to empty it with `clear`, since it allocates memory in every round; that happened up to 6,000 times
near.chibi:18:9: try `[3]int` for this literal, since `[..]int` allocates memory each time; that happened 6,000 times
```

`chibi hints near.chibi` names the same two places from estimates, without the numbers. The first change looks like this, and makes `find_crowds` 1.9 times as fast with GCC and 1.6 times with clang:

```
fn find_crowds(world: *World) {
    near: [..]int
    defer near.free()
    for &foe in world.foes {
        near.clear()
        ...
```

The second one declares the field as `steps: [3]int`, which works as long as every order has three steps.

The command has two more forms of the first hint. A list in a function without a loop around it gets "try to keep `near` between calls and to empty it with `clear`, since it allocates memory in every call": it can become a field of `world`, or a parameter. A list that is declared before the loop, but freed inside it, gets "try to empty `near` with `clear` here and to free it after the loop, since it allocates memory in every round".

## 2. What it costs

The owner's words were about literals. Timings say that most of them cost little, and that lists which grow in every round cost more. Nanoseconds per round, GCC 16.2 and clang 22.1, `--release-fast`, on a Ryzen 9 9900X with glibc's `malloc`. "Anew" makes the list in each round and frees it there; "kept" declares it before the loop and empties it, or uses `[3]int` for the literals. The right half of the table adds four square roots to each round, about 12 ns of other work:

| A round | GCC, anew | GCC, kept | clang, anew | clang, kept | with roots: GCC, anew | GCC, kept | clang, anew | clang, kept |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| makes a literal of 3 and frees it | 4.6 | 4.7 | 0.2 | 0.2 | 14.4 | 12.7 | 12.7 | 12.7 |
| moves a literal of 3 into a struct | 14.3 | 3.5 | 11.7 | 0.6 | 21.0 | 14.5 | 21.2 | 14.4 |
| 3 `push` | 5.7 | 1.1 | 5.8 | 1.0 | 14.5 | 14.4 | 14.4 | 14.4 |
| 5 `push` | 18.6 | 2.6 | 18.7 | 1.7 | 21.5 | 14.4 | 22.8 | 14.4 |
| 9 `push` | 24.5 | 5.0 | 25.9 | 4.1 | 28.7 | 14.5 | 30.0 | 14.5 |
| 40 `push` | 43.9 | 16.4 | 44.2 | 11.4 | 49.7 | 19.7 | 49.0 | 15.2 |
| 200 `push` | 128.0 | 100.6 | 98.6 | 62.7 | 130.1 | 106.5 | 103.3 | 70.5 |
| `reserve(40)`, then 40 `push` | 21.8 | 18.2 | 26.6 | 23.7 | 24.3 | 19.8 | 31.4 | 27.4 |
| one `push_all` of 5 | 7.8 | 5.8 | 5.8 | 5.4 | 14.5 | 14.4 | 14.4 | 14.4 |
| 4 `push_all` of 5 | 30.7 | 16.5 | 27.9 | 19.1 | 32.9 | 16.8 | 31.8 | 19.3 |
| 3 `print` | 42.0 | 34.6 | 33.5 | 27.4 | 45.0 | 36.2 | 37.3 | 31.4 |

- **A literal that is freed in the same round costs almost nothing.** clang removes the allocation. GCC keeps it, but takes as long for an array, and only next to other work is the array 2 ns faster.
- **A literal that is kept,** because it moves into a struct, a list or an argument, costs 7 to 11 ns each time.
- **A list that outgrows its first block costs 6 to 36 ns in each round,** also next to other work. The first block holds 4 elements (8 if they have one byte, 1 if they have more than 1,024 bytes), or as many as the first `push_all` adds. Each further block is at least twice as large, and has to be allocated and filled from the old one, which is then freed.
- **One block per round costs up to 5 ns,** whether the list stays small or reserves its room first. Next to other work that often disappears, since the processor does both at once. So `reserve` is a cure too, if the size is known.
- **The same holds for an arena.** With `context.temp` as the allocator, a round that collects near foes among 20 to 200 runs 1.0 to 1.7 times as fast with a kept list; with the heap it is 1.2 to 3.3.

## 3. The rule

**A list gets a hint** when a function declares it, fills it and frees it there, in two cases:

- It outgrows its first block: on average over the rounds in which it gets elements, it gets more than this block holds. That doesn't count if the function reserves or resizes the list in at least half of these rounds.
- It gets by with one block, but the rest of the round is light: about 10 ns for each block, or less.

The list gets no hint if it

- is given away: moved, returned, assigned as a whole, or passed to C or to a function value,
- comes out of a call, or has an allocator of its own,
- belongs to a function that calls itself, unless the list is made in a loop there.

A list that is freed on a way out, for example by a `defer` before a `return` inside a loop, counts for the loop in which the code goes on. So its hint names the place where the list could live instead: before that loop, or outside of the function.

What a called function does with a `*[..]T` counts as if it stood at the call. A `push_all` or an `extend` with a constant length adds that many elements, and makes the first block as large as that. Any other one, and a `print`, counts as half a first block, so the third one in a round makes the list grow.

**A literal gets a hint** when its list isn't freed in the function, since then it is kept or lost. There is no such hint when the program sets its own `context.allocator`: then it has decided where such memory goes.

**How often code runs** comes from the same estimates or run counts as for `@soa`. The rule takes 15 ns for a round in which a list outgrows its first block, 3 ns for one with a single block, and 6 ns for a literal. It subtracts 1 ns for every round, because an emptied list stays in memory and not in registers. Places that run fewer than 64 times are never named. Without run counts, a place is named if it costs a tenth of its loop's estimated time; with `--run`, if it costs about 1% of the whole run. At most ten are shown, the most expensive first, after the hints for `@soa`.

## 4. How good the hints are

The measure is random programs in pairs: in one form the list is made anew in each round, in the other one it is kept, or the literal is an array. GCC and clang built both with `--release-fast`, and the gain is the geometric mean of the two. These 240 pairs weren't used to set the rule:

| | Hints | At least 10% faster | 3 to 10% | Less | On average | Without a hint | Of these, at least 10% faster |
| --- | --- | --- | --- | --- | --- | --- | --- |
| from estimates | 181 | 128 | 25 | 28 | 1.57 times as fast | 59 | 9 |
| from run counts | 175 | 128 | 22 | 25 | 1.60 times as fast | 65 | 9 |

Most of the hints that gain less stand in rounds of about 1,000 ns, where the change saves up to 2.7%. In ten light rounds the processor hides the allocation behind square roots. Estimates miss many lists that only `print` fills, since they take the library's printing code for more work than it is; run counts find them.

## 5. What the hints don't see

- Lists that are members of a struct or variables at the top level, and lists that a called function frees.
- A function that makes a list and returns it, and its caller that frees it in every round. The cure would be a parameter that the function fills.
- Lists that a recursive function fills.
- How many elements a `push_all` or an `extend` adds if its length isn't constant, and whether a `reserve` asks for enough room.

The number behind "up to" counts the rounds in which the list could grow: a round whose inner loop finds nothing counts too.

## 6. What others do

- Unity's manual gives the same two changes for C#: "you can hoist this `List` out of the method and into the containing class and clear and reuse it each time, so that your code doesn't need to allocate a new `List` each frame" ([Pooling and reusing objects](https://docs.unity.com/en-us/engine/6000.7/manual/analysis/performance-memory/managed-memory/optimizing-code-managed-memory/reusable-code)).
- The Rust Performance Book calls it a "workhorse" collection, declared outside the loop and cleared in it, and names the price: it obscures "the fact that each iteration's usage of the `Vec` is unrelated to the others" ([Reusing Collections](https://nnethercote.github.io/perf-book/heap-allocations.html#reusing-collections)).
- .NET's analyzer names constant arrays that are passed as arguments, and asks for a static field instead ([CA1861](https://learn.microsoft.com/en-us/dotnet/fundamentals/code-analysis/quality-rules/ca1861)). Clippy names a `vec![…]` that could be an array ([useless_vec](https://github.com/rust-lang/rust-clippy/blob/master/clippy_lints/src/useless_vec.rs)). Go's [prealloc](https://github.com/alexkohler/prealloc) and clang-tidy's [performance-inefficient-vector-operation](https://clang.llvm.org/extra/clang-tidy/checks/performance/inefficient-vector-operation.html) ask for reserved room before a loop that pushes. None of them asks whether the code runs often.
- Rider marks code that Unity calls in every frame as performance critical, together with everything that such code calls, and highlights known expensive calls in it ([JetBrains](https://github.com/JetBrains/resharper-unity/wiki/Performance-critical-context-and-costly-methods)).
