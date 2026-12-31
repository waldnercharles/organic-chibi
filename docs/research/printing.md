# Printing and building text

Written 2026-12-31 for the owner's decision. `any` is built since that day, so one function can print a value of every type. This sheet asks how a call to it is written, and what `print` does with the text.

**The owner chose option A, a text with marks, on 2026-12-31,** and for the end of the line to lean on Zig and Odin, where `print` writes the text as it is and a second function ends the line. Both are built; the rules are in the row of that date in [decisions.md](../decisions.md). Two names changed: `text(…)` became `format(…)`, because the scripts have a package `text`, and `list.append(…)` became `list.print(…)`, as Zig's lists have it. Everything below is the sheet as the owner read it.

**Recommendation: values inside the text, `print("saved \(saved) frames to \(folder)")`,** as a short form of `print("saved ", saved, " frames to ", folder)`. No mark can be missing, extra or of the wrong kind, nothing is allocated, and every function with a `..any` parameter takes such a text: a log, a label, an assert.

## 1. What the game and its tools print

cel-shooter has 42 lines with `printf` and 64 with `snprintf`. Five kinds cover them:

1. A message: `printf("saved %u frames to %s\n", saved, folder)`.
2. A line of the overlay, built every frame: `snprintf(line, 256, "compose and develop %.2f ms   bodies %u", ms, bodies)`.
3. A row of a table: `printf("%-10s %-9s %dx%d x%d  %s\n", r.name, …)`.
4. A path or a shell command: `snprintf(name, 512, "%s/shot-%04u.png", folder, saved)`.
5. JSON, added to a buffer piece by piece: `snprintf(w, 512, "\"width\": %d, \"height\": %d, \"batch_size\": %d", …)`.

C's way leaves four kinds of mistakes open. A mark that doesn't fit its value compiles and prints garbage. So does a missing value. A buffer of 256 to 4,096 bytes cuts a longer text without a word; one place in the game checks for that. And no mark prints a chibi `string`, a struct or an enum.

## 2. How a call is written

**Option A, a text with marks,** as in Zig, Odin, C3, C++ and Rust, or with a bare `%` as in Jai:

```chibi
print("saved {} frames to {}", saved, folder)
print("compose and develop {:.2} ms   bodies {}", ms, bodies)
print("{:<10} {:<9} {}x{} x{}  {}", r.name, r.family, r.width, r.height, r.batch, r.subject)
path := text("{}/shot-{:04}.png", folder, saved)
json.append("{{\"width\": {}, \"height\": {}, \"batch_size\": {}}}", r.width, r.height, r.batch)
```

**Option B, values in a row,** as in Go's `Print`, Python's `print` and JavaScript's `console.log`:

```chibi
print("saved ", saved, " frames to ", folder)
print("compose and develop ", shown(ms, .digits = 2), " ms   bodies ", bodies)
print(shown(r.name, .width = 10, .left = true), " ", shown(r.family, .width = 9, .left = true), " ", r.width, "x", r.height, " x", r.batch, "  ", r.subject)
path := text(folder, "/shot-", shown(saved, .width = 4, .fill = '0'), ".png")
json.append("{\"width\": ", r.width, ", \"height\": ", r.height, ", \"batch_size\": ", r.batch, "}")
```

**Option C, values inside the text,** as in C#, Swift, Kotlin, Python, D and Nim. The compiler turns each line into the one of option B, so B comes with it:

```chibi
print("saved \(saved) frames to \(folder)")
print("compose and develop \(ms, .digits = 2) ms   bodies \(bodies)")
print("\(r.name, .width = 10, .left = true) \(r.family, .width = 9, .left = true) \(r.width)x\(r.height) x\(r.batch)  \(r.subject)")
path := text("\(folder)/shot-\(saved, .width = 4, .fill = '0').png")
json.append("{\"width\": \(r.width), \"height\": \(r.height), \"batch_size\": \(r.batch)}")
```

| | A: marks | B: in a row | C: inside |
|---|---|---|---|
| Mistakes it leaves open | too few or too many values, a mark that doesn't fit | a forgotten space | none of these |
| Found when | while compiling, if the compiler knows the function; else when the line runs | - | - |
| New in the language | that check | nothing | `\(` in a string |
| JSON, C and shader text | every brace doubled | as it is | as it is |
| A text chosen at run time, such as a translation | yes | no | no |
| The overlay line, in ns (`snprintf` 52) | 65 | 60 | 60 |
| The message, in ns (`snprintf` 27) | 21 | 16 | 16 |

The times come from a prototype of 160 lines of chibi, and 64 more for A's marks, in release-fast builds with GCC. It prints structs, enums, unions, errors, lists and optionals too, and still calls `snprintf` for a float. The cost is no reason to choose.

What the others do with a wrong call: Rust, Zig and C++ refuse it while compiling. Odin and Go print `%!(EXTRA …)` into the text, and C3 `<MISSING>` ([Rust](https://doc.rust-lang.org/std/fmt/), [Zig](https://raw.githubusercontent.com/ziglang/zig/master/lib/std/Io/Writer.zig), [Odin](https://raw.githubusercontent.com/odin-lang/Odin/master/core/fmt/doc.odin), [Go](https://pkg.go.dev/fmt), [C3](https://raw.githubusercontent.com/c3lang/c3c/master/lib/std/io/formatter.c3)). Rust takes a name inside the text, `{saved}`, but no expression ([RFC 2795](https://rust-lang.github.io/rfcs/2795-format-args-implicit-identifiers.html)).

**Why C.** It is the least error-prone: each value stands where it prints. It is also the smallest: the library walks a list of values and never reads a pattern.

**What speaks against it.** Code moves into strings, where an editor must color it, and a long expression makes a text hard to read; a local with a name helps. A text that a translator writes can't hold code, so a game with translations needs a second function, such as `fill("{1} took {0} damage", …)`, whose mistakes show only when the line runs. That function can come when a game needs it.

**An earlier note said no.** [adopt-or-settle.md](adopt-or-settle.md) section 5 turned interpolation down in November, because it allocates and because the lexer finds strings 64 bytes at a time. The first reason is gone: the pieces are arguments, and nothing is joined before `print` writes. The second is small: a string with `\(` takes the lexer's existing slow path, and every other string is found as fast as today.

**Why `\(` and no prefix.** `\(` means nothing today, so every string can have it and no other string changes. C#'s and Python's `{saved}` needs a prefix, `$"…"` or `f"…"`, and doubles the braces of JSON and C.

**Where it's allowed.** Only as an argument for a `..any` parameter. `name: string = "foe \(n)"` is an error that shows the way, `text("foe \(n)")`, because joining the pieces needs memory and the call says whose.

## 3. Where the text goes

These are my choices, for the owner to change:

| Call | What it does |
|---|---|
| `print(…)` | writes to standard output and ends the line |
| `print_error(…)` | the same, to standard error |
| `text(…)` | gives a `string` in `context.temp`, which a game clears every frame |
| `list.append(…)` | adds to a `[..]u8`, for JSON and files |

- **`print` ends the line,** as in Python, Swift, Go's `Println` and C#'s `WriteLine`. All 42 `printf` lines of the game end one.
- **Each `print` is one write.** The call builds its text first and hands it to the system once. So nothing waits in a buffer that a crash or a trap would lose, nothing needs a flush, and the lines of two threads don't mix. Zig leaves both to the programmer: "Please use buffering! And don't forget to flush!" ([0.15.1 notes](https://ziglang.org/download/0.15.1/release-notes.html)). A program that writes much text adds it to a list and writes that.
- **No fixed buffer.** `text` and `append` take memory as they need it, so nothing is cut.
- **They are built in, like `max` and `sort`,** and a program's own `print` wins.
- **A list of `any`s prints its values in a row,** without brackets, so a log hands its values on:

  ```chibi
  fn log(level: Level, parts: ..any) {
      print(level, ": ", parts)
  }

  log(.warning, "\(foe.name) fell out of the level at \(foe.at)")
  ```

- **A line without an end,** such as a prompt that waits for an answer, has no function yet, because no program here writes one.

What values look like: `7`, `2.5`, `true`, `angry` for an enum, `not_found` for an error, `nil`, `[1, 2, 3]`, and `{ .name = "Ada", .hp = 7 }` for a struct. A float prints the fewest digits that read back as the same number. A pointer prints what it points to at the start, and as an address inside a value, as in Go, so a circle of pointers ends.

A type that prints in its own way, such as a color as `#ff8800`, waits until a program needs it. Until then, `\(hex(color))` calls the function.

## 4. Questions

1. **How is a call written:** A, B alone, or C on top of B? I recommend C.
2. **Does `print` end the line?** I recommend yes.
