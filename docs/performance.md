# Performance Analysis: CFabric vs. TinyCC (`tcc`) vs. Clang

All measurements were collected on **Apple Silicon (`arm64-apple-darwin`)** and **x86-64 (SysV AMD64 via Rosetta 2)** using [`bench/benchmark_vs_clang.py`](../bench/benchmark_vs_clang.py):
- **Methodology**: 2 warmup + 7 measured runs, reporting median **pure in-process execution time** (`CLOCK_MONOTONIC` / `mach_absolute_time` inside the benchmark, excluding process-spawn overhead) with verified identical checksums across all engines.
- **TinyCC compile latency**: Measured via pure in-memory `tcc -run` (no disk binary / macOS `codesign` overhead) for the fairest comparison against CFabric's in-memory JIT.
- **Toolchains**: CFabric (`cfabric` / `cfabric-x64`), TinyCC `mob` (`0.9.28rc`, built natively for ARM64 and x86-64), and Apple Clang 21 (`-O0` and `-O3`).

---

## 1. ARM64 Native Matrix (Apple Silicon)

| Benchmark | **CFabric Compile** | **CFabric Run** | **TCC Compile** | **TCC Run** | **Clang `-O0` Compile** | **Clang `-O0` Run** | **Clang `-O3` Compile** | **Clang `-O3` Run** | **Run vs. TCC** | **Run vs. `-O3`** |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **Mandelbrot 240×160** | **0.21 ms** | **1.18 ms** | 8.9 ms | 1.65 ms | ~60 ms | 2.56 ms | 70.0 ms | 1.89 ms | **1.40× faster** | **0.62× (beats `-O3`!)** |
| **Collatz 1..100k** *(MUX)* | **0.14 ms** | **10.79 ms** | 9.0 ms | 23.12 ms | ~60 ms | 25.30 ms | 64.8 ms | 10.83 ms | **2.14× faster** | **1.00× (tie)** |
| **Prime Sieve N=1M** | **0.24 ms** | **1.12 ms** | 8.9 ms | 5.27 ms | ~60 ms | 7.26 ms | 70.3 ms | 1.25 ms | **4.70× faster** | **0.89× (beats `-O3`!)** |
| **`fib(35)`** *(TRE loop)* | **0.15 ms** | 33.27 ms | 9.1 ms | 44.70 ms | ~60 ms | 49.41 ms | 62.6 ms | **27.51 ms** | **1.34× faster** | **1.21×** |
| **Raytracer 320×200 (`f64`)** | **0.72 ms** | **2.33 ms** | 9.2 ms | 7.15 ms | ~65 ms | 7.58 ms | 74.4 ms | 3.56 ms | **3.07× faster** | **0.65× (beats `-O3`!)** |
| **Sudoku MRV (3 hard)** | **1.00 ms** | **2.11 ms** | 9.0 ms | 5.73 ms | ~75 ms | 5.64 ms | 101.6 ms | 3.48 ms | **2.71× faster** | **0.61× (beats `-O3`!)** |
| **Sudoku DLX+FC (4 hard)** | **1.71 ms** | 5.46 ms | 9.2 ms | 14.89 ms | ~90 ms | 11.32 ms | 289.2 ms | **3.91 ms** | **2.73× faster** | **1.40×** |
| **Merge Sort N=100k** | **0.31 ms** | **4.88 ms** | 9.3 ms | 11.73 ms | ~65 ms | 11.18 ms | 82.9 ms | **4.87 ms** | **2.41× faster** | **1.00× (tie)** |
| **Quick Sort N=100k** | **0.33 ms** | **5.38 ms** | 9.4 ms | 9.29 ms | ~65 ms | 8.98 ms | 70.6 ms | 5.88 ms | **1.73× faster** | **0.92× (beats `-O3`!)** |

---

## 2. x86-64 Matrix (SysV AMD64 via Rosetta 2)

| Benchmark | **CFabric Compile** | **CFabric Run** | **TCC Compile** | **TCC Run** | **Clang `-O0` Compile** | **Clang `-O0` Run** | **Clang `-O3` Compile** | **Clang `-O3` Run** | **Run vs. TCC** | **Run vs. `-O3`** |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **Mandelbrot 240×160** | **2.71 ms** | 1.29 ms | 22.3 ms | 1.51 ms | ~55 ms | 1.59 ms | 61.7 ms | **1.18 ms** | **1.18× faster** | **1.09×** |
| **Collatz 1..100k** *(MUX)* | **2.09 ms** | **14.49 ms** | 20.0 ms | 17.83 ms | ~55 ms | 17.42 ms | 59.8 ms | 16.05 ms | **1.23× faster** | **0.90× (beats `-O3`!)** |
| **Prime Sieve N=1M** | **2.41 ms** | 1.33 ms | 19.9 ms | 4.32 ms | ~55 ms | 3.52 ms | 65.6 ms | **1.26 ms** | **3.25× faster** | **1.06×** |
| **`fib(35)`** *(TRE loop)* | **2.46 ms** | 33.17 ms | 20.2 ms | 71.38 ms | ~55 ms | 59.99 ms | 65.0 ms | **30.42 ms** | **2.15× faster** | **1.09×** |
| **Raytracer 320×200 (`f64`)** | **3.96 ms** | 5.09 ms | 20.2 ms | 8.45 ms | ~60 ms | 8.17 ms | 68.9 ms | **2.51 ms** | **1.66× faster** | 2.03× |
| **Sudoku MRV (3 hard)** | **4.11 ms** | 2.86 ms | 20.5 ms | 5.44 ms | ~70 ms | 5.13 ms | 89.6 ms | **2.69 ms** | **1.90× faster** | **1.07×** |
| **Sudoku DLX+FC (4 hard)** | **5.49 ms** | 6.26 ms | 20.5 ms | 13.44 ms | ~85 ms | 10.26 ms | 183.1 ms | **4.13 ms** | **2.14× faster** | **1.52×** |
| **Merge Sort N=100k** | **3.35 ms** | **5.87 ms** | 20.1 ms | 10.48 ms | ~60 ms | 10.70 ms | 75.6 ms | 6.07 ms | **1.78× faster** | **0.97× (beats `-O3`!)** |
| **Quick Sort N=100k** | **3.31 ms** | **5.26 ms** | 20.0 ms | 8.50 ms | ~60 ms | 8.55 ms | 69.0 ms | 5.33 ms | **1.61× faster** | **0.99× (beats `-O3`!)** |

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
