# RFC · Optional safety verification for CFabric

**RFC ID** CF-RFC-SAFETY · **Status** Draft

Add a shared, Rust-style verifier between participating frontends and the
CFabric netlist. It checks which values are initialized, who owns them, which
references can access them, and how they may cross thread boundaries. Lowering
uses the verified facts to emit cleanup and required runtime checks. A proven
access can become an ordinary load or store. The existing atomics remain
explicit operations through optimization and emission.

```mermaid
flowchart LR
    F[Checked frontend] --> IR[Typed control-flow IR]
    IR --> V[Verify]
    V --> L[Lower checks, drops, and atomics]
    L --> N[Netlist]
    U[Existing frontend path] --> N
    N --> O[Optimize and emit]
```

Each `SAF-nnn` identifies one work item. Use that ID in issues, reviews, and
tests. Keep it stable if the title or delivery order changes.

## Current compiler

Vala lowers typed source directly to the netlist. It already emits retain,
copy, release, and scope cleanup. Its `(owned)` transfer leaves `null` in the
source. The parser accepts `?` on reference types and discards the qualifier.
ARM64 smoke probes showed that a nullable dereference can lower to a plain
load and that a repeated null test can survive optimization. Vala is a real
first client for the shared verifier and already has ABI and cleanup hooks
the verifier can build on.
[Vala type parsing](../src/frontend/vala/parser.c) ·
[Vala expressions](../src/frontend/vala/expr.c) ·
[Vala ownership roadmap](../src/frontend/vala/ROADMAP.md)

Fab and the legacy micro-frontends translate to C. Fab emits `restrict` for
pointer types, and the C parser currently consumes that qualifier without
recording it at that point. The C declaration parser also skips GNU
`nonnull`. A frontend using this verifier needs to preserve source-level
ownership, lifetime, and nullability before translation or through an explicit
interface to lowering.
[Fab lowering](../src/frontend/fab/fab_synth.c) ·
[Micro frontend pipeline](../src/micro/micro_common.c) ·
[C declaration parser](../src/frontend/c/c_decl.c)

The netlist uses 16-byte nodes and 16-bit wire indices. It already carries
atomic load, store, read-modify-write, compare-exchange, and fence operations.
The C frontend supports atomic objects and builtins on ARM64 and a narrower
builtin path on Metal. A fetch-add smoke probe emitted `ATOMIC_ADD` on ARM64
and was rejected on x64.
[Netlist definitions](../src/ir/cfabric_ir.h) ·
[C atomic builtins](../src/frontend/c/c_synth.c) ·
[Metal atomics](gpu-targets.md#supported-netlist-subset)

## Adoption and build cost

<a name="saf-001"></a>
### SAF-001 · Make checked compilation opt-in

Select checked semantics explicitly through the frontend or its compilation
mode. For an existing frontend such as Vala, keep the current mode available.
A future language that specifies checked semantics can select the verifier as
part of its language mode. Once selected, verification is required at every
optimization level and through each supported CLI, library, and object-output
entry point. An unsupported operation in checked code is a compilation error.

Keep the existing compilation path free of verifier graph construction,
analysis passes, and per-node or per-wire safety metadata. Make it possible to
exclude the verifier from compiler builds that contain no checked frontend.
Use the existing frontend build configuration to include the verifier once
a checked frontend is enabled. If a binary built without the verifier receives
a checked-mode request, report that the mode is unavailable.
[Frontend configuration](../src/frontend/config.h) ·
[Frontend dispatch](../src/frontend/frontend.c)

<a name="saf-002"></a>
### SAF-002 · Establish and enforce performance baselines

Before enabling the first frontend, record total compilation time, compiler
binary size, and peak memory for the existing C and Vala paths. Extend
`--stats` to time verification separately when it runs. Compare compiler
builds with the verifier excluded, included with checked mode off, and
included with checked mode on. Measure checked builds on small functions,
branch-heavy functions, large functions, and borrow-heavy loops. Record
verifier time, peak scratch memory, emitted code size, guard count, and
drop-flag count. Compare median and tail latency across repeated runs with the
same host, compiler flags, and inputs.

The disabled path should stay within baseline measurement noise and preserve
legacy golden output. Set checked-mode budgets from the first measured
implementation before widening the supported subset. Report the cost and
code generation effect of each analysis as it lands. Keep check elimination
out of the correctness requirement when a language permits a cheap runtime
guard.
[Compile telemetry](../src/ir/codegen.c) ·
[Compile benchmarks and golden checks](../Makefile)

## Semantics and verification

<a name="saf-003"></a>
### SAF-003 · Define the checked semantics and unsafe boundary

Specify initialization and valid representations for supported types, along
with the rules for alignment, bounds, lifetime, and aliasing. Distinguish
owned values, shared borrows, exclusive borrows, optional values, and raw
pointers. A safe reference carries a valid pointee and a lifetime guarantee.
A nonzero raw address establishes only non-nullness. Creating a reference from
a raw address requires an explicitly trusted operation with obligations for
the allocation, bounds, alignment, initialization, lifetime, and aliases.

Authorize unsafe operations individually. Keep initialization, typing, and
borrow checks active around them. The compiler, checked lowering and backend,
runtime, and trusted unsafe or foreign code form the trust boundary. Specify
arithmetic behavior and failure semantics for the subset as part of this
contract. Start with single-threaded checked code on hosted ARM64 and
abort-on-panic. Add unwinding only when the graph and runtime can represent
and test cleanup on unwind edges.
[Rust Reference on undefined behavior](https://doc.rust-lang.org/reference/behavior-considered-undefined.html) ·
[Unsafe Rust](https://doc.rust-lang.org/book/ch20-01-unsafe-rust.html)

<a name="saf-004"></a>
### SAF-004 · Build a compact typed control-flow IR

Represent a function as basic blocks with explicit successors, typed locals
and temporaries, and stable place IDs for storage such as `x`, `x.field`, or
an indexed element. Keep source spans on operations. Represent copy, move,
borrow, read, write, call, branch, and drop explicitly. Include normal exits,
early returns, loop exits, and any failure edges the frontend supports.
Keep language parsing, ABI representation, and runtime hooks in the frontend
or target. For example, Vala can encode an ownership transfer followed by a
null assignment, while a move-only frontend can leave the source unavailable.

Add a structural verifier for types, operands, place projections, control
flow, call signatures, permissions, and allowed origins of references and
other restricted values. Run it before lowering every checked function.
Use small IR fixtures to test it directly, then add a Vala adapter that
builds checked IR before emitting netlist nodes. Keep reference nullability in
Vala's source types and validate behavior against the compatibility policy
defined in its roadmap. Treat boxed nullable scalars and weak reference
representation as separate ABI and runtime work.
[Rust MIR](https://rustc-dev-guide.rust-lang.org/mir/) ·
[Vala compatibility roadmap](../src/frontend/vala/ROADMAP.md)

<a name="saf-005"></a>
### SAF-005 · Solve facts per function with reusable scratch space

Assign dense IDs to blocks, places, and borrows. Reuse an arena or equivalent
bounded scratch storage and release the function's analysis data after
lowering. Use a linear transfer pass for straight-line bodies and queue blocks
whose input changes when handling joins and loops. Store common facts in
compact bitsets and create projected place and region data only when needed.
Use one dataflow framework for the analyses while keeping their transfer rules
and diagnostics explicit. Check capacity failures instead of truncating the
graph or silently skipping a proof.
[Rust MIR dataflow](https://rustc-dev-guide.rust-lang.org/mir/dataflow.html) ·
[CFabric capacity limits](architecture.md#7-capacity-limits)

<a name="saf-006"></a>
### SAF-006 · Check initialization, moves, and reinitialization

Track definite initialization for uses and possible initialization for cleanup.
A value is definitely initialized at a join only if every reachable incoming
path initializes it. Moving a value removes initialization from its source.
Reinitializing the place restores availability. Check copies against the type's
copy rules and carry move state around loop back edges. Start with whole
locals. Keep a distinct moved-from cause for diagnostics so a user can find
the transfer that invalidated a use. A frontend can express a replacement
value after a move when its language defines one.
[Rust move paths](https://rustc-dev-guide.rust-lang.org/borrow-check/moves-and-initialization/move-paths.html)

<a name="saf-007"></a>
### SAF-007 · Refine nullability and bounds across control flow

Associate refinements with the exact tested value. After `if (p == null)
return`, the surviving edge proves that the tested value is non-null.
Assignment replaces the fact. Calls and stores invalidate facts about
storage they may write through an alias. An unchanged local snapshot can
retain the null fact, while a separate lifetime proof establishes whether
its pointee remains live. Similarly, matching `Some(xs)` in an optional slice
proves that the slice exists. Indexing still requires a proof or a runtime
check of the index against the slice length before forming the access.

Lower a proven operation directly. When a proof is missing, either emit the
language-defined guard with its failure edge or issue a source diagnostic if
the language requires a static proof. Keep checks for validity distinct from
null tests. Use only facts established on every incoming path to eliminate
checks, and preserve the evaluation of expressions with side effects.
[LLVM reference on non-null and dereferenceable pointers](https://llvm.org/docs/LangRef.html)

<a name="saf-008"></a>
### SAF-008 · Elaborate cleanup on each exit

Determine which scopes and live owners each edge leaves, including through
`return`, `break`, `continue`, and ordinary scope exit. Drop a replaced value
when its language requires it. Emit a direct drop for a definitely initialized
owner, omit cleanup for a definitely moved or uninitialized place, and use
a runtime drop flag or an existing equivalent representation when ownership
depends on the path taken. Preserve the frontend's drop order and use its
concrete cleanup hooks, including Vala's existing release operations. Track
field-level obligations once partial moves are supported. Add failure and
unwind edges alongside their corresponding language features.
[Vala cleanup](../src/frontend/vala/parser.c) ·
[Rust drop elaboration](https://rustc-dev-guide.rust-lang.org/mir/drop-elaboration.html)

<a name="saf-009"></a>
### SAF-009 · Check lexical borrows and overlap

Record each borrow's source place, permission, scope, and relationship to
any parent borrow. Shared borrows permit reads and block conflicting writes
to their place. An exclusive borrow reserves access through itself and its
derived reborrows. Check for conflicts when accessing, moving, overwriting,
or dropping an overlapping place. Reject an escape beyond the owner's
lifetime. Treat unknown projections as potentially overlapping. Accept known
disjoint fields when the layout guarantees disjointness. Diagnose conflicts
with both the borrow's origin and the operation that conflicts with it.
[Rust borrow checker](https://rustc-dev-guide.rust-lang.org/borrow-check.html)

<a name="saf-010"></a>
### SAF-010 · Extend borrow checking to inferred lifetimes and partial moves

Add use-based liveness and outlives constraints on the same graph so borrows
can end at their last use and signatures can tie borrowed results to inputs.
Track moves and initialization at field granularity, including the interaction
with custom destructors and enum variants. Solve region constraints only in
bodies that need them. Add escaping captures and borrows across suspension as
their lifetime and cleanup rules become available. Treat lexical checking as
the initial sound subset and measure the incremental cost of each extension.
[Rust region inference](https://rustc-dev-guide.rust-lang.org/borrow-check/region-inference.html) ·
[Rust move paths](https://rustc-dev-guide.rust-lang.org/borrow-check/moves-and-initialization/move-paths.html)

<a name="saf-011"></a>
### SAF-011 · Verify calls using contracts

Record which arguments a function copies, consumes, borrows, or writes
through, which references it can retain, and which input lifetimes bound
borrowed results. Check definitions against their contracts and calls against
the declared signatures. Use summaries across functions and translation
units. Check generic bodies once against their declared bounds where possible,
then resolve layout and type capabilities and verify any obligations specific
to a specialization. Assume a conservative effect when a fact is unavailable.

Require a trusted declaration or wrapper for foreign functions that create,
write through, or retain references. Validate representation properties at
the ABI boundary when they can be checked locally. A null test can validate
an address property, while the wrapper still owes the lifetime and aliasing
guarantees. Include asynchronous callbacks and out parameters when those
forms gain checked support.
[Vala native calls](vala.md#native-calls) ·
[Vala binding ownership](https://docs.vala.dev/developer-guides/bindings/writing-a-vapi-manually/05-00-fundamentals-of-binding-a-c-function/05-02-ownership.html)

## Lowering, atomics, and concurrency

<a name="saf-012"></a>
### SAF-012 · Preserve safety through lowering and optimization

Lower verified IR to the existing netlist and erase source-level proof facts
after their immediate uses. Make runtime guards, failure edges, and cleanup
explicit. The lowering contract must preserve the order of guard-dependent
accesses, exactly-once cleanup on modeled exits, and atomic ordering. The
current netlist validator checks structural details such as table indices.
It supplies a starting point for structural checks after lowering. The
optimizer already includes conditional load speculation and loop-invariant
load motion, so audit both netlist rewrites and backend instruction
selection for checked code.

Start with a per-function checked marker and gate transformations until their
preservation rules are established, including cross-mode inlining. Re-enable
them incrementally with tests for guarded loads, cleanup, and side effects.
Keep the 16-byte `Node` layout. Consider scoped alias or dereferenceability
facts for the optimizer only once the netlist needs them and transformations
know how to maintain them. Keep guards when a transformation cannot establish
their redundancy.
[Netlist validator](../src/ir/netlist_dump.c) ·
[Optimization passes](../src/ir/opt.c) ·
[Node layout](../src/ir/cfabric_ir.h)

<a name="saf-013"></a>
### SAF-013 · Share target-aware atomic validation and lowering

Provide a common path for building atomic loads, stores, read-modify-write,
compare-exchange, and fences. Validate legal orderings per operation, including
both compare-exchange orders, storage width and alignment, and target support.
Keep atomics as ordered side effects according to the memory model. Give
checked code explicit atomic object access rules, including how an exclusively
owned atomic may be accessed and how mixed atomic and ordinary accesses are
controlled. Begin with the existing ARM64 operations. Qualify additional targets
by operation, width, and required runtime or ISA features. Reject unsupported
combinations during compilation. Measure generated code separately for atomic
loads and stores, fences, and contention in read-modify-write retry loops.
[ARM64 atomic emitter](../src/arch/bitstream_arm64.c) ·
[Metal atomic support](gpu-targets.md) ·
[Atomic ordering](https://doc.rust-lang.org/std/sync/atomic/enum.Ordering.html)

<a name="saf-014"></a>
### SAF-014 · Check thread transfer and shared mutation

Compute `Send`- and `Sync`-style properties from types and the contracts of
trusted runtime primitives. Check thread arguments, closure captures, and
thread result values. A detached thread must own its captures or use data
with a sufficient lifetime. A scoped thread can borrow data when its join
is guaranteed before the borrow ends. Permit shared mutation through checked
primitives such as atomics or a lock whose guard carries the access right.

An atomic pointer can publish an address with release/acquire ordering. Its
pointee still needs a lifetime guarantee, such as a retained owner or a lock
that prevents reclamation. A reference-counted value can cross threads only
if its retention, release, and contained data satisfy the concurrency rules.
CFabric-generated Vala reference counts currently use ordinary loads and
stores. Keep those references thread-confined unless a thread-safe protocol
is implemented and verified.
[Vala reference-count lowering](../src/frontend/vala/ir.c) ·
[Rust thread transfer and sharing](https://doc.rust-lang.org/stable/book/ch16-04-extensible-concurrency-sync-and-send.html)

## Acceptance and delivery

<a name="saf-015"></a>
### SAF-015 · Test the guarantees at each compiler boundary

Use verifier fixtures and frontend compile-pass and compile-fail tests for
joins, loops, stale null facts, moved values, overlapping borrows, escaping
references, and foreign call effects. For code generation, check that a
proven access emits no redundant guard, an unproven dynamic access reaches
the failure path before the memory operation, and each eligible owner is
dropped on the right exits. Compare observable behavior with optimization on
and off. Inspect optimized netlist and emitted code for the safety-critical
cases. Compare the linear fast path with the general solver on generated
straight-line bodies, and test the worklist on small graphs with joins and
back edges.

Add tests for checked CLI and library entry points as they are enabled.
Compare supported Vala behavior with the pinned `valac` reference. When safe
threads land, cover rejected transfers, memory-ordering litmus tests, and
multithreaded stress tests on each supported target. Keep the legacy golden
check and performance baseline from [SAF-002](#saf-002) in the release criteria.
[Vala conformance criteria](../src/frontend/vala/ROADMAP.md#conformance-criteria) ·
[Hosted atomic tests](../tests/test_hosted.py) ·
[GPU atomic tests](../tests/test_gpu_targets.py)

<a name="saf-016"></a>
### SAF-016 · Deliver the first checked slice on hosted ARM64

Start with opt-in dispatch and the benchmark baseline ([SAF-001](#saf-001),
[SAF-002](#saf-002)). Land the typed graph, structural verifier, and
per-function scratch storage ([SAF-003](#saf-003) through
[SAF-005](#saf-005)). Then wire in initialization, nullability, cleanup, and
guard-preserving lowering ([SAF-006](#saf-006) through [SAF-008](#saf-008),
[SAF-012](#saf-012)). Qualify the slice with [SAF-017](#saf-017) and
[SAF-018](#saf-018).

Next add lexical borrows and call contracts ([SAF-009](#saf-009),
[SAF-011](#saf-011)). Inferred lifetimes and partial moves extend that work
([SAF-010](#saf-010)). The shared atomic builder can proceed independently
([SAF-013](#saf-013)). Enabling safe threads requires both the borrow and call
rules and verified synchronization primitives ([SAF-014](#saf-014)). Apply
[SAF-015](#saf-015) at each milestone before expanding the checked subset.

<a name="saf-017"></a>
#### SAF-017 · Qualify Vala nullability end to end

In checked Vala, a guarded nullable access emits one necessary null branch,
and an unguarded access at a static-proof site produces a source diagnostic.
Exercise a stale refinement after reassignment as well.

<a name="saf-018"></a>
#### SAF-018 · Qualify conditional moves and cleanup end to end

In a Rust-shaped typed-IR fixture, a conditional move makes a subsequent
unconditional use fail verification. With the invalid use removed,
instrumented cleanup runs exactly on the paths that still own the value.
