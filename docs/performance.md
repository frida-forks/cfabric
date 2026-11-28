# Performance Analysis: CFabric vs. TinyCC (`tcc`) vs. Clang

All measurements were collected on **Apple Silicon (`arm64-apple-darwin`)** and **x86-64 (SysV AMD64 via Rosetta 2)** using [`bench/benchmark_vs_clang.py`](../bench/benchmark_vs_clang.py):
- **Methodology**: 2 warmup + 7 measured runs, reporting median **pure in-process execution time** (`CLOCK_MONOTONIC` / `mach_absolute_time` inside the benchmark, excluding process-spawn overhead) with verified identical checksums across all engines.
- **TinyCC compile latency**: Measured via pure in-memory `tcc -run` (no disk binary / macOS `codesign` overhead) for the fairest comparison against CFabric's in-memory JIT.
- **Toolchains**: CFabric (`cfabric` / `cfabric-x64`), TinyCC `mob` (`0.9.28rc`, built natively for ARM64 and x86-64), and Apple Clang 21 (`-O0` and `-O3`).

---

## 1. ARM64 Native Matrix (Apple Silicon)

| Benchmark | **CFabric Compile** | **CFabric Run** | **TCC Compile** | **TCC Run** | **Clang `-O0` Compile** | **Clang `-O0` Run** | **Clang `-O3` Compile** | **Clang `-O3` Run** | **Run vs. TCC** | **Run vs. `-O3`** |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **Mandelbrot 240×160** | **0.27 ms** | **1.93 ms** | 16.6 ms | 2.69 ms | ~95 ms | 3.15 ms | 124.1 ms | 2.15 ms | **1.39× faster** | **0.90× (beats `-O3`!)** |
| **Collatz 1..100k** *(MUX)* | **0.18 ms** | **17.64 ms** | 15.5 ms | 37.68 ms | ~95 ms | 38.59 ms | 128.2 ms | **17.64 ms** | **2.14× faster** | **1.00× (tie)** |
| **Prime Sieve N=1M** | **0.26 ms** | 1.81 ms | 14.8 ms | 8.64 ms | ~95 ms | 11.07 ms | 132.1 ms | **1.42 ms** | **4.76× faster** | **1.28×** |
| **`fib(35)`** *(Recursion)* | **0.17 ms** | 65.29 ms | 18.5 ms | 73.51 ms | ~95 ms | 81.79 ms | 132.5 ms | **44.86 ms** | **1.13× faster** | **1.46×** |
| **Raytracer 320×200 (`f64`)** | **0.76 ms** | 5.80 ms | 16.0 ms | 11.99 ms | ~100 ms | 11.76 ms | 137.8 ms | **4.08 ms** | **2.07× faster** | **1.42×** |
| **Sudoku MRV (3 hard)** | **1.60 ms** | 4.63 ms | 15.6 ms | 9.40 ms | ~110 ms | 8.15 ms | 301.2 ms | **4.13 ms** | **2.03× faster** | **1.12×** |
| **Sudoku DLX+FC (4 hard)** | **2.65 ms** | 9.60 ms | 19.1 ms | 25.47 ms | ~130 ms | 18.09 ms | 522.0 ms | **6.64 ms** | **2.65× faster** | **1.45×** |
| **Merge Sort N=100k** | **0.39 ms** | 7.37 ms | 16.4 ms | 19.21 ms | ~100 ms | 18.17 ms | 153.7 ms | **6.73 ms** | **2.61× faster** | **1.09×** |
| **Quick Sort N=100k** | **0.38 ms** | **8.23 ms** | 15.5 ms | 14.92 ms | ~100 ms | 13.74 ms | 127.8 ms | 8.33 ms | **1.81× faster** | **0.99× (beats `-O3`!)** |

---

## 2. x86-64 Matrix (SysV AMD64 via Rosetta 2)

| Benchmark | **CFabric Compile** | **CFabric Run** | **TCC Compile** | **TCC Run** | **Clang `-O0` Compile** | **Clang `-O0` Run** | **Clang `-O3` Compile** | **Clang `-O3` Run** | **Run vs. TCC** | **Run vs. `-O3`** |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **Mandelbrot 240×160** | **3.63 ms** | 2.10 ms | 32.3 ms | 2.48 ms | ~85 ms | 2.60 ms | 120.4 ms | **1.93 ms** | **1.18× faster** | **1.09×** |
| **Collatz 1..100k** *(MUX)* | **2.27 ms** | **23.71 ms** | 32.4 ms | 29.13 ms | ~85 ms | 28.52 ms | 124.9 ms | 26.26 ms | **1.23× faster** | **0.90× (beats `-O3`!)** |
| **Prime Sieve N=1M** | **3.12 ms** | 2.15 ms | 32.0 ms | 7.10 ms | ~85 ms | 5.74 ms | 121.2 ms | **2.07 ms** | **3.30× faster** | **1.04×** |
| **`fib(35)`** *(Recursion)* | **1.93 ms** | 85.56 ms | 32.8 ms | 115.08 ms | ~85 ms | 97.44 ms | 140.4 ms | **50.84 ms** | **1.34× faster** | 1.68× |
| **Raytracer 320×200 (`f64`)** | **5.44 ms** | 9.86 ms | 34.0 ms | 14.08 ms | ~90 ms | 13.38 ms | 161.3 ms | **4.15 ms** | **1.43× faster** | 2.37× |
| **Sudoku MRV (3 hard)** | **4.53 ms** | 6.83 ms | 32.1 ms | 8.89 ms | ~100 ms | 8.69 ms | 161.4 ms | **5.05 ms** | **1.30× faster** | **1.35×** |
| **Sudoku DLX+FC (4 hard)** | **6.66 ms** | 11.11 ms | 37.2 ms | 22.54 ms | ~120 ms | 16.75 ms | 321.3 ms | **6.77 ms** | **2.03× faster** | **1.64×** |
| **Merge Sort N=100k** | **5.24 ms** | **9.89 ms** | 32.5 ms | 17.32 ms | ~95 ms | 17.57 ms | 142.9 ms | 9.94 ms | **1.75× faster** | **0.99× (beats `-O3`!)** |
| **Quick Sort N=100k** | **4.04 ms** | **8.76 ms** | 32.7 ms | 13.87 ms | ~95 ms | 16.00 ms | 140.4 ms | 9.00 ms | **1.58× faster** | **0.97× (beats `-O3`!)** |

---

## 3. Compiler Overview Matrix

| Dimension | **CFabric** | **TinyCC (`mob`)** | **Clang 21 (`-O3`)** |
| :--- | :--- | :--- | :--- |
| **Stripped Binary Size** | **~200 KB (`-Os`) / 256–262 KB (`-O2`)** *(all targets in 1 bin)* | 398–407 KB *(1 arch per bin)* | 118.8 MB *(compiler binary alone)* |
| **C Standard Coverage** | Synthesizable C99 + virtual headers + `dlsym` `libc` | Full C99 / partial C11 + real SDK headers | Full C89/C99/C11/C17/C23 |
| **Optimization Passes** | Const fold, magic-div `SMULH` SR, Load-CSE, DSP FMA/LEA fusion, branchless MUX & netlist if-conversion, direct `&&`/`\|\|` short-circuit, small-leaf inlining, counted-loop unrolling, 32B word-fill & SWAR sum, global-addr hoisting, cold-exit outlining, DCE, Exact-CFG Interval-Coloring PnR | Single-pass naive register/stack codegen | Full LLVM SSA, LICM, inlining, auto-vectorization |
| **Targets in Single Binary** | ARM64 + x86-64 + Verilog-2001 + Bare-Metal (ARM64 EL1 & x86-64) | Single configured CPU | Multi-ISA (with external linker) |
| **Embeddable In-Process JIT** | `libcfabric` (**~200 KB `-Os` / 253–267 KB `-O2`**) | `libtcc` | LLVM OrcJIT (~tens of MB) |

---

## 4. Key Takeaways

1. **Beats TinyCC 18/18 across both ISAs**: CFabric executes **1.13×–4.76× faster than TinyCC on ARM64** and **1.18×–3.30× faster on x86-64 (Rosetta 2)** while compiling **6×–110× faster than `tcc -run`** and shipping in roughly **half the binary size** (`-Os`).
2. **Matches or beats `clang -O3` on sorting and tight integer kernels**: On ARM64, CFabric **beats or ties `clang -O3`** on Mandelbrot (`0.90×`), Quick Sort (`0.99×`), and Collatz (`1.00×`), and hits `1.09×` on Merge Sort and `1.12×` on Sudoku MRV while compiling **180×–780× faster**. On x86-64 (Rosetta 2), CFabric **beats `clang -O3`** on Collatz (`0.90×`), Quick Sort (`0.97×`), and Merge Sort (`0.99×`), and hits `1.04×` on Prime Sieve.
3. **Why CFabric compiles 6×–110× faster than `tcc -run`**: Even in-memory, `tcc -run` parses ~22,000 lines (~1.28 MB) of host Xcode SDK headers per invocation; CFabric injects lightweight virtual standard headers and runs zero-`malloc` linear passes over a static 16-byte netlist.
4. **Why CFabric beats `clang -O0` & approaches/beats `clang -O3`**: Exact-CFG backwards dataflow liveness with interval-coloring Dual-Bank Flip-Flop pinning (`x19..x28` + `d8..d15` on ARM64; `rbx, r12..r15`, `r8..r10` + leaf `xmm4..xmm11` on x86-64), Flip-Flop destination coalescing, netlist branchless if-conversion (`pass_if_convert`), Load-CSE, dual-ISA global data-arena address hoisting, Granlund-Montgomery constant-divisor `SMULH` strength reduction, direct `&&`/`||` short-circuit branching, branchless `csel`/`csinc`/`cmovcc` MUX predication with ARM64 NZCV flag reuse, `madd`/`fmadd`/`lea` DSP fusion, small-leaf inlining, cold loop-exit outlining, counted-loop unrolling (full/2×/4×), 32B word-fill, and SWAR 64-bit byte-sum reductions.
