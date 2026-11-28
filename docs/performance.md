# Performance Analysis: CFabric vs. TinyCC (`tcc`) vs. Clang

All measurements were collected on **Apple Silicon (`arm64-apple-darwin`)** and **x86-64 (SysV AMD64 via Rosetta 2)** using [`bench/benchmark_vs_clang.py`](../bench/benchmark_vs_clang.py):
- **Methodology**: 2 warmup + 7 measured runs, reporting median **pure in-process execution time** (`CLOCK_MONOTONIC` / `mach_absolute_time` inside the benchmark, excluding process-spawn overhead) with verified identical checksums across all engines.
- **TinyCC compile latency**: Measured via pure in-memory `tcc -run` (no disk binary / macOS `codesign` overhead) for the fairest comparison against CFabric's in-memory JIT.
- **Toolchains**: CFabric (`cfabric` / `cfabric-x64`), TinyCC `mob` (`0.9.28rc`, built natively for ARM64 and x86-64), and Apple Clang 21 (`-O0` and `-O3`).

---

## 1. ARM64 Native Matrix (Apple Silicon)

| Benchmark | Metric | **CFabric** | **TinyCC (`tcc -run`)** | **Clang `-O0`** | **Clang `-O3`** | **CF vs. TCC** | **CF vs. `-O3`** |
| :--- | :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **Mandelbrot 240×160** | Compile / Exec / **Total** | **150 µs** / 2.10 ms / **2.25 ms** | 14.0 ms / 2.66 ms / 16.66 ms | ~85 ms / 2.77 ms / ~88 ms | 99.9 ms / **1.89 ms** / 101.8 ms | **1.27× faster** | 1.11× |
| **Collatz 1..100k** *(MUX)* | Compile / Exec / **Total** | **125 µs** / 25.69 ms / **25.82 ms** | 14.4 ms / 37.75 ms / 52.15 ms | ~85 ms / 38.43 ms / ~123 ms | 98.5 ms / **17.61 ms** / 116.1 ms | **1.47× faster** | 1.46× |
| **Prime Sieve N=1M** | Compile / Exec / **Total** | **149 µs** / 4.07 ms / **4.22 ms** | 14.1 ms / 8.64 ms / 22.74 ms | ~90 ms / 11.11 ms / ~101 ms | 104.5 ms / **1.23 ms** / 105.7 ms | **2.12× faster** | 3.30× |
| **`fib(35)`** *(Recursion)* | Compile / Exec / **Total** | **117 µs** / 65.25 ms / **65.37 ms** | 15.3 ms / 72.98 ms / 88.28 ms | ~85 ms / 80.85 ms / ~166 ms | 96.1 ms / **44.30 ms** / 140.4 ms | **1.12× faster** | 1.47× |
| **Raytracer 320×200 (`f64`)** | Compile / Exec / **Total** | **454 µs** / 7.13 ms / **7.58 ms** | 14.3 ms / 11.66 ms / 25.96 ms | ~95 ms / 11.70 ms / ~107 ms | 111.3 ms / **4.07 ms** / 115.4 ms | **1.64× faster** | 1.75× |

---

## 2. x86-64 Matrix (SysV AMD64 via Rosetta 2)

| Benchmark | Metric | **CFabric** | **TinyCC (`tcc -run`)** | **Clang `-O0`** | **Clang `-O3`** | **CF vs. TCC** | **CF vs. `-O3`** |
| :--- | :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| **Mandelbrot 240×160** | Compile / Exec / **Total** | **1.12 ms** / 2.44 ms / **3.56 ms** | 32.5 ms / 2.47 ms / 34.97 ms | ~95 ms / 3.00 ms / ~98 ms | 131.1 ms / **1.93 ms** / 133.0 ms | **1.01× faster** | 1.26× |
| **Collatz 1..100k** *(MUX)* | Compile / Exec / **Total** | **1.07 ms** / **26.16 ms** / **27.23 ms** | 32.1 ms / 29.07 ms / 61.17 ms | ~95 ms / 29.17 ms / ~124 ms | 111.7 ms / 26.30 ms / 138.0 ms | **1.11× faster** | **0.99× (faster!)** |
| **Prime Sieve N=1M** | Compile / Exec / **Total** | **1.09 ms** / 4.19 ms / **5.28 ms** | 31.8 ms / 7.08 ms / 38.88 ms | ~95 ms / 5.80 ms / ~101 ms | 116.6 ms / **2.02 ms** / 118.6 ms | **1.69× faster** | 2.07× |
| **`fib(35)`** *(Recursion)* | Compile / Exec / **Total** | **1.04 ms** / 90.58 ms / **91.62 ms** | 34.3 ms / 117.66 ms / 151.96 ms | ~95 ms / 100.44 ms / ~195 ms | 114.7 ms / **49.85 ms** / 164.6 ms | **1.30× faster** | 1.82× |
| **Raytracer 320×200 (`f64`)** | Compile / Exec / **Total** | **1.87 ms** / 10.09 ms / **11.96 ms** | 31.8 ms / 13.78 ms / 45.58 ms | ~100 ms / 13.61 ms / ~114 ms | 125.3 ms / **4.11 ms** / 129.4 ms | **1.37× faster** | 2.46× |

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
