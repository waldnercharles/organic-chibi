# The x86-64 development backend

`src/jit/x64_target.h`, `x64_encode.h` and `x64_select.h` are the x86-64 parts of the JIT, built into `src/jit.c` in place of the arm64 parts when `CHIBI_JIT_X64` is defined. Every build still uses the arm64 parts by default until the x86-64 backend compiles everything the arm64 one does (step 3x.7); then the default follows the host.

`make check` builds the backend with `CHIBI_JIT_X64` and runs, on an x86-64 host:
- every function that takes two `int`s and returns one in the backend test programs (`test/backend_programs.c`), over the same grid of inputs as the C backend's test, against the IR reference interpreter, traps included. A program the backend refuses is split into its functions, and each function that checks on its own is tried alone;
- ten programs written for this backend, in `check.c`: loops with more locals than registers, calls with stack arguments and values live across them, recursion, 8- to 64-bit arithmetic and narrowing, checked `u64` products with values live in `rax` and `rdx`, comparisons as values and as branches, expressions deep enough to spill, pointers to locals with `mem.prefetch`, division and remainder at every width by constants (powers of two, negative, magic and wide) and by variables, `INT_MIN / -1` and `INT_MIN % -1`, shifts and bit counts at every width, with counts of several types, counts that trap, zero and negative values, and floats: arithmetic in both precisions, every comparison with NaN as a branch and as a value, conversions to `u64` on both sides of 2^63 and from `u64` above it, conversions that trap on range, NaN and infinity, `f32` and `f64` round trips, bitcasts and −0.0, calls with ten float arguments and with mixed arguments, so both register files spill to the stack, floats through pointers, and a float value `if` in a loop.

A function tried alone keeps the top-level declarations that come before the program's first function, such as its enums. At step 3x.2, 106 functions agree and none fail; at step 3x.4.1, 159; at step 3x.4.2, 185, and no program is refused for floats.

CI runs `make check` and `make encode` on GitHub's x86-64 Linux runner, with `LLVM_MC=llvm-mc-18`.

`make check ARGS=-v` also names each refused program and the reason.

The debugger checks for both backends are in [experiments/debuggers](../debuggers/README.md).

`make encode` writes 37,719 instructions with the encoder, covering every register pair (with `bsf`, `bsr`, `popcnt` and `cmove`), every pair of `xmm` registers and every `xmm` and general register for the scalar SSE instructions the backend uses, the one-operand `mul`, `imul`, `div` and `idiv`, shifts by `cl`, `bts`, `cdq` and `cqo`, `prefetcht0` at every base register and displacement, the immediates and displacements at each size boundary, the memory forms that need a SIB byte or a zero displacement, and the indexed load of a jump table, then has `llvm-mc` assemble the same text and compares the bytes. The encoder picks the encodings `llvm-mc` picks.

## What the backend does (step 3x.2, 2026-11-26)

- **Registers.** Values use `rax`, `rcx`, `rdx`, `rsi`, `r8` and `r9`. `r10` and `r11` are scratch, `rdi` holds the context, `rbp` the frame and `rsp` the stack. Locals used at least twice take `rbx` and `r12`–`r15`, which calls preserve; a function without calls also gives one local `rdi`.
- **The invariant** is arm64's: a value narrower than 64 bits sits in the low half, sign- or zero-extended to 32 bits, with the high half zero. 32-bit instructions keep it for free.
- **Two-operand instructions.** Where the result register is the right operand of a subtraction, the backend computes in `r11` and moves the result.
- **Overflow** traps with `jo` for signed types and `jb` for unsigned ones. 8- and 16-bit results are compared with their own extension, and a checked `u32` product is computed in 64 bits and tested above bit 31.
- **Fixed registers.** A checked `u64` product is `mul`, which reads `rax` and writes `rdx:rax`. Before it, a value living in `rax` or `rdx` moves to a free value register, or to the stack when none is free; `free_reg` does this, and division and shifts use it too (step 3x.4.1, below).
- **`switch`** is arm64's: a jump table of 4-byte offsets when the cases are dense (`lea` of the table from `rip`, `movsxd` of the entry, `add`, `jmp`), otherwise a binary search over the case ranges. A conversion to an enum checks membership with the same search.
- **Calls** go through the function table with `call [rip + disp]`. Before a call, live values move to free callee-saved registers or the stack, so arguments move into `rsi`, `rdx`, `rcx`, `r8` and `r9` without overwriting each other; further arguments go to 8-byte stack slots. The context is reloaded from `[rbp - 8]` before any call that a call precedes or a loop surrounds, as on arm64. Nothing in chibi code reads the context yet, so `make check` can't see a wrong one; the calls into C of step 3x.6 can.
- **Frames.** Each function reserves 48 bytes before its body, and the prologue it needs is written at the end of them: `push rbp`, `mov rbp, rsp`, `push rdi` when the context is saved, the callee-saved registers, then `sub rsp`. A frame of 4 KB or more is reserved a page at a time by a stub after the traps. Every `return` jumps to one epilogue, which ends with `leave` and `ret`.
- **Traps** are `ud1 eax, [rax + kind]`, so a `SIGILL` handler reads the kind at the fourth byte.
- **Refused for now,** each with its own message: arrays, structs and slices, optionals, errors and tuples, vectors, 128-bit integers, and calls into C.

## Division, shifts and bit counts (step 3x.4.1, 2026-11-28)

- **Division by a variable** frees `rax` and `rdx` with `free_reg`, traps on a zero divisor, sign-extends with `cdq` or `cqo` (or zeroes `edx`) and runs `idiv` or `div`. `idiv` faults on `INT_MIN / -1`, which arm64's `sdiv` doesn't, so a signed 32- or 64-bit division whose divisor may be −1 first compares it: a quotient then tests `cmp dividend, 1` for overflow and traps, and a remainder skips the `idiv` and gives 0. 8- and 16-bit values divide in 32 bits, where nothing faults, and a quotient is checked against its own extension as before.
- **Division by a constant** is arm64's. A power of two is a shift or a mask, with a bias for signed dividends; `x % 2^k == 0` is one `test`; other divisors multiply by the magic number of the shared `signed_magic` or `unsigned_magic` with the one-operand `imul` or `mul`, so they need `rax` and `rdx` too, and a remainder multiplies back and subtracts.
- **Shifts by a variable** need the count in `cl`: `free_reg` empties `rcx`, the count is compared with the width in its own width and traps when it is as large or larger, as on arm64, and the shift runs in `r11`. A constant count is an immediate. A left shift of an 8- or 16-bit value is extended again.
- **Bit counts** use x86-64-v2's `popcnt`, but `bsf` and `bsr` in place of `tzcnt` and `lzcnt`, which only x86-64-v3 has. For 8-, 16- and 32-bit values, `trailing_zeros` sets the bit just above the width with `bts` before `bsf`, and `leading_zeros` is the width less `bsr(2x + 1)`, so zero needs no branch; 64-bit values use `cmove` for zero. A signed 8- or 16-bit value is zero-extended first, except for `trailing_zeros`.
- **Choice open to review:** the backend emits only x86-64-v2 instructions, the compiler's own baseline. A JIT knows its host and could test `cpuid` for BMI1, BMI2 and LZCNT and use `tzcnt`, `lzcnt` and `shlx`, which needs no `rcx`, as V8 does; both paths would then need tests, and this machine would run only the newer one.

## Floats (step 3x.4.2, 2026-11-28)

- **Registers.** Float values use `xmm0`–`xmm13`, with `xmm14` and `xmm15` as scratch. System V keeps no `xmm` register across a call, so float values live across a call on the stack, and float locals live on the stack.
- **Arithmetic** is scalar SSE2: `addsd`, `subsd`, `mulsd`, `divsd` and their `ss` forms, computed in `xmm14` when the result register is the right operand of a subtraction or division. Negation flips the sign bit with `xorps`. A constant is built in `r11` and moved with `movq`, or is `xorps` for zero.
- **Comparisons** use `ucomisd` or `ucomiss`, with the operands swapped for `<` and `<=` so that every ordered test is `above` or `above or equal`, which an unordered result fails. `==` and `!=` also need the parity flag, which `ucomisd` sets for NaN: the backend has two pseudo-conditions for them, so a fused `if` jumps twice (`jne` and `jp`, or `jp` over `je`) and a value takes two `setcc` joined by `and` or `or`.
- **Conversions.** Integers become floats with `cvtsi2sd` or `cvtsi2ss` after `xorps` breaks the dependency on the destination, from 32 bits for narrow signed values and from 64 bits otherwise; a `u64` with its top bit set is halved with its low bit kept, converted and doubled. Floats become integers with `cvttsd2si` after arm64's range checks, which trap on NaN too: the upper bound with `jbe`, the lower with `jbe` or `jb`. A `u64` result at or above 2^63 subtracts 2^63 first and sets the top bit after. `cvtsd2ss` and `cvtss2sd` change precision, and `movq` and `movd` bitcast.
- **Calls** pass floats in `xmm0`–`xmm7` and return them in `xmm0`, as System V does, so the calls into C of step 3x.6 need no second layout; arguments beyond the registers of their class go to 8-byte stack slots in order. Caller and callee place them by the callee's parameter types, because a value's IR type isn't always its own: a comparison's is its operands'.
- **Code generation on the corpus.** With floats, the backend compiles the whole 694,816-line generated corpus: 389.4 cycles per line against arm64's 291 on the Ryzen 9 9900X, 199.6 instructions per IR instruction against 161.8, and 17.9 MB of code against 15.0 MB. Step 3x.8 is where that gap is studied.
- **Choices open to review:** float locals aren't given registers, though in a function without calls any free `xmm` register would do, as arm64 gives its leaf functions' float parameters their argument registers; float constants take two instructions where a constant pool read relative to `rip` would take one; and only SSE2 is used, though a host with AVX could use its three-operand forms.

## Against clang and gcc (2026-11-27)

Measured on the Ryzen 9 9900X, pinned to one core, with clang 22 and gcc 16 under Fedora 44.

**Generated code.** The backend runs only integer code without division or shifts yet, so `make output`'s `collatz` and `primes` can't run here, and `sum` adds `i ^ (i + 7)` in place of `i ^ (i >> 3)`. The release builds are `chibi build`'s: the C backend's output, compiled with `-std=c11 -O2`. chibi checks `+`, `-` and `*` for overflow in debug and release builds and wraps in release-fast builds (the Integer overflow row of 2026-11-10), so its `fib` checks three operations and its `sum` two. The plain C checks only `sum`'s `total +=`, and "C with chibi's checks" checks the same operations as chibi, with `__builtin_add_overflow` and `__builtin_trap`. Best of 7, in ms, across three processes:

| Build | `fib(35)` | `sum(1000000000)` |
|---|---|---|
| chibi, development backend | 29.9–30.9 | 250–251 |
| `chibi build`, clang | 25.9–26.3 | 226–227 |
| `chibi build`, gcc | 25.7–26.2 | 363–379 |
| `chibi build --release-fast`, clang | 15.3–15.6 | 157 |
| `chibi build --release-fast`, gcc | 5.6–5.7 | 221–224 |
| C, clang -O0 | 26.5–27.3 | 971–985 |
| C, clang -O2 | 15.4–15.8 | 195–198 |
| C, gcc -O0 | 26.4–27.3 | 473–484 |
| C, gcc -O2 | 6.4–6.6 | 238–244 |
| C with chibi's checks, clang -O2 | 25.7–26.1 | 240–247 |
| C with chibi's checks, gcc -O2 | 25.4–26.2 | 375–389 |

The checks account for the release builds' distance from C: with the same checks, the C takes as long as `chibi build`, and without them `--release-fast` matches clang -O2 and gcc -O2. gcc's checked `sum` loop runs 14 instructions to clang's 9, from the C backend's output and from the hand-written C alike.

**Compile time,** for the compiler itself: its 13 C files (23,466 lines, 42,870 after preprocessing) against the 41,228-line chibi translation that `make translated` writes, one process each, from start to exit, pinned to one core. chibi reads the 21 files, lexes, parses, checks and generates arm64 code into executable memory, ready to run; the x86-64 backend can't compile the compiler yet. clang and gcc compile the 13 files in one invocation and link them with the objects of `gdb_jit.c` and xxHash into an executable. Means of 50 runs for chibi and 3 for the C compilers, each within 1.5%:

| Compiler | Source to runnable code |
|---|---|
| chibi | 13.8 ms |
| clang -O0 | 514 ms |
| clang -O2 | 3,711 ms |
| gcc -O0 | 1,730 ms |
| gcc -O2 | 7,535 ms |

Of chibi's 13.8 ms, starting the process takes 0.6 ms, and lexing, parsing, checking and code generation take 10.0–11.9 ms in `experiments/arm64-backend/bench.c`, which repeats them in memory with the files already read; debug info adds less than their 15% spread from run to run at this size (10.1–11.5 ms). The rest is reading 2.1 MB and touching fresh memory. Of clang's 514 ms, linking takes 15 ms. In separate invocations per file, one after the other, without linking, clang -O0 takes 491 ms, -O0 -g 655 ms, -O2 3,691 ms and -fsyntax-only 309 ms, and gcc 1,715 ms, 7,377 ms at -O2 and 650 ms for -fsyntax-only.

**Release builds compile at the C compiler's speed.** `chibi c` writes the translation's 131,187 lines of C in 35 ms, one file, so the C compiler can't spread it over cores:

| C compiler, one core | checked | `--release-fast` |
|---|---|---|
| clang -O0 | 670 ms | 639 ms |
| clang -O2 | 4,897 ms | 4,651 ms |
| gcc -O0 | 2,384 ms | 2,204 ms |
| gcc -O2 | 8,524 ms | 8,117 ms |
