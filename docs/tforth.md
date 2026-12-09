# Typed Forth

CFabric checks the types and stack effect of each word before generating
native code. Stack entries become ordinary parameters and locals. Words call
one another through the native C ABI.

```sh
make
./cfabric examples/tforth/sum.tforth
./cfabric --lang=tforth -e ': main ( -- i64 ) 4 square 16 - ; : square ( i64 -- i64 ) dup * ;'
make test-tforth
```

Typed Forth uses `.tforth` files and the `tforth` frontend name.
`--lang=typed-forth` also works as an alias. The legacy MicroForth mode uses `.fs`,
`.fth`, and `.4th`. To build with just C and Typed Forth, use
`make FRONTENDS='c tforth' LEGACY_MICRO=0`.

Each example prints its result and exits with status zero when its checks pass.

| Example | Demonstrates |
| --- | --- |
| [factorial.tforth](../examples/tforth/factorial.tforth) | Recursive calls and conditional returns. |
| [fibonacci.tforth](../examples/tforth/fibonacci.tforth) | Carrying two sequence values and a counter through a loop. |
| [gcd.tforth](../examples/tforth/gcd.tforth) | Euclid's algorithm with a loop and remainder. |
| [sum.tforth](../examples/tforth/sum.tforth) | Reading a borrowed slice in a loop. |
| [first_negative.tforth](../examples/tforth/first_negative.tforth) | Searching a borrowed slice and mutating its owner after both views are consumed. |
| [ownership.tforth](../examples/tforth/ownership.tforth) | Borrowing, mutating after the borrow ends, and transferring ownership. |
| [c_interop.tforth](../examples/tforth/c_interop.tforth) | Calling C's `puts` and `abs`. |
| [string_compare.tforth](../examples/tforth/string_compare.tforth) | Passing two C strings to `strcmp` and interpreting the result. |
| [wrapping_counter.tforth](../examples/tforth/wrapping_counter.tforth) | Using explicit wrapping arithmetic at the signed integer boundary. |

## Words and control flow

A word definition has the form `: name ( inputs -- result ) body ;`. The
rightmost input is on top of the stack. A word can take up to 16 inputs and
return one scalar (`i32`, `i64`, or `bool`) or leave the output side empty.
Inputs also accept `cstr`, `slice`, and `owned-slice`. Define names as lowercase
C identifiers starting with a letter. Calls and built-in words are case-insensitive.
Definitions can call later definitions and can recurse.

`if` consumes a `bool`. Both sides of `if ... else ... then` must produce the
same stack shape. Omitting `else` gives the false branch an empty body.
`begin ... while ... repeat` runs the test up to `while`, which consumes a
`bool`. If true, execution runs the body and returns to `begin` with the
original stack shape. If false, execution continues after `repeat` with the
stack left by the test. Joins also check that owners and the sources of their
borrows agree.

Use `( ... )` for comments and a backslash for a line comment. Literals are
signed decimal `i64` values and `true` or `false`. Integer words include
`+`, `-`, `*`, `/`, `mod`, `=`, `<>`, `<`, `<=`, `>`, and `>=`.
Addition, subtraction, and multiplication trap on signed `i64` overflow.
Division rounds toward zero. Division and remainder trap on a zero divisor
or on `INT64_MIN` with a divisor of `-1`. Use `wrap+`, `wrap-`, or `wrap*` for
explicit arithmetic modulo 2⁶⁴. Boolean words are `and`, `or`, and `not`. Stack words are
`dup`, `over`, `swap`, `rot`, `-rot`, `2swap`, and `drop`.

Double-quoted literals push `cstr` values. They support `\n`, `\r`, `\t`,
`\\`, and `\"`. `type ( cstr -- )` prints text and `. ( i64 -- )` prints
a decimal integer followed by a newline. `i32>i64` widens a signed integer.
`i64>i32` checks the range and traps on overflow. Checked arithmetic and
narrowing use CFabric's existing integer lowering on ARM64, x86-64, RV64, and
WebAssembly. Targets without integer traps reject these checked words.

## Slices and ownership

| Word | Stack effect |
| --- | --- |
| `slice-new` | `( i64 -- owned-slice )` |
| `borrow` | `( owned-slice -- owned-slice slice )` |
| `slice-len` | `( S -- S i64 )` |
| `slice@` | `( S i64 -- S i64 )` |
| `slice!` | `( owned-slice i64 i64 -- owned-slice )` |
| `drop` | `( owned-slice -- )` releases the allocation. It discards other values. |

`S` is either slice type. Indices start at zero. `slice!` takes the index
below the value. `slice-new` returns a zero-filled slice and aborts on an
invalid length or allocation failure. Indexing aborts for out-of-range
indices. Slice words require a hosted native target. Slice lengths must fit
in the target's signed pointer difference type after scaling to bytes.

An owned slice can be moved around the stack or transferred to a word
that takes `owned-slice`. Every normal path must consume each owner by
releasing it or transferring it. A borrow lives while any copy of its
`slice` remains on the stack. During that time, the compiler rejects writes
to the owner, releases, and transfers. Passing a `slice` to a word consumes
that view argument. Word results are scalars, so a borrow cannot escape
through a return. TForth checks these rules in its typed stack before
lowering. Branches and loop back-edges must agree on the types, owners, and
borrow origins they carry.

## Calling C

Declare a fixed-arity C function with `extern name ( inputs -- result ) ;`
and call it by name. Match the C prototype using `i32` for `int`, `i64` for
`long long`, `bool` for `_Bool`, and `cstr` for `const char *` arguments.
Results can be `i32`, `i64`, `bool`, or empty for `void`. C callees receive
`cstr` arguments as read-only, NUL-terminated strings for the duration of
the call. `extern` is a trusted declaration. The callee must honor the ABI,
return normally, and preserve the lifetime of TForth values.

```forth
extern puts ( cstr -- i32 ) ;

: main ( -- i64 )
    "Hello from TForth" puts drop
    0
;
```

The JIT resolves libc functions and symbols registered through `cf_add_symbol()`.
Use `./cfabric --link caller.tforth helper.c` to JIT-link a C source file.
On hosts with native linking, `./cfabric -o caller caller.tforth helper.c`
writes an executable. Extern calls and printing require a hosted native target.

## Calling TForth and building programs

A `slice` parameter in a TForth word expands to `const long long *` followed
by a `long long` element count.
An `owned-slice` parameter uses `long long *` and the same count. C callers
must supply a valid, initialized array for the duration of the call. A null
pointer can represent an empty slice. Entry guards reject negative or
oversized lengths, null pointers for nonempty slices, misaligned addresses,
and ranges whose end wraps. Two shared views can overlap. A range that
overlaps an owned argument, or shares its nonnull base address, aborts before
the word runs. `cstr` entries also reject null.

C callers must establish the actual allocation extent, lifetime, and aliases
outside the argument list. Ownership transfers require a uniquely owned,
`free`-compatible allocation with the stated extent. C string callers must
provide readable, NUL-terminated storage. Runtime traps terminate without
unwinding. Normal ownership cleanup follows the word's stack effect.

To run a file directly, define `main` with `( -- i64 )`. It lowers to C
`int main(void)`. Library words can be compiled with
`cf_compile_typed_forth()` and looked up with `cf_get_fn()`. The hosted
output modes can also compile `.tforth` files to native objects or
executables.

```sh
./cfabric -o /tmp/forth-sum examples/tforth/sum.tforth
/tmp/forth-sum
```

tyForth's tagged stack values served as a design reference. [tyForth](https://github.com/rthelen/tyForth)
