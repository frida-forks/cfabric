# Typed Forth

CFabric checks the types and stack effect of each word before generating
native code. Stack entries become ordinary parameters and locals. Words call
one another through the native C ABI.

```sh
make
./cfabric examples/tforth/sum.tforth
./cfabric --lang=tforth -e '." Hello, Forth!" CR 21 2 * .'
make test-tforth
```

Typed Forth uses `.tforth` files and the `tforth` frontend name.
`--lang=typed-forth` also works as an alias. The legacy MicroForth mode uses `.fs`,
`.fth`, and `.4th`. To build with just C and Typed Forth, use
`make FRONTENDS='c tforth' LEGACY_MICRO=0`.

The batch examples print their results and exit with status zero when their
checks pass. The examples that use `extern` require `--tforth-unsafe`.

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
| [strings.tforth](../examples/tforth/strings.tforth) | Passing a Forth string's address and length to a word that prints it. |
| [stdlib/demo.tforth](../examples/tforth/stdlib/demo.tforth) | Linking reusable TForth math and text words. |
| [json_demo.tforth](../examples/tforth/json_demo.tforth) | Validating JSON and printing a token from the input buffer. |
| [repl.tforth](../examples/tforth/repl.tforth) | Reading and evaluating integer stack words interactively. |
| [wrapping_counter.tforth](../examples/tforth/wrapping_counter.tforth) | Using explicit wrapping arithmetic at the signed integer boundary. |

The `stdlib` examples use `extern` declarations to share words through the
native linker. These declarations require the foreign-call opt-in. Files
loaded with `INCLUDE` share definitions and are checked together.

```sh
./cfabric --tforth-unsafe --link examples/tforth/stdlib/demo.tforth \
    examples/tforth/stdlib/math.tforth examples/tforth/stdlib/text.tforth
```

## Interactive example

Run the interactive example directly or compile it to a standalone executable.

```sh
./cfabric examples/tforth/repl.tforth
./cfabric --exe examples/tforth/repl.tforth
./a.out
```

Enter `." Hello World" CR` or `S" Hello World" TYPE CR` to print a line.
`S"` pushes the string's address and byte count for a later `TYPE`.
The stack persists across input lines, so you can also enter `S" Hello World"`
on one line and `TYPE CR` on the next. Enter `BYE` or send EOF to quit.
[Forth S"](https://forth-standard.org/standard/file/Sq) · [Forth TYPE](https://forth-standard.org/standard/core/TYPE)

The example uses `KEY` for input and maintains a checked 64-cell stack.
It accepts signed decimal `i64` values and the case-insensitive words
`+`, `-`, `*`, `.`, `DUP`, `DROP`, `."`, `S"`, `TYPE`, `CR`, `SPACE`,
`SPACES`, `EMIT`, and `BYE`. Arithmetic wraps modulo 2⁶⁴. Ordinary
tokens can be up to 20 bytes.

`."` and `S"` skip one separator byte and read up to the next quote or
end of line. `."` prints immediately without adding a newline. The two
most recent `S"` strings remain available to `TYPE`, each up to 4096 bytes.
An invalid `TYPE` range or `EMIT` value produces an error and leaves its
arguments on the stack. `EMIT` accepts byte values from 0 through 255.

The roadmap tracks a full TForth REPL that can compile definitions entered
interactively. [TForth roadmap](../src/frontend/tforth/ROADMAP.md#2-add-checked-forth-storage-and-interpreted-input)

## Words and control flow

Put executable words at the top level to run a script.

```forth
21
: twice ( i64 -- i64 ) 2 * ;
twice .
```

Top-level words execute in source order using one checked stack. The stack
is preserved across definitions and `extern` declarations. Complete a control
structure before starting a declaration. Forward calls work as they do
inside definitions.
Top-level code must leave an empty stack on every exit and returns status
zero. Use `: main ( -- i64 ) ... ;` to supply a process exit status.
A source file uses either top-level code or an explicit `main`.

A word definition has the form `: name ( inputs -- result ) body ;`. The
rightmost input is on top of the stack. A word can take up to 16 inputs and
return one scalar (`i32`, `i64`, or `bool`) or leave the output side empty.
Inputs also accept `cstr`, `c-addr`, `slice`, and `owned-slice`. Define names as
lowercase C identifiers starting with a letter. Calls and built-in words are
case-insensitive.
Definitions can call later definitions. `RECURSE` calls the current word.
`EXIT` returns immediately and checks the declared result and ownership
requirements on that path.

Start a definition with `LOCALS| top bottom |` to bind stack inputs, top
first. Each local inherits the type of its input. Reading a local pushes
its current value. `TO name` replaces an integer or boolean local with a
value of the same type. `c-addr` and `cstr` locals are read-only.
[Forth LOCALS|](https://forth-standard.org/standard/locals/LOCALS)

`if` consumes a `bool`. Both sides of `if ... else ... then` must produce the
same stack shape. Omitting `else` gives the false branch an empty body.
`begin ... while ... repeat` runs the test up to `while`, which consumes a
`bool`. If true, execution runs the body and returns to `begin` with the
original stack shape. If false, execution continues after `repeat` with the
stack left by the test. `BEGIN ... UNTIL` runs the body and ends when its
test produces `true`. `BEGIN ... AGAIN` repeats unconditionally.

`DO` and `?DO` take `( limit start -- )` as two `i64` values. `DO` enters
the body immediately. `?DO` skips it when the bounds are equal. `LOOP`
increments the index modulo 2⁶⁴ and ends when it equals the limit. `I`
copies the innermost counted loop's current index, and `LEAVE` exits that
loop immediately. [Forth DO](https://forth-standard.org/standard/core/DO) ·
[Forth ?DO](https://forth-standard.org/standard/core/qDO)

`+LOOP` takes a signed step and ends when the index crosses the boundary
between the limit minus one and the limit in the direction of the step.
It uses the same modulo-2⁶⁴ index arithmetic as `LOOP`. `J` copies the
next outer counted-loop index. `UNLOOP` removes the innermost loop state.
Continuing to that loop's closing word after `UNLOOP` is a compile error.
[Forth +LOOP](https://forth-standard.org/standard/core/PlusLOOP)

`CASE` accepts an `i64`, `i32`, or `bool` selector. Each `OF` compares a
value of the same type with the selector. A match consumes both values,
runs the arm, and skips to the end at `ENDOF`. Otherwise the selector
remains available to the following arms and the default code. `ENDCASE`
drops the selector on the default path. [Forth CASE](https://forth-standard.org/standard/core/CASE)

Loop back-edges, `LEAVE` exits, and `CASE` arms check that stack types,
owners, and borrow origins agree where control flow joins.

Use `( ... )` for comments and a backslash for a line comment. Integer
literals are checked signed `i64` values. The `#`, `$`, and `%` prefixes select
decimal, hexadecimal, and binary respectively. A sign follows the
prefix, as in `$-2a`. A printable ASCII character literal such as `'A'`
pushes its byte value. Boolean literals are `true` and `false`.
[Forth numeric input](https://forth-standard.org/standard/usage)

Integer words include
`+`, `-`, `*`, `/`, `mod`, `=`, `<>`, `<`, `<=`, `>`, and `>=`.
`1+` and `1-` increment and decrement an `i64`. Addition, subtraction,
and multiplication trap on signed `i64` overflow.
Division rounds toward zero. Division and remainder trap on a zero divisor
or on `INT64_MIN` with a divisor of `-1`. Use `wrap+`, `wrap-`, or `wrap*` for
explicit arithmetic modulo 2⁶⁴.
`NEGATE` and `ABS` also trap on signed overflow. `MIN` and `MAX` compare
signed integers. `/MOD` leaves the remainder under the quotient.
`LSHIFT` and `RSHIFT` shift bits with zero fill and require a count from
0 through 63. Runtime shift counts require a hosted target. `U<` and `U.`
compare and print the unsigned interpretation of an `i64` cell.
`0=` and `0<` test an `i64` for zero or a negative value and return `bool`.
`AND`, `OR`, and `XOR` act as logical operations on two `bool` values and
as bitwise operations on two `i64` values. `NOT` negates a boolean and
`INVERT` also complements the bits of an `i64`. `bool>flag` maps a boolean
to the Forth cell flag `-1` or `0`. `flag>bool` maps any nonzero integer
to `true` for use with `IF` or `WHILE`.

Stack words are
`dup`, `over`, `swap`, `rot`, `-rot`, `2dup`, `2over`, `2swap`, `drop`, and
`2drop`. `2OVER ( a b c d -- a b c d a b )` applies the same ownership
copy checks as `DUP`. [Forth 2OVER](https://forth-standard.org/standard/core/TwoOVER)

`NIP` drops the value below the top, `TUCK` copies the top beneath the
next value, and `DEPTH` pushes the current stack depth. `PICK` copies
and `ROLL` moves the item at the supplied index, with index zero at the
top. A literal index can select across different types. Runtime indices
require a hosted target and a stack of copyable values of one type and
borrow origin. `?DUP` duplicates a known nonzero integer. TForth needs
its value at compile time to determine the resulting stack depth.

`>R` and `R>` move values between the data and return stacks. `R@` copies
the top return value. `2>R`, `2R>`, and `2R@` handle pairs in the same
order. Each word has its own return stack and must empty it on every
return. Branches and loops check both stacks. A view on the return stack
still borrows its owner, and copy operations obey the same rules as `DUP`.

`. ( i64 -- )` prints a signed integer followed by a newline, using
decimal by default. `U.` prints the unsigned interpretation.
`i32>i64` widens a signed integer.
`i64>i32` checks the range and traps on overflow. Checked arithmetic and
narrowing use CFabric's existing integer lowering on ARM64, x86-64, RV64, and
WebAssembly. Targets without integer traps reject these checked words.

### Number base and formatting

`HEX` and `DECIMAL` at file scope select the radix of following
unprefixed literals, including literals in subsequent definitions.
In scripts they also change the output base. Inside a definition they
change the output base when the word runs. Explicit `#`, `$`, and `%`
prefixes always select their own radix. `BASE @` reads the output base,
and `BASE !` sets it to a value from 2 through 36.

Pictured formatting works on the unsigned interpretation of one `i64`
cell. `<#` starts formatting. `#` prepends one digit and returns the
quotient. `#S` prepends digits until the quotient is zero, including one
digit for zero. `HOLD` prepends a byte, and `SIGN` prepends a minus sign
for a negative input. `#>` consumes the remaining quotient and returns
`( owned-bytes c-addr i64 )`. Consume the view before dropping its owner.

```forth
123 <# #S #> TYPE DROP CR
```

## Constants and variables

`CONSTANT` defines a word that pushes a scalar literal. `VARIABLE` defines
a word that pushes a typed cell reference. Variables default to `i64` and
can also be declared as `i32` or `bool`. Each cell starts at zero or `false`.

```forth
42 CONSTANT answer
VARIABLE counter
VARIABLE ready bool

answer counter !
true ready !
ready @ IF counter @ . THEN
```

`@` reads the referenced cell and `!` stores a value of its exact type.
A cell reference can be copied and rearranged on the stack. The compiler
limits access to the declared cell. Storage belongs to the source unit
and persists across calls in the program instance.
Hosts must synchronize concurrent calls that access the same mutable cell.
`2VARIABLE` reserves two adjacent cells of the same type. `2!` stores two
values and `2@` returns them in the same stack order. `@` and `!` access
the first addressed cell, which holds the value that was on top when
`2!` took the pair. [Forth 2@](https://forth-standard.org/standard/core/TwoFetch) ·
[Forth 2!](https://forth-standard.org/standard/core/TwoStore)

## Strings

`S" Hello"` pushes a read-only `c-addr` and an
`i64` byte count. The literal starts after the first delimiter following
`S"` and ends at the closing quote or the end of the line. Backslashes are
literal bytes. The address carries the backing storage's size for bounds
checks. `TYPE ( c-addr i64 -- )` writes exactly the requested number of
bytes and aborts if the count is negative or exceeds the available size.
Like CFabric's `CfStr`, the pair describes a length-delimited byte range.
`C@` loads the first byte as a nonnegative `i64`. `CHAR+` advances one
byte and reduces the available extent by one. Both abort on an empty
range. `CHARS` is the identity because a character occupies one byte.
`+` also accepts a `c-addr` and a nonnegative byte offset in either order.
The offset can reach the end of the range, and the resulting address
carries the remaining extent.
`." Hello"` prints a literal directly. `CR` prints a newline and `SPACE`
prints one space. `EMIT ( i64 -- )` writes one byte on a hosted target
and aborts for values outside 0 through 255.
[Forth Core S"](https://forth-standard.org/standard/core/Sq) ·
[Forth Core TYPE](https://forth-standard.org/standard/core/TYPE) ·
[Forth Core ."](https://forth-standard.org/standard/core/Dotq) ·
[Forth EMIT](https://forth-standard.org/standard/core/EMIT)

Bare double-quoted literals such as `"Hello"` push `cstr` for C interop.
They support `\n`, `\r`, `\t`, `\\`, and `\"`. TForth also accepts
`TYPE ( cstr -- )` to print a NUL-terminated string.

### Length-delimited strings

`S\" A\zB"` produces three bytes, including an embedded NUL. Escaped
literals support the Forth Core Extension escapes, including `\xHH`
for one byte. `C" hello"` produces a bounded counted string with a
one-byte length prefix. `COUNT` checks that prefix against the readable
extent and produces the payload address and length.
[Forth S\"](https://forth-standard.org/standard/core/Seq) ·
[Forth COUNT](https://forth-standard.org/standard/core/COUNT)

| Word | Stack effect | Behavior |
| --- | --- | --- |
| `/STRING` | `( c-addr i64 i64 -- c-addr i64 )` | Skips the requested number of bytes, from zero through the input length. |
| `COMPARE` | `( c-addr i64 c-addr i64 -- i64 )` | Compares unsigned bytes lexicographically and returns `-1`, `0`, or `1`. |
| `SEARCH` | `( c-addr i64 c-addr i64 -- c-addr i64 bool )` | Returns the suffix at the first match, or the original range and `false`. An empty needle matches at the start. |

These words validate supplied lengths against the backing extent. A
returned byte view borrows the same storage as its source.
[Forth String word set](https://forth-standard.org/standard/string)

### UTF-8 views and owned strings

| Word | Stack effect |
| --- | --- |
| `utf8?` | `( c-addr i64 -- bool )` |
| `utf8` | `( c-addr i64 -- str )` |
| `str-slice` | `( str start length -- str )` |
| `str-len` | `( str -- str i64 )` or `( string -- string i64 )` |
| `str>bytes` | `( str -- c-addr i64 )` |
| `string-new` | `( c-addr i64 -- string )` |
| `string-append` | `( string c-addr i64 -- string )` |
| `borrow` | `( string -- string str )` |
| `TYPE` | `( str -- )` |

`str` is a read-only UTF-8 view. `utf8?` tests the encoding of a valid
byte range. `utf8` and `string-new` abort on malformed UTF-8. `str-slice`
takes a byte offset and count and accepts endpoints at UTF-8 character
boundaries. Indexing, lengths, and output include embedded NUL bytes.

`string` holds uniquely owned UTF-8 storage. `string-new` copies its
input, and `string-append` validates and copies additional bytes into
grown storage. `drop` releases the allocation. A live view prevents
growth or release. Owned strings stay in the creating word or script.
A `str` can be passed to another word while its backing storage stays live.

## Console and file access

`KEY` returns the next input byte as an `i64` and returns `-1` at EOF.
`ACCEPT ( mut-c-addr i64 -- i64 )` consumes a writable view, reads up to
the requested limit or a newline, and returns the byte count without the
newline. `SPACES` writes a nonnegative count of spaces. `CHAR` and
`[CHAR]` take the first byte of the following source token.

File words operate on hosted targets. `R/O`, `W/O`, and `R/W` push a
mode. `BIN` keeps that mode, since the streams already use binary I/O.
Filenames use bounded `c-addr i64` ranges and reject embedded NUL.

| Word | Stack effect |
| --- | --- |
| `OPEN-FILE`, `CREATE-FILE` | `( c-addr i64 mode -- file ior )` |
| `CLOSE-FILE` | `( file -- ior )` |
| `READ-FILE` | `( mut-c-addr i64 file -- file count ior )` |
| `READ-LINE` | `( mut-c-addr i64 file -- file count bool ior )` |
| `WRITE-FILE`, `WRITE-LINE` | `( c-addr i64 file -- file ior )` |
| `FLUSH-FILE` | `( file -- file ior )` |
| `FILE-POSITION`, `FILE-SIZE` | `( file -- file i64 ior )` |
| `REPOSITION-FILE` | `( i64 file -- file ior )` |
| `RESIZE-FILE` | `( i64 file -- file ior )` |
| `FILE-STATUS` | `( c-addr i64 -- info ior )` |
| `DELETE-FILE` | `( c-addr i64 -- ior )` |
| `RENAME-FILE` | `( old-addr old-len new-addr new-len -- ior )` |

A file is a noncopyable handle local to the word. Operations return the
handle for the next operation, and `CLOSE-FILE` or `DROP` consumes it.
An `ior` of zero means success. On open failure, consume the unopened
handle with `DROP` or `CLOSE-FILE`. `CREATE-FILE` truncates an existing
file. `READ-LINE` stops at LF, which it consumes without storing, and
returns `false` when it reaches EOF before reading any bytes.

`RESIZE-FILE` takes a nonnegative byte count, keeps the handle, and
restores its position on success. `FILE-STATUS` currently reports existence,
with zero in both result cells for an existing path and `-1` for both on
failure. `DELETE-FILE` unlinks a file. `RENAME-FILE` uses the host rules
for replacing an existing destination.

## Loading source files

Use `INCLUDE path.tforth` or `INCLUDE "path with spaces.tforth"` at file
scope. `REQUIRE` accepts the same syntax and skips files already loaded
in the current compilation. Relative paths start from the resolved
directory of the including file. Inline source starts from the process
working directory.

```forth
REQUIRE lib/math.tforth
S" lib/messages.tforth" INCLUDED
```

`INCLUDED` and `REQUIRED` accept a preceding `S"` path literal at file
scope. Loading happens during compilation. Included definitions share
the current dictionary, and included executable words use the current
script's checked stack. Each file must finish its definitions and control
structures before returning to the including file. Recursive `INCLUDE`
reports the offending source location. [Forth file-access words](https://forth-standard.org/standard/file)

## JSON

[The JSON parser](../examples/tforth/stdlib/json.tforth) reads the supplied
`c-addr i64` byte range and returns offsets into that buffer. It uses no
heap allocation. Numbers and strings retain their original spelling.

```sh
./cfabric --tforth-unsafe --link examples/tforth/json_demo.tforth examples/tforth/stdlib/json.tforth
```

| Word | Stack effect | Result |
| --- | --- | --- |
| `json_parse` | `( c-addr i64 -- i64 )` | The input length if it contains exactly one complete JSON value and optional surrounding whitespace. |
| `json_skip` | `( c-addr i64 pos -- i64 )` | The exclusive end of the value at or after `pos`, skipping leading JSON whitespace. |
| `json_whitespace` | `( c-addr i64 pos -- i64 )` | The start of the token after whitespace, or the end of the input. |
| `json_kind` | `( c-addr i64 pos -- i64 )` | The kind at a validated token start. Tags 1 through 7 mean null, false, true, number, string, array, and object. Tag 0 means no value starts there. |

Positions are zero-based byte offsets. `json_parse` and `json_skip`
return `-1 - offset` on malformed input or when the nesting limit of 128
arrays and objects is exceeded. Pass a nonnegative length within the
address's readable extent. The parser validates UTF-8 and Unicode escapes,
rejects unpaired escaped surrogates, and accepts duplicate member names in
source order. [RFC 8259](https://www.rfc-editor.org/rfc/rfc8259.html)

The parser source also loads in Gforth using standard words from Core,
Core Extensions, and Locals Extensions. It assumes decimal input literals,
8-bit address units, and cells at least 32 bits wide. The TForth types
appear inside Forth stack-effect comments. The Forth Foundation Library's
JSON input stream served as a reference for the address-and-length API.
[Forth LOCALS|](https://forth-standard.org/standard/locals/LOCALS) ·
[FFL JSON input stream](https://irdvo.nl/FFL/docs/jis.html)

## Slices and ownership

| Word | Stack effect |
| --- | --- |
| `slice-new` | `( i64 -- owned-slice )` |
| `borrow` | `( owned-slice -- owned-slice slice )` |
| `borrow-mut` | `( owned-slice -- owned-slice mut-slice )` |
| `slice-len` | `( S -- S i64 )` |
| `slice@` | `( S i64 -- S i64 )` |
| `slice!` | `( W i64 i64 -- W )` |
| `bytes-new` | `( i64 -- owned-bytes )` |
| `borrow` | `( owned-bytes -- owned-bytes c-addr )` |
| `borrow-mut` | `( owned-bytes -- owned-bytes mut-c-addr )` |
| `bytes-len` | `( B -- B i64 )` |
| `C!` | `( i64 mut-c-addr -- )` |
| `drop` | Releases an owned buffer or discards other values. |

`S` is any slice type, `W` is `owned-slice` or `mut-slice`, and `B` is a byte
buffer or byte view. Indices start at zero. `slice!` takes the index below
the value. The allocation words return zero-filled buffers and abort on an
invalid length or allocation failure. `C!` consumes an exclusive byte view
and writes the first byte. It checks for a nonempty view and a value in
0 through 255. `C@`, `CHAR+`, and byte offsets also work with exclusive
byte views. Buffer words require a hosted native target.

Owned buffers can move around the stack or transfer to a word that takes
ownership. Each normal path must consume or transfer its owners.
A shared borrow permits reads until every copy of the view is consumed.
An exclusive borrow grants access through one noncopyable view and blocks
owner reads as well as writes and other borrows. Both kinds block releasing
or transferring the owner. Offsetting a view preserves its borrow origin.
Exclusive views are local to the word. Branches and loop back-edges check
the types, owners, and borrow origins they carry.

## Calling C

TForth rejects raw imports and unsafe definitions by default. Compile trusted
source with `--tforth-unsafe` to enable both. Mark a word with
`unsafe : name ( inputs -- result ) ... ;` when it calls an `extern` or another
unsafe word. Ordinary definitions and top-level scripts can call safe words
only, even with `--tforth-unsafe`. Use `unsafe : main` as the entry point when
a program needs to call an unsafe word.

Unsafe definitions still undergo the same stack, ownership, and lifetime
checks and retain bounds and arithmetic traps. The marker permits calls whose
foreign behavior the compiler cannot verify. Built-in console, file, and
allocation words use the compiler's runtime adapters and are available in
ordinary definitions. Names used by those adapters are reserved.

Declare a fixed-arity C function with `extern name ( inputs -- result ) ;`
and call it by name. Match the C prototype using `i32` for `int`, `i64` for
`long long`, `bool` for `_Bool`, and `cstr` for `const char *` arguments.
Results can be `i32`, `i64`, `bool`, or empty for `void`. C callees receive
`cstr` arguments as read-only, NUL-terminated strings for the duration of
the call. A `c-addr` argument passes a read-only pointer and a byte extent
as two C parameters. `extern` is a trusted declaration. The callee must honor the ABI,
return normally, and preserve the lifetime of TForth values.

```forth
extern puts ( cstr -- i32 ) ;

unsafe : main ( -- i64 )
    "Hello from TForth" puts drop
    0
;
```

Run the C interop example with `./cfabric --tforth-unsafe examples/tforth/c_interop.tforth`.
Use `./cfabric --tforth-unsafe --link caller.tforth helper.c` to JIT-link a C
source file, or `./cfabric --tforth-unsafe -o caller caller.tforth helper.c`
to make a hosted executable. The JIT resolves libc functions and symbols
registered through `cf_add_symbol()`. Embedders opt in per compilation with
`cf_compile_typed_forth_unsafe()`. Extern calls and printing require a hosted
native target.

## Calling TForth and building programs

A `slice` parameter in a TForth word expands to `const long long *` followed
by a `long long` element count.
An `owned-slice` parameter uses `long long *` and the same count.
An `owned-bytes` parameter uses `unsigned char *` and a byte count. C callers
must supply a valid, initialized array for the duration of the call. A null
pointer can represent an empty slice. Entry guards reject negative or
oversized lengths, null pointers for nonempty slices, misaligned addresses,
and ranges whose end wraps. A `c-addr` parameter expands to `const char *`
followed by a `long long` byte extent. For example, `( c-addr i64 -- )`
takes three C parameters, with the requested byte count last. The extent
must be nonnegative and may be zero with a null pointer. The bytes must
be readable for the duration of the call and the address range must not
wrap. Two shared views can overlap. A range that overlaps an owned
argument, or shares its nonnull base address, aborts before the word runs.
`cstr` entries also reject null. A `str` entry uses the same representation
as `c-addr` and also checks that the bytes are valid UTF-8.

C callers must establish the actual allocation extent, lifetime, and aliases
outside the argument list. Ownership transfers require a uniquely owned,
`free`-compatible allocation with the stated extent. C string callers must
provide readable, NUL-terminated storage. Runtime traps terminate without
unwinding. Normal ownership cleanup follows the word's stack effect.

Top-level code or a definition of `main` supplies the C entry point
`int main(void)`. Files containing only library words and declarations
compile without an entry point. The embedding API compiles with
`cf_compile_typed_forth()` and looks up words or the entry point with
`cf_get_fn()`. The hosted output modes can also compile `.tforth` files
to native objects or executables.

```sh
./cfabric -o /tmp/forth-sum examples/tforth/sum.tforth
/tmp/forth-sum
```

## Direct scalar compilation

Use `--tforth-direct` to compile the scalar subset through a typed control-flow
graph and the CFabric netlist. It uses the same stack checker as the default
generated-C path. Data and return stack values become function parameters,
instruction results, and block parameters. A loop transfers all its new
arguments together, so two values can trade places on the back-edge.

```forth
: rotate_values ( i64 i64 i64 -- i64 )
    begin dup 0 > while
        1 wrap- >r swap r>
    repeat
    drop drop
;

: main ( -- i64 ) 17 42 3 rotate_values ;
```

Save the example as `rotate.tforth`. It returns exit status 42.

```sh
./cfabric --tforth-direct --exe -o /tmp/rotate rotate.tforth
./cfabric --tforth-direct --netlist -c -o /tmp/rotate.o rotate.tforth
```

Direct mode supports explicit scalar definitions, scalar constants, stack
operators, direct calls, `IF` and `BEGIN` loops, comparisons, checked `+`, `-`
and `*`, wrapping arithmetic, and `i32` conversions. An operation outside
this subset produces a diagnostic. The default compiler path supports the
rest of TForth, including top-level scripts, I/O, storage, and borrowing.

tyForth's tagged stack values served as a design reference. [tyForth](https://github.com/rthelen/tyForth)
