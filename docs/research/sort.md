# The built-in `sort`

Built 2026-12-29. The owner agreed to a built-in name, like `max`, that a program's own `sort` comes before. The rules, the algorithm and its details are Claude's choice, for the owner to change; the rows of that date in [decisions.md](../decisions.md) hold the rules.

## 1. In use

```
sort(scores)
foes.sort(fn(a, b) => a.hp < b.hp)
near := player.at
sort(foes, fn(a, b) => distance(a.at, near) < distance(b.at, near))
```

It takes arrays, slices, `[..]T`, float vectors, and their `@soa` forms. Numbers, enums and strings need no second argument. Everything else does: `sort(foes)` is an error that shows how, as in `sort(xs, fn(a, b) => a.hp < b.hp)`. Items that compare as equal keep their order, so sorting by name and then by team gives teams sorted by name. It works at compile time too.

## 2. What others have

| Language | Keeps equal items in order | May not |
|---|---|---|
| Rust | `v.sort()`, called [driftsort](https://github.com/rust-lang/rust/blob/master/library/core/src/slice/sort/stable/mod.rs) | `v.sort_unstable()` |
| Go | [`slices.SortStableFunc`](https://github.com/golang/go/blob/master/src/slices/sort.go) | `slices.Sort`, `slices.SortFunc` |
| Zig | [`std.sort.block`, `insertion`](https://github.com/ziglang/zig/blob/master/lib/std/sort.zig) | `std.sort.pdq`, `heap` |
| Odin | [`slice.sort`, `sort_by`, `sort_by_cmp`](https://github.com/odin-lang/Odin/blob/master/core/slice/sort.odin); `stable_sort` is the same function | |
| C++ | `std::stable_sort` | `std::sort` |

chibi has one, as Odin does. A sort that may swap equal items needs no second buffer. It isn't faster for that: `std::sort` takes three times as long in the timings below.

## 3. How it works

1. It looks at how long the input keeps rising, or keeps falling. When that reaches the end, the input is sorted already, or is turned around in place.
2. Up to 8 items are sorted by insertion, which stops early on input that is nearly in order.
3. More items are sorted in blocks of 4, with 5 comparisons and no branches, into a second buffer. This is Rust's [`sort4_stable`](https://github.com/rust-lang/rust/blob/master/library/core/src/slice/sort/shared/smallsort.rs).
4. Merges then go back and forth between the two buffers. Each fills its output from both ends at once, as Rust's `bidirectional_merge` does. The two ends don't wait for each other, so the processor runs them side by side.

The second buffer lies on the stack up to 1 KB and comes from `malloc` above that, until allocators exist.

**No branch on a comparison.** Random items make every comparison a coin toss, and each wrong guess of the processor throws away the work it had begun. So the code picks an index by arithmetic, as `left +% (right -% left) *% int(first)`. The x86-64 development backend has no conditional move and runs this well too.

**A comparison that contradicts itself,** as `fn(a, b) => a.x != b.x` does, loses no item and reads nothing outside. The two ends of a merge then cross or leave a gap. The merge notices and starts over from its input, which is still whole. Rust [panics](https://github.com/rust-lang/rust/blob/master/library/core/src/slice/sort/shared/smallsort.rs) there.

**`@soa` rows** are copied into one plain buffer, sorted and copied back. A sort of columns would compare through every column it needs and move each row in pieces.

## 4. Timings

In ns per item, least of 4 runs over 1,000,000 items that are fresh in each run (Ryzen 9900X, 2026-12-29). `before` is the `sort` that the compiler itself used until then: insertion in runs of 16, then merges with branches.

| Items | GCC | before | clang | before | `chibi run` | before | `std::sort` | `std::stable_sort` |
|---|---|---|---|---|---|---|---|---|
| 100 random `u32` | 4.9 | 14.3 | 4.3 | 10.4 | 14.3 | 25.8 | 14.8 | 16.6 |
| 1,000 random `u32` | 6.8 | 23.9 | 6.1 | 14.6 | 19.3 | 41.2 | 22.3 | 24.9 |
| 10,000 random `u32` | 9.9 | 32.8 | 9.2 | 19.5 | 27.1 | 56.2 | 29.8 | 33.5 |
| 1,000 structs of 8 bytes by a number | 6.4 | 23.6 | 6.3 | 14.8 | 21.4 | 44.2 | 23.5 | 25.9 |
| 1,000 structs of 64 bytes by a number | 21.0 | 36.2 | 21.5 | 35.0 | 28.8 | 52.0 | 32.9 | 35.8 |
| 1,000 sorted `u32` | 0.2 | 0.4 | 0.3 | 0.4 | 1.2 | 1.6 | 2.5 | 2.1 |
| 1,000 falling `u32` | 0.3 | 2.9 | 0.4 | 6.5 | 1.7 | 14.9 | 1.6 | 3.8 |

Both C columns are `--release-fast`, and g++ 16 compiled the C++ with `-O2`. Builds that keep their checks take as long (6.9 and 6.3 ns for 1,000 random `u32`), because the indices can't leave the buffers and so use wrapping operators.

Benchmark data has to be fresh in every run. With the same 1,000 numbers each time, the processor learns the outcome of every branch, and the sort with branches looks twice as fast as it is.

## 5. clang turned the picks into branches

For structs of 64 bytes, clang's build took 43.8 ns an item at first, slower than the 35 before. LLVM knows that `x *% int(b)` is `x` or 0, makes a conditional move of it, and on x86-64 turns that into a branch where it feeds a load. Reading the index from a table of two didn't help; LLVM saw through that as well.

`__builtin_unpredictable` on the condition does help, and the time fell to 21.5. The C backend now writes it wherever a program multiplies a whole number by a converted `bool`. The multiplication can't overflow either, so builds with checks no longer test it. GCC still gets the multiplication, which it leaves alone.

## 6. Sorting names

Since 2026-12-31 `<`, `<=`, `>` and `>=` compare strings, so `sort(names)` works. The first byte that differs decides, and where one string ends first, the shorter one comes first. UTF-8 is made so that its bytes sort as its code points do. It isn't the order of a dictionary: `"Zoe"` comes before `"anna"`, because `Z` is 90 and `a` is 97.

`a < b` calls C's `memcmp` over the shorter length and then compares the lengths, as [Rust](https://github.com/rust-lang/rust/blob/1.90.0/library/core/src/slice/cmp.rs#L296-L318) does. Go has [assembly](https://github.com/golang/go/blob/go1.25.0/src/internal/bytealg/compare_amd64.s) of its own for it, Odin compares [8 bytes at a time](https://github.com/odin-lang/Odin/blob/74db646d3732928a0c15389a53e55ae153494d79/base/runtime/internal.odin#L331-L372), and Zig one byte at a time.

In ns per name, least of 5 runs over 32,000 paths and file names and 60,000 words and names, all shuffled first (Ryzen 9900X, 2026-12-31). They are sorted 1,000 at a time. `byte loop` is `sort(names, fn(a, b) => …)` with a loop over the bytes, which one had to write before.

| Names | GCC | byte loop | clang | byte loop | `chibi run` | byte loop | `std::sort` | `std::stable_sort` |
|---|---|---|---|---|---|---|---|---|
| File paths, 60 bytes long on average | 51.6 | 122.8 | 52.4 | 95.1 | 74.0 | 164.4 | 79.7 | 63.8 |
| File names, 17 bytes | 36.4 | 49.0 | 37.7 | 40.8 | 57.7 | 71.2 | 53.6 | 53.9 |
| English words, 4 bytes | 41.8 | 47.2 | 43.2 | 39.5 | 64.8 | 67.9 | 58.4 | 70.1 |
| Names in the compiler's source, 4 bytes | 44.7 | 45.4 | 45.8 | 38.4 | 67.3 | 65.8 | 58.4 | 57.9 |

I also tried 8 bytes at a time in chibi, with and without a look at the first byte alone. On these names it was slower than `memcmp` or as fast.

**`==` changed with it.** It was a loop over the elements. Now the lengths are compared first and then the bytes, with `memcmp`. Two equal strings of 3 to 12 letters take 1.7 ns with GCC (7.4 before), 1.9 with clang (5.9) and 3.5 in `chibi run` (10.1). A search through strings that mostly differ takes as long as before with GCC and clang, and 0.5 to 1 ns longer per comparison in `chibi run` (3.1 ns, 2.5 before). Against a literal of up to 16 bytes, one or two loads of up to 8 bytes do it, as in Go: a function that compares a name with eight literals takes 8.6 ns in `chibi run` (12.8 before), 4.2 with GCC (5.0) and 6.1 with clang (6.6).

## 7. Open

- A constant reached through a pointer, as in `p := &TABLE` and `p.sort()`, stops the program with "a write to constant data", at a line of `<sort>` and not the caller's. `sort(TABLE)` is an error.
- `sort(v * 2.0)` sorts a temporary and is accepted, though nobody sees the result.
- Input that is nearly sorted runs the whole algorithm unless it is short.
- A program with two or more `sort` functions of its own, one of which takes a slice, must write `sort(list[0..])`. Overloaded functions don't take lists or arrays for a slice yet, whatever their name.
