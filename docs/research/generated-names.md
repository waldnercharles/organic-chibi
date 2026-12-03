# Waiting for generated names

Written 2026-12-02, as the first step of compile-time code on the roadmap, for the owner's review. On 2026-11-25 the owner chose that compile-time code may generate any declaration (option B4 of [comptime-generics-reflection.md](comptime-generics-reflection.md) 7.2), so a generated name can come from data, and the checker can't know every name before it starts. A lookup that misses waits until every generator that could declare the name has run, and a name is reported as undeclared only when nothing is left to run. On 2026-11-26 the owner chose that a top-level `$if` may declare names, registered with their condition. Both rows ask for the checker's design for this wait before compile-time code is built, and the row on a program that watches the compiler (option N) asks that the design cover it too. This note gives that design.

Inserted code is placed by a `$` whose value is code, and `parse(text)` turns text into code (owner, 2026-12-03). This note, written before that, writes it `$insert(text)`. `$code` and placing code were built 2026-12-03 (roadmap, compile-time code): every `$` statement at the top level is now a generator that a lookup which misses runs, as W1 runs a pending `$for`.

Sources:
- rustc: the [rustc dev guide](https://rustc-dev-guide.rust-lang.org/macro-expansion.html), "Expansion and AST Integration" and "Error Recovery", and the [Name Resolution](https://rustc-dev-guide.rust-lang.org/name-resolution.html) chapter, "Overall strategy" and "Scopes and ribs".
- Swift: [SE-0389](https://github.com/swiftlang/swift-evolution/blob/de9bd49899f3386e63c7c2c88d8d73ed9d22ef38/proposals/0389-attached-macros.md), L509, L595 and L623.
- D: dmd 2.114's `dsymbolsem.d`, as cited in [comptime-generics-reflection.md](comptime-generics-reflection.md) section 3.4.
- Jai: community sources only, as cited in [comptime-generics-reflection.md](comptime-generics-reflection.md) section 3.2. Everything about Jai below is UNVERIFIED.

## 1. Where a lookup can wait

A lookup waits only where a generator could still add the name it wants. That narrows the problem to one kind of scope.

- **Function bodies never wait.** A local is visible only after its declaration, so inserted code, `$if` and `$for` inside a body expand where the checker's walk reaches them. A name that isn't declared by then is an error, as it is today.
- **Members never wait.** A struct's layout needs every field, and an enum's values need every member. So the phase that lays out a struct or numbers an enum runs every generator in its body first. A member lookup needs that phase anyway, and finds the scope complete.
- **The package scope waits.** Its declarations are order-free, so a function may use a name that a generator further down the file, or in another file of the package, declares. A lookup that misses here can be wrong only while the package has a generator that hasn't run.

Methods would add order-free names to a type (the 2026-11-09 row), and generic instances add names on demand. Both live in the package scope or behave like it, so the design below covers them.

Two kinds of generator reach the package scope:

| Kind | Example | Names known before it runs? |
|---|---|---|
| A branch of a top-level `$if` or `$switch` | `$if target_os == .windows { const SEP := '\\' }` | Yes: the declaration pass registers them, tagged with the condition (the 2026-11-26 row) |
| Inserted code at the top level, and a top-level `$for` | `$insert(getters("Point", .["x", "y"]))` | No: they come from data, so any name may appear |

A program that watches the compiler (option N) is a third kind, covered in section 5.

## 2. What other compilers do

- **rustc** interleaves macro expansion with the resolution of imports and macro names, in a loop (`fully_expand_fragment`). Each round resolves imports "as much as possible", queues macro calls, and expands each one it can resolve; one it can't is put "back in the queue". "If we make no progress in an iteration we have reached a compilation error." A name is absent from a module only when the module has "no unexpanded macros and no unresolved glob imports". Ordinary names are resolved later, once, "since no new names can be added". rustc can split the work that way because a macro is a separate program, which the compiler doesn't check as part of the crate.
- **Swift** makes an attached macro list the names it adds: exact names, prefixes, or "arbitrary". A lookup "expands only the macros that could produce the name it wants" (L509), and macros on top-level declarations may not use "arbitrary" names, "because that invites cycles" (L595). Every expansion sees the original declaration, so the order of expansion doesn't change the result (L623).
- **D** adds a string mixin's declarations to the symbol table only when the mixin itself is analyzed, and expands a declaration-level `static foreach` once, lazily, with a guard against cycles. Both run on demand, as chibi's `need` does for a declaration.
- **Zig** has no generated names: `@Type` rejects declarations, and `usingnamespace` was removed in 0.15. Every name in a Zig program is in its source.
- **Jai** (UNVERIFIED) reportedly sets a declaration that uses an unknown name aside, checks "all it can", tells the metaprogram with the `TYPECHECKED_ALL_WE_CAN` phase, and reports the remaining names only if the metaprogram adds nothing. `#placeholder X;` declares a name that the metaprogram will define later.

What chibi takes:
- rustc's rule for when a name is absent: none of the scope's generators is left to run.
- Swift's idea that a lookup runs only the generators that could produce its name, as an optional hint (section 4.7).
- D's on-demand expansion with a cycle guard.
- Jai's `#placeholder` and its last phase, for the watching program only (section 5).

What chibi can't take: rustc's split, which resolves every macro before any other name. A chibi generator is chibi code. It is checked and run by the compiler, and it may call functions that use generated names, so generating and checking must interleave.

## 3. How a lookup that misses waits

The checker runs on one thread today. It checks a declaration's phase on demand with `need`, which marks the declaration busy while its phase is checked. Finding a busy declaration on the way is a cycle, reported with its chain. On many threads, the 2026-11-12 row turns each phase into a claim taken with a compare-and-swap, and a thread that finds another thread's claim waits for it.

- **W1. Run the generators on demand.** A generator is a declaration with one more phase, *run*. A lookup that misses in the package scope runs each of the package's generators that hasn't run, in source order, as `need` runs a phase, and stops as soon as the name exists. With none left, the name is unknown.
  - Pros:
    - No job is suspended or repeated.
    - It reuses `need`'s busy mark and its cycle report.
    - On many threads it is a claim like any other phase.
    - The error points at the use.
    - Code without generators pays nothing.
  - Cons:
    - A misspelled name runs all of the package's generators before it is reported. They would all run anyway, so this costs no extra work, only an earlier start.
    - A slow generator runs on the stack of the first job that misses. The second costs nothing, because the generator's results are kept.
    - It can't wait for a program that watches the compiler, because that program doesn't run to an end on demand (section 5).
- **W2. Set the job aside and try it again (Jai's way, UNVERIFIED).** A job that misses stops, its partial work is thrown away, and it goes back on the queue. When nothing else can run, every job that is still waiting reports its names.
  - Pros: it covers the watching program.
  - Cons:
    - It needs a scheduler that the single-threaded checker doesn't have.
    - Each job's side effects must be undone: its IR, diagnostics, slots, constant data and global storage.
    - Every retry repeats the job's work.
    - The order of retries must not reach the output.
- **W3. Set the job aside and resume it where it stopped.** This is W2 without the repeated work. A postorder walk keeps its position, value stack and undo list in data, so it can stop and resume ([checker-and-ir.md](checker-and-ir.md) section 3.2).
  - Cons: today a declaration needed on demand is checked in nested C calls (`need`, then `check_decl`, then `walk`), which can't be set aside. The checker's control flow would have to move into data first.
- **W4. Make every generator declare its names first (option B3, Swift's rule).** No lookup would ever wait. The owner chose B4 over this on 2026-11-25. It stays as an optional hint (section 4.7).

**Recommendation: W1 now, and W3 for what W1 can't run on demand.** W1 is the same mechanism the checker already uses for declarations, extended to one more phase. It changes the checker's lookup and nothing else. W3 comes with the watching program (section 5), the only thing a lookup may have to wait for that can't run on the spot.

**The owner's choice (2026-12-02):** "My preference I think is W3 as long as it does not incur a large cost. I'm okay with adding a TODO for it though if you think it's better to do W1 now, and then W3 later. This is a key feature of the language so I don't want to sacrifice power in this area. Handling a program that watches the compiler should be supported." So W1 is built with inserted code, and W3 is a TODO for the watching program, which must be able to add names that nothing declared in advance.

## 4. The design

### 4.1 A worked example

```chibi
$if target_os == .windows {
    const SEP := '\\'
} else {
    const SEP := '/'
}

$insert(getters("Point", .["x", "y"]))

fn length(p: Point) -> f64 {
    return sqrt(get_x(p) * get_x(p) + get_y(p) * get_y(p))
}

fn join(a: string, b: string) -> string => cat(a, SEP, b)

struct Point { x: f64, y: f64 }
```

- **The declaration pass** registers `length`, `join` and `Point` as today. It registers both `SEP`s, each tagged with its branch of the `$if`, and it registers the `$insert` as the package's one generator that hasn't run.
- **`SEP` in `join`** finds two entries, both conditional. The lookup needs the `$if`'s condition, evaluates it once, and takes the entry of the branch that holds.
- **`get_x` in `length`** misses. The package has one generator that hasn't run, so the lookup runs the `$insert`. That checks and interprets `getters`, parses the text it returns, and runs the declaration pass on the result, which registers `get_x` and `get_y`. The lookup finds `get_x`. `get_y` then finds its name at once.
- **A misspelled `get_z`** misses too. Every generator has run, so it is reported at once: "unknown name `get_z`".
- **A cycle.** If `getters` itself called `get_x`, running the `$insert` would look `get_x` up again. The only generator that could declare it is the `$insert`, which is still running, so the checker reports "`get_x` is needed by the `$insert` at a:7:1, the only generator that could declare it". The rest of the chain follows, as for a cycle between declarations today.

### 4.2 What the declaration pass records

- **Each generator becomes a declaration** of a new kind, with the phases *declared*, *running* and *done*. A top-level `$if` or `$switch` is one generator, whose run evaluates its condition. Inserted code is another, whose run produces declarations. So is a top-level `$for`, whose run copies its body once per element.
- **Names under a condition are registered at once.** A branch's declarations go into the package scope at once, each tagged with its `$if` and branch. More than one declaration may share a name if they are in different branches. `package_names[name]` keeps its first declaration, and a per-declaration link chains the rest. A nested `$if` tags its names with the inner `$if`, whose own declaration is tagged with the outer branch.
- **Unfinished generators are listed per package.** The package keeps a list of its generators whose names aren't known yet, inserted code and `$for`, in source order. A generator that runs can add declarations and more generators. New generators are appended, and appending never moves an entry, so a lookup that is walking the list sees the additions.

### 4.3 The lookup

1. **A name that is found unconditionally** is used, with `need` as today. This is the common case, and it costs what it costs now: one load from `package_names`.
2. **A name whose declarations are all conditional:** for each declaration on the chain, `need` its `$if`'s run, which evaluates the condition once. Exactly one declaration in a taken branch is the answer. More than one is a duplicate. None goes on to step 3.
3. **A name that isn't found:** run each unfinished generator in source order, and look the name up again from step 1 after each one. Skip a generator that is busy, because it is running further up this thread's stack. If the name is still missing after the others and a busy generator remains, it is the only one that could have declared the name, so the error names it, as in the cycle above.
4. **Nothing left to run:** report "unknown name `x`". If a branch that wasn't taken declares the name, add the condition, as the 2026-11-26 row asks: "`x` is declared only under the `$if` at a:3:1, whose condition is false".

**Builtins never wait.** A lookup that misses in the package and names a builtin, such as `assert`, `target_os` or an imported package's name, takes the builtin at once. Otherwise every generator whose code calls `assert` would look `assert` up, find itself the only generator left, and report a false cycle. In exchange, a generator may not declare a builtin's name, which is reported as reserved, as a builtin type name is today. Otherwise a lookup that took the builtin before the generator ran would disagree with one made after. A written declaration may still use such a name, because a lookup finds it in step 1, before it reaches the builtins.

### 4.4 Cycles

A cycle that goes through a generator is the same as one between declarations. The generator is busy while it runs, and a lookup that has to run a busy generator follows the busy chain to report it. Two shapes are new:
- **A generator that needs a name that only it declares**, as in section 4.1.
- **A condition that depends on a name that its own branch declares**, which the 2026-11-26 row calls a cycle and asks to report with the chain of names.

### 4.5 Determinism

The output must not depend on which job ran a generator first (hypothesis C5).
- **Declarations and errors.** Every generator runs before checking ends (section 4.6), so the set of declarations doesn't depend on the order of lookups. A lookup that misses runs every generator that hasn't run before it reports anything, so no lookup can see a name as missing that another order would have found. A generator that declares a name already in the scope is a duplicate, whichever came first, and the error points at the later one in source order.
- **Generators that list declarations.** A generator that reads compiler state by name pulls in only what it names, through lookups. One that lists every declaration in the package, such as one that collects every function marked as a test, would see a different list depending on what had run. Listing all declarations therefore waits until every generator has run, which is the watching program's last phase (section 5). Reflection, a later step, has to keep this rule.
- **Step budgets.** As section 3.3 of [checker-and-ir.md](checker-and-ir.md) asks, a generator's step budget belongs to the generator, never to the lookup that ran it.

### 4.6 The end of checking

After the last body is checked, the checker runs every generator that hasn't run, then checks what they declared. A generator may declare an `export fn`, or one that only other generated code calls, and its compile-time asserts must run. This repeats until no generator is left. So every generator runs exactly once, whether or not anything looked its names up.

### 4.7 Cost

- **Code without generators pays nothing.** The package's list of unfinished generators is empty, so a miss is reported at once, as today.
- **A lookup that finds its name pays nothing new.** It is still one load. A conditional name adds one check that its `$if` has run.
- **A miss with generators left runs them.** That work happens once in the whole compile, not once per lookup.
- **An optional hint, later.** A generator may list the names it adds, as Swift's macros do, and a miss then skips generators that can't produce its name (L509). In chibi every generator runs once in any case (section 4.6), so the hint would only delay work, not save it. It can wait until a measurement shows that misses start generators too early, for example by making a body wait on a slow one.

### 4.8 On many threads

Running a generator is a phase claimed like any other (the 2026-11-12 row). A thread that misses claims each unfinished generator or waits for the thread that holds it, and a claim found further up its own stack is a cycle. A generator adds its declarations to `package_names` with the atomic pushes that section 2.2 of [checker-and-ir.md](checker-and-ir.md) already plans for the declaration pass. A lookup that waited reads the scope again after the generator's phase is published, with acquire ordering.

## 5. A program that watches the compiler

Option N lets a program receive the compiler's messages and add code, as Jai's metaprogram does. It doesn't run to an end on demand, so W1 can't wait for it. It is built with the build program, after compile-time code and the C tests, but the design must leave room for it now.

- **N1. `#placeholder`, as in Jai (UNVERIFIED).** A name that the watching program will define is declared as a placeholder, such as `$placeholder Settings`. A lookup that finds a placeholder waits for the watching program's answer, as a conditional name waits for its `$if`. Names the program adds that nothing else names need no placeholder.
  - Pros: W1 stays the only wait, and the placeholder documents where the name comes from.
  - Cons: the source has to name what the program will add.
- **N2. Set jobs aside.** While a watching program is running, a lookup that misses after W1 has found nothing sets its job aside (W2). When nothing else can run, the watching program gets the last phase and may add code. The jobs that were set aside then run again, and any name still missing is reported.
  - Pros: no placeholders.
  - Cons: everything W2 costs, in section 3.

**Decided 2026-12-02: N2, through W3 rather than W2.** A watching program may add any name, with no placeholder, so a lookup that W1 can't satisfy while such a program runs sets its job aside, and the job resumes where it stopped once the program has answered. Placeholders may still come as an optional way to document a name, as in Jai. What W3 needs:
- **A stack per suspended job.** A job keeps its C call chain intact on its own stack while it waits: a fiber with a small context switch per target, or a thread used as one. Without a watching program nothing suspends, so nothing runs on a second stack and the cost is zero.
- **The checker's per-body state per job.** The operand stack and the stacks of loops, breaks, defers, facts, tests, pairs and unread places live in the `Checker` and grow last in, first out across nested bodies. Each job gets its own, so a switch swaps a few dozen pointers and counts. The locals array, indexed by name, is shared, so a job undoes its bindings when it stops and replays them when it resumes. A body's IR builder belongs to its job.
- **Claims with owners.** A declaration's busy mark records the job that holds it. A job that needs a declaration held by a suspended job waits for it, and a cycle is a loop in what jobs wait for, as on many threads (section 4.8).
- **Deterministic results.** The IR keeps its functions in declaration order whatever order jobs finish in, and diagnostics are sorted, as section 3.3 of [checker-and-ir.md](checker-and-ir.md) asks.

## 6. What the next steps build

1. **The interpreter**, which runs what a `const` calls. A generator's run is the interpreter's work.
2. **`$if`, `$switch` and `$for`.** Inside function bodies they expand where they stand. At the top level they become generators, with names under a condition registered by the declaration pass.
3. **Inserted code.** This step adds the package's list of unfinished generators and step 3 of the lookup.
4. **Types as values**, which never wait.

## 7. Questions for the owner

Questions 1 and 2 were answered on 2026-12-02 (sections 3 and 5).

3. **Cross-package generation**, still open on sheet 7. A generator that could declare names in another package would make that package's lookups wait on it, and its cached results depend on it. Recommendation: a generator declares only into its own package.
