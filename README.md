# CFabric

**A ~200 KB (stripped), dual-ISA (ARM64 & x86-64), zero-dependency FPGA-HLS C99 compiler, embeddable micro-JIT, Verilog-2001 RTL emitter, and bare-metal kernel compiler.**

Built as a sibling project to [PyFabric](../python), CFabric applies the exact same **zero-`malloc` flat 16-byte FPGA circuit netlist** architecture to **Synthesizable C99 + `libc` FFI** across **both ARM64 (AArch64) and x86-64 (SysV AMD64)** from a single zero-dependency C99 codebase.

---

## Performance: CFabric vs. TinyCC (`tcc`) vs. Clang

Measured via [`bench/benchmark_vs_clang.py`](bench/benchmark_vs_clang.py) (2 warmup + 7 measured runs, median pure in-process execution time, fair in-memory `tcc -run` compile time, verified identical checksums across all engines; see [`docs/performance.md`](docs/performance.md) for full breakdown):

### ARM64 Native (Apple Silicon)

| Benchmark | **CFabric Compile** | **CFabric Run** | **TCC Compile** | **TCC Run** | **Clang `-O0` Compile** | **Clang `-O0` Run** | **Clang `-O3` Compile** | **Clang `-O3` Run** |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **Mandelbrot 240×160** | **0.21 ms** | **1.18 ms** | 8.9 ms | 1.65 ms | ~60 ms | 2.56 ms | 70.0 ms | 1.89 ms |
| **Collatz 1..100k** *(MUX)* | **0.14 ms** | **10.79 ms** | 9.0 ms | 23.12 ms | ~60 ms | 25.30 ms | 64.8 ms | 10.83 ms |
| **Prime Sieve N=1M** | **0.24 ms** | **1.12 ms** | 8.9 ms | 5.27 ms | ~60 ms | 7.26 ms | 70.3 ms | 1.25 ms |
| **`fib(35)`** *(TRE loop)* | **0.15 ms** | 33.27 ms | 9.1 ms | 44.70 ms | ~60 ms | 49.41 ms | 62.6 ms | **27.51 ms** |
| **Raytracer 320×200 (`f64`)** | **0.72 ms** | **2.33 ms** | 9.2 ms | 7.15 ms | ~65 ms | 7.58 ms | 74.4 ms | 3.56 ms |
| **Sudoku MRV (3 hard)** | **1.00 ms** | **2.11 ms** | 9.0 ms | 5.73 ms | ~75 ms | 5.64 ms | 101.6 ms | 3.48 ms |
| **Sudoku DLX+FC (4 hard)** | **1.71 ms** | 5.46 ms | 9.2 ms | 14.89 ms | ~90 ms | 11.32 ms | 289.2 ms | **3.91 ms** |
| **Merge Sort N=100k** | **0.31 ms** | **4.88 ms** | 9.3 ms | 11.73 ms | ~65 ms | 11.18 ms | 82.9 ms | **4.87 ms** |
| **Quick Sort N=100k** | **0.33 ms** | **5.38 ms** | 9.4 ms | 9.29 ms | ~65 ms | 8.98 ms | 70.6 ms | 5.88 ms |

### x86-64 (SysV AMD64 via Rosetta 2)

| Benchmark | **CFabric Compile** | **CFabric Run** | **TCC Compile** | **TCC Run** | **Clang `-O0` Compile** | **Clang `-O0` Run** | **Clang `-O3` Compile** | **Clang `-O3` Run** |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **Mandelbrot 240×160** | **2.71 ms** | 1.29 ms | 22.3 ms | 1.51 ms | ~55 ms | 1.59 ms | 61.7 ms | **1.18 ms** |
| **Collatz 1..100k** *(MUX)* | **2.09 ms** | **14.49 ms** | 20.0 ms | 17.83 ms | ~55 ms | 17.42 ms | 59.8 ms | 16.05 ms |
| **Prime Sieve N=1M** | **2.41 ms** | 1.33 ms | 19.9 ms | 4.32 ms | ~55 ms | 3.52 ms | 65.6 ms | **1.26 ms** |
| **`fib(35)`** *(TRE loop)* | **2.46 ms** | 33.17 ms | 20.2 ms | 71.38 ms | ~55 ms | 59.99 ms | 65.0 ms | **30.42 ms** |
| **Raytracer 320×200 (`f64`)** | **3.96 ms** | 5.09 ms | 20.2 ms | 8.45 ms | ~60 ms | 8.17 ms | 68.9 ms | **2.51 ms** |
| **Sudoku MRV (3 hard)** | **4.11 ms** | 2.86 ms | 20.5 ms | 5.44 ms | ~70 ms | 5.13 ms | 89.6 ms | **2.69 ms** |
| **Sudoku DLX+FC (4 hard)** | **5.49 ms** | 6.26 ms | 20.5 ms | 13.44 ms | ~85 ms | 10.26 ms | 183.1 ms | **4.13 ms** |
| **Merge Sort N=100k** | **3.35 ms** | **5.87 ms** | 20.1 ms | 10.48 ms | ~60 ms | 10.70 ms | 75.6 ms | 6.07 ms |
| **Quick Sort N=100k** | **3.31 ms** | **5.26 ms** | 20.0 ms | 8.50 ms | ~60 ms | 8.55 ms | 69.0 ms | 5.33 ms |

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
make test   # Runs 14 ARM64 + 14 x86-64 differential tests vs clang -O2,
            # libcfabric tests, Verilator RTL lint, and QEMU ARM64 + x86-64 boot tests!
make bench  # Runs CFabric vs TinyCC vs Clang (-O0/-O3) across both ISAs
```

See [`docs/architecture.md`](docs/architecture.md) for the IR, dual-ISA register partition, and lowering specification, and [`docs/performance.md`](docs/performance.md) for full CFabric vs. TinyCC vs. Clang benchmarks.

## License

[MIT](LICENSE)
