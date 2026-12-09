# Typed Forth roadmap

## Current baseline

TForth checks declared stack effects and ownership before lowering to C.
It prevents copying an `owned-slice` and rejects writes, drops, and transfers
while any shared view of the owner is live. Each normal path must consume or
transfer its owners. Slice allocation and indexing have runtime guards.
Compiled `S"` pushes a bounded, read-only character address and a byte count.
`TYPE` accepts that pair, `."` prints a literal, and `CR` starts a new line.
[Typed Forth guide](../../../docs/tforth.md#slices-and-ownership) ·
[String example](../../../examples/tforth/strings.tforth) · [Frontend](forth.c)

## 1. Make common Core definitions portable

Use Forth 2012 Core as the first compatibility target. TForth currently
implements a typed subset with extensions such as checked arithmetic,
ownership, and C imports. Track coverage word by word before claiming
conformance or adding whole optional word sets.
[Core glossary](https://forth-standard.org/standard/core) ·
[Compliance and labeling](https://forth-standard.org/standard/label)

| Area | TForth today | Forth 2012 baseline |
| --- | --- | --- |
| Definitions | Required typed stack effect, lowercase C identifier names, forward calls, and recursion by name | Stack-effect comments are optional. The dictionary resolves Forth names, and `RECURSE` calls the current definition. [Colon definitions](https://forth-standard.org/standard/core/Colon) · [RECURSE](https://forth-standard.org/standard/core/RECURSE) |
| Flags and logic | `AND`, `OR`, `XOR`, and `INVERT` support booleans and cells. `bool>flag` and `flag>bool` convert explicitly. Control flow consumes `bool`. | A standard true flag has all bits set, `IF` branches on zero, and `AND` and `OR` operate bitwise on cells. [Flags and cells](https://forth-standard.org/standard/usage) · [IF](https://forth-standard.org/standard/core/IF) · [AND](https://forth-standard.org/standard/core/AND) |
| Numbers and output | Checked decimal, hexadecimal, binary, and ASCII character literals. `.` prints one decimal line. | Input supports `BASE`, radix prefixes, and character literals. Free-field `.` uses `BASE` and a trailing space. [Numeric input and output](https://forth-standard.org/standard/usage) |
| Program entry | Top-level code compiles into an implicit entry point, or an explicit `main ( -- i64 )` can supply an exit status. | The text interpreter executes words in interpretation state as it reads them. [Text interpreter](https://forth-standard.org/standard/usage) |

- [x] Add `2DUP` and `2DROP` with the existing ownership checks.
- [x] Add `1+`, `1-`, `0=`, `0<`, `2OVER`, `EMIT`, and `SPACE`.
- [x] Add `#`, `$`, `%`, and printable ASCII character literals.
- [x] Add bitwise cell operators and explicit conversions between `bool` and cell flags.
- [x] Add `NEGATE`, `ABS`, `MIN`, `MAX`, `/MOD`, `LSHIFT`, `RSHIFT`, `U<`, and `U.`.
- [x] Add `EXIT` with result and ownership checks, and `RECURSE`.
- [x] Add `BEGIN ... UNTIL`, `BEGIN ... AGAIN`, `DO ... LOOP`, `?DO`, `I`,
  `LEAVE`, and `CASE ... OF ... ENDOF ... ENDCASE`. Check data stack
  effects and live loans on back-edges and at joins.
- [x] Add `+LOOP`, `J`, and `UNLOOP` with checked counted-loop state at merges.
- [x] Add `NIP`, `TUCK`, `DEPTH`, `PICK`, `ROLL`, and compile-time `?DUP`.
  Dynamic indexed access requires a homogeneous stack of copyable values.
- [ ] Decouple dictionary names such as `print-string`
  and `empty?` from generated C symbols. Define how standard word lookup
  and inferred effects can coexist with explicit typed signatures and
  forward calls.
- [x] Add source-order `HEX` and `DECIMAL`, a checked output `BASE` cell,
  and single-cell pictured formatting. Preserve decimal-line output by
  default.
- [ ] Apply base changes to interactive token parsing in a full interpreter.
- [ ] Port relevant Annex F cases for each supported word. Run them
  with optimization enabled and disabled, and run shared examples on
  a reference Forth implementation. [Forth 2012 test suite](https://forth-standard.org/standard/testsuite)

## 2. Add checked Forth storage and interpreted input

- [x] Add `C@` and `CHAR+` for bounded character storage, and `CHARS`
  for converting character counts to address units.
  [Core character access](https://forth-standard.org/standard/core/CFetch) ·
  [CHAR+](https://forth-standard.org/standard/core/CHARPlus)
- [x] Add `C!` for bounded writable byte storage through an exclusive view.
- [x] Add `CONSTANT`, `VARIABLE`, `@`, and `!` with typed, initialized cells.
- [x] Add `2VARIABLE`, `2@`, and `2!` for typed scalar pairs.
- [ ] Track backing lifetimes before allowing borrowed string pairs in cells.
  [VARIABLE](https://forth-standard.org/standard/core/VARIABLE) ·
  [2@](https://forth-standard.org/standard/core/TwoFetch) ·
  [2!](https://forth-standard.org/standard/core/TwoStore)
- [x] Compile file-level words with one checked stack and an implicit entry
  point. Allow definitions and declarations between top-level expressions.
- [x] Demonstrate a persistent integer stack and a fixed word set in a
  TForth-written REPL. [REPL example](../../../examples/tforth/repl.tforth)
- [ ] Add a checked top-level interpreter over the same compiler and verifier,
  then expose it in the REPL. Keep its data stack across input lines and
  publish new definitions and stack changes after successful checking. Keep
  existing execution tokens tied to their definitions after redefinition.
- [x] Compile escaped `S\"` and counted `C"` literals and add bounded `COUNT`.
- [x] Add `KEY`, bounded `ACCEPT`, `SPACES`, `CHAR`, and `[CHAR]`.
- [x] Add owned file handles with basic open, create, read, write, line,
  position, size, flush, and close operations.
- [x] Add `FILE-STATUS`, `DELETE-FILE`, `RENAME-FILE`, and `RESIZE-FILE`.
- [x] Load source at file scope through `INCLUDE`, `REQUIRE`, and the
  literal forms of `INCLUDED` and `REQUIRED`. Resolve nested paths relative
  to the including file and retain file-specific diagnostics.
- [ ] Add interpretation semantics for `S"` after the interpreter can
  track how long transient input buffers live. Core defines compiled `S"`
  and `."`. The optional File-Access word set defines interpreted `S"`.
  Treat escaped `S\"` as a Core Extension and use `C"` for the standard
  counted-string representation.
  [Core S"](https://forth-standard.org/standard/core/Sq) ·
  [File-Access S"](https://forth-standard.org/standard/file/Sq) ·
  [Escaped literals](https://forth-standard.org/standard/core/Seq) ·
  [Counted literals](https://forth-standard.org/standard/core/Cq)
- [ ] Build on checked data space for `CREATE ... DOES>`. Explore
  `POSTPONE` after the compiler can represent execution and compilation
  semantics separately.
  [DOES>](https://forth-standard.org/standard/core/DOES) ·
  [POSTPONE](https://forth-standard.org/standard/core/POSTPONE)

## 3. Make the C boundary explicit

Native entry guards check slice and character address extents and overlapping
argument ranges. C callers still establish allocation extent, lifetime, allocator
compatibility, and aliasing outside the argument list. A TForth `extern`
declaration also trusts the resolved symbol to match its stated ABI and
preserve the lifetime of passed values. [C interop contract](../../../docs/tforth.md#calling-c)

- [ ] Add a safe compilation mode with host-approved, typed imports. Keep
  raw C calls and exports behind explicit unsafe interfaces.
- [ ] Use runtime-issued buffer handles or trusted adapters for checked
  foreign buffers. Define who owns the allocation, which allocator releases
  it, and how long each view stays valid.
- [ ] Test import signature mismatches and invalid handles alongside the
  existing descriptor guard tests.

## 4. Carry ownership and lifetimes through stack effects

Words accept owner and shared slice inputs. Outputs are limited to an empty
stack effect or a single scalar. Returning an allocation from a factory, an
owner alongside a result, or a view tied to an input requires richer output
effects.

- [ ] Support multiple outputs and owned results in internal TForth calls.
  Verify that each returned owner transfers once and that owners absent from
  the outputs are consumed on every normal return path.
- [ ] Add lifetime parameters to stack effects. Check borrowed results against
  their declared input origins and instantiate those relationships at each
  call site. Reject a result that borrows storage local to the callee.
  [Lifetime signatures](https://doc.rust-lang.org/reference/lifetime-elision.html)

## 5. Track ownership across control flow

Joins currently require equal owner IDs slot by slot. This rejects an `if`
whose arms each allocate an owner and a loop that drops and replaces its
loop-carried owner. Both patterns can preserve unique ownership.

- [ ] Track transfers on each incoming edge and check ownership and loan
  state at joins. A selected view must remain tied to its possible owners.
- [ ] Compute loan state across loop back-edges. Permit owner replacement
  when the old owner is consumed and no view of it can survive into the next
  iteration.
- [ ] Evaluate reuse of CFabric's checked IR verifier before extending the
  stack scan. It already has control-flow dataflow, reference liveness, and
  shared and exclusive slice types.
  [Checked IR types](../../ir/checked.h) · [Verifier](../../ir/checked.c#L892)

## 6. Add exclusive views and reborrowing

Shared borrows live while any view copy remains on the stack. Exclusive
views are currently local to the borrowing word.

- [x] Add noncopyable exclusive byte and slice views. Block
  conflicting owner and alias access while the view is live.
- [ ] Support reborrowing and checked splitting into disjoint mutable views.
  Track the parent loan and suspend conflicting parent access while its child
  loans are active. [Borrow splitting](https://doc.rust-lang.org/nomicon/borrow-splitting.html)
- [ ] Start with explicit loan endings. Add last-use analysis across stack
  copies, calls, and control flow once the verifier tracks those uses.
  [Inferred lifetimes](../../../docs/rfc/safetyplan.md#saf-010)

## 7. Extend typed stack composition

- [ ] Add generic stack effects and element-typed slices. Give generic `dup`
  a `Copy` constraint to preserve the ownership rule for user-defined types.
- [x] Bind input types through `LOCALS|` and allow `TO` on scalar locals.
- [ ] Add destructuring and owned locals. Moving an owner out of a local
  marks it unavailable.
- [x] Add `>R`, `R>`, and `R@` and their pair forms with a separate typed
  return stack checked at calls, joins, and exits.
  [Forth locals](https://forth-standard.org/standard/locals) ·
  [Forth return stack](https://forth-standard.org/standard/usage)
- [ ] Give `EXECUTE` an execution token carrying the word's stack effect.
  Use stack row variables for combinators that operate on values underneath
  their immediate arguments. Add quotations, `curry`, and `compose`.
  Capturing an owner moves it into the closure, and capturing a borrow
  bounds the closure's lifetime. A reusable combinator such as `each`
  requires a quotation that can legally run more than once.
  [Forth EXECUTE](https://forth-standard.org/standard/core/EXECUTE) ·
  [Stack effect row variables](https://docs.factorcode.org/content/article-effects-variables.html)

## 8. Add records, variants, and typed collections

- [ ] Add records and tagged variants with exhaustive matching. Start with
  whole-value moves and drop owned fields of the active variant. Extend to
  field moves once the checker tracks which fields remain initialized.
- [ ] Define `Option<T>` and `Result<T, E>` as ordinary variants. Use them for
  lookup, allocation, parsing, and I/O. Error propagation must transfer the
  returned error and drop locally owned values once on the exit edge.
  [Rust result types](https://doc.rust-lang.org/stable/core/result/)
- [ ] Build fixed arrays, growable `Vec<T>`, and `Map<K, V>` over checked
  storage. Distinguish borrowed lookup, copying a `Copy` element, and removing
  an owned element. Resizing, removing, and rehashing require exclusive
  access to the affected storage. Specify the state of the collection after
  allocation failure.
- [ ] Explore an opt-in tagged `Value` for interactive tools and
  schema-free data. It can hold text, numbers, arrays, maps, and explicitly
  typed callable values. Matching or checked conversion recovers the
  concrete type and its permissions. tyForth's first-class objects and
  Lua-style tables are useful models for this library.
  [tyForth object model](https://github.com/rthelen/tyForth#readme) ·
  [Lua values and tables](https://www.lua.org/manual/5.4/manual.html#2.1)

## 9. Build text and byte libraries on checked storage

`/STRING`, `COMPARE`, and `SEARCH` operate on the bounded byte ranges used by
`S"` and `TYPE`. Borrowed UTF-8 views and owned strings use the same bounds
and ownership checks.
[Forth TYPE](https://forth-standard.org/standard/core/TYPE) ·
[Forth String word set](https://forth-standard.org/standard/string)

- [x] Add `/STRING`, `COMPARE`, and `SEARCH` over length-delimited bytes.
- [x] Add validated `str` views and owned growable `string` values. Preserve
  embedded NUL and check code point boundaries when slicing. Endow derived
  views with the same borrow origin as their source.
  [Rust string representation and invariants](https://doc.rust-lang.org/std/primitive.str.html#representation)
- [ ] Carry explicit lifetimes for returned byte and text views in stack
  effects. Support ownership transfer for strings across word boundaries.
- [ ] Add `u8` and a checked size type for lengths and offsets. Check signed
  inputs before conversion and check allocation-size arithmetic before
  creating a buffer.
- [ ] Add split, trim, and Unicode scalar iteration on validated text.
  Add normalization and grapheme traversal as explicitly named operations
  if needed.
- [ ] Add a string builder with spare capacity for repeated appends.
- [ ] Preserve the current `cstr` literal surface during migration. Add an
  explicit conversion to a scoped C string that checks for interior NUL and
  allocates room for the terminator. Export length-aware foreign adapters
  for APIs that take pointer and length.

## 10. Add modules and separately checked interfaces

Use Forth wordlists as the model for named dictionaries and Factor
vocabularies as the model for explicit file-local imports.
[Forth search order](https://forth-standard.org/standard/search) ·
[Factor vocabularies](https://docs.factorcode.org/content/article-tour-vocabularies.html)

- [ ] Start with named modules, private definitions, explicit exports, and
  qualified or selective imports. Let two modules define the same word.
  Diagnose ambiguous unqualified calls and show the candidate modules.
- [ ] Resolve imports from declared source roots and check the dependency
  graph before compiling bodies. Start with acyclic imports and collect
  declarations within each module to preserve local forward calls and
  recursion. Keep initialization explicit if modules gain state.
- [ ] Share checked interfaces across JIT and object builds. Include stack
  effects, type identities, ownership and lifetime contracts, and ABI
  versions in interface metadata. Reject stale or incompatible interfaces
  before linking. Treat native bindings as explicit imports under the C
  boundary rules.
- [ ] Organize the first standard-library modules around `core`, `bytes`,
  `text`, `collections`, `io`, and `json`. Give I/O words typed stream or
  file handles and propagate read, write, and close errors through `Result`.

## 11. Use JSON as a standard-library milestone

- [x] Parse complete JSON from a bounded character address and length. Expose
  byte offsets for syntax errors, source spans, and value kinds. Check UTF-8,
  escaped surrogates, and nesting depth. Run the same parser source in Gforth.
  [JSON library example](../../../docs/tforth.md#json)
- [ ] Build an owned document parser over length-delimited bytes. It should
  return a recoverable error with a byte offset and error kind. Parse full
  number tokens and preserve their decimal text for checked integer or
  floating-point conversion. Support array traversal, object lookup,
  scalar access, and serialization. Represent a missing key separately
  from JSON `null` and wrong-type access.
- [ ] Follow RFC 8259 grammar and document the Unicode and duplicate-key
  policy. Start with UTF-8, reject unpaired surrogate escapes, and reject
  duplicate keys after decoding their escapes. Set explicit limits on
  nesting and allocation. Clean up the partial document after syntax,
  limit, or allocation failures.
  [JSON grammar and interoperability](https://www.rfc-editor.org/rfc/rfc8259.html) ·
  [I-JSON profile](https://www.rfc-editor.org/rfc/rfc7493.html)
- [ ] Keep `JsonDoc` as the owner and tie `JsonRef<'doc>` and returned text
  views to its lifetime. Later add a borrowed parser that can point
  unescaped strings into the input and owns storage for decoded strings.
  Keep the input live for the borrowed document. Add pull-based streaming
  with event views tied to each buffer borrow, plus typed decoding to
  records and variants once the document API is exercised.
  [Serde deserializer lifetimes](https://serde.rs/lifetimes.html)
- [ ] Review CFabric's existing TypeScript JSON code for test cases and
  reusable parsing logic. Its public API takes UTF-16 strings and returns
  TypeScript runtime values. Use TForth byte offsets and recoverable errors
  in the TForth interface. [TypeScript JSON implementation](../ts/ts_json.c)

Illustrative stack effects use provisional word and type names. `json-get`
borrows its key only for lookup. The result remains tied to the document.

```text
str-slice   ( str<'a> usize usize -- Result<str<'a>, TextError> )
json-parse  ( bytes<'input> -- Result<JsonDoc, JsonError> )
json-root   ( &'doc JsonDoc -- JsonRef<'doc> )
json-get    ( JsonRef<'doc> str<'key> -- Result<Option<JsonRef<'doc>>, JsonTypeError> )
```

## Acceptance tests

Use `strings.tforth` as the initial example shared with a reference Forth.
Cover empty strings, embedded NUL in byte buffers, and checked `TYPE` counts.
The next Core milestone should run a `DO ... LOOP` using `I` and `LEAVE`,
a recursive definition using `RECURSE`, and a reader for a stored character
address and length. Add rejection cases for out-of-bounds character access,
uninitialized cells, and a stored address that outlives its backing memory.

The first ownership milestone should cover a word returning a fresh owner,
a branch selecting an owner, a loop replacing an owner, and a helper returning
a view tied to a caller-owned input. Pair those with rejection cases for
dropping either possible owner while a merged view is live, carrying a stale
view across a loop back-edge, and returning a view into a local allocation.
Run the cases with optimization enabled and disabled.

After that milestone, build a small CLI that reads a UTF-8 JSON file, selects
an array of objects, and prints one field per row through a separate TForth
module. This exercises length-aware input and output, owned results,
borrowed fields, typed iteration, module interfaces, and error cleanup
together. Build the first version with explicit loops and an owned JSON
document. Use it to compare the later quotation, typed decoding, and
borrowed parsing APIs. Give each layer focused tests as well.

- **Text.** Preserve empty views and embedded NUL bytes in length-aware
  operations. Reject invalid UTF-8, splits inside a multibyte character, and
  interior NUL when converting to `cstr`.
- **Modules.** Resolve same-named words with qualification. Reject ambiguous
  imports, access to private words, dependency cycles, and stale interfaces.
- **JSON.** Round-trip nested documents, decode surrogate pairs and escaped
  NUL, and test malformed or truncated input, duplicate decoded keys,
  numeric overflow on conversion, and resource limits. Check cleanup on
  injected allocation failure. Reject retaining a document view after its
  owner is dropped.
- **Stack composition.** Reject a copied owner inside a record, a callable
  with the wrong stack effect, and a closure that outlives a captured view.
  Verify early exits and error propagation drop owned values once.

Run `make test-tforth` for native output, ABI guards, and WebAssembly
arithmetic coverage. Expand runtime coverage across hosted targets,
including RV64 as runners become available.
[TForth regression suite](../../../tests/test_tforth.py)
