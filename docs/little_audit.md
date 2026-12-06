# **CFabric: deeper technical audit**

I'm going to approach this as a compiler-engineering review rather than a README review.

One important distinction: the current repository describes a substantially expanded project, including Windows cross-compilation, WebAssembly, Xtensa and parallel compilation. The earlier assessment should therefore not be treated as an audit of the current code.

The first issue I want to investigate is the relationship between the intermediate representation, register allocation and machine-code generation. That's where a defect can produce incorrect results across many apparently unrelated C programs.

## **Audit priorities**

1. **Semantic correctness:** Does the compiler preserve C behavior?
2. **IR correctness:** Are dependencies, control flow and memory effects represented correctly?
3. **Register allocation:** Are liveness, spilling and calling conventions correct?
4. **JIT runtime:** Are generated code pages, memory and function calls handled safely?
5. **Optimization correctness:** Can an optimization change program behavior?
6. **Cross-target consistency:** Does the same program behave identically on every backend?

## **1. Intermediate representation and frontend**

I inspected the current `c_synth.c` implementation and the shared IR definitions.



Positive finding

**The node-index limit is internally consistent.**



The IR uses 16-bit wire identifiers and reserves `WIRE_NONE`. The maximum node count is 65,534, preventing ordinary node identifiers from overflowing into the reserved sentinel value. This is a good example of an explicit representation invariant.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://raw.githubusercontent.com\&sz=32)

GitHub+1



Other positive observations:

- Scope visibility follows actual parent-scope relationships rather than relying on numeric scope IDs.
- Local-variable indexing supports shadowing and rollback after speculative parsing.
- Address-taken variables are treated differently from ordinary register-backed locals.
- The frontend invalidates cached variable wires at control-flow boundaries.

These are sensible solutions to difficult compiler implementation problems.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://raw.githubusercontent.com\&sz=32)

GitHub



**My concern:** the frontend is a large, stateful parser and synthesizer. Correctness depends on many global tables being reset and synchronized consistently between functions and translation units.

I would specifically test:

- Nested shadowing of typedefs and variables.
- Struct and union aliasing.
- Pointer arithmetic across different element sizes.
- Static local initialization.
- Volatile and atomic accesses.
- Computed jumps and labels.
- Repeated compilation through the embedding API.

I haven't established a frontend miscompilation from the inspected sections, so these are audit targets, not confirmed defects.

## **2. Register allocation and PnR**

This is arguably the most sophisticated part of the project.

The implementation has:

- CFG-based backwards liveness.
- Basic-block use/def sets.
- Call-crossing analysis.
- Interval coloring.
- Architecture-specific register pools.
- Spill handling.
- Special handling for vector registers.

The allocator also recognizes that a register surviving a function call has different constraints from a temporary used only between two instructions.

Positive finding

One particularly good decision is the conservative fallback for functions exceeding 2,048 basic blocks. Rather than overflowing the fixed CFG tables, the implementation switches to a less precise allocation strategy.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://raw.githubusercontent.com\&sz=32)

GitHub+1



### **Important area to test: fallback allocation**

The fallback uses a limited six-pass loop-closure procedure.

This deserves stress testing with:

- Deeply nested loops.
- Multiple back edges.
- Variables live across several loops.
- Calls inside nested loops.
- Switch statements inside loops.
- Address-taken locals.

The six-pass limit is not automatically a bug: it may be sufficient for the conservative allocation strategy. But I would want an explicit proof or a test demonstrating that the fallback cannot assign overlapping live ranges to the same physical register.

### **Another important area: argument-register conflicts**

The allocator contains special logic for argument moves and call boundaries. It checks whether an allocated register could conflict with argument registers and certain emitter scratch registers.

This is exactly the kind of code where a seemingly harmless register-pool change can introduce subtle ABI violations.

I would add automated tests for every combination of:

- Integer and floating-point arguments.
- More arguments than available argument registers.
- Mixed integer and floating-point calls.
- Recursive calls.
- Variadic calls.
- Functions returning floating-point values.

## **3. JIT runtime and memory protection**

Needs attention

This is my first concrete implementation-level concern.

The runtime has a W^X design:

- Writable memory while generating machine code.
- Executable, non-writable memory during execution.
- Special handling for Apple's `MAP_JIT`.
- Separate handling for shared mappings used by parallel linking.

The architecture is thoughtful.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://raw.githubusercontent.com\&sz=32)

GitHub+1



However, there is a weakness in the implementation:

**The return values of&#x20;**`mprotect()`**&#x20;are not checked in the write-enable and execute-enable functions.**

For example, the runtime calls `mprotect()` and then updates its internal protection state without verifying that the operating system successfully changed the mapping.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://raw.githubusercontent.com\&sz=32)

GitHub



Why this matters:

1. The runtime attempts to change memory permissions.
2. The operating system may reject the operation.
3. The runtime still updates its internal state.
4. Subsequent code may write into non-writable memory or attempt execution from non-executable memory.

This can result in crashes or an incorrect understanding of the actual memory protection state.

It is not proof of an exploitable vulnerability, but it is a legitimate reliability and security-hardening issue.

**My proposed fix:**

- Check every `mprotect()` return value.
- Preserve the previous state if the operation fails.
- Propagate errors to the compiler/API caller.
- Never execute generated code unless the executable transition succeeds.
- Add fault-injection tests for failed permission transitions.

I would consider this a high-priority improvement.

## **4. Embedding API: a more significant issue**

Potential API contract violation

I found something worth prioritizing even above some of the compiler optimizations.

The public API header promises:

> Previously compiled function pointers remain valid across calls.

However, `cf_compile()` contains this logic:

```
size_t used = (size_t)(g_cf.jit_slab_cur - g_cf.jit_slab_base);

if (used + 65536 >= JIT_BUF_SIZE) {
    g_cf.jit_slab_cur = g_cf.jit_slab_base;
}
```

When the remaining space reaches the threshold, the allocator resets its cursor to the beginning of the JIT slab.

That means subsequent compilations can overwrite machine code belonging to previously compiled functions.

The public contract does not describe this invalidation.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://raw.githubusercontent.com\&sz=32)

GitHub+1



### **Recommended correction**

I would implement one of these approaches:

1. **Preferred:** refuse compilation when the slab is exhausted, preserving all existing function pointers.
2. Grow the executable slab while preserving the previous mapping and code addresses.
3. Introduce explicit code-generation arenas with documented lifetimes and an API for releasing them.

For a library intended to be embedded in other applications, option 1 is the safest immediate correction.

This is a more concrete issue than a hypothetical register-allocation bug because it follows directly from the implementation and the public API contract.

## **5. Thread safety**

Another important observation concerns the embedding library.

The public interface exposes functions such as:

- `cf_compile()`
- `cf_get_fn()`
- `cf_add_symbol()`
- `cf_reset_globals()`

But the implementation uses shared global compiler state (`g_cf`) and static working tables.

For example, `cf_compile()` modifies the compiler configuration, error state, code-generation cursor and compilation pipeline without an API-level mutex.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://raw.githubusercontent.com\&sz=32)

GitHub+2



This means concurrent compilation calls cannot safely be assumed to work.

I recommend:

- Documenting that compilation and symbol registration require external serialization.
- Adding a mutex around state-mutating API operations if thread-safe compilation is a goal.
- Separating immutable generated code from mutable compiler state.
- Defining whether generated functions may execute concurrently with compilation.

The last point matters because execution and code generation share the JIT memory infrastructure.

## **6. Optimization engine**

The optimizer is considerably more sophisticated than its small binary size might suggest.

I inspected its load-CSE, store-to-load forwarding and loop-related optimization infrastructure.

One interesting feature is its attempt to preserve memory-load results across control-flow paths when dominance relationships make reuse safe.

It also invalidates cached memory values when it encounters operations that may change memory contents, including calls, atomics and memory-block operations.&#x20;

[image](https://www.google.com/s2/favicons?domain=https://raw.githubusercontent.com\&sz=32)

GitHub



This is a sensible approach, but memory optimization is one of the most dangerous areas in a C compiler.

### **Tests I would add**

| Test case                         | Failure it could expose                 |
| --------------------------------- | --------------------------------------- |
| `restrict` pointers               | Incorrect alias assumptions             |
| Overlapping `memcpy`/`memmove`    | Incorrect memory transformations        |
| Volatile pointers                 | Elimination of observable accesses      |
| Atomic loads/stores               | Incorrect ordering                      |
| Pointer arithmetic across structs | Wrong address calculation               |
| Partial-width stores              | Invalid load forwarding                 |
| Signed overflow                   | Incorrect assumptions about C semantics |
| Floating-point NaNs               | Invalid algebraic transformations       |

I would also test the same programs at different optimization levels, where available, and compare the results with Clang and GCC.

One important qualification: the README's differential tests provide good evidence of progress, but passing differential tests does not establish full C conformance.

## **7. Recommended fixes, ranked**

Here is the order in which I would address the findings.

**P0 — Fix first**

High priority

**JIT slab exhaustion and API contract**

Remove silent cursor reset. Preserve previously compiled function pointers and report capacity exhaustion.

**P1 — Runtime hardening**

High priority

**W^X transition error handling**

Check `mprotect()` results, propagate errors and verify actual permission transitions.

**P1 — API correctness**

High priority

**Concurrency contract**

Explicitly document thread-safety guarantees and protect shared compiler state if concurrent compilation is supported.

**P2 — Compiler correctness**

Important

**PnR stress testing**

Validate register allocation around calls, nested loops, spills, indirect branches and oversized CFGs.

**P2 — Semantic correctness**

Important

**Optimization verification**

Expand differential and fuzz testing around pointer aliasing, atomics, floating-point edge cases and integer overflow.

## **8. Proposed regression tests**

These are concrete tests I would add to the repository.

| Test                                            | Expected result                             |
| ----------------------------------------------- | ------------------------------------------- |
| Compile 100 small programs through `libcfabric` | Earlier function pointers remain valid      |
| Exhaust JIT slab deliberately                   | Clean error, no overwrite                   |
| Inject `mprotect()` failure                     | Compilation/execution fails safely          |
| Compile concurrently from two threads           | Serialized behavior or documented rejection |
| Generate 2,100+ basic blocks                    | Safe PnR fallback                           |
| Generate high register pressure                 | Correct spill/reload behavior               |
| Nested loops with function calls                | Correct values across calls                 |
| Differential floating-point fuzzing             | Matching defined C behavior                 |

## **9. Overall conclusion**

My assessment has become more positive about the engineering quality, but also more specific about what needs attention.

CFabric has a genuinely interesting architecture. Its compiler, register allocator and backend infrastructure demonstrate substantial engineering effort.

However, I found two particularly actionable problems:

1. The embedding API's promise of persistent function pointers conflicts with its slab-reset implementation.
2. The runtime doesn't check the results of its memory-protection transitions.

These deserve attention before expanding the project's feature set.

**Audit limitations:** This is a source-level inspection of selected current repository files, not a complete security audit. I haven't built or executed the project, reproduced the findings experimentally, or exhaustively inspected every backend. The API slab issue is a directly visible contract inconsistency; the runtime issue is a failure-handling weakness, not a demonstrated exploit.

## **10. What I'd do next**

I recommend moving from inspection to an actual corrective engineering pass.

My suggested sequence:

1. Fix the JIT memory-lifetime problem.
2. Harden W^X transitions.
3. Add regression tests for both.
4. Audit ARM64 and x86-64 instruction emission.
5. Run targeted differential fuzzing against Clang.

The next particularly valuable investigation is the **ARM64 backend and its register allocator working together**. That's where I would look for subtle correctness problems involving spills, stack frames, ABI preservation and function calls.

I can also develop concrete patches against the repository, with regression tests and proposed commit descriptions.
