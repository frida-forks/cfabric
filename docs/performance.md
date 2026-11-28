# Performance Analysis: CFabric vs. TinyCC (`tcc`) vs. Clang

All measurements were collected on **Apple Silicon (`arm64-apple-darwin`)** and **x86-64 (SysV AMD64 via Rosetta 2)** using [`bench/benchmark_vs_clang.py`](../bench/benchmark_vs_clang.py):
- **Methodology**: 2 warmup + 7 measured runs, reporting median **pure in-process execution time** (`CLOCK_MONOTONIC` / `mach_absolute_time` inside the benchmark, excluding process-spawn overhead) with verified identical checksums across all engines.
- **TinyCC compile latency**: Measured via pure in-memory `tcc -run` (no disk binary / macOS `codesign` overhead) for the fairest comparison against CFabric's in-memory JIT.
- **Toolchains**: CFabric (`cfabric` / `cfabric-x64`), TinyCC `mob` (`0.9.28rc`, built natively for ARM64 and x86-64), and Apple Clang 21 (`-O0` and `-O3`).

---

## 1. ARM64 Native Matrix (Apple Silicon)

| Benchmark | **CFabric Compile** | **CFabric Run** | **TCC Compile** | **TCC Run** | **Clang `-O0` Compile** | **Clang `-O0` Run** | **Clang `-O3` Compile** | **Clang `-O3` Run** | **Run vs. TCC** | **Run vs. `-O3`** |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **Mandelbrot 240×160** | **0.24 ms** | 1.92 ms | 15.4 ms | 2.71 ms | ~95 ms | 2.85 ms | 103.8 ms | **1.89 ms** | **1.41× faster** | **1.01×** |
| **Collatz 1..100k** *(MUX)* | **0.17 ms** | 17.86 ms | 14.9 ms | 38.87 ms | ~95 ms | 39.37 ms | 103.9 ms | **17.83 ms** | **2.18× faster** | **1.00× (tie)** |
| **Prime Sieve N=1M** | **0.23 ms** | 1.83 ms | 15.1 ms | 8.69 ms | ~95 ms | 11.36 ms | 112.0 ms | **1.24 ms** | **4.76× faster** | **1.47×** |
| **`fib(35)`** *(Recursion)* | **0.15 ms** | 66.44 ms | 17.1 ms | 80.53 ms | ~95 ms | 84.27 ms | 101.2 ms | **45.04 ms** | **1.21× faster** | **1.48×** |
| **Raytracer 320×200 (`f64`)** | **0.70 ms** | 5.81 ms | 15.8 ms | 11.75 ms | ~100 ms | 11.92 ms | 125.8 ms | **4.20 ms** | **2.02× faster** | **1.38×** |

---

## 2. x86-64 Matrix (SysV AMD64 via Rosetta 2)

| Benchmark | **CFabric Compile** | **CFabric Run** | **TCC Compile** | **TCC Run** | **Clang `-O0` Compile** | **Clang `-O0` Run** | **Clang `-O3` Compile** | **Clang `-O3` Run** | **Run vs. TCC** | **Run vs. `-O3`** |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **Mandelbrot 240×160** | **2.36 ms** | 2.38 ms | 33.0 ms | 2.47 ms | ~85 ms | 2.64 ms | 99.7 ms | **1.93 ms** | **1.04× faster** | 1.24× |
| **Collatz 1..100k** *(MUX)* | **1.93 ms** | **24.09 ms** | 31.8 ms | 29.56 ms | ~85 ms | 28.86 ms | 97.1 ms | 26.58 ms | **1.23× faster** | **0.91× (beats `-O3`!)** |
| **Prime Sieve N=1M** | **2.68 ms** | 2.40 ms | 33.9 ms | 7.59 ms | ~85 ms | 5.75 ms | 95.1 ms | **2.01 ms** | **3.17× faster** | **1.19×** |
| **`fib(35)`** *(Recursion)* | **1.46 ms** | 89.96 ms | 31.2 ms | 115.43 ms | ~85 ms | 97.65 ms | 96.5 ms | **49.75 ms** | **1.28× faster** | 1.81× |
| **Raytracer 320×200 (`f64`)** | **3.40 ms** | 9.70 ms | 30.1 ms | 13.79 ms | ~90 ms | 13.33 ms | 106.9 ms | **4.12 ms** | **1.42× faster** | 2.36× |

---

## 3. Compiler Overview Matrix

| Dimension | **CFabric** | **TinyCC (`mob`)** | **Clang 21 (`-O3`)** |
| :--- | :--- | :--- | :--- |
| **Stripped Binary Size** | **183–197 KB (`-Os`) / 235–245 KB (`-O2`)** *(all targets in 1 bin)* | 398–407 KB *(1 arch per bin)* | 118.8 MB *(compiler binary alone)* |
| **C Standard Coverage** | Synthesizable C99 + virtual headers + `dlsym` `libc` | Full C99 / partial C11 + real SDK headers | Full C89/C99/C11/C17/C23 |
| **Optimization Passes** | Const fold, SR, DSP FMA/LEA fusion, branchless MUX, small-leaf inlining, counted-loop unrolling, 32B word-fill & SWAR sum, cold-exit outlining, DCE, Interval-Coloring Dual-Bank PnR | Single-pass naive register/stack codegen | Full LLVM SSA, LICM, inlining, auto-vectorization |
| **Targets in Single Binary** | ARM64 + x86-64 + Verilog-2001 + Bare-Metal (ARM64 EL1 & x86-64) | Single configured CPU | Multi-ISA (with external linker) |
| **Embeddable In-Process JIT** | `libcfabric` (**183–197 KB `-Os` / 232–246 KB `-O2`**) | `libtcc` | LLVM OrcJIT (~tens of MB) |

---

## 4. Key Takeaways

1. **Beats TinyCC 10/10 across both ISAs**: CFabric executes **1.21×–4.76× faster than TinyCC on ARM64** and **1.04×–3.17× faster on x86-64 (Rosetta 2)** while compiling **10×–115× faster than `tcc -run`** and shipping in **half the binary size** (`-Os`).
2. **Matches or beats `clang -O3` on tight integer kernels**: On ARM64, CFabric hits **1.00×–1.48× of `clang -O3`** across all 5 benchmarks (tying `-O3` on Collatz and landing within 1% on Mandelbrot) while compiling **180×–680× faster**. On x86-64 (Rosetta 2), CFabric beats `clang -O3` by **9%** on Collatz and lands at **1.19×** on Prime Sieve.
3. **Why CFabric compiles 10×–115× faster than `tcc -run`**: Even in-memory, `tcc -run` parses ~22,000 lines (~1.28 MB) of host Xcode SDK headers per invocation; CFabric injects lightweight virtual standard headers and runs zero-`malloc` linear passes over a static 16-byte netlist.
4. **Why CFabric beats `clang -O0` & approaches `clang -O3`**: Interval-coloring Dual-Bank Flip-Flop pinning (`x19..x28` + `d8..d15` on ARM64; `rbx, r12..r15`, `r8..r10` + leaf `xmm4..xmm11` on x86-64), Flip-Flop destination coalescing, branchless `csel`/`csinc`/`cmovcc` MUX predication, `madd`/`fmadd`/`lea` DSP fusion, small-leaf inlining, cold loop-exit outlining, counted-loop unrolling (full/2×/4×), 32B word-fill, and SWAR 64-bit byte-sum reductions.
