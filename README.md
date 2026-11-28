# CFabric

**A ~200 KB (stripped), dual-ISA (ARM64 & x86-64), zero-dependency FPGA-HLS C99 compiler, embeddable micro-JIT, Verilog-2001 RTL emitter, and bare-metal kernel compiler.**

Built as a sibling project to [PyFabric](../python), CFabric applies the exact same **zero-`malloc` flat 16-byte FPGA circuit netlist** architecture to **Synthesizable C99 + `libc` FFI** across **both ARM64 (AArch64) and x86-64 (SysV AMD64)** from a single zero-dependency C99 codebase.

---

## Performance: CFabric vs. TinyCC (`tcc`) vs. Clang (`-O0` / `-O3`)

Measured via [`bench/benchmark_vs_clang.py`](bench/benchmark_vs_clang.py) (2 warmup + 7 measured runs, median pure in-process execution time via `CLOCK_MONOTONIC` / `mach_absolute_time`, verified identical checksums across all engines, and fair in-memory `tcc -run` compile time):

### ARM64 Native (Apple Silicon `arm64-apple-darwin`)

| Benchmark | **CFabric Comp** | **TCC `-run` Comp** | **Clang `-O3` Comp** | **CFabric Exec** | **TCC Exec** | **Clang `-O0`** | **Clang `-O3`** | **vs. TCC** | **vs. `-O3`** |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **Mandelbrot 240×160** | **150 µs** | 14.0 ms | 99.9 ms | **2.10 ms** | 2.66 ms | 2.77 ms | 1.89 ms | **1.27× faster** | **1.11×** |
| **Collatz 1..100k** *(MUX)* | **125 µs** | 14.4 ms | 98.5 ms | **25.69 ms** | 37.75 ms | 38.43 ms | 17.61 ms | **1.47× faster** | **1.46×** |
| **Prime Sieve N=1M** | **149 µs** | 14.1 ms | 104.5 ms | **4.07 ms** | 8.64 ms | 11.11 ms | 1.23 ms | **2.12× faster** | **3.30×** |
| **`fib(35)`** *(Recursion)* | **117 µs** | 15.3 ms | 96.1 ms | **65.25 ms** | 72.98 ms | 80.85 ms | 44.30 ms | **1.12× faster** | **1.47×** |
| **Raytracer 320×200** *(`f64`)* | **454 µs** | 14.3 ms | 111.3 ms | **7.13 ms** | 11.66 ms | 11.70 ms | 4.07 ms | **1.64× faster** | **1.75×** |

### x86-64 (SysV AMD64 via Rosetta 2)

| Benchmark | **CFabric Comp** | **TCC `-run` Comp** | **Clang `-O3` Comp** | **CFabric Exec** | **TCC Exec** | **Clang `-O0`** | **Clang `-O3`** | **vs. TCC** | **vs. `-O3`** |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **Mandelbrot 240×160** | **862 µs** | 29.9 ms | 93.3 ms | **2.43 ms** | 2.46 ms | 2.60 ms | 1.92 ms | **1.01× faster** | **1.26×** |
| **Collatz 1..100k** *(MUX)* | **809 µs** | 30.0 ms | 91.4 ms | **25.71 ms** | 29.11 ms | 28.38 ms | 26.25 ms | **1.13× faster** | **0.98× (faster!)** |
| **Prime Sieve N=1M** | **860 µs** | 30.2 ms | 101.6 ms | **4.18 ms** | 7.07 ms | 5.74 ms | 2.01 ms | **1.69× faster** | **2.08×** |
| **`fib(35)`** *(Recursion)* | **789 µs** | 30.6 ms | 99.6 ms | **90.69 ms** | 116.41 ms | 97.63 ms | 49.52 ms | **1.28× faster** | **1.83×** |
| **Raytracer 320×200** *(`f64`)* | **1,714 µs** | 30.1 ms | 107.1 ms | **13.66 ms** | 13.85 ms | 13.35 ms | 4.10 ms | **1.01× faster** | **3.33×** |

### Binary Size (Stripped)

| Binary | Targets Included | Stripped Size |
| :--- | :--- | :---: |
| **`cfabric`** (ARM64) | ARM64 + x86-64 + Verilog-2001 + Bare-Metal (ARM64 EL1 & x86-64 Long Mode) | **212 KB** |
| **`cfabric-x64`** (x86-64) | ARM64 + x86-64 + Verilog-2001 + Bare-Metal (ARM64 EL1 & x86-64 Long Mode) | **195 KB** |
| **`libcfabric.dylib`** | Embeddable Micro-JIT shared library (`cf_compile`, `cf_get_fn`, `cf_add_symbol`) | **197 KB** |
| **TinyCC `tcc` (`mob`)** | Single-architecture C compiler | **398–407 KB** *(~2× larger)* |
| **Apple Clang 21** | Full LLVM/Clang toolchain | **118.8 MB** *(~560× larger)* |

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

See [`docs/architecture.md`](docs/architecture.md) for the full IR, dual-ISA register partition, and lowering specification.

## License

[MIT](LICENSE)
