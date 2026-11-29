# Roadmap

Updated 2026-11-28, and with every step that changes it. This page gives the order of the work and where it stands. The owner's decisions behind the order are in [decisions.md](decisions.md), each built step's details and measurements are in [research/checker-and-ir.md](research/checker-and-ir.md) section 8, and open questions are in [research/README.md](research/README.md).

## Where things stand

- **Built:** the lexer and parser; the checker and its typed IR, through step 3k; the one-pass arm64 development backend (JIT); the C backend with `chibi build` and `chibi c`; the C-to-chibi translator and the bootstrap check; the x86-64 development backend's integers, control flow and `switch` (3x.0–3x.2), its division, shifts, bit counts and floats (3x.4), its pointers, arrays, structs and slices (3x.5), and its calls into C, callbacks and exports (3x.6); and debug info for both development backends: functions, lines, frames, failed checks, parameters, locals and types (3x.3).
- **The compiler's source is still C.** `make translated` translates it to chibi on every run, and the translated compiler rebuilds its own C byte for byte. On the Ryzen 9 9900X the translation runs within 1% of the C build's cycles.

## Now: before the switch

The owner chose on 2026-11-25 to build the x86-64 development backend and debug info in C, translated, before chibi becomes the compiler's source.

1. **3x.3 Debug info for the development backends.**
   - 3x.3.1 Function names, line tables, unwinding through gdb's JIT interface, and a perf map. Built 2026-11-27. Debug info costs 19% more code generation time than none (365.9 against 306.9 cycles per line on the Ryzen 9 9900X), and nothing when off.
   - 3x.3.2 A failed check stops at its own line, not the function's last. Built 2026-11-27: with debug info, each statement gets its own trap stubs, 2.9% more code on the corpus and 5.8% more code generation time (382.2 against 361.2 cycles per line); without, the code and its speed are unchanged.
   - 3x.3.3 Locals, parameters and their types in the debugger. Built 2026-11-28: one location per variable, since each slot has one home, and chibi's type names in both debuggers; 6.3% more code generation time with debug info (400.4 against 376.5 cycles per line), and the code is unchanged.
   - Compile speed, 2026-11-28: the debugger's object is written on another thread, a call skips its callee's members unless a parameter has a default, the checker tests for names before its `switch`, and the lexer's last-name test is branchless. All four phases take 2.0% fewer cycles on the generated corpus and 2.1% fewer on the translated compiler; with debug info, 7.9% fewer, code generation 17% fewer ([experiments/arm64-backend](../experiments/arm64-backend/README.md)). A second round the same day: register pinning and frame layout without per-slot branches, 3.2% and 4.2% less code generation on the two corpora, and `mem.prefetch`.
   - lldb: checked 2026-11-27 on x86-64 and arm64 Linux and on GitHub's macOS runner, and CI runs gdb and lldb on every push ([experiments/debuggers](../experiments/debuggers/README.md)).
2. **3x.4** Division, shifts and bit counts on x86-64, then floats.
   - 3x.4.1 Division, shifts and bit counts. Built 2026-11-28: constant divisors by shifts, masks and magic numbers as on arm64, `idiv` kept from faulting on `INT_MIN / -1`, shifts through `cl`, and bit counts from `bsf`, `bsr` and `popcnt` without a branch for zero below 64 bits; 159 functions agree with the reference interpreter, and CI now runs the x86-64 checks. The arm64 backend is unchanged.
   - 3x.4.2 Floats. Built 2026-11-28: scalar SSE2 arithmetic and conversions with arm64's range checks, NaN-correct comparisons through the parity flag, and System V's `xmm0`–`xmm7` for float arguments and `xmm0` for results; 185 functions agree with the reference interpreter, and the backend compiles the whole generated corpus, at 389.4 cycles per line of code generation against arm64's 291.
   - 3x.4.3 Host features, float constants and float locals, taken up from 3x.4's open choices, and the gap to arm64. Built 2026-11-28:
     - the encoder writes each instruction with one or two stores where it reloaded its cursor after every byte;
     - a function whose calls fit in registers skips the scan for stack arguments, from the checker's new `most_args`;
     - `tzcnt`, `lzcnt`, `shlx`, `shrx`, `sarx` and VEX three-operand float arithmetic run when `cpuid` reports BMI1, LZCNT, BMI2 and AVX, and `make check` runs every program with and without them;
     - float constants load from a pool after each function;
     - functions without calls keep float locals in `xmm8`–`xmm13`;
     - additions and subtractions that need no flags use `lea` or `neg` and `add`;
     - on arm64, float constants take one `fmov` immediate or one `ldr` from the same kind of pool, where they took two to five instructions: its code is 1.4% smaller, at the same speed ([experiments/arm64-backend](../experiments/arm64-backend/README.md)).

     Code generation on the corpus takes 337.8 cycles per line against 389.0 (13% fewer; arm64 294.3) and 186.1 instructions per IR instruction against 199.6. The instructions take 2.1% fewer bytes, and the pool adds 0.41 MB to the 17.9 MB. 189 functions agree with the reference interpreter in each run ([experiments/x64-backend](../experiments/x64-backend/README.md)).
3. **3x.5** Pointers, arrays, structs, slices, bounds checks and stack probes on x86-64.
   - 3x.5.1 Constant data, fields, indexing with bounds checks, zeroing and copying, and large frames. Built 2026-11-28: `lea` relative to `rip` for constant data, `lea` with a scaled index, 16-byte `movups` through `xmm15` with loops above 64 bytes, and the stack probe stub exercised by a 40 KB frame; 302 functions agree with the reference interpreter, up from 189. The generated corpus has no arrays, so its code and speed are unchanged.
   - 3x.5.2 Slices. Built 2026-11-28: indexing and slicing with unsigned bounds checks, slices in memory as two words, and slices passed in two integer registers or on the stack and returned in `rax` and `rdx`, as System V passes 16-byte structs; 343 functions agree with the reference interpreter, up from 302. Code generation on the corpus is unchanged at 338.7 cycles per line.
   - 3x.5.3 Structs as parameters, arguments and results, with System V's classes, so that the calls into C of 3x.6 need no second layout. Built 2026-11-28: up to 16 bytes in integer and `xmm` registers by word, larger ones copied to the stack, and large results written through a hidden pointer in `rsi`; 451 functions agree with the reference interpreter, up from 343, and the backend refuses only optionals, errors, tuples and 128-bit integers. Code generation on the corpus is unchanged at 339.9 cycles per line.
   - 3x.5.4 Parameters in argument registers, from 3x.5's open choices. Built 2026-11-29: a function without calls keeps up to four integer parameters in the registers they arrive in, as the arm64 backend does, except in `rdx` and `rcx` when a division, a checked unsigned 64-bit product or a shift by a variable without BMI2 needs them; the checker records those operations per function (`fixed_ops`). The tests' code is 4.2% smaller, and a call loop into a three-parameter function without calls runs 14–16% faster. Code generation and the checker execute the same instructions per line on the corpus, which gains 336 bytes. `make output` now times the generated code against clang on x86-64. 453 functions agree with the reference interpreter.
4. **3x.6** Calls into C on x86-64: System V's classes for structs, variadic calls, callbacks, exports and C globals.
   - 3x.6.1 arm64's backend tests on x86-64, so that the calls into C are tested by the cases that test arm64's. Built 2026-11-29: `make cases` in experiments/x64-backend runs `test/arm64_test.c` against the x86-64 backend, 41 of its 58 cases; the other 17 need calls into C (3x.6.2 and 3x.6.3) or 3x.7's types. They found two bugs in functions that C calls: a function returning a struct through memory took the hidden pointer after the context, where System V passes it first and the 2026-11-20 decision makes the context an ordinary first parameter, and a `bool` parameter kept the caller's bits above bit 7. Code generation runs at the same speed and emits 0.7% fewer instructions per IR instruction, because parameters kept in memory are stored straight from their registers.
   - 3x.6.2 Calls into C and C globals. Built 2026-11-29: an `extern fn` binds through `dlsym` as on arm64 (the binding moved to `jit.c` for both backends), takes its arguments from `rdi` on with System V's classes, gets `al` set to the number of `xmm` registers when it is variadic, and has a result narrower than 64 bits extended; an `extern` global's address loads from the entries table relative to `rip`. 44 of arm64's cases now run on x86-64, adding `calls_into_c`, `stack_arguments` and `variadic_calls`; the optionals of `calls_into_c` moved to their own case, `optional_c_calls`, which waits for 3x.7. Code generation keeps its speed and instructions per IR instruction on both backends, because chibi calls and C calls now take separate cases in the dispatch.
   - 3x.6.3 Callbacks and exports. Built 2026-11-29: an adapter lets C call a chibi function, as arm64's does: it moves the integer arguments up one register to make room for the context, stores the words that chibi's convention puts on the stack in a frame of its own, loads the default context, and jumps to the function, or calls it when it built that frame. Callbacks, exports and the program's entry now run on x86-64: 49 of arm64's 59 cases (3x.6.2 split one in two), all but optionals, errors, tuples, vectors and 128-bit integers. The corpus has no callbacks, so its code and speed are unchanged. The compiler's own translation now compiles on x86-64 up to its first optional.
5. **3x.7** Next. Optionals, errors and tuples, then 16- and 64-byte vectors and 128-bit integers. x86-64 hosts then use the x86-64 backend by default.
   - 3x.7.1 Optionals and errors. Built 2026-11-29: a value optional or an error union travels as two words, its payload by its own class and its flag or error code as an integer word, as arm64 passes them, and comes back in `rax` or `xmm0` with the second word in `rdx`; an optional in memory keeps its flag byte after the payload; and an optional field of a struct counts its payload's words by their class and its flag as an integer word, as System V classes the C struct. Tuples needed nothing more: they are structs in memory. 526 functions agree with the reference interpreter, up from 453, and 55 of arm64's 59 cases run on x86-64; the rest need vectors or 128-bit integers. Code generation on the corpus is unchanged.
6. **3x.8** Time x86-64 code generation against arm64's on the corpus.
7. **The switch.** chibi becomes the compiler's source (the Compiler rows of 2026-11-17 and 2026-11-23). The merged source must run on GitHub's macOS runner.

## After the switch

- **Compile-time code:** `$` marks compile-time names and expressions, `const` always evaluates at compile time, and a top-level `$if` may declare (decided 2026-11-25 and 2026-11-26).
- **The build program** as compile-time code in any file, adding steps to a graph that may grow (decided 2026-11-26).
- **Dependencies:** a flat list pinned by git commit or hash, fetched through the `git` command at first. The curated libraries: SDL2, SDL3, Box2D, Box3D, stb_truetype, kb_text_shape, stb_image, stb_vorbis, cgltf, Dear ImGui, ENet and Vulkan-Headers ([libraries.md](libraries.md)).
- **Generics and packages.**
- **chibi's own optimizing backend,** written in chibi once compile-time code, generics and packages exist (decided 2026-11-27). Debug builds start on the one-pass backend's code and swap in its code for hot functions while the program runs, and it replaces the C backend for release builds.
- **The C tests in chibi,** translated once chibi has what they need, such as `@test` and calls through function values (the Compiler row of 2026-11-25).
- **Still to decide,** in [research/README.md](research/README.md) under "After self-hosting": reflection, tasks and coroutines, the memory model, hot reload, targets such as WebAssembly, and the GPU recommendations.

## Long term

The 2026-11-09 goal is a chibi that needs no C compiler:

- a C header parser written in chibi, in place of clang for imports;
- chibi's own linker;
- prebuilt archives of the curated C libraries;
- a git client of chibi's own, using the operating system's TLS (decided 2026-11-27).

GPU output follows its own order: SPIR-V first, then MSL and WGSL, all from one typed IR (decided 2026-11-10).
