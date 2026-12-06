# CFabric Milestone 8: Reproducible Performance Benchmarks

## Methodology & Environment
- **Script**: `python3 benchmarks/run_benchmarks.py`
- **Machine-Readable Results**: `benchmarks/results.json` (plus `benchmarks/fpga_synth_report.json` for iCE40UP5K PnR)
- **Hardware**: Apple M1 (8 cores), macOS 27.2.1 (`arm64`)
- **Measurements**: Median of 3 runs per workload (5 runs for compiler startup). All native runs verified identical `stdout` across compilers.
- **Tool Versions**:
  - `cfabric`: `cfabric 1.0.0 (ARM64)` (`-O0` and `-O2`, `--exe --stats`)
  - `clang`: `Apple clang version 21.0.0 (clang-2100.4.1.1)` (`-O2`)
  - `gcc`: `Apple clang version 21.0.0 (clang-2100.4.1.1)` (`-O2`, macOS `/usr/bin/gcc` wrapper)
  - `tcc`: `tcc version 0.9.28rc 2026-11-28 mob@79ba990 (AArch64 Darwin)`
  - `verilator`: `Verilator 5.054 2026-11-01`
  - `yosys`: `Yosys 0.71+post`
  - `nextpnr-ice40`: `0.11.1_2` (`--up5k --package sg48`, see `docs/M6_FPGA_SYNTHESIS.md`)

## Results Summary

### Compiler Startup & Per-Phase Compilation Breakdown
- **Compiler Startup** (`cfabric -e "int main(void){return 0;}"`): **3.674 ms**
- **Internal Compile Phases** (`--stats` on `--exe`, in milliseconds):
  - `matrix_mul_int` (`-O2`): **0.281 ms** total (`parse=0.050 ms`, `ir_gen=0.067 ms`, `opt=0.102 ms`, `codegen=0.063 ms`)
  - `matrix_mul_int` (`-O0`): **0.278 ms** total (`parse=0.047 ms`, `ir_gen=0.070 ms`, `opt=0.104 ms`, `codegen=0.058 ms`)

> **Note on End-to-End `--exe` Time**: CFabric's internal compiler runs in **0.23–0.28 ms**. The ~48–55 ms end-to-end `--exe` wall-clock time is dominated by macOS `ld` / `codesign` and process-spawn overhead.

### Compilation Time, Execution Time & Executable Size
| Workload | Compiler | End-to-End (ms) | Internal (ms) | Exec (ms) | Exe Size (B) |
| :--- | :--- | ---: | ---: | ---: | ---: |
| `loop_licm_dsp` | `cfabric -O0` | 54.57 | 0.24 | 10.23 | 33432 |
| `loop_licm_dsp` | `cfabric -O2` | 50.02 | 0.23 | 10.90 | 33432 |
| `loop_licm_dsp` | `clang -O2` | 85.57 | — | 5.39 | 33448 |
| `loop_licm_dsp` | `gcc -O2` | 89.55 | — | 5.82 | 33448 |
| `loop_licm_dsp` | `tcc` | 29.04 | — | 26.30 | 34688 |
| `prime_sieve` | `cfabric -O0` | 49.76 | 0.26 | 4.46 | 33432 |
| `prime_sieve` | `cfabric -O2` | 48.30 | 0.26 | 4.22 | 33432 |
| `prime_sieve` | `clang -O2` | 88.06 | — | 4.51 | 33512 |
| `prime_sieve` | `gcc -O2` | 98.04 | — | 4.16 | 33504 |
| `prime_sieve` | `tcc` | 29.32 | — | 8.85 | 34720 |
| `matrix_mul_int` | `cfabric -O0` | 50.90 | 0.28 | 4.33 | 33432 |
| `matrix_mul_int` | `cfabric -O2` | 50.18 | 0.28 | 4.44 | 33432 |
| `matrix_mul_int` | `clang -O2` | 91.83 | — | 4.42 | 33512 |
| `matrix_mul_int` | `gcc -O2` | 104.90 | — | 5.08 | 33512 |
| `matrix_mul_int` | `tcc` | 29.11 | — | 9.01 | 34752 |

### Verilog Generation & FPGA Resource/Timing Estimates
| Kernel | Gen Time (ms) | Size (B) | Lines |
| :--- | ---: | ---: | ---: |
| `fir_4tap` | 8.70 | 5053 | 183 |
| `gcd_iter` | 4.67 | 5833 | 207 |

For full Lattice iCE40UP5K (`--up5k --package sg48`) synthesis, resource utilization (LCs, BRAMs, DSPs), and `Fmax` timing estimates via `yosys` + `nextpnr-ice40`, see [M6_FPGA_SYNTHESIS.md](file:///Users/lasarux/ai/projects/compilers/cfabric/docs/M6_FPGA_SYNTHESIS.md) and `benchmarks/fpga_synth_report.json`.
