# The x86-64 development backend

The package `src/jit/x64` is the x86-64 part of the JIT. The shared skeleton, `src/jit/jit.chibi`, imports it on x86-64 hosts, and `src/jit/arm64` elsewhere; experiments/arm64-backend's bench and codehash build a copy of `src/` that always imports `arm64`, to measure arm64's code on any host. Until the switch (2026-11-30) they were the C headers `src/jit/x64_*.h`, built into `src/jit.c`, and from step 3x.7.4 the default on x86-64 hosts.

`make check` builds the compiler's library with the x86-64 files and runs, on an x86-64 host:
- every function that takes two `int`s and returns one in the backend test programs (`test/backend_programs.c`), over the same grid of inputs as the C backend's test, against the IR reference interpreter, traps included. A program the backend refuses is split into its functions, and each function that checks on its own is tried alone;
- twelve programs written for this backend, in `check.c`: loops with more locals than registers, calls with stack arguments and values live across them, recursion, 8- to 64-bit arithmetic and narrowing, checked `u64` products with values live in `rax` and `rdx`, comparisons as values and as branches, expressions deep enough to spill, pointers to locals with `mem.prefetch`, division and remainder at every width by constants (powers of two, negative, magic and wide) and by variables, `INT_MIN / -1` and `INT_MIN % -1`, shifts and bit counts at every width, with counts of several types, counts that trap, zero and negative values, and floats: arithmetic in both precisions, every comparison with NaN as a branch and as a value, conversions to `u64` on both sides of 2^63 and from `u64` above it, conversions that trap on range, NaN and infinity, `f32` and `f64` round trips, bitcasts and −0.0, calls with ten float arguments and with mixed arguments, so both register files spill to the stack, floats through pointers, a float value `if` in a loop, more float values live at once in a function without calls than the registers its pinned locals leave, subtractions whose result takes the register of their right operand, arrays, structs and slices zeroed, copied, passed and returned, and parameters kept in their registers past a shift by a variable and `bits.mul_overflow`.

A function tried alone keeps the top-level declarations that come before the program's first function, such as its enums. At step 3x.2, 106 functions agree and none fail; at step 3x.4.1, 159; at step 3x.4.2, 185, and no program is refused for floats; at step 3x.4.3, 189; at step 3x.5.1, 302; at step 3x.5.2, 343; at step 3x.5.3, 451, and the backend refuses only optionals, errors, tuples and 128-bit integers; at step 3x.5.4, 453.

`make check` runs everything twice: first with `JIT_BASELINE`, which limits the backend to x86-64-v2, then with every feature the host has among BMI1, BMI2, LZCNT and AVX. Each run prints its own summary line, which names the features it used.

CI runs `make check` and `make encode` on GitHub's x86-64 Linux runner, with `LLVM_MC=llvm-mc-18`.

`make check ARGS=-v` also names each refused program and the reason.

`make test` at the top of the repository runs `test/jit_test.c`, the backend test cases written for arm64, against this backend on x86-64 hosts, with the address and undefined-behavior sanitizers; see steps 3x.6.1 and 3x.7.4 below.

`make output` times four functions compiled by the backend against clang at `-O0` and `-O2`, with `output.c` and `reference.c` from [experiments/arm64-backend](../arm64-backend/README.md).

The debugger checks for both backends are in [experiments/debuggers](../debuggers/README.md).

`make encode` adds `encodings.chibi` to a copy of the package `src/jit/x64`, so it runs the compiler's own encoder; at the switch the translator wrote it from the C `encode.c`, and the two wrote the same 69,771 instructions. At step 3x.7 it wrote 66,439 instructions with the encoder, with `lea` of a scaled index, `lea` relative to `rip` and `movups` at every base register and displacement, covering every register pair (with `bsf`, `bsr`, `popcnt`, `tzcnt`, `lzcnt`, `cmove` and `lea` of a sum), `shlx`, `shrx` and `sarx` with four count registers, the VEX forms `vaddsd`, `vsubsd`, `vmulsd`, `vdivsd`, their `ss` forms and `vxorps` with four first sources, `vcvtss2sd` and `vcvtsd2ss`, `movsd` and `movss` relative to `rip`, every pair of `xmm` registers and every `xmm` and general register for the scalar SSE instructions the backend uses, the one-operand `mul`, `imul`, `div` and `idiv`, shifts by `cl`, `bts`, `cdq` and `cqo`, `prefetcht0` at every base register and displacement, the immediates and displacements at each size boundary, the memory forms that need a SIB byte or a zero displacement, and the indexed load of a jump table, then has `llvm-mc` assemble the same text and compares the bytes. The encoder picks the encodings `llvm-mc` picks.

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
- **Choice open to review, taken up in step 3x.4.3:** the backend emitted only x86-64-v2 instructions, the compiler's own baseline.

## Floats (step 3x.4.2, 2026-11-28)

- **Registers.** Float values use `xmm0`–`xmm13`, with `xmm14` and `xmm15` as scratch. System V keeps no `xmm` register across a call, so float values live across a call on the stack, and float locals live on the stack.
- **Arithmetic** is scalar SSE2: `addsd`, `subsd`, `mulsd`, `divsd` and their `ss` forms, computed in `xmm14` when the result register is the right operand of a subtraction or division. Negation flips the sign bit with `xorps`. A constant is built in `r11` and moved with `movq`, or is `xorps` for zero.
- **Comparisons** use `ucomisd` or `ucomiss`, with the operands swapped for `<` and `<=` so that every ordered test is `above` or `above or equal`, which an unordered result fails. `==` and `!=` also need the parity flag, which `ucomisd` sets for NaN: the backend has two pseudo-conditions for them, so a fused `if` jumps twice (`jne` and `jp`, or `jp` over `je`) and a value takes two `setcc` joined by `and` or `or`.
- **Conversions.** Integers become floats with `cvtsi2sd` or `cvtsi2ss` after `xorps` breaks the dependency on the destination, from 32 bits for narrow signed values and from 64 bits otherwise; a `u64` with its top bit set is halved with its low bit kept, converted and doubled. Floats become integers with `cvttsd2si` after arm64's range checks, which trap on NaN too: the upper bound with `jbe`, the lower with `jbe` or `jb`. A `u64` result at or above 2^63 subtracts 2^63 first and sets the top bit after. `cvtsd2ss` and `cvtss2sd` change precision, and `movq` and `movd` bitcast.
- **Calls** pass floats in `xmm0`–`xmm7` and return them in `xmm0`, as System V does, so the calls into C of step 3x.6 need no second layout; arguments beyond the registers of their class go to 8-byte stack slots in order. Caller and callee place them by the callee's parameter types, because a value's IR type isn't always its own: a comparison's is its operands'.
- **Code generation on the corpus.** With floats, the backend compiles the whole 694,816-line generated corpus: 389.4 cycles per line against arm64's 291 on the Ryzen 9 9900X, 199.6 instructions per IR instruction against 161.8, and 17.9 MB of code against 15.0 MB. Step 3x.8 is where that gap is studied.
- **Choices open to review, taken up in step 3x.4.3:** float locals weren't given registers, float constants took two instructions, and only SSE2 was used.

## Host features, literals and leaf floats (step 3x.4.3, 2026-11-28)

The owner took up the four choices left open by step 3x.4 and asked for the gap to arm64 to be closed where it can be.

- **The encoder** builds each instruction's prefix, REX byte, opcode, ModRM and SIB bytes in a register, branch-free, and writes them with one 8-byte store, then the displacement and immediate with one 4-byte store each, advancing by the real lengths. It used to write a byte at a time through `as->at`, and since the buffer is `u8 *` the compiler reloaded and stored the cursor after every byte. The spare bytes each store writes land where the next instruction goes; the gaps between functions are filled with `int3`, and the prologue's buffer has 8 bytes to spare. fadec, the encoder TPDE uses, writes the same way ([encode2.c](https://github.com/aengelke/fadec/blob/master/encode2.c)). The code is byte for byte what it was.
- **Stack arguments.** The checker records each function's widest call (`most_args`), so a function whose calls all fit in registers skips the scan of its instructions for stack arguments. The scan cost 1.3% of all instructions the benchmark runs.
- **Host features.** Each compile reads `cpuid`, and `xgetbv` for AVX (`cpu_features` in `src/jit/x64/features.chibi`, which writes two small routines into the code buffer and calls them, as HotSpot does ([vm_version_x86.cpp](https://github.com/openjdk/jdk/blob/master/src/hotspot/cpu/x86/vm_version_x86.cpp))), unless `JIT_BASELINE` is set:
  - with BMI1, `trailing_zeros` of a 32- or 64-bit value is one `tzcnt`; with LZCNT, `leading_zeros` is one `lzcnt`, less `32 - width` for 8- and 16-bit values;
  - with BMI2, a shift by a variable is `shlx`, `shrx` or `sarx` from any register into any register, so `rcx` stays as it is;
  - with AVX, float arithmetic is `vaddsd d, a, b` and the like, negation `vxorps d, a, mask`, precision changes `vcvtss2sd d, a, a`, which no longer depend on the old `d`, and the `u64` conversion's subtraction of 2^63 takes one instruction. `vxorps` swaps its sources when that allows the 2-byte VEX prefix, as `llvm-mc` does.
- **Float constants** other than zero load from a pool placed after the function's trap stubs and stack probe: `movsd xmm, [rip + d]` or `movss`, 8 or 9 bytes, where `mov r11, imm` and `movq` took 11 to 15 bytes and two instructions. `f64` entries come first, 8-byte aligned, then 4-byte `f32` entries; a constant reuses an entry among the last 8 added. Negation's sign mask and the range checks' bounds come from the pool too.
- **Float locals** in a function without calls take `xmm8`–`xmm13`, by weight when more want them, and the pool of float values shrinks to `xmm0`–`xmm7`; a parameter moves into its register at entry. Functions with calls keep float locals on the stack, since System V preserves no `xmm` register.
- **Addition and subtraction without flags.** A wrapping addition, or a checked 8- or 16-bit one, which is checked against its own extension rather than the flags, becomes `lea d, [a + b]` or `lea d, [a + imm]` when `d` isn't `a`; a subtraction into the register of its right operand is `neg d` then `add d, a`, where it was three instructions through `r11`. V8's Liftoff does both ([liftoff-assembler-x64-inl.h](https://github.com/v8/v8/blob/main/src/wasm/baseline/x64/liftoff-assembler-x64-inl.h)).
- **Tried and dropped:** allocating a result in its first operand's register when that register has just been freed, as TPDE does, saved 0.24% of the code and cost 5 cycles per line, and the `mov`s it saves are removed by register renaming; skipping the stack-argument pass of short calls changed nothing measurable.
- **Tests:** deliberate breaks, seven of the feature paths, six of the pool, two of the float locals and three of `lea` and `neg`, each fail `make check`; two of them needed the new programs above. Two breaks pass: a pool constant loaded with `movsd` in place of `movss`, which reads the same low 32 bits, and a 64-bit `lea` for a 32-bit sum, which leaves the high half nonzero against the invariant, where no test can see it yet.

On the Ryzen 9 9900X with `-march=x86-64-v2`, pinned to one core, 9 rounds taking turns, the generated corpus:

| | Code generation, cycles per line | Instructions per IR instruction | Code |
|---|---|---|---|
| step 3x.4.2 | 389.0 | 199.6 | 17.87 MB |
| byte-at-a-time stores removed | −5.9% | | the same |
| `most_args` | −8.1% | | the same |
| step 3x.4.3, host features | 337.8 | 186.1 | 17.91 MB, of which 0.41 MB constants |
| step 3x.4.3, `JIT_BASELINE` | 338.9 | 186.4 | 17.95 MB |
| arm64 | 294.3 | 162.9 | 15.02 MB |

The instructions take 2.1% fewer bytes (17.50 MB), and the pool adds 413 KB for 63,086 constant loads, which share few entries: this corpus is denser in float constants than most code. The pool costs about 2.5 cycles per line. The remaining distance to arm64, 15%, is mostly the encoder's work for variable-length instructions, about 23 host instructions per IR instruction.

## Arrays, fields and constant data (step 3x.5.1, 2026-11-28)

- **Constant data and globals** are `lea d, [rip + offset]`: the constant data sits in the same mapping as the code, and globals usually lie within 2 GB of it; otherwise a 64-bit `mov`.
- **Fields** add their offset with `lea d, [p + offset]`, or reuse the pointer's register when the offset is 0 and nothing else needs the pointer; an offset of 2 GB or more goes through `r10`.
- **Indexing** is `lea d, [p + i*size]` for element sizes of 1, 2, 4 and 8, and `imul r10, i, size` then `lea d, [p + r10]` for others. A signed index narrower than 64 bits is sign-extended first with `movsxd`. Through a pointer to an array, the index is compared with the length before anything else, unsigned, so a negative index fails too, and `jae` traps with the bounds check's kind. A constant index is a field offset.
- **Zeroing** clears `xmm15` and stores 16 bytes at a time with `movups`, then 8 and 4 bytes from `xmm15`, then 2 and 1 from a zeroed `r10`; above 64 bytes, a loop stores 32 bytes per turn with `r10` as the cursor and `r11` as the count, which is 0 after it for the last bytes.
- **Copies** go through `xmm15` the same way, with a general register for the last 2 and 1 bytes: `r11` or `r10`, whichever the two pointers leave free, or `rax` saved with `push` when both pointers are in scratch registers. Above 64 bytes, a loop copies 32 bytes per turn with `r10` and `r11` as cursors and `rax`, saved with `push`, as the count. A function that pushes keeps its frame pointer, so the unwinder never depends on `rsp`.
- **Frames of 4 KB or more**, such as a `[5000]int` local, run the stack probe stub of step 3x.2 for the first time.
- **Tests:** 302 functions agree with the reference interpreter in each run, up from 189: the backend test programs with arrays and structs that don't pass them to calls, and a new program that reads the 2- and 1-byte tails of locals zeroed again in a loop and copies 3-byte structs. Nine deliberate breaks fail the check: the bound's condition, the index scale and its multiply, the 2- and 1-byte tails, the two loop counts, the constant data's address, and the index's sign extension (the last one by crashing the check).
- **Still refused:** slices (step 3x.5.2), structs as parameters, arguments and results (step 3x.5.3), and optionals, errors and tuples.

## Slices (step 3x.5.2, 2026-11-28)

- **Two values.** A slice is its pointer and its length, two IR values, and a slice local or parameter is two slots, as on arm64. A slice made just before it is stored to a local whose two slots have registers is computed straight into them.
- **Indexing** compares the index with the length, unsigned, and traps on `jae`, or compares the length with a constant index and traps on `jbe`, then scales the index as for arrays.
- **Slicing** checks `hi <= len` and `lo <= hi`, unsigned, then computes the length as `hi - lo` and the pointer with `lea`; a constant `lo` folds into the pointer's offset.
- **In memory** a slice is two 8-byte words, loaded and stored with two `mov`s.
- **Calls** pass a slice in two consecutive integer registers, or both words on the stack when only one register is left, which stays free for later arguments: System V's rule for a 16-byte struct. A slice result comes back in `rax` and `rdx`. Moving a pair into two registers that hold each other's halves goes through `r11`.
- **Argument passing** now walks the callee's parameter types once with a cursor shared by caller, callee and the frame's outgoing area, and skips the pass for stack arguments when a call has at most 5 argument values. Folding the refusal test into the classification brought code generation on the corpus back to 338.7 cycles per line, from 357.9 on the first version, against 338.5 before this step.
- **Tests:** 343 functions agree with the reference interpreter, up from 302, including both slice programs, and a new function whose value `if` builds its slices in opposite registers. Eleven deliberate breaks fail the check: both bounds checks, the order check, the length, the pair load and its order, the pair store, the swap, the result register, a constant `lo`, and a pair received from the stack. Moving a pair split across a register and the stack passes: caller and callee change together, and only the calls into C of step 3x.6 can tell.
- Optionals of floats used to pass the check for plain values and are now refused, as their IR is a pair.

## Structs as parameters and results (step 3x.5.3, 2026-11-28)

- **Classes.** A struct or array of at most 16 bytes is split into 8-byte words, and a word holding anything but floats is an integer word, as System V classifies them; a larger one is passed in memory. `check_member_offset` gives the field offsets for the walk.
- **Arguments.** Integer words take the next integer registers, float words the next `xmm` registers, loaded from the struct with `mov`, `movsd` or `movss`; a word shorter than 8 bytes is loaded in 4-, 2- and 1-byte pieces joined with shifts in `r10`, so nothing past the struct is read. When the registers run out, or the struct is larger than 16 bytes, its bytes are copied to the outgoing stack area, and later arguments may still use registers.
- **Parameters.** The callee stores the words from their registers into the parameter's slot in its frame, or copies the bytes from the caller's stack area into it.
- **Results.** Up to 16 bytes come back in `rax` and `rdx` and in `xmm0` and `xmm1`, word by word, and the caller stores them into the result's slot. A larger result is written by the callee through a hidden pointer to the caller's slot, passed in `rsi`, the first argument register after the context in `rdi`, as System V passes it in the first argument register; the callee keeps it in its frame until the `return`. Step 3x.6.1 moved the pointer to `rdi`, ahead of the context.
- **Speed.** Argument passing stays inlined for the common case: the struct paths sit in their own functions. A first version, with the struct case inside the placement of every argument, took 2.5% more code generation time on the corpus; now 339.9 cycles per line against 337.8, within noise, with the same code.
- **Tests:** 451 functions agree with the reference interpreter, up from 343. Nine deliberate breaks fail the check: the pieces of a short word on load and on store, the hidden pointer, a struct received from and passed on the stack, the width of a float word, the result's slot, a large result's copy, and a result struct whose address sits in `rax`. A spilled struct address passes: a struct's address is loaded just before its use and is never spilled.
- **Debuggers.** The debugger checks of `types.chibi`, which print a struct parameter, a float, an array, a string and a slice, now run on x86-64 as well: gdb 16 of 16 and lldb 14 of 14.
- **Choice open to review:** chibi functions use System V's classes for structs, with the hidden result pointer after the context, so the calls into C of step 3x.6 can share the layout instead of converting.

## Parameters in argument registers (step 3x.5.4, 2026-11-29)

- **Before.** In a function without calls, the first local took `rdi`, the other locals used twice or more took `rbx` and `r12`–`r15`, each with a `push` and a `pop` and the frame they need, and the rest went to the stack. So a parameter used once was stored and loaded again, and `clamp3(x, lo, hi)` took 20 instructions.
- **Now.** Such a function keeps up to four integer parameters, slice halves included, in the registers they arrive in, as the arm64 backend keeps them in `x1`–`x7`. `clamp3` takes 10 instructions.
- **Limits.** The argument registers are also the pool for temporaries, and code generation needs two of its six free at any point (with one it fails an assertion), so it keeps four at most. Division and checked unsigned 64-bit products use `rax` and `rdx`, and shifts by a variable without BMI2 use `rcx`, so a function with them keeps no parameter in that register. The checker records those operations for each function (`fixed_ops`), in the branch it already takes to report division by zero, so the backend knows before it emits.
- **32-bit parameters** kept in place are zero-extended with `mov r32, r32`, as the move to another register did, because a C caller may leave the upper half set.
- **Code.** The test programs take 152,752 bytes against 159,425 (4.2% less), with 120 spills against 113. 200 million calls take 206–210 ms against 247–250 into `clamp3` and 201 ms against 234 into a three-parameter `mix`.
- **Speed.** Few functions of the generated corpus take parameters and make no calls, so its code shrinks by 336 bytes, and code generation and the checker execute the same instructions per line (755 and 937). In alternating runs the checker's cycles read 1–2% higher, but `perf stat` counts the same cycles for the whole process, with 20% more instruction cache misses: the code moved. The first version recorded the operations in a branch of its own and executed 4 more checker instructions per line.
- **Tests:** 453 functions agree with the reference interpreter, up from 451. `shift_args` and `wide_args` reach parameters that a shift by a variable and `bits.mul_overflow` would overwrite. Seven deliberate breaks fail the check: dropping the guard for division, products or shifts, dropping the checker's record of shifts, of the overflow builtin or of unsigned products, and keeping six parameters. Three pass because they change the code but not its results: starting the walk without the hidden result pointer, keeping one slice half, and dropping the zero-extension, which only a C caller can observe (step 3x.6). `make codehash` in experiments/arm64-backend gives the same hash before and after, so the arm64 backend's code is unchanged.
- **Debuggers.** `locals(n, scale)` and `shapes(k, at, scale)` in the debugger checks now keep their parameters in place, and gdb (16 of 16) and lldb (14 of 14) show them.
- **Generated code against clang.** `make output` runs on x86-64 for the first time; best of 3, in ms, on the Ryzen:

  | Function | chibi | clang -O0 | clang -O2 | chibi / -O2 | arm64 on the M4 Pro, / -O2 |
  |---|---|---|---|---|---|
  | fib(32) | 7.1 | 7.0 | 3.7 | 1.91 | 1.81–1.83 |
  | sum(100000000) | 21.7 | 55.3 | 21.5 | 1.01 | 1.08–1.20 |
  | collatz(300000) | 45.1 | 132.5 | 22.0 | 2.05 | 1.84–1.86 |
  | primes(2000000) | 248.3 | 250.7 | 214.0 | 1.16 | 1.03–1.08 |

  None of the four takes more than one parameter, so this step leaves them unchanged.

## arm64's backend tests (step 3x.6.1, 2026-11-29)

- **The cases.** `make cases` builds `test/arm64_test.c` with `CHIBI_JIT_X64` and runs it on x86-64, as `make test` runs it on arm64. 41 of its 58 cases run here; the other 17 need calls into C, callbacks and exports (steps 3x.6.2 and 3x.6.3) or optionals, errors, tuples, vectors and 128-bit integers (step 3x.7). On x86-64 the file reads a trap's kind from `ud1`, as `check.c` does, and skips the checks of arm64's instruction words (`REQUIRE_ARM64_CODE`) and the runs in Apple's convention.
- **Where the ABIs differ.** AAPCS passes a struct over 16 bytes as a pointer to a copy, and the arm64 backend passes a local's own address when nothing reads the local after the call, which the cases observe through a C function that writes through the pointer. System V passes such a struct by value on the stack, so on x86-64 those C stand-ins take it by value and their writes never show.
- **The hidden pointer.** A function that returns a struct through memory now takes the pointer in `rdi` and the context in `rsi`, its parameters from `rdx` on, and returns the pointer in `rax`, as System V does for `T f(void *context, ...)`: the 2026-11-20 decision makes the context an ordinary first parameter. Step 3x.5.3 had put the pointer after the context, which only chibi callers agreed with. The callee moves the context to `rdi` if it calls anything, its prologue saves `rsi` as the context, and its callers load the context into `rsi`.
- **Parameters from C.** System V defines only the low 8 bits of a `bool` and the low 32 bits of a 32-bit argument. Parameters kept in a register are now extended by their width, as arm64's `take_from_c` does, `bool` with `movzx`, where `bool`, not being a small integer, got `mov r32, r32`; a parameter kept in a register that arrives on the stack is extended after its load. A parameter that lives in memory is stored straight from its argument register, without the move to `r11` it took before: the corpus's code is 0.11% smaller (17.89 MB against 17.91 MB), and code generation emits 186.6 instructions per IR instruction against 187.9, in the same time.
- **Tests:** 41 of 41 cases pass. `spread` returns a 24-byte struct after three calls and `spreads` calls it twice, so the context passes through a function that returns through memory; `t_stack` takes a `u32` ninth parameter whose upper half the caller sets. Seven deliberate breaks fail the cases: the callee's move of the context, its prologue's save, the caller's load and move of the context, the zero-extension of 32-bit and the extension of 8-bit parameters, and the extension after a stack load. One passes: returning the pointer in `rax`, which System V requires but C callers don't read, as they keep the address they passed. 453 functions still agree in `make check`.

## Calls into C (step 3x.6.2, 2026-11-29)

- **Calls.** An `extern fn` binds its symbol with `dlsym` on its first call, as on arm64; `bind_c` moved into `jit.c` for both backends. The call passes its arguments from `rdi` on with System V's classes, the layout chibi calls use after the context, and goes through the entries table. A struct result over 16 bytes gets its hidden pointer in `rdi`.
- **Variadic calls.** The arguments past the named ones take registers by their own class, the checker having promoted `f32` to `f64`, and `al` gets the number of `xmm` registers the call uses, which System V asks of every call to a variadic function. The stack area counts them too.
- **Results.** C defines only the low bits of a result narrower than 64 bits, so `take_from_c` extends it, as it does for parameters.
- **The context.** A C call passes none and may change `rdi`, so the next chibi call reloads the context from the frame.
- **C globals.** An `extern` global's address loads from the entries table with `mov r, [rip + disp]` (`load_absolute`), or with a 64-bit `mov` and a load when the table is out of reach. `make encode` checks the load at every register: 66,455 instructions match `llvm-mc`.
- **Speed.** The variadic arguments first went through the loops every call runs, which made `pass_args` too large for the compiler to inline: code generation executed 2.1% more instructions per IR instruction. The variadic tails now sit in their own functions and `pass_args` is always inlined. Chibi calls and C calls also take separate cases in the dispatch, so the chibi path drops the C branches; with one shared case code generation took 2.5% more cycles. Now 186.5 instructions per IR instruction against 186.6, at the same speed, with the same code. The arm64 backend executes 160.6 instead of 162.0, its cycles within 1.5%, and `make codehash` gives the same hash on the same tests.
- **Tests:** 44 of 44 of arm64's cases pass here, adding `calls_into_c`, `stack_arguments` and `variadic_calls`. The optionals that `calls_into_c` passed to C moved to their own case, `optional_c_calls`, which runs on arm64 until step 3x.7. `wide_moved` passes `chibi_c_wide` an argument other than its own parameter, after a deliberate break of the hidden pointer's register passed by chance: `wide` hands on the `x` that `rsi` already holds. Ten deliberate breaks fail the cases: `al`, the extension of results, the class, stack size, store, store offset, register move and float width of variadic arguments, the hidden pointer's register, and the global's load.

## Callbacks and exports (step 3x.6.3, 2026-11-29)

- **Adapters.** C passes its first integer argument in `rdi`, where chibi passes the context, so each chibi function that C may call gets an adapter. It works word by word, in an order that never overwrites a word it still needs:
  1. it stores the words that chibi's convention puts on the stack, from C's registers or C's stack;
  2. it moves integer registers up one, from the highest;
  3. it moves `xmm` registers down, which happens only when a struct with an integer word falls to chibi's stack while C still had a register for it, freeing an `xmm` register too;
  4. it loads the words that come from C's stack into chibi's registers, which happens in the same case;
  5. it puts the address of the program's starting context (until 2026-12-30 a pointer that the host set) into the context's register, `rsi` when a hidden result pointer stays in `rdi`.

  An adapter without stack words jumps to the function. Otherwise it builds a frame aligned to 16 bytes, calls, and returns, and describes the frame to the debugger.
- **Limit.** 4,064 bytes of stack arguments, with arm64's message, so the frame stays under a page and needs no stack probe.
- **Callback addresses.** A chibi function's address is its adapter's, by `lea` relative to `rip`; a C function's loads from the entries table.
- **Encoder.** `jump_through` (`jmp [rip + disp]`) and `call_through` are now checked by `make encode`: 66,457 instructions match `llvm-mc`.
- **Tests:** 49 of 49 of arm64's cases pass here, adding `callbacks`, `callback_stack_limit`, `exports`, `many_pointers` and `top_level_code`. Three exports cover the adapter's rarer paths on both backends: `spill_ints` takes a struct that C passes in its last two registers and chibi on the stack, then an integer that C passes on the stack and chibi in `r9`; `spill_floats` does the same with a struct of an integer and a float, so eight floats move down one `xmm` register and the last loads from C's stack; `wide3` returns through a hidden pointer, so the context goes to `rsi`. Eight deliberate breaks fail the cases: the `xmm` moves, the integer and float loads, the order of the integer moves, the context's register, the width of a float word's store, the offset of C's stack, and the callback's address.
- **Speed.** The corpus has no callbacks: its code, its 186.5 instructions per IR instruction and its time are unchanged.
- **The compiler's translation** (`make real` in experiments/arm64-backend) now compiles on x86-64 up to its first optional, so it becomes the real-code benchmark for this backend after step 3x.7.

## Optionals and errors (step 3x.7.1, 2026-11-29)

- **Two words.** The IR keeps a value optional as two values and two slots, its payload and a `bool`, and an error union as its payload and an error code. Calls pass the two as separate words, as arm64 does: the payload takes the next register of its own class, integer or `xmm`, and the second word the next integer register, each falling to the stack on its own when its registers run out. A result comes back in `rax`, or `xmm0` for a float payload, with the second word in `rdx`, where arm64 uses `x1`.
- **In memory.** An optional loads and stores its payload, then the flag byte right after it.
- **In structs.** An optional field of a struct counts its payload's words by their own class and its flag as an integer word, so a `?f64` field fills one `xmm` word and one integer word, as System V classes the C struct `{ double; bool; }`. This is what `optional_c_calls` passes to C.
- **Tuples** are structs in memory in the IR, so they needed nothing more.
- **Tests:** 526 functions agree with the reference interpreter, up from 453, and the backend refuses only vectors and 128-bit integers. 55 of arm64's 59 cases pass here, adding `optional_c_calls`, `value_optionals`, `stored_optionals`, `optional_branches`, `error_unions` and `wide_error_codes`. Eleven of twelve deliberate breaks fail the check or the cases: the second word's register in a result and in a return, the float result's register, the second word's argument register and stack offset, the stack area for the pair, the flag's offset in memory, the order of loads when the pointer's register is reused, a struct's flag word, a float payload kept in an integer register, and the payload's class on receipt. The survivor gives an error code the value info of a `bool`, which changes nothing, since every move of the second word is 64 bits wide and comparisons take the IR's width.
- **Speed.** The corpus has no optionals: the same code, in the same time.

## Vectors (step 3x.7.2, 2026-11-29)

- **Shape.** The IR turns a lanewise operation on a 16- or 64-byte integer array into vector values between a load and a store, so vectors never cross a call: calls pass the arrays as structs.
- **Registers.** `xmm14` holds the vector being computed, as `v29` does on arm64. A result that the next instruction reads stays there, and any other goes to a 16-byte home on the stack. `xmm15` is the scratch register, and the rare operation that needs a third register takes one from the float pool for its duration. A 64-byte vector lives in a 64-byte home, and each operation runs four times, a quarter at a time, on the same registers. The bookkeeping of homes moved from the arm64 backend to `jit.c`, and arm64's code is byte for byte the same (`make codehash`).
- **Instructions.** SSE4.2, which x86-64-v2 guarantees, has most of what arm64 uses. The rest are short sequences:
  - byte multiplies: two 16-bit `pmullw`, one for the even bytes and one for the odd;
  - byte shifts: the bytes widen to 16-bit lanes, sign- or zero-extended by unpacking the register with itself and shifting by 8, shift, and pack back;
  - 64-bit multiplies: one `imul` per lane through the stack;
  - 64-bit arithmetic right shifts: `((x ^ s) >> c) ^ s`, with the sign mask `s` from `pcmpgtq`;
  - unsigned compares flip the lanes' sign bits and compare signed, and `!=`, `<=` and `>=` invert a compare;
  - lookups: `pshufb`, after a saturating add of `0x70` sets the top bit of every index above 15, so those lanes read zero as `tbl` makes them on arm64;
  - top bits: `pmovmskb`, `movmskps` and `movmskpd`, with `packsswb` first for 16-bit lanes;
  - constants: zero by `pxor`, all ones by `pcmpeqb`, any other lane value from one 8-byte entry of the literal pool broadcast by `punpcklqdq`.
- **Encoder.** `make encode` checks each new instruction at 64 register pairs: 69,209 instructions match `llvm-mc`.
- **Tests:** 532 functions agree with the reference interpreter, up from 526, with `DEFERS` in full, and the backend refuses only 128-bit integers. 57 of arm64's 59 cases pass here, adding `vectors` and `defers`. Sixteen deliberate breaks fail the check or the cases: the unsigned bias, the swap for `<` and `>=`, the inversion for `>=`, the byte and 64-bit multiplies, the lookup's fix of large indices, the arithmetic byte shift, the 64-bit arithmetic shift, the trap on a shift count, the 16-bit top bits, the 16-bit splat, the spread of a constant across lanes, the order of operands when the right one is the current vector, the 64-byte top bits, the transfer of a 64-byte value out of an `if`, and the masking of a byte shift left.
- **Speed.** The corpus has no vectors, so its code is the same, in the same cycles. Code generation executes 1.2% more instructions per IR instruction: the compiler inlines `fetch`, `release` and `result` differently now that the vector code calls them too.

## 128-bit integers (step 3x.7.3, 2026-11-29)

- **Where they live.** A 128-bit value lives where a vector does, in `xmm14` or a 16-byte home, so loads, stores, `and`, `or`, `xor`, `if` and bitcasts go through the vector code. Arithmetic moves the first operand into `r11` and `r10` and takes the second as memory operands of its home: `add`/`adc`, `sub`/`sbb` with the overflow trap on `o` or `b`, comparisons by `cmp`/`sbb` or by `xor` and `or` for equality, negation as `0 - x`. A constant 128-bit value is built in a home with two 64-bit moves, never splatted like a vector constant.
- **Shifts.** Constant shifts use `shld` and `shrd`, with a move and a clear past 64. Variable ones need `cl`: the backend saves `rcx` with `push` and `pop` around the shift and touches no stack slot in between, then fixes counts of 64 and more after `test cl, 64`. Shifts of a vector or a 64-bit value by a 128-bit count trap unless its high word is zero.
- **Routines.** Multiplies and divisions call one of two routines that each function carries after its body when it uses them, as arm64's do. A call passes the first operand's home in `r11` and the second's in `r10`, with the mode in its two low bits. The routine saves every register it touches, writes the result over the first operand, and sets the flags so the caller traps on overflow, keeping the trap at the call site with its line; the caller checks for division by zero before the call. The multiply uses `mul` on the halves, three ways: wrapping, checked unsigned and checked signed, which multiplies the magnitudes and checks the result against the sign. The division uses two 64-bit `div` when the divisor fits in 64 bits, and a 128-step shift-and-subtract loop otherwise, as arm64's does.
- **Conversions.** Integers sign- or zero-extend into the high word. A 128-bit value narrows by checking that its high word only extends the low one. To a float, as on arm64: a value whose high word is zero converts as a 64-bit one; otherwise the backend shifts it left by its leading zeros, keeps the bits shifted out as a sticky bit, converts the top 64 bits, and multiplies by `2^(64 - n)` built in the exponent field. From a float: the high word is `x * 2^-64` truncated, and the low word what remains.
- **Calls.** A 128-bit argument takes two integer registers, or two stack words when two are not left, and a result comes back in `rax` and `rdx`, as System V passes `__int128`. A 128-bit value is one IR value but two registers, so the checker now counts 128-bit arguments among `passes_aggregates`, which keeps the backend's scan for stack arguments; without it, a slice and two 128-bit arguments filled the registers while the shortcut counted five words.
- **Tests:** nothing in the tests is refused any more. 557 functions agree with the reference interpreter, and all 59 of arm64's cases pass on x86-64, adding `int128` and `mul_high_tests`. `wide_div` divides by values of 2^64 and more, signed and unsigned, and `pair_wide_call` passes a slice and two 128-bit values, so the last one goes to the stack. 24 deliberate breaks fail the check or the cases, two of them only after those tests: the carry in an addition, the swap for `>` and `<=`, the high word in equality, the trap on negation, the large constant shift, the fix for variable shifts of 64 and more, the cross products and the carry of a multiply, the sign of a remainder, the overflow of a signed division, the division's fast path, the signed product's range, sign extension, a narrowing check, the exponent and the sticky bit of a conversion to float, the remainder of a conversion from float, a constant's high word, the order of a bit count's words, the second stack word of an argument and of a parameter, and the checker's count in both of its call paths. The random programs of `differential` caught one regression on the way: the scalar shift released its count twice after it began reading counts through the 128-bit helper.
- **Encoder.** `make encode` adds `shld`, `shrd`, `mul`, `div`, `rcl`, the ALU instructions with a stack operand and `test r8, imm8`: 69,771 instructions match `llvm-mc`. A shift by one now takes the one-byte-shorter `D1` form, as `llvm-mc` writes it.
- **Speed.** The corpus has no 128-bit values. Its code is 0.015% smaller from the shorter shifts, and code generation took 343.1 cycles per line against 347.8, with 190.0 instructions per IR instruction against 187.5 as the compiler inlines differently around the new code.

## The default on x86-64 (step 3x.7.4, 2026-11-29)

- **The switch.** `src/jit.h` defines `CHIBI_JIT_X64` on x86-64 hosts unless `CHIBI_JIT_ARM64` is defined, so `make test`, the translated compiler's tests and the debugger checks now compile and run x86-64 code there. experiments/arm64-backend's bench and codehash pass `CHIBI_JIT_ARM64`, so they keep measuring and hashing arm64's code on any host: its codehash is unchanged.
- **One test file.** `test/arm64_test.c` became `test/jit_test.c`, its suite `jit_tests`, and `make test` runs all 59 cases with whichever backend the host runs. `make cases` and its runner are gone. On x86-64 the cases now run under the address and undefined-behavior sanitizers, which found two bugs that the plain build hid:
  - A variadic call to C sized its stack arguments before the function was emitted, from the per-value types that only emission fills in, so it read another function's: under the sanitizers' memory layout `snprintf`'s twelve arguments got a stack area too small, and one overwrote a spilled value. The classes of variadic arguments now come from the IR's types, as everywhere else. The bug dates from step 3x.6.2.
  - A 128-bit parameter passed on the stack indexed the register table one past its end, without using the value.
- **The translation.** `make translated` now translates the x86-64 backend into chibi. It refused `params[-1]`, a constant negative index that C allows, so the parameter list now comes with its count at index 0. The translated compiler passes the tests, including the 59 cases, and the bootstrap.
- **macOS.** The universal test binary's x86-64 half runs under Rosetta on GitHub's Apple silicon runner, so the trap handler reads `rip` from macOS's `ucontext` there.
- **Speed.** Unchanged: the same code on the corpus, 190.1 instructions per IR instruction.

## Against arm64 (step 3x.8, 2026-11-29)

- **How.** experiments/arm64-backend's bench, built twice from one tree, once with `CHIBI_JIT_ARM64`, on the Ryzen 9 9900X pinned to one core; the builds take turns for 10 to 15 rounds, each the median of 11 runs. arm64's code is written, not run. Two corpora: the compiler's translation, 21 files and 42,946 lines, with the bench linked `-rdynamic` so that its `extern fn`s bind; and the 694,816-line generated corpus.
- **Where the gap was.** A cycle profile of the translation at step 3x.7.4 put 19% of x86-64's code generation in argument passing and calls, against 6% of arm64's:
  - each call found its callee's parameter list through three dependent loads, declaration, function type and list, and classified every parameter again: `check_is_flag_optional` and `check_is_error_pair` for each, and a walk of a struct's members for each struct, 234,000 walks in 11 compiles;
  - a function whose calls might pass stack arguments placed every call's arguments twice, once for the stack stores and once for the registers, and once more in the scan of its instructions that sizes the outgoing area. 63% of the calls sat in functions that ran the scan, and 48% took the second pass, while 9.5% pass stack arguments;
  - arm64 does none of this: the checker computes its stack area in AAPCS64's terms, and its calls read each argument's own info byte.
- **Classes per type.** `classify` stores a type's argument class and, for a struct, its System V words in one byte of `Emit.classes`, beside `info`, the first time it is asked; about 140 types per compile on the translation.
- **Plans per function type.** `build_plan` places a function type's parameters once: one entry per IR argument, its class and its register or stack word, after a head with the cursor past the named arguments, the stack words and the first refused parameter. Every call through that type reads the plan, and so does the scan, so placing a callee's arguments costs the same however many calls it has. A call stores stack arguments only when its plan has stack words or it passes variadic arguments, which are still placed one at a time. Keyed by declaration, the plans missed the cache on the generated corpus, whose 20,001 functions call each other at random, and cost it 2–3%; keyed by function type, declarations with the same signature share one, and the index takes 4 bytes per type. A call fetches its plan before it saves live values, so the loads overlap that work.
- **`most_words` and `passes_memory`.** The checker records the most 8-byte words any call passes, counting 128-bit integers and aggregates of 9 to 16 bytes as two and a result larger than 16 bytes as one more, and whether any call passes an aggregate larger than 16 bytes, which System V copies to the stack however many registers remain. They replace `most_args` and `passes_aggregates`, which counted IR values and any aggregate. The scan for stack arguments now runs in 358 of the translation's 1,293 functions, down from 495, and 353 of them pass stack arguments.
- **Tried and dropped:** finding the calls 64 opcodes at a time through `simd.h` saved 0.4% of the translation's instructions, cost the generated corpus 1.3% by changing what LTO inlined, and moved the cycles less than the noise.
- **Results,** code generation, one session:

| | Translation, cycles per line | Instructions per IR instruction | Generated corpus, cycles per line | Instructions per IR instruction |
|---|---|---|---|---|
| step 3x.7.4 | 287.1 | 254.5 | 351.5 | 190.1 |
| classes per type | 279.8 | 231.3 | 361.2 | 189.6 |
| `most_words` and `passes_memory` | 270.6 | 230.0 | 357.3 | 189.8 |
| plans per function type | 254.6 | 212.5 | 348.3 | 183.9 |
| the plan fetched first: step 3x.8 | 251.6 | 212.3 | 346.2 | 183.7 |
| arm64 | 218.4 | 185.1 | 302.7 | 160.6 |

  Step 3x.8 takes 12.4% fewer cycles than step 3x.7.4 on the translation, 15% more than arm64, where step 3x.7.4 took 31% more; two other sessions measured 11.0% and 10.7% fewer. The generated corpus never passes stack arguments, and its cycles move by up to 3% between builds that run the same instructions, as the code moves; its instructions fell 3.4%, its cycles 1.5%, and it takes 14% more than arm64, where it took 16% more.
- **What remains,** on the translation: argument passing and calls take 12% of x86-64's code generation cycles, against arm64's 6%, and the encoder 11%, against 8% for arm64's one word per instruction. x86-64 emits 1.54 instructions per IR instruction against arm64's 1.42 (186,180 against 171,613), and 1.60 against 1.32 on the generated corpus. Not yet measured: how much of that comes from the moves that two-operand instructions need, and how much from spills, with six value registers.
- **Tests.** The code is byte for byte the same over the 18,370 compilations of `make codehash`'s programs and both compiles of the translation, built for x86-64. Seven deliberate breaks: the second word of a 128-bit stack argument, a slice's second register, the stack stores of variadic calls, the stack words of variadic calls, the first register of C calls and a call with one stack word each fail `make check` or `make test`. Dropping the refusal of a parameter passes: no parameter the checker lets through is refused on x86-64 any more.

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
