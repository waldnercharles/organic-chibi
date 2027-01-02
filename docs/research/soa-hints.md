# When `@soa` pays, and how `chibi hints` finds it

Built 2027-01-02. The owner asked for it on 2026-12-09: "I was hoping static analysis could just give a hint as to when it might be worthwhile to try @soa." The command's name, its rule and its limits are Claude's choices, for the owner to change; the row of that date in [decisions.md](../decisions.md) holds the rule.

## 1. In use

`game.chibi` moves sparks, removes the dead ones and counts the bright ones:

```
struct Spark { x: f32, y: f32, dx: f32, dy: f32, life: f32, hue: u8 }
struct World { sparks: [..]Spark, lit: int }

fn move(world: *World, dt: f32) {
    for &spark in world.sparks {
        spark.x += spark.dx * dt
        spark.y += spark.dy * dt
        spark.life -= dt
    }
}
```

`chibi hints game.chibi` checks the program and reads its loops, but doesn't run it:

```
game.chibi:2:16: try `@soa [..]Spark` for `sparks`, so that loops can handle several elements at once
game.chibi:5:10: this loop uses 20 of the 24 bytes of each `Spark`
game.chibi:25:10: this loop uses 1 of the 24 bytes of each `Spark`
```

With `sparks: @soa [..]Spark`, and nothing else changed, the program runs 1.4 times faster with GCC and 1.5 times with clang. The command prints nothing when no list is worth a try. The declaration still decides the layout, and only the programmer changes it.

## 2. What decides

The first plan was to look for loops that use a small share of each element's bytes. Timings say that this isn't what decides. What decides is whether the C compiler can turn the loop into vector instructions, which handle 4 to 16 elements at once. With the fields of one element side by side it mostly can't.

179 loops were timed in both layouts, with GCC 16.2 and clang 22.1, `--release-fast`, on a Ryzen 9 9900X. The elements have 56 bytes, except where the table says so. The numbers say how many times faster the loop is with `@soa`:

| Loop body | GCC, 1,000 elements | GCC, 50,000 | clang, 1,000 | clang, 50,000 |
|---|---|---|---|---|
| `p.x += p.vx * dt` | 4.0 | 6.8 | 3.8 | 7.0 |
| `p.pos += p.vel * dt` | 1.9 | 3.4 | 3.4 | 3.8 |
| `p.life -= dt` | 3.5 | 9.0 | 6.3 | 11.7 |
| `n += int(p.hp)` | 2.8 | 4.5 | 2.8 | 4.4 |
| `if p.life > 0.5 { n += 1 }` | 1.8 | 2.6 | 1.1 | 1.4 |
| `p.hit = false` | 64 | 133 | 69 | 139 |
| `p.sx = sqrt(p.x * p.x + p.y * p.y)` | 2.1 | 2.2 | 1.4 | 2.0 |
| four additions that use all 64 bytes of an element | 1.8 | 1.5 | 1.4 | 1.3 |
| `f += p.x` | 1.0 | 1.1 | 1.0 | 1.1 |
| `if p.x < best { best = p.x; n = i }` | 1.1 | 1.1 | 1.1 | 1.1 |
| `p.sy = sin(p.x)` | 1.0 | 1.0 | 1.3 | 1.2 |
| `others[i] = p.*` | 0.2 | 0.3 | 0.2 | 0.3 |

- A loop that uses every byte gains, and `f += p.x`, which uses 4 of 56 bytes, doesn't: additions of floats must happen in order, so the C compiler may not put several into one instruction.
- Copying a whole element to another list gets 3 to 5 times slower. The fields are gathered one by one and then read back as one block, and the processor has to wait for that.
- A search such as `for &foe in foes { if near(foe, shot) { foe.hp -= 1; break } }` gains 3 to 4 times with GCC and up to 1.2 times with clang. What it does with the foe that it found happens once, outside of the loop.
- A loop that calls a function behaves like the same code written in the loop, since both C compilers put small functions in place of their calls. `pull(world, foe)`, which reads `world.pull` and writes `foe.y`, gains 4 to 6 times. When the function also counts in `world.count`, or takes the next random number from `world`, the loop gains nothing.
- In builds with run-time checks most of these loops gain as much. Loops that add or multiply integers gain less, mostly 1.2 to 2.2 times, because each sum has a check.

## 3. What `@soa` costs

330 programs made at random, each with one list and 1 to 5 loops over it, were timed in both layouts. Fitted to their times, one element costs or saves about this much:

| What the code does | Time per element |
|---|---|
| a loop in order that can use vector instructions | saves 0.16 to 0.22 ns, and 0.56 ns when the list is larger than the cache |
| another loop in order | costs 0 to 0.15 ns |
| a line that reads some fields of one element, at a computed place | costs 0.1 ns for each field after the first |
| copying a whole element to another list or to a function | costs 0.8 ns and 0.14 ns for each field |

## 4. The rule

The hints weigh savings against costs for each list: a member of a struct, a variable or a named local whose type is `[..]T`, or `[N]T` with at least 32 elements. A list gets a hint when two things hold:

- Its loops save at least 1.5 times what the rest costs.
- They save at least a twentieth of the time that all loops over this list take. A loop that plays 32 voices into a buffer may spend 99% of its time on the buffer, and then the layout of the voices doesn't matter.

The lists with the most to gain come first, at most ten.

**A loop can use vector instructions** when it walks the list in order, holds no other loop and no `switch`, calls only small functions without loops (and what they read and write counts as if it stood in the loop), doesn't divide an integer by a variable, writes memory in every round or never, and keeps nothing from one round to the next except counters and integer sums, minima and maxima. Code that ends in `break` or `return` doesn't count as part of the loop.

**How often code runs** is an estimate, since nothing is run:

- A loop over a list counts as 64 rounds, one with a constant bound as that many (at most 64), and any other as 8. The estimates multiply through nested loops and through calls. HP's compiler found that such estimates, carried along the calls from `main`, agree well with measured profiles (a correlation of 0.89, against 0.69 when each function is judged by itself; [Hundt et al., CGO 2006](https://web.eecs.umich.edu/~mahlke/courses/583f23/lectures/Dec4/group21_paper.pdf)).
- Code behind an `if` counts for a third of the rounds, and an `else` for two thirds. HP assumed one half. Counted in the compiler and in cel-shooter, the code behind an `if` runs in 34% of the cases inside of loops (the mean of 1,652 places) and in 30% elsewhere (4,807 places).
- Putting an element into a list or taking it out (`push`, `insert`, `pop`, `remove`, `swap_remove`) counts for a sixteenth. An element enters and leaves a list once, while the loops come by in every frame. In cel-shooter, one body in 342 is removed per round. A program that calls `clear` on lists of this type fills them anew each time, so there `push` counts in full.

**A list that a function takes as a slice** hands what happens to it back to the list that was passed.

Elements of at most 16 bytes whose fields are all used, such as `struct Vec { x: f32, y: f32 }`, count neither way: GCC and clang already handle them well (1.0 to 1.4 times).

## 5. How good the hints are

The costs and the limits were set with the first 330 random programs. The other 140 are new ones:

| Programs | Hints | Faster by 10% or more | About equal | Slower | Mean with a hint | Mean without |
|---|---|---|---|---|---|---|
| 330, used to set the rule | 177 | 155 | 16 | 6 | 1.84 | 0.81 |
| 70 new ones, GCC | 39 | 33 | 4 | 2 | 1.88 | 0.91 |
| 70 new ones, clang | 43 | 38 | 2 | 3 | 1.66 | 0.89 |

11 programs without a hint in the new sets would have gained 1.3 times or more, and 29 would have lost.

Random programs aren't typical ones, so 22 small programs were written the way parts of a game are, and each of their 28 lists was timed in both layouts. Seven lists got a hint. With `@soa` the whole program then runs this many times faster:

| Program | List | GCC | clang |
|---|---|---|---|
| dims a picture and draws a square into it | `pixels` | 3.9 | 11.0 |
| moves 500 foes and 100 shots, and looks for hits | `foes` | 3.1 | 0.96 |
| spreads light over a tile map | `tiles` | 3.0 | 2.2 |
| moves sparks and removes the dead ones | `sparks` | 1.6 | 1.7 |
| steers a crowd of 3,000 | `crowd` | 1.3 | 1.4 |
| moves 1,000 tweens along | `tweens` | 1.1 | 1.9 |
| moves a mesh and measures its bounds | `vertices` | 1.1 | 0.7 |

The mesh is a wrong hint for clang. It compiles the search for the bounds far better in the plain layout, though only when the other two loops stand in the same program.

The other 21 lists got none. With `@soa` their programs would run 0.8 to 1.1 times as fast with GCC, and 0.8 to 1.5 times with clang. The 1.5 is a list of 2,000 lights.

- **cel-shooter** gets no hint, and that is right: with its usual 57 to 561 bodies, `@soa` for `bodies` makes a step 5 to 10% slower, because the collisions jump from body to body.
- **The compiler** gets nine hints, all for lists that are short when it runs, so there is nothing to win. That is the weakness of estimates: they can't see how long a list is or how often a function runs.

## 6. What the hints don't see

- How long the lists are and how often each loop runs. Counting both in `chibi run` is the next step.
- Loops that gain only when the list is larger than the cache.
- `if p.hp > most { most = p.hp }`, which gains 3.6 to 8.9 times for an `i32`. Written as `most = max(most, p.hp)` it counts.
- Slices, since a slice doesn't own its elements, and lists that C code gets as a `[*]T`, since C needs the plain layout.
- Lines that keep a plain `*T`. After the change the compiler's errors name them.
