# Typed Forth roadmap

## Current baseline

TForth checks declared stack effects and ownership before lowering to C.
It prevents copying an `owned-slice` and rejects writes, drops, and transfers
while any shared view of the owner is live. Each normal path must consume or
transfer its owners. Slice allocation and indexing have runtime guards.
[Typed Forth guide](../../../docs/tforth.md#slices-and-ownership) ·
[Frontend](forth.c)

## 1. Make the C boundary explicit

Native entry guards check slice descriptor shape and overlapping argument
ranges. C callers still establish allocation extent, lifetime, allocator
compatibility, and aliasing outside the argument list. A TForth `extern`
declaration also trusts the resolved symbol to match its stated ABI and
preserve the lifetime of passed values. [C interop contract](../../../docs/tforth.md#calling-c) ·
[Entry guards](forth.c#L756)

- [ ] Add a safe compilation mode with host-approved, typed imports. Keep
  raw C calls and exports behind explicit unsafe interfaces.
- [ ] Use runtime-issued buffer handles or trusted adapters for checked
  foreign buffers. Define who owns the allocation, which allocator releases
  it, and how long each view stays valid.
- [ ] Test import signature mismatches and invalid handles alongside the
  existing descriptor guard tests.

## 2. Carry ownership and lifetimes through stack effects

Words accept owner and shared slice inputs. Outputs are limited to an empty
stack effect or a single scalar. Returning an allocation from a factory, an
owner alongside a result, or a view tied to an input requires richer output
effects. [Stack-effect parser](forth.c#L255) · [Call lowering](forth.c#L405)

- [ ] Support multiple outputs and owned results in internal TForth calls.
  Verify that each returned owner transfers once and that owners absent from
  the outputs are consumed on every normal return path.
- [ ] Add lifetime parameters to stack effects. Check borrowed results against
  their declared input origins and instantiate those relationships at each
  call site. Reject a result that borrows storage local to the callee.
  [Lifetime signatures](https://doc.rust-lang.org/reference/lifetime-elision.html)

## 3. Track ownership across control flow

Joins currently require equal owner IDs slot by slot. This rejects an `if`
whose arms each allocate an owner and a loop that drops and replaces its
loop-carried owner. Both patterns can preserve unique ownership.
[Join and loop checking](forth.c#L671)

- [ ] Track transfers on each incoming edge and check ownership and loan
  state at joins. A selected view must remain tied to its possible owners.
- [ ] Compute loan state across loop back-edges. Permit owner replacement
  when the old owner is consumed and no view of it can survive into the next
  iteration.
- [ ] Evaluate reuse of CFabric's checked IR verifier before extending the
  stack scan. It already has control-flow dataflow, reference liveness, and
  shared and exclusive slice types.
  [Checked IR types](../../ir/checked.h) · [Verifier](../../ir/checked.c#L892)

## 4. Add exclusive views and reborrowing

Shared borrows cover whole slices and live while any view copy remains on the
stack. A helper that wants to write through a slice currently takes ownership.
[Slice operations](forth.c#L526)

- [ ] Add a noncopyable exclusive view for mutation through a borrow. Block
  conflicting owner and alias access while the view is live.
- [ ] Support reborrowing and checked splitting into disjoint mutable views.
  Track the parent loan and suspend conflicting parent access while its child
  loans are active. [Borrow splitting](https://doc.rust-lang.org/nomicon/borrow-splitting.html)
- [ ] Start with explicit loan endings. Add last-use analysis across stack
  copies, calls, and control flow once the verifier tracks those uses.
  [Inferred lifetimes](../../../docs/rfc/safetyplan.md#saf-010)

## 5. Extend typed stack composition

- [ ] Add generic stack effects and element-typed slices. Give generic `dup`
  a `Copy` constraint to preserve the ownership rule for user-defined types.
- [ ] Add typed execution tokens or quotations with declared stack effects.
  Use stack row variables for combinators that operate on values underneath
  their immediate arguments. [Stack effect row variables](https://docs.factorcode.org/content/article-effects-variables.html)

## 6. Add records, variants, and typed collections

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

## 7. Make length-delimited strings first class

Forth's `TYPE` takes an address and length. tyForth describes a string
object with a buffer and length. TForth can expose a length-delimited
value whose backing storage and lifetime are checked.
[Forth TYPE](https://forth-standard.org/standard/core/TYPE) ·
[tyForth strings](https://github.com/rthelen/tyForth#readme)

- [ ] Introduce borrowed `bytes<'a>` for arbitrary octets, `str<'a>` for
  validated UTF-8, and an owned growable `string`. Each view carries a byte
  length, supports embedded NUL, and can refer to an interior range.
  Literals can have static lifetime. Validate UTF-8 at construction and
  reject text slices whose endpoints split a code point.
  [Rust string representation and invariants](https://doc.rust-lang.org/std/primitive.str.html#representation)
- [ ] Add `u8` and a checked size type for lengths and offsets. Check signed
  inputs before conversion and check allocation-size arithmetic before
  creating a buffer.
- [ ] Provide length-aware output, comparison, find, split, trim, and
  checked slicing. Distinguish byte offsets from Unicode scalar iteration.
  Start with exact byte equality for validated text. Add normalization and
  grapheme traversal as explicitly named operations if needed.
- [ ] Add a builder that borrows as `str` and transfers ownership on
  completion. Use checked length arithmetic and reject mutation or resize
  while a view into the builder is live.
- [ ] Preserve the current `cstr` literal surface during migration. Add an
  explicit conversion to a scoped C string that checks for interior NUL and
  allocates room for the terminator. Export length-aware foreign adapters
  for APIs that take pointer and length.

## 8. Add modules and separately checked interfaces

Use Forth wordlists as the model for named dictionaries and Factor
vocabularies as the model for explicit file-local imports.
[Forth search order](https://forth-standard.org/standard/search) ·
[Factor vocabularies](https://docs.factorcode.org/content/article-tour-vocabularies.html)

- [ ] Start with named modules, private definitions, explicit exports, and
  qualified or selective imports. Let two modules define the same word.
  Diagnose ambiguous unqualified calls and show the candidate modules.
  Allow idiomatic names such as `empty?` and `push!` by mangling internal
  symbols independently of C export names.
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

## 9. Use JSON as a standard-library milestone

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

## 10. Adopt Forth idioms with checked stack effects

- [ ] Add typed locals and destructuring for words that need more than a
  few stack values. Moving an owner out of a local marks it unavailable.
  Typed temporaries can lower to locals. If `>r`, `r>`, and `r@` are added,
  track a separate typed stack and verify it at calls, joins, and exits.
  [Forth locals](https://forth-standard.org/standard/locals)
- [ ] Add `?do ... loop`, `begin ... until`, `leave`, and early `exit`.
  Verify the stack and active loans on each edge. Add `case` for scalar
  dispatch and exhaustive dispatch for tagged variants. Expose useful
  stack words such as `nip`, `tuck`, and `2dup` with the same copy rules as
  `dup`. [Forth core glossary](https://forth-standard.org/standard/core)
- [ ] Give `execute` an execution token carrying the word's stack effect.
  Add quotations, `curry`, and `compose`. Capturing an owner moves it into the
  closure, and capturing a borrow bounds the closure's lifetime. Require
  reusable combinators such as `each` to receive a quotation that can
  legally run more than once.
  [Forth EXECUTE](https://forth-standard.org/standard/core/EXECUTE) ·
  [Factor combinator effects](https://docs.factorcode.org/content/article-inference-combinators.html)
- [ ] Add typed constants and initialized cells as building blocks for
  defining words inspired by `CREATE ... DOES>`. Give generated words
  declared effects and typed storage. Explore `POSTPONE`-style
  metaprogramming through checked compile-time definitions that generate
  code the same stack checker verifies.
  [Forth DOES>](https://forth-standard.org/standard/core/DOES) ·
  [Forth POSTPONE](https://forth-standard.org/standard/core/POSTPONE)
- [ ] Build a REPL over the same compiler and verifier. Show the data stack's
  values and types, word signatures, documentation, and module provenance.
  Publish new definitions and stack changes only after successful
  compilation. Keep existing execution tokens tied to their definitions
  when a word is redefined.
  [Factor stack effect tools](https://docs.factorcode.org/content/article-tools.inference.html)

## Acceptance tests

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

`make test-tforth` passed on ARM64 during the review, including the native
ABI guards and WebAssembly arithmetic. The branch and loop rejections
reproduced with optimization enabled and disabled. Expand runtime coverage
to x86-64 and RV64 as those hosts or runners become available.
[TForth regression suite](../../../tests/test_tforth.py)
