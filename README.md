# CFabric

**A ~200 KB (stripped), dual-ISA (ARM64 & x86-64), zero-dependency FPGA-HLS C99 compiler, embeddable micro-JIT, Verilog-2001 RTL emitter, and bare-metal kernel compiler.**

Built as a sibling project to [PyFabric](../python), CFabric applies the exact same **zero-`malloc` flat 16-byte FPGA circuit netlist** architecture to **Synthesizable C99 + `libc` FFI** across **both ARM64 (AArch64) and x86-64 (SysV AMD64)** from a single zero-dependency C99 codebase.

---

## Performance: CFabric vs. TinyCC (`tcc`) vs. Clang

Measured via [`bench/benchmark_vs_clang.py`](bench/benchmark_vs_clang.py) (2 warmup + 7 measured runs, median pure in-process execution time, fair in-memory `tcc -run` compile time, verified identical checksums across all engines; see [`docs/performance.md`](docs/performance.md) for full breakdown):

### ARM64 Native (Apple Silicon)

| Benchmark | **CFabric Compile** | **CFabric Run** | **TCC Compile** | **TCC Run** | **Clang `-O0` Compile** | **Clang `-O0` Run** | **Clang `-O3` Compile** | **Clang `-O3` Run** |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **Mandelbrot 240×160** | **0.24 ms** | 1.92 ms | 15.4 ms | 2.71 ms | ~95 ms | 2.85 ms | 103.8 ms | **1.89 ms** |
| **Collatz 1..100k** *(MUX)* | **0.17 ms** | 17.86 ms | 14.9 ms | 38.87 ms | ~95 ms | 39.37 ms | 103.9 ms | **17.83 ms** |
| **Prime Sieve N=1M** | **0.23 ms** | 1.83 ms | 15.1 ms | 8.69 ms | ~95 ms | 11.36 ms | 112.0 ms | **1.24 ms** |
| **`fib(35)`** *(Recursion)* | **0.15 ms** | 66.44 ms | 17.1 ms | 80.53 ms | ~95 ms | 84.27 ms | 101.2 ms | **45.04 ms** |
| **Raytracer 320×200 (`f64`)** | **0.70 ms** | 5.81 ms | 15.8 ms | 11.75 ms | ~100 ms | 11.92 ms | 125.8 ms | **4.20 ms** |

### x86-64 (SysV AMD64 via Rosetta 2)

| Benchmark | **CFabric Compile** | **CFabric Run** | **TCC Compile** | **TCC Run** | **Clang `-O0` Compile** | **Clang `-O0` Run** | **Clang `-O3` Compile** | **Clang `-O3` Run** |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **Mandelbrot 240×160** | **2.36 ms** | 2.38 ms | 33.0 ms | 2.47 ms | ~85 ms | 2.64 ms | 99.7 ms | **1.93 ms** |
| **Collatz 1..100k** *(MUX)* | **1.93 ms** | **24.09 ms** | 31.8 ms | 29.56 ms | ~85 ms | 28.86 ms | 97.1 ms | 26.58 ms |
| **Prime Sieve N=1M** | **2.68 ms** | 2.40 ms | 33.9 ms | 7.59 ms | ~85 ms | 5.75 ms | 95.1 ms | **2.01 ms** |
| **`fib(35)`** *(Recursion)* | **1.46 ms** | 89.96 ms | 31.2 ms | 115.43 ms | ~85 ms | 97.65 ms | 96.5 ms | **49.75 ms** |
| **Raytracer 320×200 (`f64`)** | **3.40 ms** | 9.70 ms | 30.1 ms | 13.79 ms | ~90 ms | 13.33 ms | 106.9 ms | **4.12 ms** |

### Compiler Overview

| Dimension | **CFabric** | **TinyCC (`mob`)** | **Clang 21 (`-O3`)** |
| :--- | :--- | :--- | :--- |
| **Stripped Binary Size** | **183–197 KB (`-Os`) / 235–245 KB (`-O2`)** *(all targets in 1 bin)* | 398–407 KB *(1 arch per bin)* | 118.8 MB *(compiler binary alone)* |
| **C Standard Coverage** | Synthesizable C99 + virtual headers + `dlsym` `libc` | Full C99 / partial C11 + real SDK headers | Full C89/C99/C11/C17/C23 |
| **Optimization Passes** | Const fold, SR, DSP FMA/LEA fusion, branchless MUX, small-leaf inlining, counted-loop unrolling, 32B word-fill & SWAR sum, cold-exit outlining, DCE, Interval-Coloring Dual-Bank PnR | Single-pass naive register/stack codegen | Full LLVM SSA, LICM, inlining, auto-vectorization |
| **Targets in Single Binary** | ARM64 + x86-64 + Verilog-2001 + Bare-Metal (ARM64 EL1 & x86-64) | Single configured CPU | Multi-ISA (with external linker) |
| **Embeddable In-Process JIT** | `libcfabric` (**183–197 KB `-Os` / 232–246 KB `-O2`**) | `libtcc` | LLVM OrcJIT (~tens of MB) |

---

## Four Ways to Use CFabric

### 1. Standalone Dual-ISA C99 JIT Runner
```sh
make          # builds native cfabric + libcfabric.dylib/.so
make x64      # on Apple Silicon macOS, also builds cfabric-x64 + libcfabric-x64.dylib

./cfabric --stats examples/raytracer.c
arch -x86_64 ./cfabric-x64 --stats examples/raytracer.c

# Inspect synthesized FPGA circuit netlist or emitted machine-code bitstream for either ISA
./cfabric --netlist --stats tests/programs/03_dsp_fusion.c
./cfabric --arch=x64 --disasm -e 'int add(int a, int b) { return a + b; }'
```

### 2. Embeddable Micro-JIT (`libcfabric`)
```c
#include "cfabric.h"

cf_add_symbol("my_host_cb", (void *)my_host_cb);
if (cf_compile("double saxpy(double a, const double *x, double *y, int n) { ... }") == 0) {
    double (*fn)(double, const double *, double *, int) = cf_get_fn("saxpy");
    double res = fn(2.5, x, y, n);  /* zero wrapper overhead: native C ABI! */
}
```

### 3. Verilator-Clean C-to-Verilog-2001 FPGA HLS (`--verilog`)
```sh
./cfabric --verilog -o accel.v tests/programs/03_dsp_fusion.c
verilator --lint-only -Wno-WIDTH --top-module poly_mac accel.v
```

### 4. Bare-Metal Kernels for Both ARM64 EL1 & x86-64 Long Mode (`--bare-metal`)
```sh
# ARM64 EL1 kernel (688 B image with "ARM\x64" header, PL011 UART0 & PSCI shutdown)
./cfabric --bare-metal --arch=arm64 -o examples/cos_arm64.bin examples/cos_kernel_arm64.c
qemu-system-aarch64 -M virt -cpu cortex-a72 -m 128M -nographic -kernel examples/cos_arm64.bin

# x86-64 Long Mode kernel (5.2 KB Multiboot1 ELF32 -> 1 GB 2 MB page tables -> 64-bit Long Mode + COM1)
./cfabric --bare-metal --arch=x64 -o examples/cos_x64.elf examples/cos_kernel_x64.c
qemu-system-x86_64 -nographic -no-reboot -kernel examples/cos_x64.elf
```

---

## Supported Language Subset ("Synthesizable C99 + `libc` FFI")

- **Types**: `void`, `bool`/`_Bool`, `char`, `short`, `int`, `long`, `long long`, `int8/16/32/64_t`, `uint8/16/32/64_t`, `size_t`, `float`, `double`, pointers (`T*`, `void*`, multi-level), fixed arrays (`T a[N]`, 2D arrays), `struct` (natural alignment & nesting), `enum`, `typedef`, `const`/`static`/`extern`.
- **Automatic `addr_taken` Escape Analysis**: Scalar locals never having `&x` taken live purely in pinned Flip-Flop registers (`x19`–`x28` / `d8`–`d15` on ARM64; `rbx`/`r12`–`r15` / leaf `xmm4`–`xmm11` on x86-64); `&local`, local arrays, and structs live in aligned stack-frame memory.
- **Preprocessor & Virtual Std Headers**: `#define` (object-like constants), `#undef`, `#ifdef`/`#ifndef`/`#if`/`#else`/`#endif`, `#include "local.h"`, and instant virtualized `<stdint.h>`, `<stdbool.h>`, `<stddef.h>`, `<limits.h>`, `<math.h>`, `<stdio.h>`, `<stdlib.h>`, `<string.h>`, `<cfabric/mmio.h>` backed by `dlsym` host `libc` FFI (supporting both Darwin ARM64 stack-varargs and SysV AMD64 `al = #xmm` varargs for `printf`/`snprintf`).
- **Out of Scope (v1)**: Host `/usr/include` header parsing, function-like variadic `#define` macros, bitfields, VLAs, `setjmp`/`longjmp`, inline `asm`, and function-pointer typedefs.

---

## Testing & Verification

```sh
make && make x64
make test   # Runs 12 ARM64 + 12 x86-64 differential tests vs clang -O2,
            # libcfabric tests, Verilator RTL lint, and QEMU ARM64 + x86-64 boot tests!
make bench  # Runs CFabric vs TinyCC vs Clang (-O0/-O3) across both ISAs
```

See [`docs/architecture.md`](docs/architecture.md) for the IR, dual-ISA register partition, and lowering specification, and [`docs/performance.md`](docs/performance.md) for full CFabric vs. TinyCC vs. Clang benchmarks.

## License

[MIT](LICENSE)
