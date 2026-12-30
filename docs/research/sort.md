# The built-in `sort`

Built 2026-12-29. The owner agreed to a built-in name, like `max`, that a program's own `sort` comes before. The rules, the algorithm and its details are Claude's choice, for the owner to change; the rows of that date in [decisions.md](../decisions.md) hold the rules.

## 1. In use

```
sort(scores)
foes.sort(fn(a, b) => a.hp < b.hp)
near := player.at
sort(foes, fn(a, b) => distance(a.at, near) < distance(b.at, near))
```

It takes arrays, slices, `[..]T`, float vectors, and their `@soa` forms. Numbers and enums need no second argument. Everything else does: `sort(foes)` is an error that shows how, as in `sort(xs, fn(a, b) => a.hp < b.hp)`. Items that compare as equal keep their order, so sorting by name and then by team gives teams sorted by name. It works at compile time too.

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

## 6. Open

- `string` has no `<`, so `sort(names)` needs a comparison written by hand.
- A constant reached through a pointer, as in `p := &TABLE` and `p.sort()`, stops the program with "a write to constant data", at a line of `<sort>` and not the caller's. `sort(TABLE)` is an error.
- `sort(v * 2.0)` sorts a temporary and is accepted, though nobody sees the result.
- Input that is nearly sorted runs the whole algorithm unless it is short.
- A program with two or more `sort` functions of its own, one of which takes a slice, must write `sort(list[0..])`. Overloaded functions don't take lists or arrays for a slice yet, whatever their name.
