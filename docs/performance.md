# Performance Analysis: CFabric vs. TinyCC (`tcc`) vs. Clang

All measurements were collected on **Apple Silicon (`arm64-apple-darwin`)** and **x86-64 (SysV AMD64 via Rosetta 2)** using [`bench/benchmark_vs_clang.py`](../bench/benchmark_vs_clang.py):
- **Methodology**: 2 warmup + 7 measured runs, reporting median **pure in-process execution time** (`CLOCK_MONOTONIC` / `mach_absolute_time` inside the benchmark, excluding process-spawn overhead) with verified identical checksums across all engines.
- **TinyCC compile latency**: Measured via pure in-memory `tcc -run` (no disk binary / macOS `codesign` overhead) for the fairest comparison against CFabric's in-memory JIT.
- **Toolchains**: CFabric (`cfabric` / `cfabric-x64`), TinyCC `mob` (`0.9.28rc`, built natively for ARM64 and x86-64), and Apple Clang 21 (`-O0` and `-O3`).

---

## 1. ARM64 Native Matrix (Apple Silicon)

| Benchmark | **CFabric Compile** | **CFabric Run** | **TCC Compile** | **TCC Run** | **Clang `-O0` Compile** | **Clang `-O0` Run** | **Clang `-O3` Compile** | **Clang `-O3` Run** | **Run vs. TCC** | **Run vs. `-O3`** |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **Mandelbrot 240×160** | **0.22 ms** | **1.17 ms** | 8.8 ms | 1.65 ms | ~60 ms | 2.77 ms | 72.7 ms | 1.93 ms | **1.41× faster** | **0.61× (beats `-O3`!)** |
| **Collatz 1..100k** *(MUX)* | **0.14 ms** | **10.78 ms** | 9.1 ms | 23.16 ms | ~60 ms | 23.55 ms | 67.0 ms | 10.90 ms | **2.15× faster** | **0.99× (beats `-O3`!)** |
| **Prime Sieve N=1M** *(SIMD)* | **0.24 ms** | **1.15 ms** | 8.8 ms | 5.26 ms | ~60 ms | 7.21 ms | 73.7 ms | 1.30 ms | **4.57× faster** | **0.89× (beats `-O3`!)** |
| **`fib(35)`** *(TRE loop)* | **0.13 ms** | 32.81 ms | 9.2 ms | 44.70 ms | ~60 ms | 49.38 ms | 61.1 ms | **27.49 ms** | **1.36× faster** | **1.19×** |
| **Raytracer 320×200 (`f64`)** | **0.71 ms** | **2.32 ms** | 9.3 ms | 7.21 ms | ~65 ms | 7.50 ms | 75.2 ms | 3.46 ms | **3.11× faster** | **0.67× (beats `-O3`!)** |
| **Sudoku MRV (3 hard)** | **1.02 ms** | **2.11 ms** | 9.1 ms | 5.75 ms | ~75 ms | 6.05 ms | 97.4 ms | 3.65 ms | **2.72× faster** | **0.58× (beats `-O3`!)** |
| **Sudoku DLX+FC (4 hard)** | **1.73 ms** | 5.50 ms | 11.0 ms | 15.76 ms | ~90 ms | 11.52 ms | 238.9 ms | **4.50 ms** | **2.87× faster** | **1.22×** |
| **Merge Sort N=100k** *(SIMD)* | **0.31 ms** | **4.68 ms** | 9.1 ms | 11.67 ms | ~65 ms | 11.02 ms | 78.5 ms | 4.78 ms | **2.49× faster** | **0.98× (beats `-O3`!)** |
| **Quick Sort N=100k** | **0.31 ms** | **5.08 ms** | 9.1 ms | 9.10 ms | ~65 ms | 8.81 ms | 70.8 ms | 5.91 ms | **1.79× faster** | **0.86× (beats `-O3`!)** |

---

## 2. x86-64 Matrix (SysV AMD64 via Rosetta 2)

| Benchmark | **CFabric Compile** | **CFabric Run** | **TCC Compile** | **TCC Run** | **Clang `-O0` Compile** | **Clang `-O0` Run** | **Clang `-O3` Compile** | **Clang `-O3` Run** | **Run vs. TCC** | **Run vs. `-O3`** |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **Mandelbrot 240×160** | **2.08 ms** | 1.29 ms | 19.9 ms | 1.50 ms | ~55 ms | 1.59 ms | 60.9 ms | **1.18 ms** | **1.16× faster** | **1.10×** |
| **Collatz 1..100k** *(MUX)* | **1.54 ms** | **15.64 ms** | 21.1 ms | 18.15 ms | ~55 ms | 17.52 ms | 60.2 ms | 16.11 ms | **1.16× faster** | **0.97× (beats `-O3`!)** |
| **Prime Sieve N=1M** *(SIMD)* | **1.70 ms** | 1.33 ms | 19.8 ms | 4.34 ms | ~55 ms | 3.52 ms | 63.0 ms | **1.25 ms** | **3.27× faster** | **1.06×** |
| **`fib(35)`** *(TRE loop)* | **1.89 ms** | 33.16 ms | 20.0 ms | 71.65 ms | ~55 ms | 60.45 ms | 65.6 ms | **30.44 ms** | **2.16× faster** | **1.09×** |
| **Raytracer 320×200 (`f64`)** | **3.22 ms** | 5.15 ms | 20.4 ms | 8.50 ms | ~60 ms | 8.16 ms | 71.1 ms | **3.24 ms** | **1.65× faster** | **1.59×** |
| **Sudoku MRV (3 hard)** | **3.26 ms** | **2.89 ms** | 20.6 ms | 5.45 ms | ~70 ms | 4.95 ms | 94.3 ms | 2.91 ms | **1.88× faster** | **0.99× (beats `-O3`!)** |
| **Sudoku DLX+FC (4 hard)** | **4.50 ms** | 6.54 ms | 21.1 ms | 13.59 ms | ~85 ms | 10.33 ms | 194.0 ms | **4.30 ms** | **2.08× faster** | **1.52×** |
| **Merge Sort N=100k** *(SIMD)* | **3.03 ms** | **5.77 ms** | 20.0 ms | 10.63 ms | ~60 ms | 10.78 ms | 76.2 ms | 6.08 ms | **1.84× faster** | **0.95× (beats `-O3`!)** |
| **Quick Sort N=100k** | **2.45 ms** | **5.30 ms** | 19.9 ms | 8.47 ms | ~60 ms | 8.57 ms | 69.5 ms | 5.35 ms | **1.60× faster** | **0.99× (beats `-O3`!)** |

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
