# The first arm64 backend

`src/jit/jit.chibi`, with the arm64 parts in `src/jit/arm64/` (the C `src/jit.c` and `src/jit/arm64_*.h` until the switch on 2026-11-30, and `src/arm64.c` until step 3x.1), compiles the step-2 IR to arm64 machine code in one pass, writing straight into executable memory. The owner moved this ahead of checker step 3 on 2026-11-14 ([decisions.md](../../docs/decisions.md), Compiler). This experiment measures what it costs, from source text to machine code, on the corpus from [check-bodies](../check-bodies/README.md).

`make run` generates the corpus, then runs the four phases 11 times and reports the median of each:
1. lexing and parsing;
2. checking;
3. code generation;
4. all four together.

`make output` times the generated code against clang. Since step 3x.7.4 x86-64 hosts use the x86-64 backend by default, so the bench and `make codehash` build the compiler's library with the arm64 files to keep measuring and hashing arm64's code on any host; the bench's library is compiled with `--release-fast`. `CHIBI_BENCH_JIT_FLAGS=1` makes the bench compile with `JIT_DEBUGGER`, which writes and registers the debugger's object (step 3x.3.1). `make codehash` writes a hash of the code and data of 18,370 compilations, in both calling conventions, to `build/codehash.txt`, so a change to the backend can show that it leaves the code unchanged byte for byte; it runs under `setarch -R`, so the addresses written into the code repeat, and builds with clang, because the random programs depend on the order in which arguments are evaluated. `time-switch.sh TREE WORK [PAIRS] [RUNS]` times the C build of the compiler in TREE against its release-fast translation, as `make translated` builds it, on this corpus, with the bench from its own directory: PAIRS pairs of processes (5 by default), one of each build, which take turns run by run for RUNS runs (41), each process taking the median of its runs. It prints the median of those medians and the best, in cycles per line and ms, then IPC and instructions per line, then the spread: the slowest process's median ms over the fastest's, and last each translated run's time over the C run beside it, with the quartiles. `time-trees.sh BEFORE AFTER WORK [PAIRS] [RUNS]` times two chibi trees against each other the same way, for a change after the switch: it builds each tree's compiler from its seed and has that compiler write the tree's library with `--release-fast` and the host's backend, so a change to the C backend shows, and builds each tree's bench, and on Linux pins both processes to core 11 (`CORE` picks another). It prints each phase's median cycles per line and instructions per line, then the median of each run pair's ratio with the quartiles; the bench still calls code generation "arm64" on any host. The cycles and instructions come from `proc_pid_rusage` on macOS and from `perf_event_open` in user mode on Linux; where the machine hides the counters, they read 0 and only the ms are measured. `.github/workflows/timing.yml` runs it on GitHub's Apple silicon runner with Xcode 27 and on its arm64 Linux runner with clang 20, for each push to `claude-research` that changes the compiler, and on the Apple silicon runner again on the two commits the owner timed on the M4 Pro, 28909a4 and 2b0c6d4, and writes the tables to the run's summary. In the first run (2026-11-25), the Apple silicon runner was an M1 virtual machine with 3 cores and Apple clang 21.0.0 that hides the counters, and its slowest process took up to 1.74 times as long as its fastest; on 28909a4 its medians put the translation 5.3% above the C build, where the M4 Pro measured 5.8% more cycles. The Linux runner was a Neoverse N2 with 4 cores whose counters work, and its processes stayed within 5% of each other. The builds ran one process after the other then, and the runner's speed drifts over seconds: the second run put step 3k.29's translation 1.6% under the C build where the first put it 2.6% over, so the builds now take turns run by run. With turns, the third and fourth runs' 615 run pairs put step 3k.29's translation 1.2% and 0.8% above the C build (quartiles 0.950 to 1.074 in the fourth), 28909a4's 5.5% and 5.9% above (the M4 Pro: 5.8%) and 2b0c6d4's 1.3% above (the M4 Pro: 1.5%), so one run now resolves about half a percent of the whole compiler; single phases differ from the M4 Pro's by up to 1.7 points. The fifth run read high throughout, 3k.29 at 1.8%, 2b0c6d4 at 2.0% and 28909a4 at 5.5%, so a commit reads best against 2b0c6d4 in the same run, where 3k.29 sat 0.2 to 0.5 points under it. On the Linux runner 3k.29's translation took 2.3%, 2.6% and 2.3% more cycles (1.015 to 1.032), 5.3% more in arm64 code generation. The sixth run timed step 3k.30, whose lexer packs its masks as the C build's does: on the M1 its translation took 2.0% more time than the C build, beside 2b0c6d4's 1.8%, and 6.3% more in the lexer and parser, beside 2b0c6d4's 3.1%; on the Neoverse N2 it took 2.7% more cycles, and 4.1% more in the lexer and parser, where 3k.29 took 2.1%, while running 4.1% more instructions there, where 3k.29 ran 5.5% more. So 3k.30 was reverted. On 2026-11-25 the script ran on a Ryzen 9 9900X (Zen 5) with clang 22 under Fedora 44, pinned to one core with `taskset`, after e375354 taught the translator clang 22's and glibc 2.43's AST shapes: in two runs of 287 and 369 run pairs, the translation took 0.7% and 0.5% fewer cycles than the C build (quartiles 0.981 to 1.004 and 0.972 to 1.016) and ran 1.9% fewer instructions, 2.4% fewer in the lexer and parser and 3.7% fewer in arm64 code generation, where its IPC was lower, 2.14 against 2.22, so its cycles there were the same. The translation is one C file and compiles without LTO: on macOS, LTO drops the functions that the C's asm labels name. `dump.c` compiles one `.chibi` file and prints each function's machine code as bytes for `llvm-mc --disassemble -triple=aarch64`.

## What the backend does

- **Locals** live in registers when they are used enough, chosen by use counts before the function is emitted (2026-11-15):
  - The checker counts each load and store of a local, weighted ×8 for each enclosing loop, and counts each function's calls.
  - In a function without calls, parameters stay in their argument registers, and other locals take the free `x0`–`x7` and `v0`–`v7`, then `x19`–`x28` and `d8`–`d15`.
  - In a function with calls, locals used at least twice take `x19`–`x28` and `d8`–`d15`, which calls preserve.
  - When there are more such locals than registers, the heaviest win. The rest live in stack slots at fixed offsets from `sp`, grouped by size, and locals never used get no slot.
  - Parameters of 32 bits or less are zero- or sign-extended on entry, because C callers may leave the upper bits set.
- **Loads of a register-held local** make no copy: the value names the local's register. A store to the local while such a value is still live copies the value out first. The checker never emits that order today; one test makes it by reordering IR.
- **Pointers** (step 3d.1, 2026-11-19): a local whose address is taken stays in its stack slot for the whole function, and `&x` is one `add` from `sp` (two beyond 4 KB). `p.*` loads and stores with the pointee's size and sign.
- **Arrays** (step 3d.2, 2026-11-19) live in the frame after the scalar slots, largest alignment first, and never in registers. `index` with a constant is one `add`; otherwise the index is sign- or zero-extended, compared unsigned with the length, and scaled with `add ..., lsl #k`, or with `madd` when the element size is not a power of two. A failed bounds check is `brk #6`. `copy` and `zero` are unrolled up to 64 bytes with `q` registers and `stp xzr`, and loop over 32-byte chunks beyond that.
- **Structs** (step 3d.4, 2026-11-19) live in the frame as arrays do, with C's layout. `field` adds the field's offset to the struct's address with one `add`; folding it into the load or store that follows is not done yet. `copy` and `zero` work on structs as on arrays.
- **Slices** (step 3d.3, 2026-11-19) are two values, a pointer and a length, each in its own register, and a slice local is two slots that can each be pinned to a register. A slice parameter takes two integer argument registers, and a slice result comes back in `x0` and `x1`, as C passes a 16-byte `struct { T *ptr; int64_t len; }`. `index-len` compares the index with the length, unsigned. `slice` compares `hi` with the length and `lo` with `hi`, unsigned, and skips a compare whose two sides are constants or whose lower side is 0. A failed check is `brk #6`. When the result goes straight into a local or a return, each half is computed into that register, unless a live value still names it.
- **Stack probes:** a frame of 4 KB or more is reserved one page at a time by a stub after the traps, which stores zero at each new page, so a large frame cannot step over the guard page. The prologue branches to the stub and the stub branches back. A frame of 16 MB or more is an error.
- **Values** each get a register when they are made, and free it at their one use. Integer values use `x9`–`x15` and floats `v16`–`v28`. When none is free, the oldest value is spilled to the stack, because it will be used last. A value about to be stored to a register-held local, returned, or passed as the last argument of a call is computed straight into that register.
- **Calls** go through a table of function addresses at the start of the mapping, using `adrp`, `ldr` and `blr`. Replacing one entry redirects every call to that function, and a test does so while the program is loaded. Values still needed after a call move to free callee-saved registers, and are spilled only when none is left. Calling directly with `bl` instead measured the same on `fib` (7.7 against 7.8 ms), so the table stays.
- **The context** (step 3d.9, 2026-11-20) arrives in `x0`, and integer arguments start at `x1`. A function passes `x0` unchanged to a call that no call precedes in the code and no loop surrounds. Before any other call it reloads `x0` with `ldr x0, [x29, #16]`, and a function that reloads pushes a 32-byte frame record and stores `x0` there in its prologue. A function without calls uses `x0` as one more free register.
- **Calls into C** (step 3h.1, 2026-11-20) follow C's convention: no context, and integer arguments from `x0`. A C result narrower than 64 bits is put into the form chibi keeps in registers, as parameters are on entry, because C may leave the upper bits set: below 32 bits it is sign- or zero-extended to 32, and at 32 bits the upper half is cleared. The first call to an `extern fn` that the backend compiles looks its name up with `dlsym` in the running process and writes the address into the function table, so later calls and a declaration that nothing calls cost no lookup. A call into C never reloads the context, and a chibi call after one reloads it, because C doesn't keep `x0`.
- **Stack arguments** (step 3h.2, 2026-11-20) follow AAPCS64 in both directions: past 7 integer arguments after the context (8 for C) and 8 float arguments, scalars go in 8-byte slots, a struct of up to 16 bytes goes whole in slots of its size rounded up to 8, and a larger struct goes as a pointer. Once a struct or a slice doesn't fit in the registers left, the arguments of its class after it go on the stack too. The caller stores them at the bottom of its frame, below the locals, in an area whose size the checker records in each function's IR. A function with stack parameters pushes the 32-byte frame record and reads them at `x29 + 32` and up; a struct that arrives in stack memory is copied into its slot. A variadic call into C passes the arguments after `..` as named ones on Linux. `arm64_compile` takes a `Convention`: with Apple's, every variadic argument goes in an 8-byte stack slot and named stack arguments are packed at their own size and alignment.
- **Callbacks that C calls** (step 3h.3, 2026-11-21) go through an adapter for each chibi function that the program converts to an `extern fn(...)` type, written before the functions. The adapter moves the integer arguments up one register, puts the address of the program's starting context into `x0` (until 2026-12-30 a pointer that the host set), and loads the function's entry from the table, so `native_replace` reaches pointers that C already holds. Without stack arguments it jumps to the function with `br`, 6 instructions for one integer argument; with them it pushes a frame, copies the stack arguments into chibi's layout, calls and returns. A function with over 4064 bytes of stack arguments can't be a callback.
- **Exports** (step 3h.4, 2026-11-21) use the same adapters: each `export fn` gets one, the backend keeps their addresses after compiling, and `native_export` returns the address of an export by its index in the IR's callback list, where the exports come first.
- **`[*]T`** (step 3h.5, 2026-11-21) is a 64-bit integer in a register. `p[i]` and `p + n` are `index` on a `[*]T` value, which the backend leaves unchecked because it checks only an `index` on a pointer to an array, and `p[a..b]` is a `slice` whose length is the constant `INT64_MAX`. Changing a value's type to `[*]T` is an `index` by 0, which takes over the register.
- **Bit counts** (step 3i.1, 2026-11-21). `trailing_zeros` is `rbit` and `clz`, after an `orr` that sets the bit just past an 8- or 16-bit width, so a zero gives the width. `leading_zeros` is `clz`, then a `sub` of the bits a 32-bit `clz` sees above an 8- or 16-bit value. `count_ones` moves the value to `v31`, counts each byte's bits with `cnt`, adds the bytes with `addv` and moves the sum back: base arm64 has no population count in general registers. Signed 8- and 16-bit values are zero-extended first for the last two, because registers hold them sign-extended.
- **Overflow checks** (step 3i.2, 2026-11-21). A 32- or 64-bit addition or subtraction test is one `adds` or `subs` to the zero register, read as `vs` for signed types, `hs` for an unsigned addition and `lo` for an unsigned subtraction. An 8- or 16-bit one adds or subtracts in 32 bits and compares the result with its own extension. Multiplication is `smulh`, `mul` and a `cmp` against the product's sign for `int`, `umulh` and a `cmp` with 0 for `u64`, and, for narrower types, `smull` or `umull` and a `cmp` of the 64-bit product against its own extension from the type's width. The flags feed a `cset`, or an `if`'s branch directly, as a comparison's do.
- **Frames:** each function reserves 13 words before its body. When the body is done, the prologue it needs is written at the end of those words and the function's entry skips the rest. A function without calls, stack slots or callee-saved registers has no prologue. Every `return` jumps to one shared epilogue.
- **Comparisons** that feed the next `if` become a compare and a conditional branch, with no `bool` in a register. `x % 2^k == 0` and `x & c == 0` become one `tst`.
- **Constants** become immediates where arm64 has them: 12-bit and shifted 12-bit for `+`, `-` and comparisons, negated as `sub` or `cmn` where the flags still mean the same, and bitmask immediates for `&`, `|` and `^`. A constant on the left of a commutative operator or a comparison moves to the right.
- **Division by a constant** uses shifts and masks for powers of two, and a multiply by a "magic number" otherwise (Hacker's Delight, chapter 10), as clang does. On the M4 Pro a magic-number division of 64-bit integers ran 1.8× the throughput of `sdiv` and cut latency from about 9 cycles to 6. Dividing by a constant other than 0 and -1 can't trap, so those checks go too.
- **Every `block`, `loop` and `if`** spills the live values first. At statement level none are live, so this costs nothing; inside an expression it keeps every value in the same place on both paths. An `if` that carries a value picks its result register when its first arm ends.
- **An `if` on a constant** emits only the arm that runs. The checker uses such an `if` to type-check the right side of `false and f()` without running it.
- **Loop heads** get one `nop` and are then padded to 16 bytes; "Speed of the generated code" explains why.
- **Checks** follow the decisions.md overflow row. `+`, `-`, `*` and negation use flags or a range check. Division checks for a zero divisor and for the most negative value divided by -1, a shift checks its count, and narrowing checks the range, including float to integer and NaN. A range check on an 8-, 16- or 32-bit result, or on narrowing between integers, is one compare against the value's own extension (`cmp w0, w0, sxtb`) or one `tst`. A failed check branches to `brk #kind` at the end of the function, so a debugger or signal handler can read which check failed.

**Limits:**
- arm64 only;
- a local keeps one register for the whole function, so a function with more hot locals than registers keeps the lighter ones in memory even where they are hot;
- values are integers, floats, `bool`, enums, pointers, structs, and arrays and slices of those. An optional or error union is rejected with an error, and so is a struct or array passed or returned by value. A slice argument counts as two integer arguments.

## Prediction and result

Predicted before building ([checker-and-ir.md](../../docs/research/checker-and-ir.md) section 8, step 2b):
- about 40 cycles per IR instruction (25–60);
- about 3 arm64 instructions per IR instruction;
- about 670 cycles per line for all four phases, 6 million lines per second.

| Version | Cycles per IR instruction | Instructions per IR instruction | IPC | Code generation, M lines/s | All four, cycles per line | All four, M lines/s |
|---|---|---|---|---|---|---|
| First version | 70.6–73.8 | 208 | 2.82 | 13.5–14.1 | 757 | 5.25 |
| Type facts from a table, register tracking by bit masks | 52.9–56.2 | 135 | 2.4–2.6 | 17.8–18.7 | 683–685 | 5.8–5.9 |
| Loop heads padded, arms of constant `if`s skipped, review fixes (2026-11-15) | 51.7 | 129 | 2.5 | 19.9 | 653 | 6.3 |
| Locals in registers, constant division, immediates (2026-11-15) | 55.5–57.2 | 140–143 | 2.5–2.6 | 17.1–18.5 | 667–692 | 5.7–6.1 |

The last version emits 3,506,602 arm64 instructions for the same IR, 1.26 for each IR instruction, 22% fewer than before. Code generation costs 7–10% more: choosing registers and tracking which values name a local's register cost more than the loads and stores they remove. The first cut cost 33% more; a profile found two causes:
- Picking registers searched all the function's locals once per register. It now assigns them in one pass when they fit, and otherwise keeps the heaviest in one pass.
- Removing a value from the list of values that name a local's register searched the list from the front. The independent review below found this quadratic; it now takes constant time.

The first two versions emit the same 4,521,042 arm64 instructions for 2,790,514 IR instructions, 1.62 each. That is fewer than predicted, because loads, stores and comparisons fused with branches take one instruction each.

Breakdown of the second version, per line:

| Phase | Cycles per line | M lines per second |
|---|---|---|
| Lexing and parsing | 204–210 | 18.8–19.5 |
| Checking | 255–258 | 15.3–15.7 |
| arm64 code generation | 213–226 | 17.8–18.7 |
| All four | 683–685 | 5.8–5.9 |

At 1M lines per second, one core has about 4,000 cycles per line. These four phases use 17% of that.

## Why the first version missed

The first version ran 208 instructions per IR instruction to write 1.6. A profile with inlining off showed overhead, not code generation:
- **Saving registers before each call** walked all 64 register slots. It now walks only the occupied registers, from bit masks.
- **Every type question** (is it a float, how wide, is it signed) took three dependent loads through the checker's type tables, several times per operand. One byte of facts per type, built once per compile, replaced them. Each value also records its byte when it gets a register.
- **Frame layout** made four passes over the slots; it now makes two.
- **Each write of an instruction** stored and reloaded the output position, because C lets a `u32` store change a `u32` field. The position is now a pointer.

**What remains:**
- Page faults cost about 3 of the 37 ms: 1,114 first touches of 16 KB pages, at 2.3–2.8 µs each for JIT memory, against 1.0–1.7 µs for ordinary memory.
- Flushing the instruction cache and unmapping cost about 4%.
- The rest is the dispatch on each IR instruction's kind and type, at an IPC of about 2.5. Every IR instruction pays for at least one hard-to-predict branch.

## Speed of the generated code

`make output` compiles four functions with the backend and times them against the same functions compiled by clang at `-O0` and `-O2` (`reference.c`):
- `fib(32)`, recursive;
- `sum(100000000)`, a checked addition in a loop;
- `collatz(300000)`, which counts steps with `%`, `/` and `*`;
- `primes(2000000)`, trial division.

The C versions don't check for overflow, except in `sum`. Best of 3 runs, in ms, with the range over three sessions (2026-11-15):

| Function | chibi, locals in memory | chibi, locals in registers | clang -O0 | clang -O2 | now / -O0 | now / -O2 |
|---|---|---|---|---|---|---|
| fib | 8.0 | 6.9–7.0 | 7.7–8.2 | 3.7–3.9 | 0.86–0.91 | 1.81–1.83 |
| sum | 58.3 | 26.1–28.3 | 51.9–67.3 | 23.5–25.0 | 0.42–0.52 | 1.08–1.20 |
| collatz | 86.7 | 45.6–46.5 | 88.3–89.9 | 24.8–25.3 | 0.51–0.52 | 1.84–1.86 |
| primes | 124.0 | 112.9–116.0 | 113.1–113.7 | 107.5–110.0 | 0.99–1.02 | 1.03–1.08 |

- `sum` runs one iteration per cycle, which is the limit for a loop with one taken branch. Rotating the loop to test at the bottom would save one instruction but not that branch, so it isn't done.
- `collatz` gained most from `x % 2 == 0` becoming `tst` and `x / 2` becoming two shifts. What remains is the overflow check on `3 * x + 1` and `steps`, and clang's `-O2` branchless loop.
- `primes` spends its time in `sdiv` by a variable, as clang's code does.
- `fib` is within 10% of `-O0`; clang `-O2` turns one of the two recursive calls into a loop.

Before loop heads were padded, `collatz` took 146 ms and `primes` 270 ms. On the M4 Pro, a loop whose first instruction loads a slot that the instruction just before the loop stored ran at half speed. The cost covers the whole loop, not just its first iteration. Clang's `-O0` code avoids it by chance: it puts a `b` to the next instruction before each loop. Removing that one `b` made clang's own `primes` 2.2× slower.

The cause was found by elimination. The overflow checks, the trap stubs, the frame setup, the registers, the slot offsets and the inner loop's instructions each made no difference. Changing the instruction before the loop head did:
- Any one instruction between the store and the loop head was enough to fix it.
- So was storing a different slot last.

Alignment alone did not fix it, but helped about 10% once the store was separated. The backend now emits one `nop` before each loop head, then pads to 16 bytes. This costs 3.3% more code and no measurable compile time. Why the core behaves this way isn't known; macOS doesn't expose the counters that would show it without root.

The `and`/`or` choice was also re-timed on the backend's own code. Two loops that test `and` and `or` in conditions and assignments ran 21% and 27% faster with the `if` that carries a value than with the hidden local.

Before locals moved to registers, the remaining gap to `-O2` came mostly from locals living in stack slots: every use loaded, and every assignment stored.

## Review, 2026-11-15

An independent review ran inputs against the backend and confirmed four bugs that the tests missed. Each is now fixed, with a test that fails on the committed version:
- **A function returning `!void`.** Its `ret` has no operand, but the backend loaded "value 0" and released a stale spill slot, which a later spill reused while it was live. Non-scalar types are now rejected.
- **Pointers, optionals and slices** were cut to the byte width read from their element type's id. They are now rejected too.
- **`false and g()` with a value live across it.** The skipped arm's call marked outer values as spilled, but the stores sat in code that never runs. Constant arms are now skipped, and every block, loop and `if` spills live values on entry. The checker now also drops the skipped `g()` value, which nothing used before, so the IR keeps its rule that every value is used once.
- **Seven nested `and`/`or`** ran out of registers, because each level held its result register through both arms. The register is now chosen when the first arm ends, so nesting has no limit.

Suspected and left for step 3, where they become reachable:
- Narrow integer and `bool` results returned by C functions may have unspecified upper bits on Linux. Calls to C will extend them after the call. Built in step 3h.1.
- Frames larger than a page need stack probes, as clang emits through `___chkstk_darwin`. That arrives with arrays on the stack. Built in step 3d.2.

## Tests added on 2026-11-15

- **A differential test** compiles random well-typed programs (`test/random/program.c`) and runs each entry function on random and edge-case arguments, both natively and on a reference interpreter of the IR (`test/ir_reference.c`). Results and trap kinds must match. Each program has six helper functions at three call depths and four entry functions, with locals of every scalar type, `if`, `while`, `for`, `break`, `continue`, early `return`, every operator, conversions, masks and calls.
  - `make test` runs 150 programs. `CHIBI_DIFFERENTIAL=<count>` and `CHIBI_DIFFERENTIAL_SEED=<n>` scale it up; 1.8 million programs passed across the changes of this round.
  - Bugs planted to check it were all found: a wrong condition code, a missing overflow check on `i8` negation (after 5,000 programs), and a wrong mask in the `tst` fusion.
  - About 40% of runs finish without a trap; the rest stop at overflow (30%), range (23%), division and shift checks.
- **Constant division** runs every integer type against 54 divisors and 160 dividends each, edges included, and compares with C. It found each of three planted bugs.
- **Store while loaded** reorders the IR of a small program to store to a register-held local while an earlier load of it is live.
- **Narrow parameters** call functions taking `u32`, `u8`, `i8` and `bool` with the upper bits of the argument register set, as C callers may.

## Review, 2026-11-15, second round

An independent review of this round ran 400,000 more random programs and 2,000 from its own generator, aimed at deep nesting, many parameters and locals, frames over 32 KB and running out of callee-saved registers, with no wrong result. It checked the bitmask-immediate encoder against the architecture's decoder over every valid encoding. It confirmed two problems, now fixed with a test or a measurement:
- **Parameters of 32 bits or less kept the caller's upper bits,** which a C caller may leave set. Division by a constant reads all 64 bits, so `t(0x1_0000_0009)` with a `u32` parameter returned 1431655768 instead of 3. The first commit stored parameters to memory and reloaded them, which cleared those bits. Parameters are now extended on entry.
- **Releasing a value that names a local's register searched a list,** quadratic in the nesting of calls: 19.2 ms to generate 80,000 IR instructions of calls nested 250 deep, against 1.55 ms before. It now takes constant time, and the same input takes 1.1 ms.

It also listed code that only checker guarantees keep safe; the return hint now also checks the type, and unused results of the bitmask encoder are asserted.

## Where the compile time goes (2026-11-28)

On the Ryzen 9 9900X with clang 22, pinned to one core, the bench takes 315–330 cycles per line to lex and parse, 425–438 to check and 299–311 to generate code without debug info (402–426 with it): 1,040–1,083 in all. No function takes more than a quarter of the cycles and no source line more than about 3%. The counters (`perf stat -M PipelineL1,PipelineL2`, debug info off) put 28.5% of issue slots to work, 37.8% waiting on instruction fetch (26.6% on latency: about 75 instruction-cache misses per line, since `walk` at 34.5 KB and `emit_function` at 40 KB each outgrow the 32 KB cache), 16.2% on mispredicted branches (12.6 per line) and 15.5% on data memory.

Changes to the build, each against the same build without it, medians of alternating runs:

| Build | lex + parse | check | arm64 | all four |
|---|---|---|---|---|
| `-march=x86-64-v3` (AVX2) | −4.6% | 0% | −1.4% | −1.5% |
| `-march=x86-64-v4` (AVX-512) | −3.0% | +0.5% | −1.0% | −0.7% |
| PGO | −1.6% | −2.8% | −0.6% | −2.2% |
| PGO and `-fsplit-machine-functions` | −2.9% | −3.2% | +0.3% | −1.9% |

So neither wider vectors nor code layout moves much: the per-token, per-node and per-instruction decisions cost the cycles, not the byte scanning, and splitting the cold code out of `walk` (48 KB of it) and `emit_function` gains no more than PGO's layout alone.

Checking slows as the package grows, from 364 cycles per line for 200 functions (2 files) to 366 for 1,000, 389 for 5,000 and 425–438 for the corpus's 20,000; lexing, parsing and code generation stay flat. Each call reads the callee's name binding, declaration, function type, parameter list and members from separate arrays, one load waiting on the next.

Number literals cost about 3.5% of all four phases (`exact_parse`, `scan_number`, `exact_float`, `exact_from_float`, `mag_divmod` and `int_fits`): the corpus has 0.46 integer and 0.06 float literals per line, and each float literal converted to `f64` goes through big-number division.

With debug info, 101 cycles per line go to writing the DWARF (`symfile_write`, 56), the per-statement rows and trap sites (`next_line` 21, `place_trap_sites` 6), copying (11) and the locals' homes (`describe_locals`, 7). `write_var` built each location in a buffer and copied 32 bytes of it; it now writes the location in place: 402.1 against 406.2 cycles per line, with the same 6,524,320-byte object.

### The changes of 2026-11-28

- **The DWARF is written on another thread.** Code generation still records the rows, trap sites and homes, then hands them to a thread that writes the object and registers it with the debugger while the program starts. When a debugger is attached at compile time (`TracerPid` on Linux, `P_TRACED` on macOS), the object is written first, so breakpoints set before the run resolve before any code runs. `native_wait` waits for the writer; `native_free` waits too, so the checker must outlive the `Native`. The bench counts the writer's cycles with an inherited counter and prints them as "debug info".
- **A call no longer reads its callee's members** unless a parameter has a default (`DECL_DEFAULTS` on the function).
- **The checker tests for `NODE_NAME` before its `switch`.** Names are 53% of the nodes in the translated compiler, and a name follows a name 71% of the time; the conditional branch predicts them better than the indirect jump.
- **`extend_last_name` is branchless.** Whether a block's last token is a name continuing into the next block was mispredicted on 40% of blocks.
- **A fraction or float that fits in a word skips big-number arithmetic** (`finish`, `exact_from_float`).

The generated code and the debug object are byte-identical before and after. Against 8c0dd13, medians of alternating runs, cycles per line:

| Corpus | lex + parse | check | arm64 | all four |
|---|---|---|---|---|
| generated | 317.3 → 308.6 | 422.9 → 405.4 | 297.9 → 299.2 | 1,035.1 → 1,013.9 (−2.0%) |
| generated, debug info, cores 10–11 | 318.1 → 314.3 | 425.6 → 405.2 | 406.9 → 337.7, and 69.1 on the writer | 1,148.3 → 1,057.0 (−7.9%) |
| the translated compiler (41,822 lines) | 410.2 → 404.5 | 547.0 → 524.8 | 216.5 → 218.6 | 1,174.1 → 1,149.0 (−2.1%) |

`make real` runs the bench on the compiler's source, `src/main.chibi` and the packages it imports (on the translation in `build/translated` until the switch), so its checking phase includes reading and parsing the packages; it links the bench with `-rdynamic`, so the translation's `extern fn`s find the C functions the bench defines. The translation changes with the compiler, so comparing two compilers needs one fixed copy of it, as the last row used 8c0dd13's.

### Mispredicted branches

The bench mispredicts 12.6 branches per line on the generated corpus (3.6% of branches) and 10.3 on the translated compiler (1.6%), about 2.0 and 1.3 per node. Zen 5's branch records (`perf record -b`) name the branches; they log taken branches only, so they undercount conditional branches that fall through. After the changes above, the share of recorded mispredictions, generated corpus and translated compiler:

| Branch | Generated | Translated compiler | Mispredicted when taken |
|---|---|---|---|
| `switch` on the IR kind in `emit_function` | 21% | 15% | 52–53% |
| `switch` on the node kind in `walk` (all but names and markers) | 10% | 8% | 36–43% |
| `kind == NODE_NAME` in `walk` | 7% | 4% | 12–19% |
| local or package name in `walk` | 4% | 3% | 45–58% |
| parser: postfix, statement, binary and list decisions | 10% | 9% | 4–79% |
| per function in code generation: `pin_locals`, `pin_by_weight`, `lay_out_frame` | 6% | 4% | 19–87% |

Testing for `IR_LOAD`, the most common IR kind (27–32%), before the code generator's `switch` changed nothing, and neither did joining `ends_statement`'s four tests into one branch.

### The second round of 2026-11-28

- **Register pinning and frame layout collect their candidates without branches.** `collect_pins` writes every slot's index and advances by whether it qualifies, so `pin_by_weight` and `pin_in_order` see only candidates, in the same order; `lay_out_frame` counts each slot into a bucket, with one bucket for slots that aren't on the stack, and places structs and arrays by alignment from a list of them instead of scanning every slot once per alignment. Code generation took 298.5 → 288.9 cycles per line on the generated corpus and 218.1 → 208.9 on the translated compiler, and `make codehash` is byte-identical over its 18,370 compilations.
- **`mem.prefetch(p)`** is built: the checker, the IR (`prefetch`), the C backend (`__builtin_prefetch`), both development backends (`prfm pldl1keep` and `prefetcht0`, checked against `llvm-mc`) and the reference interpreter, and the translator turns `__builtin_prefetch` into it. In the checker's call path, prefetching the callee's parameter list saved 4.9 cycles per line before the checker tested for names first, and nothing after (408.6 and 408.8 against 409.6, 15 pairs), so the checker doesn't use it.
- **Dropping `load` from the IR was measured, not built.** Dispatches to `load` make 30–31% of the code generator's mispredicted dispatches on both corpora, the same rate as other kinds, and the `load` case with its recovery takes about 2.3% of all cycles on the generated corpus: the most that fusing loads into their users could save, before the test each operand would then need.

Code layout alone moves a phase by up to 3%: two builds that differ only in the checker measured code generation 8 cycles per line apart. A change smaller than that needs alternating runs of both builds, more than once.

### Grammar

Statements that end at a new line cost less than enforced semicolons. With a `;` after each statement of the generated corpus (0.58 per line), the current parser takes 322.4 cycles per line to lex and parse, against 314.0 without them; a parser that ignores new lines and ends a statement only at `;`, at `}` or after a block takes 319.6 on the same input. The new-line tests it drops are worth about 3 cycles per line, and each added token costs about 14.5. Declarations that start with a keyword would add about 0.25 tokens per line, about 3.6 cycles, to remove the second-token test in `parse_statement`, which makes 0.7–0.8% of the recorded mispredictions, about 1.3 cycles per line. Parentheses around `if` conditions add two tokens and remove no test.

## Float constants (2026-11-28)

The backend built every float constant other than zero in `x8` with one to four `movz`, `movn` or `movk`, then moved it with `fmov`: two to five instructions, even for 1.0. Since step 3x.4.3 a constant that fits the 8-bit float immediate (±n/16 × 2^e, n from 16 to 31, e from −3 to 4) is one `fmov d, #imm`, and any other loads with `ldr d, [pc + offset]` from a pool placed after the function's trap stubs, as the x86-64 backend does: `f64` entries first, 8-byte aligned, then `f32` entries, a constant reusing an entry among the last 8. The pool is in range wherever the trap stubs are, since a trap's `b.cond` has the same ±1 MB reach.

On the generated corpus, pinned to one core on the Ryzen 9 9900X, the code is 1.4% smaller (14.80 MB against 15.02 MB), of which 0.35 MB is the pool; the instructions take 3.7% fewer bytes. Of the constants loaded, 6,587 take `fmov` and 54,417 the pool. Code generation runs at the same speed (295.0 against 294.4 cycles per line).

## Not measured

- x86-64.
- Real programs: the corpus is generated, and its random calls between functions would recurse without end if run.
