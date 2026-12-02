# GPU targets (first stage)

CFabric can now emit GPU kernel source from the flat netlist:

```sh
./cfabric --gpu=cuda  tests/programs/01_arithmetic.c --gpu-dump=kernel.ptx
./cfabric --gpu=hip   tests/programs/01_arithmetic.c -o kernel.hip
```

`--gpu=cuda` emits PTX loaded in-process through the CUDA driver
(`cuModuleLoadData`). `--gpu=hip` emits HIP C compiled in-process by `hiprtc`
and loaded with `hipModuleLoadData`. Both take the **in-process** path: no
external compiler is invoked and no build-time GPU SDK is required — the vendor
libraries are resolved with `dlopen` at run time, the same way CFabric resolves
libm/libdl functions.

## What is implemented

- New target ids `ARCH_CUDA` / `ARCH_HIP`; CLI `--gpu=cuda|hip` (aliases
  `--arch=cuda|hip`), `--gpu-dump=<path>`, `-o <path>`; output defaults to
  stdout. GPU targets conflict with `--link`, `-shared`, `--exe`, `-c`,
  `--bare-metal`, `--verilog` and `--parallel`.
- `src/gpu_emitter.c`: one kernel per defined IP core. Wire indices become
  virtual registers (`%rN` in PTX, `rN` in HIP); `OP_ARG` reads `args[i]`,
  `OP_GLOB_ADDR` offsets the device globals pointer, `OP_RET` writes the return
  value to `args[255]`. FFLOP slots become a per-kernel local array (slots with
  a writer in the core) or argument reads (parameter slots). The compiler's
  text buffer is static: zero `malloc` still holds.
- `src/gpu_runtime.c`: `cf_gpu_launch()` (public in `cfabric.h`) loads the
  vendor libraries lazily, allocates/copies arguments and globals, launches one
  block of threads, synchronizes, copies results back. Missing libraries or
  devices produce a clear `cf_last_error()` instead of a crash.
- `tests/test_gpu_targets.py` (`make test-gpu`, also in `make test` and
  `make test-portable`): checks emitted PTX/HIP text, dump flags, conflicts,
  unsupported-op diagnostics and the no-driver failure path.

## Supported netlist subset

`CONST`, `COPY`, `ADD/SUB/MUL/AND/OR/XOR/SHL`, `SHL/ASR/LSR/ADD/SUB/AND_IMM`,
`CMP/CMP_IMM`, `MUX`, `GLOB_ADDR`, 64-bit `MEM_LD`/`MEM_ST`, `ARG`,
`LABEL/JMP/BRZ/BRNZ/BR_CMP`, `FFLOP_RD/WR`, `RET`.

Everything else — calls, floating-point ops, division, narrow loads, string
addresses, SIMD, bare-metal intrinsics — is rejected with a diagnostic naming
the op, node and core. This is deliberate: a silent miscompile would be worse
than a rejected program.

## Verification boundary

**No GPU or vendor toolchain was available when this was written.** The tests
prove only that the emitted text is structurally correct and that the launcher
fails cleanly without drivers. They do **not** prove generated kernels execute
correctly. Before this is used for real work:

1. Assemble the PTX with `ptxas` and compile the HIP C with `hipcc`.
2. Run the differential corpus on an NVIDIA GPU and an AMD GPU and compare
   against the CPU JIT (use a tolerance for floating point: GPU FMA contraction
   can change exact bits).
3. Add those runs to a CI runner that has CUDA/ROCm installed.

Known first-stage limitations: kernels are launched with a fixed 1×1 grid
(no loop-index-to-thread mapping yet), the PTX target is `sm_70`, the HIP code
object buffer is bounded at 4 KiB, and the argument array is a flat `uint64_t`
buffer. These are scaffolding, not a finished SIMT mapping.

## Next phase

Map outlined `--parallel` cores (`src/opt.c:16-140`) to thread blocks, add FP
and division ops, device math intrinsics for externs, reductions/atomics, and
grow the launch API beyond a single kernel. Only after hardware validation
should any of this be considered production-ready.
