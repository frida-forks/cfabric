# Performance Analysis: CFabric vs. TinyCC (`tcc`) vs. Clang

All measurements were collected on **Apple Silicon (`arm64-apple-darwin`)** and **x86-64 (SysV AMD64 via Rosetta 2)** using [`bench/benchmark_vs_clang.py`](../bench/benchmark_vs_clang.py):
- **Methodology**: 2 warmup + 7 measured runs, reporting median **pure in-process execution time** (`CLOCK_MONOTONIC` / `mach_absolute_time` inside the benchmark, excluding process-spawn overhead) with verified identical checksums across all engines.
- **TinyCC compile latency**: Measured via pure in-memory `tcc -run` (no disk binary / macOS `codesign` overhead) for the fairest comparison against CFabric's in-memory JIT.
- **Toolchains**: CFabric (`cfabric` / `cfabric-x64`), TinyCC `mob` (`0.9.28rc`, built natively for ARM64 and x86-64), and Apple Clang 21 (`-O0` and `-O3`).

---

## 1. ARM64 Native Matrix (Apple Silicon)

| Benchmark | **CFabric Compile** | **CFabric Run** | **TCC Compile** | **TCC Run** | **Clang `-O0` Compile** | **Clang `-O0` Run** | **Clang `-O3` Compile** | **Clang `-O3` Run** | **Run vs. TCC** | **Run vs. `-O3`** |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **Mandelbrot 240×160** | **0.25 ms** | 1.92 ms | 14.1 ms | 2.69 ms | ~95 ms | 2.77 ms | 99.2 ms | **1.89 ms** | **1.40× faster** | **1.02×** |
| **Collatz 1..100k** *(MUX)* | **0.18 ms** | **17.66 ms** | 14.7 ms | 37.79 ms | ~95 ms | 38.55 ms | 100.7 ms | 17.67 ms | **2.14× faster** | **1.00× (beats `-O3`!)** |
| **Prime Sieve N=1M** | **0.25 ms** | 1.82 ms | 14.5 ms | 8.62 ms | ~95 ms | 11.14 ms | 105.4 ms | **1.26 ms** | **4.74× faster** | **1.45×** |
| **`fib(35)`** *(Recursion)* | **0.16 ms** | 65.44 ms | 14.7 ms | 73.11 ms | ~95 ms | 80.70 ms | 95.2 ms | **44.49 ms** | **1.12× faster** | **1.47×** |
| **Raytracer 320×200 (`f64`)** | **0.71 ms** | 5.74 ms | 14.3 ms | 11.69 ms | ~100 ms | 11.72 ms | 110.5 ms | **4.07 ms** | **2.04× faster** | **1.41×** |
| **Sudoku MRV (3 hard)** | **1.52 ms** | 5.03 ms | 14.5 ms | 9.39 ms | ~110 ms | 8.06 ms | 151.6 ms | **4.16 ms** | **1.86× faster** | **1.21×** |
| **Sudoku DLX+FC (4 hard)** | **2.09 ms** | 9.12 ms | 14.6 ms | 24.40 ms | ~130 ms | 18.00 ms | 374.2 ms | **5.95 ms** | **2.68× faster** | **1.53×** |

---

## 2. x86-64 Matrix (SysV AMD64 via Rosetta 2)

| Benchmark | **CFabric Compile** | **CFabric Run** | **TCC Compile** | **TCC Run** | **Clang `-O0` Compile** | **Clang `-O0` Run** | **Clang `-O3` Compile** | **Clang `-O3` Run** | **Run vs. TCC** | **Run vs. `-O3`** |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **Mandelbrot 240×160** | **2.32 ms** | 2.07 ms | 31.0 ms | 2.47 ms | ~85 ms | 2.61 ms | 95.0 ms | **1.95 ms** | **1.20× faster** | **1.06×** |
| **Collatz 1..100k** *(MUX)* | **2.12 ms** | **23.85 ms** | 30.6 ms | 29.20 ms | ~85 ms | 28.45 ms | 97.5 ms | 26.30 ms | **1.22× faster** | **0.91× (beats `-O3`!)** |
| **Prime Sieve N=1M** | **2.40 ms** | 2.18 ms | 30.2 ms | 7.10 ms | ~85 ms | 5.75 ms | 97.8 ms | **2.02 ms** | **3.26× faster** | **1.08×** |
| **`fib(35)`** *(Recursion)* | **1.75 ms** | 86.05 ms | 32.3 ms | 114.66 ms | ~85 ms | 98.64 ms | 95.5 ms | **49.90 ms** | **1.33× faster** | 1.72× |
| **Raytracer 320×200 (`f64`)** | **3.40 ms** | 9.53 ms | 30.8 ms | 13.90 ms | ~90 ms | 13.47 ms | 113.6 ms | **4.20 ms** | **1.46× faster** | 2.27× |
| **Sudoku MRV (3 hard)** | **3.89 ms** | 6.97 ms | 30.4 ms | 8.92 ms | ~100 ms | 8.07 ms | 139.0 ms | **4.41 ms** | **1.28× faster** | **1.58×** |
| **Sudoku DLX+FC (4 hard)** | **5.26 ms** | 10.99 ms | 31.5 ms | 22.09 ms | ~120 ms | 16.84 ms | 295.9 ms | **6.80 ms** | **2.01× faster** | **1.62×** |

---

## 3. Compiler Overview Matrix

| Dimension | **CFabric** | **TinyCC (`mob`)** | **Clang 21 (`-O3`)** |
| :--- | :--- | :--- | :--- |
| **Stripped Binary Size** | **~200 KB (`-Os`) / 256–262 KB (`-O2`)** *(all targets in 1 bin)* | 398–407 KB *(1 arch per bin)* | 118.8 MB *(compiler binary alone)* |
| **C Standard Coverage** | Synthesizable C99 + virtual headers + `dlsym` `libc` | Full C99 / partial C11 + real SDK headers | Full C89/C99/C11/C17/C23 |
| **Optimization Passes** | Const fold, magic-div `SMULH` SR, DSP FMA/LEA fusion, branchless MUX, direct `&&`/`||` short-circuit, small-leaf inlining, counted-loop unrolling, 32B word-fill & SWAR sum, global-addr hoisting, cold-exit outlining, DCE, Exact-CFG Interval-Coloring PnR | Single-pass naive register/stack codegen | Full LLVM SSA, LICM, inlining, auto-vectorization |
| **Targets in Single Binary** | ARM64 + x86-64 + Verilog-2001 + Bare-Metal (ARM64 EL1 & x86-64) | Single configured CPU | Multi-ISA (with external linker) |
| **Embeddable In-Process JIT** | `libcfabric` (**~200 KB `-Os` / 253–267 KB `-O2`**) | `libtcc` | LLVM OrcJIT (~tens of MB) |

---

## 4. Key Takeaways

1. **Beats TinyCC 14/14 across both ISAs**: CFabric executes **1.12×–4.74× faster than TinyCC on ARM64** and **1.20×–3.26× faster on x86-64 (Rosetta 2)** while compiling **6×–90× faster than `tcc -run`** and shipping in roughly **half the binary size** (`-Os`).
2. **Matches or beats `clang -O3` on tight integer kernels**: On ARM64, CFabric hits **1.00×–1.53× of `clang -O3`** across all 7 benchmarks (beating `-O3` on Collatz, landing within 2% on Mandelbrot and 1.21× on Sudoku MRV) while compiling **100×–600× faster**. On x86-64 (Rosetta 2), CFabric beats `clang -O3` by **9%** on Collatz and lands at **1.06×** on Mandelbrot and **1.08×** on Prime Sieve.
3. **Why CFabric compiles 6×–90× faster than `tcc -run`**: Even in-memory, `tcc -run` parses ~22,000 lines (~1.28 MB) of host Xcode SDK headers per invocation; CFabric injects lightweight virtual standard headers and runs zero-`malloc` linear passes over a static 16-byte netlist.
4. **Why CFabric beats `clang -O0` & approaches `clang -O3`**: Exact-CFG backwards dataflow liveness with interval-coloring Dual-Bank Flip-Flop pinning (`x19..x28` + `d8..d15` on ARM64; `rbx, r12..r15`, `r8..r10` + leaf `xmm4..xmm11` on x86-64), Flip-Flop destination coalescing, dual-ISA global data-arena address hoisting, Granlund-Montgomery constant-divisor `SMULH` strength reduction, direct `&&`/`||` short-circuit branching, branchless `csel`/`csinc`/`cmovcc` MUX predication, `madd`/`fmadd`/`lea` DSP fusion, small-leaf inlining, cold loop-exit outlining, counted-loop unrolling (full/2×/4×), 32B word-fill, and SWAR 64-bit byte-sum reductions.
