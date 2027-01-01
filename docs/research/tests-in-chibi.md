# Tests in chibi

Written 2026-12-31 for the owner's decision. The compiler's tests move from C to chibi right after the compiler is split into packages, and the owner asked first for "better ways to write these tests using compile time features" (2026-11-30). The first two questions below are about every chibi program, the game included. The last two are about the compiler's own tests.

**Recommendation:** `@test fn stops_at_zero() { … }` marks a test. `chibi test` runs each test in a process of its own. `assert` says what it compared. The compiler's 1,123 programs with expected text stand in text files, and compile-time code makes a test of each.

## 1. The tests today

| Part | Lines of C | Lines that are quoted text | What it does |
|---|---|---|---|
| Checker | 61,424 | 58,885 | compiles 1,123 programs and compares the messages, declarations or operations |
| Backends | 42,780 | 31,908 | compiles programs, calls their functions and compares 4,009 results with the expected ones |
| Driver and packages | 9,879 | 7,578 | runs the whole compiler on small projects |
| Lexer, parser, exact numbers, debug info | 3,680 | 1,398 | compares with slow second versions, on random input too |

So 99,769 of 117,763 lines are chibi programs and the text that the compiler must answer with, in C strings. Another 2,211 lines of headers describe the compiler's structs to C.

After a change in the checker, 47 s pass until its tests have run. Nearly all of it is clang, which compiles the compiler's C with the address and undefined-behavior sanitizers.

## 2. What three prototypes show

All three run in today's chibi.

1. **The checker's tables as text files,** and a program of 129 lines that imports the compiler's packages and runs them. All 1,166 cases of today pass, and 1.6 s pass from the source to the result under `chibi run`, the compiler's own 95,000 lines included. 21 programs that never end, such as functions that need copies of themselves without end, take 1.4 s of it, and the other 1,145 take 0.2 s.
2. **31 of the backends' programs with their calls written as `assert`s.** 1,981 calls take 24 ms in `chibi run` and 3.5 s as C with GCC. 216 more must end in a trap. A function of 30 lines runs each in a child process and returns the trap's message; that takes 66 ms.
3. **All 1,123 cases read and turned into functions by compile-time code,** in 0.09 s.

For the prototypes I replaced the 7 functions that the compiler then took from C (xxHash and `src/gdb_jit.c`) with small chibi ones.

## 3. How a program marks a test

**Option A, a mark on a function,** as in Odin, C3, Hare, Rust and Swift:

```chibi
@test fn stops_at_zero() {
    foe := Foe.{ "slime", 5 }
    strike(&foe, 8)
    assert(foe.hp == 0)
}
```

**Option B, a block with a text as its name,** as in Zig:

```chibi
test "stops at zero" {
    foe := Foe.{ "slime", 5 }
    strike(&foe, 8)
    assert(foe.hp == 0)
}
```

**Option C, nothing:** a program full of `assert`s, started with `chibi run`.

| | A, `@test fn` | B, `test "…"` | C, a program |
|---|---|---|---|
| New in the language | a mark, in the form of `@inline` | a keyword, which no program can use as a name any more | nothing |
| A test that traps | the next test still runs | the same | ends the whole run |
| One test alone | `chibi test foe.chibi stops_at_zero` | needs its text | needs a flag of its own |
| Made by compile-time code | `$for row in DAMAGES { @test fn $("damage_", row.name)() { … } }` | the name must allow parts | a call in the loop |
| Stands beside the code it tests | yes, and sees what isn't `pub` | the same | no, the program must import the code |

`chibi test` runs the tests of a program's own files and folders. Any other build reads past a test without checking it. In Zig, too, tests are ["omitted from the build"](https://ziglang.org/documentation/0.15.2/#Zig-Test), and in C3 they are ["usually not compiled"](https://c3-lang.org/faq/allfeatures/).

**Each test runs in a process of its own,** which costs about 0.2 ms. An index out of range or a `nil` then fails one test, and no test sees another's globals. The Rust runner nextest [works this way](https://nexte.st/docs/design/why-process-per-test/) and gives the reason: "One test segfaulting does not take down a bunch of other tests." Odin and C3 run tests in one process and catch the signals instead, so a test that overwrote memory can break the next one.

I recommend A, as the note of 2026-11-10 did ([adopt-or-settle.md](adopt-or-settle.md), section 3.9).

## 4. What a failed test says

Today an `assert` prints `foe.chibi:10: trap: assertion failed`, without the values.

**Option A, `assert` says what it compared,** as in pytest and with Swift's `#expect`:

```
foe.chibi:10: trap: assertion failed: foe.hp == 0, where foe.hp is -3
```

**Option B, a second function beside `assert`,** such as `check(foe.hp == 0)`, which notes the failure and goes on, as in Go, Odin and Swift.

A has one name instead of two, and the `assert`s in the game say more too. The first failure ends a test, as in Rust, Zig and pytest, and the next test runs anyway. In the prototype the values cost 40 bytes of text for each `assert` and 3 to 5 KB once, and only in builds with checks. Two texts of many lines show the first line that differs.

`--release-fast` drops every `assert`. So in `chibi test --release-fast` the ones that stand in tests stay.

I recommend A.

## 5. Where the programs with expected text stand

**Option A, text files with many cases,** as in tree-sitter's [corpus](https://tree-sitter.github.io/tree-sitter/creating-parsers/5-writing-tests.html):

```
===== a field of a value that may be nil
struct Foe { speed: f32 }
fn speed(foe: ?Foe) -> f32 {
    return foe.speed
}
-----
a:3:16: `?Foe` may be nil, so it needs `!!`, `??` or a check against `nil` first
```

**Option B, strings in chibi source,** as in C now. Each line needs quotes, a `\n` and a backslash before every quote, because chibi has no string over several lines.

**Option C, one chibi file for each program,** with each message in a comment on its line, as in [Go](https://github.com/golang/go/blob/master/test/assign.go), C3 and [Rust](https://rustc-dev-guide.rust-lang.org/tests/ui.html):

```chibi
fn speed(foe: ?Foe) -> f32 {
    return foe.speed  // error: `?Foe` may be nil, so it needs `!!`, `??` or a check against `nil` first
}
```

| | A, text files | B, strings | C, a file each |
|---|---|---|---|
| Reads as plain chibi | yes | no | yes, with the editor's colors |
| Message beside the mistake | no, a line and column | no | yes |
| Declarations or operations, which 1,073 of the prototype's 1,074 cases expect beside or instead of messages | the same form | the same form | a second block at the end of the file |
| Files | about 60 | the tests' own | 1,123 |
| The move | done in the prototype, by a script | by a script | by a script; 124 cases have two messages on one line |

The cases hold 4,303 messages. In A and C a program rewrites the expected text after a change, and `git diff` shows what changed, as `tree-sitter test --update`, Rust's `--bless` and D's [`AUTO_UPDATE=1`](https://github.com/dlang/dmd/blob/master/compiler/test/README.md) do.

I recommend A. Two cases with bytes that aren't text stay strings.

## 6. What runs while compiling

The decision of 2026-11-30 names three ideas.

1. **Cases found and expanded.** With A of section 5, compile-time code reads the files and declares a test for each case: `$for case in cases("errors.txt") { @test fn $("errors_", case.name)() { … } }`. Every case gets a name, a process and a line in the report, for 0.09 s in total. The other way is one test with a loop, where the first trap ends all cases of a file. I recommend the expansion.
2. **Expected values computed by the interpreter.** A test that passes in `chibi run` and as C can also run in the compile-time interpreter, so three ways to run a program check each other. Zig's own tests do this: [`testBreakContInDefer(10); comptime testBreakContInDefer(10);`](https://github.com/ziglang/zig/blob/0.15.2/test/behavior/defer.zig). It would replace a second interpreter of 1,554 lines of C. Two things are missing: compile-time code refuses top-level variables, which 21 of the 31 programs use, and it can't expect a trap. I recommend building it after the move, as a third way for `chibi test` to run.
3. **Checks of the compiler's tables.** Built since 2026-12-03: `src/kinds/tables.chibi` doesn't compile when a row breaks the tables' rules.

## 7. What the tests run on

Commit `compiler.txt` names an earlier chibi, and that one compiles the new source together with its tests. So a fault in the new source can't hide in the code of its own tests, as today, when clang compiles them. Tests can use what that earlier chibi knows, like the source itself. CI keeps one run as C with the sanitizers, which find a use of freed memory that chibi's own checks don't.

The order of work:

1. `@test`, `chibi test` and the fuller `assert`.
2. `compiler.txt` names that commit, and the first test in chibi stands. From then on every new test is written in chibi.
3. The checker's tables, then the driver, the packages and the backends, then the small ones. Each step deletes its C.
4. The headers in `src/`, the layout checks, `build/kinds.h` and pico_unit go with the last one.

## 8. Questions

1. Does `@test fn name() { … }` mark a test? (A recommended)
2. Does `assert` itself say what it compared, with no second function? (A recommended)
3. Do the 1,123 programs stand in text files, with a program that rewrites the expected text? (A recommended)
4. Does compile-time code make a test of each case, and does the interpreter as a third way to run come after the move? (recommended)
