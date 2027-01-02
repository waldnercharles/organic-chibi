# A plan for chibi's own optimizing backend

Written 2027-01-02. Waits for the owner (section 6). The backend itself is decided ([decisions.md](../decisions.md), 2026-11-25 and 2026-11-27): it builds releases without a C compiler, and it recompiles hot functions while a debug build runs. [optimizing-backends.md](optimizing-backends.md) compares existing backends, and [optimizer-from-lowir.md](optimizer-from-lowir.md) ranks the passes of cppgm's LowIR. This sheet adds measurements on today's compiler, a trial of the first half, a design and an order of steps.

**How it was measured.** One core of a Ryzen 9 9900X, GCC 16.2, clang 22. "The compiler" is chibi's own source, 104,000 lines: checking it, or all four phases (reading, checking, IR, machine code) over the 200 corpus files. "The 22 programs" are loops as a game has them, such as particles, skinning, sorting and path finding, each with plain lists and with `@soa`. Percentages compare cycles and vary by 1 to 2%.

## Summary

- **A release build of the compiler spends 32 s in GCC or 19 s in clang, after 0.06 s in chibi.** `chibi run` starts the same program in 0.04 s, but its code then takes 3.3 times as long as the release build. The 22 programs take 1.6 times as long as with GCC `-O2`, and 2.7 times with `@soa`.
- **Inlining is worth 40%, and no other group of GCC's passes more than 7%.** Eight of the 17 groups reach 1.11 times GCC's time.
- **The first half of the backend needs one pass over each function.** A throwaway trial of 2,700 lines of chibi inlines functions, and turns locals and fields into values that are computed only once. It builds the graphs of the whole compiler in 44 ms. GCC's own passes for reusing values find nothing more behind it.
- **The second half, registers and instructions, decides what `chibi run` gains.** Fed back into the one-pass backend, the trial's code runs 14% slower than today's, because that backend has registers for only a few locals.
- **Recommendation:** seven steps, about 20,000 lines. The first one runs in front of today's backends. Hot functions under `chibi run` come third, before loops, vectors, arm64 and object files.

## 1. What GCC's passes are worth

For the compiler, over all four phases, the time against GCC `-O2` (about 1,160 cycles per line):

| Group of passes | Turned off alone | Added one after the other, the best first |
| --- | --- | --- |
| none of the 17 | | +126% |
| `switch` as tables | +0.5% | +104% |
| inlining | +39.9% | +79% |
| dead code | +5.4% | +54% |
| registers: joining copies, saving around calls | +6.0% | +44% |
| order of the code | +6.1% | +36% |
| facts about called functions | +2.8% | +35% |
| folding | +7.3% | +21% |
| reusing values | +2.1% | +11% |
| the other nine | at most +3.5% each | +0.5% |

LowIR's passes, turned off one at a time on the compiler, also put inlining first (57% more instructions). Splitting structs (24%), simplifying values (13%), jump threading (12.5%) and forwarding stores to loads (9.8%) follow.

For the 22 programs the ranking differs. The numbers are the geometric mean of the time against GCC `-O2`, with the slowest program in brackets:

| | Plain lists | `@soa` |
| --- | --- | --- |
| GCC without vectors | 1.08 (1.7) | 1.35 (4.3) |
| GCC without its loop passes | 1.13 (1.9) | 1.38 (4.6) |
| GCC without inlining | 1.00 (1.2) | 1.00 (1.1) |
| GCC without scheduling | 0.99 (1.2) | 1.01 (1.2) |
| clang `-O2` | 0.96 (2.8) | 0.97 (3.1) |
| `chibi run` | 1.58 (3.5) | 2.66 (13.7) |

- **Vectors matter for `@soa`.** Without them, those programs take a third longer.
- **Run-time checks cost little.** With GCC, the 22 programs take 2% longer with them, and 4% with `@soa`.

## 2. The trial

It goes through a function once, turns it into a graph of values (section 3), and then writes the graph back as ordinary IR. So both of today's backends can run the result. GCC also shows what the trial misses: that is whatever GCC's own passes still gain behind it.

**It is right.** The compiler, sent through the trial, writes the same C for itself as before: built by clang, and under `chibi run`, with and without inlining. Of 499 saved test programs that can be compared, 496 behave the same. Two need an adapter for C callbacks that the trial loses, and one prints its own timings.

**It is fast.** With inlining, the compiler has 1.0 million IR operations. Building the graphs takes 30 ms, and dropping what nobody uses 14 ms.

**What it replaces.** "GCC reduced" is `-O2` without inlining, value reuse, jump threading, value ranges, loop passes, facts about called functions and sinking. It keeps folding, dead code, vectors, registers and the order of the code.

| Time against GCC `-O2` | The compiler | 22 programs, plain | `@soa` |
| --- | --- | --- | --- |
| GCC reduced | +56.7% | 1.19 | 1.47 |
| the trial, then GCC reduced | +22.7% | 1.16 | 1.42 |
| … and GCC's jump threading | +15.9% | 1.11 | 1.38 |
| … and GCC's value reuse too | +15.8% | | |
| … and GCC's loop passes instead | | 1.00 | 1.27 |
| … everything but GCC's inlining | +13.4% | | |
| the trial, then the whole of `-O2` | −0.1% | 0.94 | 0.99 |
| clang `-O2` | −6.3% | 0.96 | 0.97 |
| the trial, then clang `-O2` | −6.2% | 0.91 | 0.97 |

What it taught:

- **Structs need as much care as locals.** In `ops.push(IrOp.{ kind, type, a, b })`, the struct is built, copied into the parameter and read field by field. The first version didn't look through that copy, and GCC still removed 8% of the instructions behind it. Now each field of a local struct is a value of its own.
- **One function can hold most of the loss.** The lexer copied its 64-byte blocks whole three or four times, and a struct that only a slow path takes by value stayed in memory for the fast path too. Both together cost 8% of the time of all four phases. Now a block is one vector value, and the struct is written out only for that call.
- **What is left is the choice of what to inline.** All of GCC's other passes together gain 2.5 points behind the trial. A simple rule gets close: with "functions of up to N operations", and GCC's other passes on, the compiler takes 22% longer than with GCC's choices at N = 16, 11% at 48 and 8% at 64, where the code grows by 4%. Counts from a real run show how much a better choice could save: 5% more code, in the right places, removes 88% of all calls.
- **The one-pass backend can't use it.** Each value gets a local of its own, and there are registers for only a few of them. The compiler's code under `chibi run` takes 173 ms in place of 152 ms. Inlining alone saves 6 to 14% there, but makes the start up to 70% slower.

## 3. The design

### One graph for each function

```
fn total(foes: []Foe, least: int) -> int {
    sum := 0
    for &foe in foes {
        if foe.hp > least { sum += foe.hp } else { foe.hp = least }
    }
    return sum
}
```

The IR describes this with operations on locals, inside of `loop` and `if`. The graph keeps those blocks, but its operations name values. A local that changes from round to round becomes a parameter of the loop, and one that differs between two ways to the same place becomes a parameter of that place:

```
start(foes, len, least)
    round(0, 0)

round(sum, i)
    if i < len then body() else return sum

body()
    foe = index foes, i
    hp = load foe.hp
    if hp > least then add() else raise()

add()
    next(sum + hp)

raise()
    store foe.hp, least
    next(sum)

next(sum2)
    round(sum2, i + 1)
```

`foe.hp` is loaded once, because nothing writes to it in between. Operations without an effect, such as `index` or `+%`, aren't tied to a place. Loads, stores, calls and checks stay in theirs.

### One pass forward

The IR's blocks are nested as in the source. When the pass reaches an operation, it knows every way that leads there, and for a loop it can read ahead which locals change in it. So it needs no search for loops and no second step that finds where values meet. While it builds the graph, it

- replaces locals, and fields of local structs, by their values,
- folds constants, and gives equal operations one value,
- reuses a load until something could have changed that memory. The rules are those of today's loop pass: a store to `foe.hp` doesn't change `foe.x`,
- drops checks that an earlier check or a condition already decides,
- moves values in front of the loops that don't change them,
- sends a way straight to its arm if it already knows the condition. After inlining, a condition such as `is_constant(o) and o.type == .bool` is often known to be `false` on one way, and is tested right behind it. The trial leaves this to GCC, which gains 7 points with it on the compiler.

Inlining comes before, on the IR, called functions before their callers: `@inline` always, else functions of up to 48 to 64 operations. `chibi hints` already estimates how often code runs, and `chibi run` can count it, so either can improve the choice later.

### Machine code

1. **Instructions, from the end of each block to its start.** A load, an address or a comparison that is used once becomes part of the instruction that uses it, and what nobody uses never gets written.
2. **Registers in two steps.** The first one decides which values stay in registers. Where too many are alive, the one whose next use is farthest away goes to memory, and a loop keeps those that it uses. The second one walks through the code once and assigns registers. It can't run out of them any more.
3. **Order.** Failed checks and calls of `@cold` functions stand behind the function, loops test at their end, and registers are saved only on the ways that need them.

The encoder, the calling convention, trap reports and line tables are those of the one-pass backend, so the two kinds of code can call each other.

For `total`, the one-pass backend runs 13 instructions in a round that adds to the sum, and GCC 9. The design should reach 8:

```
next:   mov  rdx, [rax]      foe.hp
        cmp  rdx, rcx        least
        jle  raise
        add  rdi, rdx
        jo   overflow
step:   add  rax, 16         the next foe
        cmp  rax, r8
        jne  next
        ...
raise:  mov  [rax], rcx
        jmp  step
```

### What else was considered

| Question | Here | Instead | Why |
| --- | --- | --- | --- |
| What has a fixed place | loads, stores, calls, checks | nothing ("sea of nodes") | V8 went back to blocks, and its compile time halved ([V8](https://v8.dev/blog/leaving-the-sea-of-nodes)) |
| When code is simplified | once, while the graph is built | all equal forms are kept, and the best is chosen at the end | in Cranelift, that choice makes the code 0.1% faster ([Fallin](https://cfallin.org/blog/2026/04/09/aegraph/)) |
| Registers | first what stays, then which one | in order of the code, by colouring, or with backtracking | against a good allocator that goes in order, 54.5% fewer reloads at a similar speed ([Braun and Hack](https://pp.ipd.kit.edu/uploads/publikationen/braun09cc.pdf)). With backtracking, registers take most of Cranelift's compile time ([Fallin](https://cfallin.org/blog/2022/06/09/cranelift-regalloc2/)). QBE works in the same two steps, in 485 and 687 lines ([spill.c](https://github.com/8l/qbe/blob/master/spill.c), [rega.c](https://github.com/8l/qbe/blob/master/rega.c)) |
| Where to inline | only in this backend | also in the one-pass backend | section 2 |

## 4. The steps

| | Step | What it brings | Lines, estimated |
| --- | --- | --- | --- |
| 1 | Inlining and the graph, written back as IR in front of GCC or clang | in the trial, 5 to 6% less time for the 22 programs with plain lists, at most 1% less with `@soa`, and no change for the compiler | 4,000 |
| 2 | x86-64 machine code from the graph, run in memory | a flag of `chibi run` for optimized code, ready in under 1 s for the compiler | 5,000 |
| 3 | `chibi run` counts calls, and swaps in this code for hot functions | a debug build of the game near release speed | 1,500 |
| 4 | Loops: addresses that move along, fewer bounds checks | plain loops as fast as GCC's | 1,500 |
| 5 | Vectors for simple loops, those for which `chibi hints` names `@soa` | the speed that `@soa` is for | 2,500 |
| 6 | arm64 | the same on Apple's machines | 4,000 |
| 7 | Object files, then `chibi build` without a C compiler | no C compiler for chibi's own code | 1,500 |

- **Step 1 ships only if it slows no program down.** In the trial, one program with `@soa` took 1.57 times as long, because GCC made vector code for three of its loops in place of five. GCC itself needs 2% more time, and clang 4%.
- **Speed to aim for.** After step 2 the compiler should take at most 1.35 times as long as with GCC `-O2`, and after step 4 at most 1.2. The decision of 2026-11-27 expects 0.95 of clang's speed in the end. LowIR needs 138,000 lines for that, so the last part is where the size grows, and each pass has to earn its place on the compiler and the 22 programs.
- **Tests from the first day.** A debug build of the compiler checks the graph after each pass. Because the graph can be written back as IR, every program with known results, the random programs and the compiler itself run through it on both of today's backends before the first machine code exists. Later the new backend is one more column in the same tests.
- **Left out at first:** scheduling (1.9% on the compiler, nothing in the 22 programs), unrolling, counts from earlier runs, Windows, and a debugger's view into optimized functions. A function with a breakpoint goes back to its one-pass code, as decided.
- **A cost that stays:** each new IR operation then needs code in the one-pass backend, the C writer and this backend.

## 5. Rules the trial found

- A function that reads `context` can't move into one that sets its own.
- `assert(false)` ends a way, also after inlining.
- `list[k] = f()` has to compute `f()` before the address. Written the other way round, the element belongs to the old memory if `f` makes the list grow. The trial's own source had this mistake twice, which is what the open question on `scores[0] = make()` is about.
- A constant that appears through inlining still needs its bounds check.

## 6. Questions for the owner

1. **When does it start?** The roadmap puts it after the tests in chibi and after `translate/`. I recommend to start step 1 while the questions on the tests are open. It needs none of the answers, and its tests are the programs that exist.
2. **When does it replace the C compiler in `chibi build`?** I recommend: once it is within 10% of GCC `-O2` on the compiler and on the 22 programs, and no program takes more than 1.5 times as long. Until then a flag chooses it, and the C way stays available after that. The other choice is to switch as soon as it is right, for builds that take a second and programs that take up to a third longer.

## 7. Not verified

- The speed of the second half. The trial ran on GCC's instruction choice and registers, so section 4's numbers for it are targets.
- The line counts, which I derived from today's one-pass backend (8,800 lines for x86-64, 13,900 for both machines), from QBE (16,000) and from MIR (28,000).
- arm64, where nothing was measured.
