# CFabric

**A ~200 KB (stripped), dual-ISA (ARM64 & x86-64), zero-dependency FPGA-HLS C99 compiler, embeddable micro-JIT, Verilog-2001 RTL emitter, and bare-metal kernel compiler.**

Built as a sibling project to [PyFabric](../python), CFabric applies the exact same **zero-`malloc` flat 16-byte FPGA circuit netlist** architecture to **Synthesizable C99 + `libc` FFI** across **both ARM64 (AArch64) and x86-64 (SysV AMD64)** from a single zero-dependency C99 codebase.

---

## Performance: CFabric vs. TinyCC (`tcc`) vs. Clang

Measured via [`bench/benchmark_vs_clang.py`](bench/benchmark_vs_clang.py) (2 warmup + 7 measured runs, median pure in-process execution time, fair in-memory `tcc -run` compile time, verified identical checksums across all engines; see [`docs/performance.md`](docs/performance.md) for full breakdown):

### ARM64 Native (Apple Silicon)

| Benchmark | **CFabric Compile** | **CFabric Run** | **TCC Compile** | **TCC Run** | **Clang `-O0` Compile** | **Clang `-O0` Run** | **Clang `-O3` Compile** | **Clang `-O3` Run** |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **Mandelbrot 240×160** | **0.27 ms** | **1.93 ms** | 16.6 ms | 2.69 ms | ~95 ms | 3.15 ms | 124.1 ms | 2.15 ms |
| **Collatz 1..100k** *(MUX)* | **0.18 ms** | **17.64 ms** | 15.5 ms | 37.68 ms | ~95 ms | 38.59 ms | 128.2 ms | **17.64 ms** |
| **Prime Sieve N=1M** | **0.26 ms** | 1.81 ms | 14.8 ms | 8.64 ms | ~95 ms | 11.07 ms | 132.1 ms | **1.42 ms** |
| **`fib(35)`** *(Recursion)* | **0.17 ms** | 65.29 ms | 18.5 ms | 73.51 ms | ~95 ms | 81.79 ms | 132.5 ms | **44.86 ms** |
| **Raytracer 320×200 (`f64`)** | **0.76 ms** | 5.80 ms | 16.0 ms | 11.99 ms | ~100 ms | 11.76 ms | 137.8 ms | **4.08 ms** |
| **Sudoku MRV (3 hard)** | **1.60 ms** | 4.63 ms | 15.6 ms | 9.40 ms | ~110 ms | 8.15 ms | 301.2 ms | **4.13 ms** |
| **Sudoku DLX+FC (4 hard)** | **2.65 ms** | 9.60 ms | 19.1 ms | 25.47 ms | ~130 ms | 18.09 ms | 522.0 ms | **6.64 ms** |
| **Merge Sort N=100k** | **0.39 ms** | 7.37 ms | 16.4 ms | 19.21 ms | ~100 ms | 18.17 ms | 153.7 ms | **6.73 ms** |
| **Quick Sort N=100k** | **0.38 ms** | **8.23 ms** | 15.5 ms | 14.92 ms | ~100 ms | 13.74 ms | 127.8 ms | 8.33 ms |

### x86-64 (SysV AMD64 via Rosetta 2)

| Benchmark | **CFabric Compile** | **CFabric Run** | **TCC Compile** | **TCC Run** | **Clang `-O0` Compile** | **Clang `-O0` Run** | **Clang `-O3` Compile** | **Clang `-O3` Run** |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **Mandelbrot 240×160** | **3.63 ms** | 2.10 ms | 32.3 ms | 2.48 ms | ~85 ms | 2.60 ms | 120.4 ms | **1.93 ms** |
| **Collatz 1..100k** *(MUX)* | **2.27 ms** | **23.71 ms** | 32.4 ms | 29.13 ms | ~85 ms | 28.52 ms | 124.9 ms | 26.26 ms |
| **Prime Sieve N=1M** | **3.12 ms** | 2.15 ms | 32.0 ms | 7.10 ms | ~85 ms | 5.74 ms | 121.2 ms | **2.07 ms** |
| **`fib(35)`** *(Recursion)* | **1.93 ms** | 85.56 ms | 32.8 ms | 115.08 ms | ~85 ms | 97.44 ms | 140.4 ms | **50.84 ms** |
| **Raytracer 320×200 (`f64`)** | **5.44 ms** | 9.86 ms | 34.0 ms | 14.08 ms | ~90 ms | 13.38 ms | 161.3 ms | **4.15 ms** |
| **Sudoku MRV (3 hard)** | **4.53 ms** | 6.83 ms | 32.1 ms | 8.89 ms | ~100 ms | 8.69 ms | 161.4 ms | **5.05 ms** |
| **Sudoku DLX+FC (4 hard)** | **6.66 ms** | 11.11 ms | 37.2 ms | 22.54 ms | ~120 ms | 16.75 ms | 321.3 ms | **6.77 ms** |
| **Merge Sort N=100k** | **5.24 ms** | **9.89 ms** | 32.5 ms | 17.32 ms | ~95 ms | 17.57 ms | 142.9 ms | 9.94 ms |
| **Quick Sort N=100k** | **4.04 ms** | **8.76 ms** | 32.7 ms | 13.87 ms | ~95 ms | 16.00 ms | 140.4 ms | 9.00 ms |

### Compiler Overview

| Dimension | **CFabric** | **TinyCC (`mob`)** | **Clang 21 (`-O3`)** |
| :--- | :--- | :--- | :--- |
| **Stripped Binary Size** | **~200 KB (`-Os`) / 256–262 KB (`-O2`)** *(all targets in 1 bin)* | 398–407 KB *(1 arch per bin)* | 118.8 MB *(compiler binary alone)* |
| **C Standard Coverage** | Synthesizable C99 + virtual headers + `dlsym` `libc` | Full C99 / partial C11 + real SDK headers | Full C89/C99/C11/C17/C23 |
| **Optimization Passes** | Const fold, magic-div `SMULH` SR, Load-CSE, DSP FMA/LEA fusion, branchless MUX & netlist if-conversion, direct `&&`/`\|\|` short-circuit, small-leaf inlining, counted-loop unrolling, 32B word-fill & SWAR sum, global-addr hoisting, cold-exit outlining, DCE, Exact-CFG Interval-Coloring PnR | Single-pass naive register/stack codegen | Full LLVM SSA, LICM, inlining, auto-vectorization |
| **Targets in Single Binary** | ARM64 + x86-64 + Verilog-2001 + Bare-Metal (ARM64 EL1 & x86-64) | Single configured CPU | Multi-ISA (with external linker) |
| **Embeddable In-Process JIT** | `libcfabric` (**~200 KB `-Os` / 253–267 KB `-O2`**) | `libtcc` | LLVM OrcJIT (~tens of MB) |

---

## Four Ways to Use CFabric

### 1. Standalone Dual-ISA C99 JIT Runner
```sh
make          # builds native cfabric + libcfabric.dylib/.so
make x64      # on Apple Silicon macOS, also builds cfabric-x64 + libcfabric-x64.dylib

./cfabric --stats examples/raytracer.c
./cfabric --stats examples/sudoku.c
./cfabric --stats examples/sudoku_dlx.c
./cfabric --stats examples/sort_merge.c
./cfabric --stats examples/sort_quick.c
arch -x86_64 ./cfabric-x64 --stats examples/sudoku_dlx.c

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

- **Types**: `void`, `bool`/`_Bool`, `char`, `short`, `int`, `long`, `long long`, `int8/16/32/64_t`, `uint8/16/32/64_t`, `size_t`, `float`, `double`, pointers (`T*`, `void*`, multi-level), fixed arrays (`T a[N]`, 2D arrays), `struct` & `union` (natural alignment, nesting, by-value assignment), designated initializers (`.field = v`, `[i] = v`), `enum`, `typedef`, function pointers (`int (*fp)(int, int)`, typedefs, tables, indirect calls & `libc` `qsort()` callbacks), `static` function-local variables, `goto` & labeled statements, `const`/`static`/`extern`/`inline`/`restrict`/`volatile`.
- **Automatic `addr_taken` Escape Analysis**: Scalar locals never having `&x` taken live purely in pinned Flip-Flop registers (`x19`–`x28` / `d8`–`d15` on ARM64; `rbx`/`r12`–`r15` / `r8`–`r10` / leaf `xmm4`–`xmm11` on x86-64); `&local`, local arrays, and structs/unions live in aligned stack-frame memory.
- **Preprocessor & Virtual Std Headers**: Object-like & function-like `#define F(a, b)` macros (with `#` stringification and `##` token pasting), `#undef`, `#ifdef`/`#ifndef`/`#if` (full constant integer expressions & `defined(...)`)/`#elif`/`#else`/`#endif`, `#include "local.h"`, and instant virtualized `<stdint.h>`, `<stdbool.h>`, `<stddef.h>`, `<limits.h>`, `<inttypes.h>`, `<math.h>`, `<stdio.h>`, `<stdlib.h>` (incl. `qsort`), `<string.h>`, `<cfabric/mmio.h>` backed by `dlsym` host `libc` FFI (supporting both Darwin ARM64 stack-varargs and SysV AMD64 `al = #xmm` varargs for `printf`/`snprintf`).
- **Out of Scope (v1)**: Host `/usr/include` header parsing, variadic `#define` (`__VA_ARGS__`), bitfields, VLAs, compound literals, passing/returning `struct` by value across calls, `setjmp`/`longjmp`, and inline `asm`.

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
