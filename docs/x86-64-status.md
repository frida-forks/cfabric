# Linux x86-64 status

The x86-64 backend (SysV AMD64) is the host backend on Linux x86-64: the
in-process JIT executes its output natively. This page records what works,
what does not, and where the remaining gaps live. Hosted AOT output is now
available natively on this host (see below).

## Working

- **JIT execution** of every program in the differential suite
  (`tests/run_tests.py`, 43/43 + 2 pre-existing skips).
- **Hosted ELF output** through the generic object writer
  (`src/arch/object.c`): `-c` objects, `--exe` executables, multi-TU
  `--jobs` linking, `-shared`/`-fPIC` shared libraries and `-pie`. Function
  interposition through the PLT works; data interposition (copy
  relocations) does not.
- **Static data caveat**: a hosted executable that combines a large static
  data object with a function-pointer initializer currently references the
  pointer at the wrong offset (observed: `fn` stored at `0x4010` but loaded
  at `buffer + 1000`). Tracked as a separate object-layout bug.
- **TLS**: `_Thread_local` works in the JIT (data arena for definitions,
  `dlsym` for externs such as `errno`) and in hosted ELF objects, which emit
  `.tdata`/`.tbss` sections and initial-exec (`@gottpoff`) relocations.
  Covered by `test_x64_object_tls` in `tests/test_tooling.py` (cross-TU
  executable and shared library, isolated per pthread). The JIT is still
  single-thread semantics: it has no per-thread TLS block.
- **`alloca` / `__builtin_alloca`**: dynamic stack allocation with calls
  afterwards; register staging is `rbp`-relative, so a lowered `rsp` cannot
  corrupt it. Covered by `tests/programs/44_alloca.c`.
- **Variadic function definitions**: `va_start`/`va_arg`/`va_copy`/`va_end`
  on the SysV `__va_list_tag` record (24 bytes), with a 176-byte
  argument-register save area in the prologue. Covered by
  `tests/programs/43_varargs.c`.
- **Atomics**: `__atomic_*` / C11 atomics on 1/2/4/8-byte integer and pointer
  objects, including fetch-add, fetch-and/or/xor, exchange, compare-exchange
  (success and failure) and thread fences, lowered to `lock xadd`,
  `lock cmpxchg`, `xchg` and `mfence/lfence/sfence`. Covered by
  `tests/programs/42_atomics.c`.
- **`long double` (x87 80-bit, 16-byte object)**: `long double` is the
  native x87 extended type (`LDBL_MANT_DIG == 64`), with x87
  arithmetic, comparisons, conversions and `isnan`/`isinf`/`isfinite`/
  `signbit`. The SysV memory-class ABI is implemented: arguments travel in
  the stack argument area (16-byte aligned), results return in `st(0)`, and
  variadic definitions read it from `overflow_arg_area`. Covered by
  `tests/programs/45_long_double.c` and the native interop test in
  `tests/test_tooling.py`.
- **Windows x64 cross-target** (PE32+/COFF), unchanged.
- **Compile speed**: 0.55 ms pipeline geomean over 46 programs, 2.3x faster
  than TinyCC and 31x faster than GCC `-O2` on this host (see
  `docs/performance.md`).

## Gaps

Each of these is a substantial cross-cutting feature, not a local fix.

| Gap | Where | Why it is large |
| :--- | :--- | :--- |
| Thread-local storage in the JIT (multi-thread) | `src/arch/bitstream_x64.c` (`OP_TLS_ADDR`) | The JIT path shares one data arena; real per-thread storage needs a TLS block at runtime. Hosted ELF objects already emit `.tdata`/`.tbss` with initial-exec relocations. |
| Object-IR batching / parallel object pipeline | `src/ir/codegen.c`, `src/arch/bitstream_arm64_parallel.inc` | The batch pipeline is hard-wired to ARM64, which is why the large generated object test (`tests/test_tooling.py`) stays ARM64-only. A single huge generated function also exceeds the 16-bit wire space (`MAX_NODES`). |

## Runtime performance

Native x86-64 results (AMD Ryzen 9 7950X3D) are in `docs/performance.md`:
2.28x faster than TinyCC and 94.4% of Clang `-O3` on the benchmark set. The
largest remaining runtime gaps are World3 (1.87x slower than `-O3`), Bytecode
VM (1.63x), Core War (1.44x) and 3-Body Orbit (1.34x). The 3-Body kernel used
to emit 5x Clang's code; a tighter x64 inlining rule (medium multi-site leaves
are no longer inlined into hot loops) roughly halved it.
