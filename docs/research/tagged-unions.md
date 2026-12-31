# Reading a tagged union

Written 2026-12-30 for the owner's decision. The row of 2026-11-11 in [../decisions.md](../decisions.md) settled how a tagged union is declared, built, matched and laid out ([syntax-options-data.md](syntax-options-data.md), sheet 1). It left one question open: what `foe.next.hit` means where nothing says that `hit` is the live member. This sheet asks that question and lists the small rules that go with it.

Tagged unions were built on 2026-12-31 without waiting for the answer. Until it comes, a member reads only where something shows that it is live, and any other read is an error. A program that compiles this way keeps its meaning under each option below. Section 4 describes what was built.

**Recommendation: option A.** Until it is checked, a member reads as an optional.

## 1. What is settled

```chibi
enum ActionKind: u8 { wait, walk, hit, say }

struct Hit { target: *Foe, damage: int }

union Action: ActionKind {
    wait
    walk: Vec2
    hit: Hit
    say: string
}

struct Foe { hp: int, at: Vec2, next: Action }

fn act(foe: *Foe) {
    switch a in foe.next {
        .wait => foe.hp += 1
        .walk => foe.at += a
        .hit => a.target.hp -= a.damage
        .say => show(a)
    }
    foe.next = .wait
}

fn attack(foe: *Foe, hero: *Foe) {
    foe.next = .{ .hit = .{ .target = hero, .damage = 3 } }
}
```

- `union Action: u8 { … }` makes the tag enum itself.
- In an arm with one label, `a` is that member's value. With several labels or `_`, `a` is the whole `Action`.
- `switch &a in foe.next` gives a pointer to the member, to change it in place.
- A `switch` must cover every member or have a `_` arm.
- `foe.next is .hit` tests the tag. After it, `foe.next.hit` needs no check.
- In memory it is a C struct: the tag, then a C union of the members. An `Action` takes 24 bytes on a 64-bit machine.

## 2. The question

```chibi
fn dodges(foe: *Foe) -> bool {
    return foe.next.hit.damage > 10
}
```

What does this do when the foe is walking?

**Option A: `foe.next.hit` is a `?Hit` until it is checked.** It is `nil` while another member is live. So the function above is an error, as `foe.target.hp` is while `foe.target` may be nil, and the same three things fix it:

```chibi
return foe.next is .hit and foe.next.hit.damage > 10
step := foe.next.walk ?? Vec2.{ 0, 0 }
damage := foe.next.hit!!.damage
```

The first line tests, the second takes a default, and the third traps in every build if `hit` isn't live. After a test, `foe.next.hit` is a `Hit` until something could change `foe.next`, by the rules for checked fields.

**Option B: a check at run time.** `foe.next.hit` is always a `Hit`, and the function compiles. Debug and release builds trap when another member is live, as for an index out of range. A release-fast build reads the bytes of `walk` as a damage.

**Option C: only a test gives access.** The function is an error, and only `is` and `switch` fix it. There is no default and no `!!`. This is what the compiler does today.

| | A: optional until checked | B: checked at run time | C: only after a test |
|---|---|---|---|
| `foe.next.hit.damage` with no test | error at compile time | trap, or wrong bytes in release-fast | error at compile time |
| Default in one line | `foe.next.walk ?? Vec2.{ 0, 0 }` | no | no |
| "I know it is a hit" | `foe.next.hit!!` | nothing to write | a `switch` with a `_` arm that stops |
| Cost while running | the tests you write | a test at each read the compiler can't prove | the tests you write |
| New rules to learn | none, a member follows the rules of `?T` | a new trap | none |
| Languages | Rust programs add it with a crate, `next.as_hit()` gives an `Option` ([enum-as-inner](https://github.com/bluejekyll/enum-as-inner)); Odin's `next.(Hit) or_else x` ([overview](https://odin-lang.org/docs/overview/#unions)) | Zig ([union](https://ziglang.org/documentation/0.15.2/#union)), Nim ([manual](https://nim-lang.org/docs/manual.html#types-object-variants)), Odin's `next.(Hit)` | Rust, Swift ([book](https://docs.swift.org/swift-book/documentation/the-swift-programming-language/enumerations/)), C#'s proposal ([notes of 2026-11-30](https://github.com/dotnet/csharplang/blob/main/meetings/2026/LDM-2026-11-30-discriminated-union-walkthrough.md)) |

I recommend A. The mistake shows up while compiling, a game needs the default and the `!!` now and then, and there is nothing new to learn. TypeScript narrows a union the same way, by its tag ([handbook](https://www.typescriptlang.org/docs/handbook/2/narrowing.html#discriminated-unions)).

## 3. Small rules

These follow from A and from what chibi does elsewhere. All of them are built; the row of 2026-12-31 in [../decisions.md](../decisions.md) has the rest.

| Case | Rule |
|---|---|
| `foe.next.hit = h` | makes `hit` the live member, as assigning to an optional fills it |
| `foe.next.hit = nil` | an error, since a union always has a member; assign another one |
| `foe.next.hit.damage = 4`, `&foe.next.hit` | need a test first, as reading does |
| `foe.next = .wait` | a member without a value is written like an enum's member |
| `foe: Foe` with no value | `next` starts as the member whose tag is 0, here `.wait`; if that member can't be zero, a value is needed |
| `ActionKind(foe.next)`, `u8(foe.next)` | give the tag and its number, for code that keeps tags in their own array |
| `foe.next == .wait` | an error that says `is`; two unions don't compare with `==`, as two structs with mixed fields don't |
| `a` in `switch a in …` | a copy, as in `for foe in foes` |
| A member of optional type, `target: ?*Foe` | reads only after a test or in a `switch`, since `nil` would mean two things |
| `union Result($T: type): u8 { ok: T, failed: string }` | works like generic structs |

## 4. As built

### What shows that a member is live

```chibi
if foe.next is .hit and foe.next.hit.damage > 10 { … }

if !(foe.next is .walk) { return }
foe.at += foe.next.walk

foe.next.hit = h
foe.next.hit.damage *= 2

if foe.next is .hit {
    kept := foe.next
    foe.next = .wait
    show(kept.hit.damage)
}
```

A test shows it, and so do a store and a copy of a tested union. In an arm with one label, `switch foe.next { .hit => … }` shows it also without a name for the member. In a union with two members, ruling one out proves the other.

A write to `foe.next` ends it, and so does a call that may write there. The error says which:

```
another member than `hit` may be live again, because the call to `hurt` at 17:9 may
change it at 13:26; check it again, or copy the value to a local before the call
```

These are the rules of a checked optional field, and the same code applies them. A check of `foes[i].next`, of a global, of the context or of a union behind a pointer lasts as long as one of an optional there.

### In memory and in machine code

- The tag comes first, then a C union of the members. The C that chibi writes, and a debugger, call the tag `tag`.
- With release-fast, `foe.next is .hit and foe.next.hit.damage > 10` is two compares. `foe.next = .wait` writes one byte, and `foe.next = .{ .hit = h }` the tag and the `Hit`. The other bytes keep what they held, and nothing reads them; only a constant has zeros there.
- `switch a in foe.next` copies a member only in an arm that uses `a`.

### In compile-time code

`meta.fields(Action)` lists the members, with the tag's number in `value`. So one function can print or save any union:

```chibi
fn show_any(a: *$T) {
    $for m in meta.fields(T) {
        if a.* is .$(m.name) {
            show(m.name)
            $if m.type != void {
                show(a.$(m.name))
            }
        }
    }
}
```

### In the compiler

src/unions.chibi holds the rules. A tagged union is a struct of two fields, the tag and an unnamed C union, so layouts, calls, copies and both back ends needed nothing new. The live member of a place is one more fact about it, beside "not `nil`" (src/cells.chibi).

### How it was tested

- 24,000 random programs with 1.4 million reads that the checker accepts, each compared with the tag at run time: none read a member that wasn't live.
- 5,000 random programs against a model in Python, in `chibi run`; hundreds of them also in both kinds of builds and at compile time.
- 78,000 programs with damaged tokens: an error or a program each time, never a trap in the compiler.
- Seven planted mistakes, for example a call that no longer ends a check: the two generators found each.

## 5. What comes later

- `@soa [N]Action` could keep the tags in one array and the members in another, as Zig's `MultiArrayList` does. It is an error today.
- An arm could read a large member in place instead of from a copy, where nothing in the arm writes the union.
