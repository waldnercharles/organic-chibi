# Debuggers on JIT code

`host.c` compiles `debug.chibi` with `JIT_DEBUGGER | JIT_PERF_MAP` and calls the function named on its command line. It uses the x86-64 backend on x86-64 hosts and the arm64 backend elsewhere. `host FILE FUNCTION SYMFILE` also writes the object that the debugger reads, for `llvm-dwarfdump` and `readelf`. Under a debugger the object is written before the code runs; otherwise another thread writes it, and `host` waits for it with `native_wait`. These checks run under the debugger, so they cover the first case; `test/symfile_test.c` and the arm64 differential test cover the second.

`make gdb` and `make lldb` run the debugger on it twice and check the output:
- a pending breakpoint on `debug.chibi:5` binds when the code registers, and stops in `fib`;
- the backtrace walks `fib`, `sum` and `run` into C's `main`;
- `next` steps over a recursive call to the next line, twice;
- `finish` returns to `sum` at line 13;
- the program runs to its end, and the perf map names each function;
- a trap stops at the line of the check that failed, `cube`'s first line, with a backtrace through `boom` to `main`.
- stopped in `locals`, the parameters and locals show their values, with chibi's type names, and the backtrace shows the arguments.

A third run stops in `types.chibi`'s `shapes` and prints a struct parameter, a float, a struct changed through a pointer, an array, a string, a slice and an enum. Since step 3x.5.3 it runs on x86-64 hosts too. A fourth, for gdb only, stops in `overlap` and prints a struct with unnamed members and a packed struct. Another stops in `walk` and prints a local struct whose fields the compiler keeps apart, some in registers and some on the stack; gdb marks the fields that nothing reads as `<optimized out>`, and lldb shows them as 0. Another stops in `changes`, which assigns to the context, and prints the function's own copy as a variable named `context`. A function that only reads the context has no such variable. One more stops in `hurt` and prints optionals, which show as `{value = 7, present = true}`, and a kept failure, which shows as `{value = 0, error = broken}`. The last stops in `decide` and prints a tagged union, which shows the name of its live member in `tag`. gdb passes 23 of 23 checks and lldb 18 of 18, on x86-64 and arm64.

lldb loads JIT code through gdb's interface only when `plugin.jit-loader.gdb.enable` is on, which is the default on Linux and not on macOS, so the check turns it on. `make lldb LLDB=lldb-18` picks another lldb, as on Ubuntu.

CI runs both debuggers on x86-64 and arm64 Linux, and lldb on macOS.
