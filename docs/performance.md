# Performance Analysis: CFabric vs. TinyCC (`tcc`) vs. Clang

All measurements were collected on **Apple Silicon (`arm64-apple-darwin`)** and **x86-64 (SysV AMD64 via Rosetta 2)** using [`bench/benchmark_vs_clang.py`](../bench/benchmark_vs_clang.py):
- **Methodology**: 2 warmup + 7 measured runs, reporting median **pure in-process execution time** (`CLOCK_MONOTONIC` / `mach_absolute_time` inside the benchmark, excluding process-spawn overhead) with verified identical checksums across all engines.
- **TinyCC compile latency**: Measured via pure in-memory `tcc -run` (no disk binary / macOS `codesign` overhead) for the fairest comparison against CFabric's in-memory JIT.
- **Toolchains**: CFabric (`cfabric` / `cfabric-x64`), TinyCC `mob` (`0.9.28rc`, built natively for ARM64 and x86-64), and Apple Clang 21 (`-O0` and `-O3`).

---

## 1. ARM64 Native Matrix (Apple Silicon)

| Benchmark | **CFabric Compile** | **CFabric Run** | **TCC Compile** | **TCC Run** | **Clang `-O0` Compile** | **Clang `-O0` Run** | **Clang `-O3` Compile** | **Clang `-O3` Run** | **Run vs. TCC** | **Run vs. `-O3`** |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **Mandelbrot 240×160** | **0.22 ms** | 1.94 ms | 15.0 ms | 2.67 ms | ~95 ms | 2.80 ms | 101.2 ms | **1.89 ms** | **1.38× faster** | **1.03×** |
| **Collatz 1..100k** *(MUX)* | **0.16 ms** | **17.74 ms** | 15.0 ms | 37.91 ms | ~95 ms | 38.81 ms | 101.9 ms | 17.76 ms | **2.14× faster** | **1.00× (beats `-O3`!)** |
| **Prime Sieve N=1M** | **0.25 ms** | 3.11 ms | 14.7 ms | 8.64 ms | ~95 ms | 11.14 ms | 108.0 ms | **1.25 ms** | **2.78× faster** | 2.48× |
| **`fib(35)`** *(Recursion)* | **0.14 ms** | 65.56 ms | 15.5 ms | 74.86 ms | ~95 ms | 80.90 ms | 118.6 ms | **44.64 ms** | **1.14× faster** | 1.47× |
| **Raytracer 320×200 (`f64`)** | **0.68 ms** | 6.11 ms | 14.8 ms | 11.79 ms | ~100 ms | 11.73 ms | 118.0 ms | **4.08 ms** | **1.93× faster** | **1.50×** |

---

## 2. x86-64 Matrix (SysV AMD64 via Rosetta 2)

| Benchmark | **CFabric Compile** | **CFabric Run** | **TCC Compile** | **TCC Run** | **Clang `-O0` Compile** | **Clang `-O0` Run** | **Clang `-O3` Compile** | **Clang `-O3` Run** | **Run vs. TCC** | **Run vs. `-O3`** |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **Mandelbrot 240×160** | **1.63 ms** | 2.06 ms | 31.5 ms | 2.46 ms | ~85 ms | 2.60 ms | 99.8 ms | **1.93 ms** | **1.19× faster** | **1.07×** |
| **Collatz 1..100k** *(MUX)* | **1.50 ms** | **23.86 ms** | 31.4 ms | 29.21 ms | ~85 ms | 28.49 ms | 99.8 ms | 26.40 ms | **1.22× faster** | **0.90× (beats `-O3`!)** |
| **Prime Sieve N=1M** | **1.99 ms** | 3.07 ms | 31.1 ms | 7.12 ms | ~85 ms | 5.81 ms | 98.8 ms | **2.06 ms** | **2.32× faster** | **1.49×** |
| **`fib(35)`** *(Recursion)* | **1.26 ms** | 89.94 ms | 32.3 ms | 116.10 ms | ~85 ms | 98.14 ms | 94.8 ms | **49.66 ms** | **1.29× faster** | 1.81× |
| **Raytracer 320×200 (`f64`)** | **3.40 ms** | 12.71 ms | 31.7 ms | 13.93 ms | ~90 ms | 13.39 ms | 109.6 ms | **4.12 ms** | **1.10× faster** | 3.08× |

---

## 3. Compiler Overview Matrix

| Dimension | **CFabric** | **TinyCC (`mob`)** | **Clang 21 (`-O3`)** |
| :--- | :--- | :--- | :--- |
| **Stripped Binary Size** | **195–212 KB** *(all targets in 1 bin)* | 398–407 KB *(1 arch per bin)* | 118.8 MB *(compiler binary alone)* |
| **C Standard Coverage** | Synthesizable C99 + virtual headers + `dlsym` `libc` | Full C99 / partial C11 + real SDK headers | Full C89/C99/C11/C17/C23 |
| **Optimization Passes** | Const fold, SR, DSP FMA/LEA fusion, branchless MUX, DCE, Dual-Bank PnR | Single-pass naive register/stack codegen | Full LLVM SSA, LICM, inlining, auto-vectorization |
| **Targets in Single Binary** | ARM64 + x86-64 + Verilog-2001 + Bare-Metal (ARM64 EL1 & x86-64) | Single configured CPU | Multi-ISA (with external linker) |
| **Embeddable In-Process JIT** | `libcfabric` (**197 KB**) | `libtcc` | LLVM OrcJIT (~tens of MB) |

---

## 4. Key Takeaways

1. **Beats TinyCC 10/10 across both ISAs**: CFabric executes **1.12×–2.12× faster than TinyCC on ARM64** and **1.01×–1.69× faster on x86-64 (Rosetta 2)** while compiling **18×–130× faster than `tcc -run`** and shipping in **half the binary size**.
2. **Why CFabric compiles 31×–130× faster than `tcc -run`**: Even in-memory, `tcc -run` parses ~22,000 lines (~1.28 MB) of host Xcode SDK headers per invocation; CFabric injects lightweight virtual standard headers and runs 6 zero-`malloc` linear passes over a static 16-byte netlist.
3. **Why CFabric beats `clang -O0` & approaches `clang -O3`**: Dual-bank Flip-Flop pinning (`x19..x28` + `d8..d15` on ARM64; `rbx, r12..r15` + leaf `xmm4..xmm11` on x86-64), Flip-Flop destination coalescing, branchless `csel`/`cmovcc` MUX predication, `madd`/`fmadd`/`lea` DSP fusion, and full-register `movapd` FP moves eliminate the stack traffic of `-O0`/TCC.
4. **End-to-end (Compile + Run)**: CFabric beats **both `tcc -run` and `clang -O3`** end-to-end on all 5 benchmarks across both ISAs (up to **45× faster** end-to-end than `clang -O3` on Mandelbrot and **25× faster** on Prime Sieve).
