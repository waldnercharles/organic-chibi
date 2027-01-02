# Files and processes

Written 2027-01-02 for the owner's decision. Packages such as `std/fs` and `std/process` reach the operating system, while compiling and at run time alike (decided 2026-12-04), and their operations and names were to come as options first. The tests in chibi need them next, then the build program.

**Recommendation:** 13 operations for files and 8 for processes, listed in section 5. Reading a file gives a `[..]u8` that the caller owns. A command is a list of words, and one that fails is an error, unless the caller asks for its exit code. Errors have plain names, such as `error.not_found`.

Both packages exist as trials, 445 lines in today's chibi. `scripts/nightly-speed.chibi` and a test of the compiler run on them, and every example below comes from a program that ran.

## 1. Who needs what

| | `scripts/` | the compiler | its tests, in C | cel-shooter and its tools |
|---|---|---|---|---|
| files read or written | 18 | 8 | 137 | 1 |
| folders made | 4 | 1 | 46 temporary ones | 2 |
| other uses of files and folders | 14 | 11 | 46 folders removed | 1 |
| commands run | 21 | 4 | 124 | 4 |
| settings of the environment | 4 read | 12 read | 40 changed | |

## 2. Two worked examples

**A script.** The two steps that unpack a commit, and the end of the nightly run:

```chibi
import "std/fs"
import "std/process"

fn unpack(from: string, commit: string, to: string) -> !void {
    try process.run(.["git", "clone", "-q", "-s", "-n", from, to])
    try process.run(.["git", "checkout", "-q", commit], .folder = to)
}

date := try process.output(.["date", "+%Y-%m-%d %H:%M"])
try fs.append(log_path, format("## {}: no commits since {}\n\n", date, head[0..7]))
```

With a misspelled commit it prints what `git` says, and then where the script was (one more line, inside the package, is left out here):

```
error: pathspec 'mian' did not match any file(s) known to git
nightly.chibi:13: error: failed
    nightly.chibi:6 in unpack
```

Today each helper in `scripts/shell` ends the program itself when something fails, so a program that wants to go on can't use them. With errors, `try` does the same in one word, and `catch` goes on.

**A test.** It builds a program from two files, runs it and looks at how it ended:

```chibi
fn builds_programs() -> !void {
    folder := try fs.make_temp_folder()
    defer fs.remove_all(folder) catch { }
    try fs.write(format("{}/main.chibi", folder), MAIN)
    try fs.write(format("{}/double.chibi", folder), DOUBLE)

    try process.run(.[chibi, "build", "main.chibi", "double.chibi", "-o", "main"], .folder = folder)
    done := try process.capture(.["./main"], .folder = folder)
    assert(done.code == 3 and done.out == "0 arguments\n42\n")
    done = try process.capture(.["./main", "x"], .folder = folder)
    assert(done.signal == 6 and done.err == "double.chibi:2: trap: integer overflow\n")
}
```

An `assert` that fails stops the program at once and runs no deferred code, so the folder stays. The runner of `chibi test` outlives the test, so it can hand out the folder and remove it, as [Go's `t.TempDir()`](https://pkg.go.dev/testing#T.TempDir) does.

## 3. What reading a file gives

| | A, a `[..]u8` | B, a `string` in `context.temp` | C, a `string` from `context.allocator` |
|---|---|---|---|
| Who frees it | the caller, with `text.free()`; the list knows its allocator | nobody | the caller, who must still have the same allocator |
| A mistake with it | forgotten: the memory stays taken | kept past `context.temp.reset()`: the text changes under the program, without an error | forgotten, or freed with another allocator |
| Where a `string` is wanted | passes | passes | passes |
| In `println("{}", text)` | prints numbers, `[35, 32, …]`, unless written `string(text)` | prints the text | prints the text |
| Can change or grow | yes | after a copy | after a copy |
| As in | [Rust](https://doc.rust-lang.org/std/fs/fn.read.html) | [C3's `load_temp`](https://github.com/c3lang/c3c/blob/master/lib/std/io/file.c3) | [Odin](https://github.com/odin-lang/Odin/blob/master/core/os/file_util.odin), [Zig](https://codeberg.org/ziglang/zig/src/branch/master/lib/std/Io/Dir.zig) |

I recommend A. A file is often large and outlives a frame, and its worst mistake is a leak. The numbers are its weak side: 3 of the 10 reads in `scripts/` print parts of the text with `{}`. The first run shows it, but the compiler doesn't.

`fs.read` takes no allocator, since library code allocates from the context (decided 2026-11-18). `context.allocator = &context.temp.allocator` in front of it, in the same block, gives B for a script or a frame.

Short results stand in `context.temp`, as the text of `format` does: names, paths and what a command printed.

## 4. Running a command

**How it looks:**

| | A, a list and settings by name | B, words as arguments | C, one text |
|---|---|---|---|
| | `process.run(.["git", "log"], .folder = root)` | `process.run("git", "log")` | `process.run("git log")` |
| A folder, settings, input | by name, behind the list | no place: nothing may follow the words, so each needs a function of its own | by name |
| A command put together step by step | a `[..]string` passes as it is | `process.run(..words)` | the program must quote each name with a space in it |
| As in | Python, Zig, Odin | Go, whose settings are fields that are set afterwards; `scripts/shell` today | C's `system` |

I recommend A. It costs three more characters than B and never needs quotes.

**What an exit code other than 0 is:**

| | |
|---|---|
| [Go](https://pkg.go.dev/os/exec#Cmd.Run), and the Rust libraries for scripts [duct](https://docs.rs/duct/latest/duct/struct.Expression.html#method.run) and [xshell](https://docs.rs/xshell/latest/xshell/struct.Cmd.html#method.ignore_status) | an error |
| [Rust](https://doc.rust-lang.org/std/process/struct.Command.html#method.status), [Odin](https://github.com/odin-lang/Odin/blob/master/core/os/process.odin), [Zig](https://codeberg.org/ziglang/zig/src/branch/master/lib/std/process.zig), [Nim](https://nim-lang.org/docs/osproc.html#execCmdEx) | a number in the result, which the caller must look at |
| [Python](https://docs.python.org/3/library/subprocess.html#subprocess.run) | a number, or an error with `check=True` |

A number in the result is easy to forget, and the script then goes on after a failed step. So I recommend three functions:

- `process.run(words)` prints where the program prints and reads what it reads. A code other than 0 is `error.failed`.
- `process.output(words)` gives what the command printed, without the line end behind it, as `$(…)` in a shell, duct and xshell do. Its error messages still appear. A code other than 0 is `error.failed`.
- `process.capture(words)` gives the code, the signal and both outputs as they are, for tests and for commands such as `diff`, whose code is an answer.

After a crash, `code` is 128 plus the signal, as a shell shows it. So 0 always means success. A command whose output is kept gets no input unless the call gives one, as in Go, Rust and Zig; otherwise a test could wait for a key.

**How the output is kept:** in temporary files that have no name, and not in pipes. Several commands can then run at once without one of them blocking on a full pipe, and a command that leaves a program running in the background doesn't hold up its caller: `sh -c "sleep 2 & echo started"` returns at once, where a pipe waits 2 s. Go has a [setting](https://pkg.go.dev/os/exec#Cmd) for that case, `WaitDelay`. Files cost 0.01 ms more for each command, and 50 ms more for 200 MB of output.

## 5. The operations

```chibi
fs.read(path) -> Error![..]u8
fs.write(path, bytes, executable = false)
fs.append(path, bytes)
fs.exists(path) -> bool
fs.info(path) -> Error!Info
fs.list(folder) -> Error![]Entry
fs.real_path(path) -> Error!string
fs.make_folder(path)
fs.make_temp_folder() -> Error!string
fs.copy(from, to)
fs.rename(from, to)
fs.remove(path)
fs.remove_all(path)
```

- `write`, `append`, `make_folder`, `copy`, `rename` and both `remove`s give `Error!void`.
- `Info` holds `kind` (`.file`, `.folder` or `.other`), `size` and `changed`; `Entry` holds `name` and `kind`.
- `list` sorts by name, as [Go](https://pkg.go.dev/os#ReadDir) does, so a build comes out the same on every machine. [Rust](https://doc.rust-lang.org/std/fs/fn.read_dir.html) gives the order of the file system, which "can change between calls".
- `make_folder` also makes the folders above, and an existing folder is fine. `remove` takes a file or an empty folder. `remove_all` takes a folder with everything in it, never follows a link out of it, and a missing one is fine.
- `fs.Error` is `error.{ not_found, no_access, exists, not_a_folder, is_a_folder, not_empty, disk_full, failed }`.

```chibi
process.run(words, folder, env) -> Error!void
process.output(words, folder, env, input) -> Error!string
process.capture(words, folder, env, input, seconds) -> Error!Outcome
process.start(words, folder, env, input, keep) -> Error!Process
process.wait(p, seconds) -> Error!Outcome
process.stop(p)
process.env(name) -> ?string
process.exit(code)
```

- Everything behind `words` has a default and is named in the call. A program name with a `/` in it is looked up from `folder`, as in Go and Python.
- `env = .[.{ "LANG", "C" }]` adds settings to those of the program.
- `start` doesn't wait, so several commands run at once. With `.keep = true`, `wait` gives their output.
- After `seconds`, the command is stopped and the result is `error.timed_out`.
- `exit` runs no deferred code, as in [Go](https://pkg.go.dev/os#Exit) and [Rust](https://doc.rust-lang.org/std/process/fn.exit.html).
- `process.Error` is `error.{ not_found, no_access, failed, timed_out }`.

The names say "folder", as chibi's documents do, where C, Go, Odin and Zig say "directory" or "dir".

An error can't carry the path. The trace names the line of the call, and for a command its own message stands above it.

## 6. While compiling

Both packages do the same there, in the interpreter. The compiler carries out the system calls below them itself, so this code needs no C and reads the same for every host and target. `process.exit` is an error there.

A relative path starts at the folder in which the program or the compiler was started. A file that belongs to the source, such as a table of levels beside it, needs a name for the source's own folder; that comes with the options for the build program.

## 7. Left out for now

- Open files that are read in pieces, and watching for changes.
- Pipes between commands. `scripts/time-trees.chibi` runs two programs that signal each other through pipes, and keeps its few C calls for that.
- Changing the program's own environment or folder, which all its threads share. For a program with several threads on Linux or macOS, Rust's documentation says ["the only sound option is to not use"](https://doc.rust-lang.org/std/env/fn.set_var.html) such functions. The C tests change settings 40 times before they call the driver; in chibi, the started compiler gets them through `env`.
- Searching and splitting text, `scripts/text` today. It becomes a package of its own, `std/text`, after these two.

## 8. Questions

1. Does reading give a `[..]u8`? (A of section 3)
2. Is a command a list of words, with its settings by name? (A of section 4)
3. Is an exit code other than 0 an error, except in `capture`?
4. Do the operations and names of section 5 suit you?

I recommend yes to all four.
