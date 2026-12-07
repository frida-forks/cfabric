# CFabric — Milestone 2: Intermediate Representation and Semantic Consistency

## 1. Architectural Decision: Separate Typed Semantic IR vs. Formalized Netlist IR
- **Decision**: **Do not introduce a separate heavyweight typed semantic IR layer** before hardware/native lowering.
- **Rationale**: CFabric's 16-byte `Node` Circuit Netlist IR (`src/ir/cfabric_ir.h`) already encodes type width/kind (`FLAG_FLOAT`, `FLAG_F32`, `FLAG_BOOL`, `FLAG_NONNEG`), signedness (`OP_SDIV`/`OP_UDIV`, `OP_SMOD`/`OP_UMOD`, `OP_ASR`/`OP_LSR`, `OP_SXTB`/`OP_UXTB`/etc., `CC_LT`/`CC_LO`), and memory access width/signedness (`MEM_AUX`). Adding a second IR layer would duplicate `Node` tables and break the compact C99 zero-dependency architecture. Instead, we formalized `Node` invariants with `cf_ir_validate("pre-opt")` (`src/ir/netlist_dump.c`, called in `src/ir/opt.c`).

## 2. Semantic Rules Across the Netlist IR
1. **Integer Types & Signedness**: Signedness is carried by operations (`OP_SDIV`/`OP_SMOD`/`OP_ASR` vs `OP_UDIV`/`OP_UMOD`/`OP_LSR`, `OP_SXT*` vs `OP_UXT*`, signed `CC_LT..CC_GE` vs unsigned `CC_LO..CC_HS`).
2. **Floating-Point Types**: `FLAG_FLOAT` marks FP wires (`FLAG_F32` for 32-bit `float`, otherwise 64-bit `double`).
3. **Constants & Arithmetic**: `OP_CONST` indexes `g_cf.consts[imm]` (`0 <= imm < g_cf.const_count`).
4. **Comparisons & Booleans**: `OP_CMP` produces `0`/`1` (`FLAG_BOOL` when boolean).
5. **Variables & Control Flow**: `Core` (`src/ir/cfabric_ir.h`) owns locals/params; `OP_LABEL`, `OP_JMP`, `OP_BRZ`, `OP_BRNZ`, `OP_BR_CMP*` encode CFG edges.
6. **Arrays & Memory Accesses**: `OP_MEM_LD` / `OP_MEM_ST` encode base (`in0`), optional index (`in1`), offset (`imm`), and width/signedness (`aux & 0x0F`).
7. **Functions & Parameters**: `OP_CORE_CALL` / `OP_CORE_TAIL` index `g_cf.cores[imm]`; `OP_EXTERN_CALL` indexes `g_cf.externs[imm]`.
8. **Overflow & Division**: Unsigned arithmetic wraps modulo $2^{32}$ / $2^{64}$; signed division truncates toward zero (`OP_SDIV`/`OP_SMOD`). Signed overflow is undefined in C, so the default lowering wraps like the hardware. With `--overflow-checks`, signed 32/64-bit `+`, `-`, `*`, `/`, `%`, unary `-`, `++`/`--` and compound assignment trap through `OP_BREAKPOINT` (`int3`/`brk`/`ebreak`, `unreachable` on wasm) when the mathematical result does not fit; the `INT_MIN / -1` case is guarded *before* the division because x86-64 `idiv` faults on it, and on hosted targets the trap writes a `write(2)` diagnostic naming the function and line first. The same flag traps division/remainder by zero (undefined for signed and unsigned alike; ARM64's `sdiv`/`udiv` silently return 0) and shift counts that are negative or `>=` the promoted operand width (one unsigned compare catches both). The check is emitted by the C synthesizer (`emit_overflow_check` in `src/frontend/c/c_synth.c`) while operand types are still known, because `OP_ADD`/`OP_MUL` carry no signedness in the netlist; unsigned arithmetic is never checked because it is defined to wrap, and the SIMD reduction templates are skipped under the flag since they emit their own arithmetic.

## 3. IR Validation & Diagnostics
- `cf_ir_validate(const char *stage)` (`src/ir/netlist_dump.c`, declared in `src/ir/cfabric_ir.h`) runs at the entry of `cf_opt_netlist()` (`src/ir/opt.c`) and emits `[cfabric IR error]` diagnostics if `node_count`, `core_count`, `OP_CONST`, `OP_CORE_CALL`/`OP_CORE_TAIL`, or `OP_EXTERN_CALL` indices are out of bounds.

## 4. Tests
- Added `tests/test_ir_invariants.py` covering signed vs unsigned div/mod, signed vs unsigned right shift, floating-point arithmetic/comparison, and unsigned wraparound.
