# Matrices

Written 2027-01-01 for the owner's decision. The memory layout was decided on 2026-11-10: a matrix `[C, R]f32` has `C` columns of `R` rows, `m[i, j]` is column `i`, row `j`, and a `[4, 4]f32` uploads to a GPU's `mat4x4<f32>` unchanged. What `*` means was left open. The type and the index were built the day this was written, as section 5 recommends; the operators wait for the answer.

**Recommendation:** `*` between two matrices is the product of mathematics, as in GLSL, WGSL and Odin. That changes what I recommended in November, element by element; section 2 says why.

## 1. A worked example

`move` puts a model at 5, `grow` doubles its size:

```chibi
grow: [4, 4]f32 = .[.[2.0, 0.0, 0.0, 0.0], .[0.0, 2.0, 0.0, 0.0], .[0.0, 0.0, 2.0, 0.0], .[0.0, 0.0, 0.0, 1.0]]
move: [4, 4]f32 = .[.[1.0, 0.0, 0.0, 0.0], .[0.0, 1.0, 0.0, 0.0], .[0.0, 0.0, 1.0, 0.0], .[5.0, 0.0, 0.0, 1.0]]

model := move * grow
println("{}", model)
```

| `*` is | prints | the model |
|---|---|---|
| the product | `[[2, 0, 0, 0], [0, 2, 0, 0], [0, 0, 2, 0], [5, 0, 0, 1]]` | twice as large, at 5 |
| element by element | `[[2, 0, 0, 0], [0, 2, 0, 0], [0, 0, 2, 0], [0, 0, 0, 1]]` | twice as large, at 0 |

The second result has no error and no odd number in it. The position is gone.

## 2. What `*` means

| | `a * b` | the other one | `m[i]` | a literal lists |
|---|---|---|---|---|
| [GLSL](https://github.com/KhronosGroup/GLSL/blob/0ff7b3aaa040c0d163065a30b76522ce2f9eecbe/chapters/operators.adoc) | product | `matrixCompMult(a, b)` | a column | columns |
| [WGSL](https://github.com/gpuweb/gpuweb/blob/375fd01398683db48c8b2fadab482d0abce0a9d9/wgsl/index.bs) | product | none | a column | columns |
| [Odin](https://github.com/odin-lang/odin-lang.org/blob/b1a611e8f8dbb12bda37b5104fc153de9ee4daaa/content/docs/overview.md#L2901) | product | `hadamard_product(a, b)` | | rows |
| [clang's matrix types](https://github.com/llvm/llvm-project/blob/7c74485851d0c9670565b6ee15d8e127c765996b/clang/docs/MatrixTypes.md) | product | none | an error | |
| [C3's library](https://github.com/c3lang/c3c/blob/92b1681d62952073ff79596da8838bc7605cb4cf/lib/std/math/matrix.c3) | product | none | | |
| [glm](https://github.com/g-truc/glm/blob/6f14f4792a0cde5d0cf2c910506724d61cb95834/glm/detail/type_mat4x4.hpp), [glam](https://github.com/bitshifter/glam-rs/blob/c0d86c8dbc2b3285fd5e56088851ae7e74ed0d91/src/f32/sse2/mat4.rs) | product | `matrixCompMult(a, b)` in glm, none in glam | a column in glm | columns |
| [HLSL](https://github.com/MicrosoftDocs/win32/blob/bc82a65f74ef2c4f2f44a3d7db5f7cfebfdc3583/desktop-src/direct3dhlsl/dx-graphics-hlsl-per-component-math.md) | element by element | `mul(a, b)` | a row | rows |
| [Unity.Mathematics](https://github.com/Unity-Technologies/Unity.Mathematics/blob/f53664de3dad88869a91ef8ebdbecf356e1312d5/src/Unity.Mathematics/float4x4.gen.cs) | element by element | `math.mul(a, b)` | a column | columns, or 16 numbers by rows |
| [NumPy](https://github.com/python/peps/blob/30898b2fc0250b0b75170f7cc414cd0e48247b3c/peps/pep-0465.rst) | element by element | `a @ b`, an operator added for it | a row | rows |

zmath (Zig), raymath and cglm have only functions, because Zig and C have no operators for it.

**A. Element by element, and the product is a function.** One rule for every shape, since `*` on `[4]f32` already works that way. This was my recommendation in [adopt-or-settle.md](adopt-or-settle.md) 2.14. Against it: nearly everyone who writes `projection * view * model` means the product, and the mistake is silent, as section 1 shows. NumPy chose this rule for tables of data, and its users then asked for a second operator, because "matrix multiplication is still used very heavily across all numerical application areas".

**B. The product.** What a shader writes is then what the game writes. Against it: `[4]f32 * [4]f32` works by elements and `[4, 4]f32 * [4, 4]f32` doesn't. And two grids, such as a height map and its mask, would multiply as matrices: `[64, 64]f32` times `[64, 64]f32` is 262,144 multiplications and a meaningless result.

**C. An error that names both functions.** No program can go wrong, and `mul(mul(projection, view), model)` is how it reads.

**I recommend B with a limit:** `*` takes matrices of up to four columns and four rows, as the shading languages do. A larger one is an error that says to write the loop. So the height map can't go wrong, and letting larger ones in later breaks no program.

## 3. A matrix and a vector

`m * v` treats `v` as a column: each column of `m` is scaled by one number of `v`, and the results are added. So `camera * .[x, y, z, 1.0]` moves a point.

GLSL, WGSL, Odin and glm also accept `v * m`, and read `v` as a row. For a 4 × 4 matrix that compiles too, and it gives what the transposed matrix would give. Libraries that store rows, such as [zmath](https://github.com/zig-gamedev/zmath/blob/43250209495cfb8a1a8d56c2977c563139c6eafe/src/root.zig#L10), want it that way round, so programmers write it from habit, and HLSL code has both.

**Recommendation:** `v * m` is an error: "write `m * v`, or `transpose(m) * v` to treat `v` as a row". glam has only `m * v` too. Accepting it later breaks no program.

A `[3]f32` times a `[4, 4]f32` is an error as well, because the fourth number decides whether the matrix moves a point (`1.0`) or only turns a direction (`0.0`).

## 4. What a literal lists

The index already decides it: `m[3]` is the fourth column, so the fourth inner list is the fourth column. That works today for `[4][4]f32`, and it is how GLSL, WGSL, glm and glam do it.

On paper the position stands at the right edge of a matrix, and in this literal it stands in the last line. So whoever copies a matrix from a book writes its transpose. This is the way to write it as on paper, and it runs today with a `transpose` written in chibi:

```chibi
const MOVE := transpose(([4]f32).[
    .[1.0, 0.0, 0.0, 5.0],
    .[0.0, 1.0, 0.0, 6.0],
    .[0.0, 0.0, 1.0, 7.0],
    .[0.0, 0.0, 0.0, 1.0],
])
```

16 numbers without inner lists stay an error, as today ("expected the length of `[4][4]f32`, found 16 elements"), because Odin and HLSL read such a list by rows and GLSL by columns.

One thing should change with the operators. A number fills an array wherever one is expected (2026-12-28), and that includes the items of a literal: `m: [2][2]f32 = .[1.0, 2.0]` gives `[[1, 1], [2, 2]]` without a word. I ran into it myself while writing this sheet: `T.[…]` takes the type of one element, so `([4][4]f32).[…]` with four columns is an array of four matrices, each filled from single numbers. In the list of an array of arrays a bare number should be an error that says to write the column, `.[1.0, 1.0]`.

## 5. One type or two

**A. `[4, 4]f32` is `[4][4]f32`.** Then everything that arrays can do works without new rules: `m[3].xyz = position`, `for column in m`, `m.len`, `==`, printing, generic functions such as `fn transpose(m: [$C][$R]$T) -> [R][C]T`, and C's `float view[4][4]` from a header. All of these run today. The parser writes `m[i, j]` as `m[i][j]`, so the checker and the back ends have no extra case.

**B. A type of its own,** as Odin's `matrix[4, 4]f32`, which needs conversions to and from arrays of arrays. It keeps the product away from an array of four points, `[4][2]f32`. With A, `points * 2.0` scales all four points, which is useful, and `points * points` is an error, because the shapes don't fit.

**Recommendation: A, as built.** An own type later would break only programs that mix both spellings.

## 6. What follows, as my choices

| Code | Then |
|---|---|
| `a + b`, `a - b`, `-a`, `m * 2.0`, `m / 2.0` | element by element, as everywhere |
| `m + 1.0` | an error: GLSL adds 1 to every element, and Odin reads the 1 as the identity matrix |
| `a * b` with other shapes | allowed when `a` has as many columns as `b` has rows, else an error that names both numbers |
| `m *= n` | `m = m * n`, for a square `n` |
| `a == b` | one `bool`, as decided |
| `transpose(m)`, `determinant(m)`, `inverse(m)` | functions without an import, as `dot` and `cross` |
| `identity([4, 4]f32)` | the identity; `m = 1.0` stays an error, because it could also fill the matrix |
| `inverse` of a matrix that has none | numbers that aren't finite, no trap; `determinant(m)` tells it before |
| alignment | 4 bytes, as C's `float[4][4]`; Odin's larger one would change the layout of structs shared with C |
| `perspective`, `look_at` and their like | not in the language: a depth from 0 to 1 or from -1 to 1 depends on the graphics API, so they belong beside its binding |

Two traps stay, and the documentation must name them. A `[3, 3]f32` has 36 bytes and WGSL's `mat3x3<f32>` has 48, which the layout check decided in November will report. And [raylib's `Matrix`](https://github.com/raysan5/raylib/blob/626f6c15aa341d131093c4f82c8f42784a2b535c/src/raymath.h#L156) lists its fields row by row, so `bitcast([4, 4]f32, m)` needs a `transpose` around it.

## 7. Speed

The product written as a function with `a[0] * b[i].x + a[1] * b[i].y + …` takes 3.18 ns in `chibi run` and 3.79 ns in C from GCC 16 on the Ryzen 9 9900X ([vector-math.md](vector-math.md) section 12), and a matrix times a vector 0.75 and 0.95 ns. An operator gives the same operations to the back ends, without the call.

## 8. The question

Should `*` between two matrices be the product (B, with the limit of section 2), element by element (A), or an error (C)? The rest of this sheet follows from B and can be changed later without breaking programs, except for section 5, where programs could come to mix both spellings.
