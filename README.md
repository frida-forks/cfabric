# CFabric

**A ~200 KB (stripped), dual-ISA (ARM64 & x86-64), zero-dependency FPGA-HLS C99 compiler, embeddable micro-JIT, Verilog-2001 RTL emitter, and bare-metal kernel compiler.**

Built as a sibling project to [PyFabric](../python), CFabric applies the exact same **zero-`malloc` flat 16-byte FPGA circuit netlist** architecture to **Synthesizable C99 + `libc` FFI** across **both ARM64 (AArch64) and x86-64 (SysV AMD64)** from a single zero-dependency C99 codebase.

---

## Performance: CFabric vs. TinyCC (`tcc`) vs. Clang

Measured via [`bench/benchmark_vs_clang.py`](bench/benchmark_vs_clang.py) (2 warmup + 7 measured runs, median pure in-process execution time, fair in-memory `tcc -run` compile time, verified identical checksums across all engines; see [`docs/performance.md`](docs/performance.md) for full breakdown):

### ARM64 Native (Apple Silicon)

| Benchmark | Metric | **CFabric** | **TinyCC (`tcc -run`)** | **Clang `-O0`** | **Clang `-O3`** |
| :--- | :--- | :---: | :---: | :---: | :---: |
| **Mandelbrot 240×160** | Compile / Exec / **Total** | **180 µs** / 2.26 ms / **2.44 ms** | 15.8 ms / 2.67 ms / 18.47 ms | ~95 ms / 2.83 ms / ~98 ms | 129.6 ms / **1.90 ms** / 131.5 ms |
| **Collatz 1..100k** | Compile / Exec / **Total** | **150 µs** / 26.33 ms / **26.48 ms** | 16.1 ms / 37.93 ms / 54.03 ms | ~95 ms / 43.78 ms / ~139 ms | 143.3 ms / **17.81 ms** / 161.1 ms |
| **Prime Sieve N=1M** | Compile / Exec / **Total** | **170 µs** / 4.08 ms / **4.25 ms** | 16.2 ms / 8.66 ms / 24.86 ms | ~95 ms / 11.17 ms / ~106 ms | 137.0 ms / **1.42 ms** / 138.4 ms |
| **`fib(35)`** | Compile / Exec / **Total** | **134 µs** / 65.71 ms / **65.84 ms** | 16.0 ms / 73.46 ms / 89.46 ms | ~95 ms / 80.89 ms / ~176 ms | 128.5 ms / **44.84 ms** / 173.3 ms |
| **Raytracer 320×200 (`f64`)** | Compile / Exec / **Total** | **565 µs** / 6.83 ms / **7.40 ms** | 16.1 ms / 11.76 ms / 27.86 ms | ~100 ms / 11.68 ms / ~112 ms | 144.3 ms / **4.14 ms** / 148.4 ms |

### x86-64 (SysV AMD64 via Rosetta 2)

| Benchmark | Metric | **CFabric** | **TinyCC (`tcc -run`)** | **Clang `-O0`** | **Clang `-O3`** |
| :--- | :--- | :---: | :---: | :---: | :---: |
| **Mandelbrot 240×160** | Compile / Exec / **Total** | **1.57 ms** / 2.18 ms / **3.75 ms** | 34.4 ms / 2.56 ms / 36.96 ms | ~95 ms / 2.66 ms / ~98 ms | 121.7 ms / **1.93 ms** / 123.6 ms |
| **Collatz 1..100k** | Compile / Exec / **Total** | **1.58 ms** / 27.45 ms / **29.03 ms** | 32.5 ms / 29.11 ms / 61.61 ms | ~95 ms / 28.65 ms / ~124 ms | 117.0 ms / **26.25 ms** / 143.3 ms |
| **Prime Sieve N=1M** | Compile / Exec / **Total** | **1.56 ms** / 4.40 ms / **5.96 ms** | 31.5 ms / 7.05 ms / 38.55 ms | ~95 ms / 5.72 ms / ~101 ms | 130.0 ms / **2.03 ms** / 132.0 ms |
| **`fib(35)`** | Compile / Exec / **Total** | **1.46 ms** / 89.54 ms / **91.00 ms** | 32.7 ms / 115.00 ms / 147.70 ms | ~95 ms / 97.31 ms / ~192 ms | 123.4 ms / **49.52 ms** / 172.9 ms |
| **Raytracer 320×200 (`f64`)** | Compile / Exec / **Total** | **2.40 ms** / 11.38 ms / **13.78 ms** | 32.6 ms / 13.82 ms / 46.42 ms | ~100 ms / 13.38 ms / ~113 ms | 130.0 ms / **4.10 ms** / 134.1 ms |

### Compiler Overview

| Dimension | **CFabric** | **TinyCC (`mob`)** | **Clang 21 (`-O3`)** |
| :--- | :--- | :--- | :--- |
| **Stripped Binary Size** | **195–212 KB** *(all targets in 1 bin)* | 398–407 KB *(1 arch per bin)* | 118.8 MB *(compiler binary alone)* |
| **C Standard Coverage** | Synthesizable C99 + virtual headers + `dlsym` `libc` | Full C99 / partial C11 + real SDK headers | Full C89/C99/C11/C17/C23 |
| **Optimization Passes** | Const fold, SR, DSP FMA/LEA fusion, branchless MUX, DCE, Dual-Bank PnR | Single-pass naive register/stack codegen | Full LLVM SSA, LICM, inlining, auto-vectorization |
| **Targets in Single Binary** | ARM64 + x86-64 + Verilog-2001 + Bare-Metal (ARM64 EL1 & x86-64) | Single configured CPU | Multi-ISA (with external linker) |
| **Embeddable In-Process JIT** | `libcfabric` (**197 KB**) | `libtcc` | LLVM OrcJIT (~tens of MB) |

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
