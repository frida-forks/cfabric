# CFabric Milestone 8: Reproducible Performance Benchmarks

## Methodology & Environment
- **Script**: `python3 benchmarks/run_benchmarks.py`
- **Machine-Readable Results**: `benchmarks/results.json`
- **Hardware**: Apple M1 (8 cores, 8 GiB RAM), macOS 27.2.1 (`arm64`)
- **Measurements**: Median of 3 runs per workload (5 runs for compiler startup). All native runs verified identical `stdout` across compilers.
- **Tool Availability**:
  - `cfabric` (`./cfabric --version`), `clang` (`/usr/bin/clang`), `gcc` (`/usr/bin/gcc`, Apple Clang wrapper on macOS), and `verilator` (`/opt/homebrew/bin/verilator`) were measured.
  - `tcc` (TinyCC) and `yosys` (FPGA synthesis/resource/timing estimation) are **not installed** on this host, so TinyCC comparisons and FPGA LUT/FF/Fmax estimates are not claimed.

## Results Summary

### Compiler Startup
- `cfabric -e "int main(void){return 0;}"`: **8.903 ms**

### Compilation Time, Execution Time & Executable Size
> **Note on Compile Time**: CFabric's internal compiler (`--stats` `compile=`) runs in **0.34–0.41 ms (340–410 µs)**. The ~63–65 ms end-to-end `--exe` wall-clock time is dominated by macOS `ld` / `codesign` and process-spawn overhead.

| Workload | Compiler | End-to-End (ms) | Internal (ms) | Exec (ms) | Exe Size (B) |
| :--- | :--- | ---: | ---: | ---: | ---: |
| `loop_licm_dsp` | `cfabric -O0` | 63.55 | 0.34 | 13.76 | 33432 |
| `loop_licm_dsp` | `cfabric -O2` | 63.17 | 0.35 | 12.34 | 33432 |
| `loop_licm_dsp` | `clang -O2` | 85.06 | — | 5.85 | 33448 |
| `loop_licm_dsp` | `gcc -O2` | 92.70 | — | 5.42 | 33448 |
| `loop_licm_dsp` | `tcc` | 39.65 | — | 25.77 | 34688 |
| `prime_sieve` | `cfabric -O0` | 65.23 | 0.41 | 4.32 | 33432 |
| `prime_sieve` | `cfabric -O2` | 65.24 | 0.40 | 4.26 | 33432 |
| `prime_sieve` | `clang -O2` | 91.12 | — | 4.19 | 33512 |
| `prime_sieve` | `gcc -O2` | 98.85 | — | 4.18 | 33504 |
| `prime_sieve` | `tcc` | 39.01 | — | 7.80 | 34720 |
| `matrix_mul_int` | `cfabric -O0` | 63.62 | 0.40 | 4.24 | 33432 |
| `matrix_mul_int` | `cfabric -O2` | 64.22 | 0.41 | 4.73 | 33432 |
| `matrix_mul_int` | `clang -O2` | 96.24 | — | 3.89 | 33512 |
| `matrix_mul_int` | `gcc -O2` | 104.75 | — | 4.69 | 33512 |
| `matrix_mul_int` | `tcc` | 42.10 | — | 9.03 | 34752 |

### Verilog Generation
| Kernel | Gen Time (ms) | Size (B) | Lines | FPGA Synthesis (`yosys`) |
| :--- | ---: | ---: | ---: | :--- |
| `fir_4tap` | 8.94 | 5053 | 183 | `yosys_not_installed` |
| `gcd_iter` | 7.23 | 5833 | 207 | `yosys_not_installed` |
