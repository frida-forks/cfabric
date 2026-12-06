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
| Workload | Compiler | Compile (ms) | Exec (ms) | Exe Size (B) |
| :--- | :--- | ---: | ---: | ---: |
| `loop_licm_dsp` | `cfabric -O0` | 79.86 | 19.66 | 33432 |
| `loop_licm_dsp` | `cfabric -O2` | 78.27 | 13.42 | 33432 |
| `loop_licm_dsp` | `clang -O2` | 114.44 | 9.69 | 33448 |
| `loop_licm_dsp` | `gcc -O2` | 121.26 | 11.66 | 33448 |
| `prime_sieve` | `cfabric -O0` | 74.34 | 8.28 | 33432 |
| `prime_sieve` | `cfabric -O2` | 76.13 | 4.78 | 33432 |
| `prime_sieve` | `clang -O2` | 121.12 | 23.76 | 33512 |
| `prime_sieve` | `gcc -O2` | 126.65 | 9.24 | 33504 |
| `matrix_mul_int` | `cfabric -O0` | 73.02 | 8.59 | 33432 |
| `matrix_mul_int` | `cfabric -O2` | 96.28 | 5.27 | 33432 |
| `matrix_mul_int` | `clang -O2` | 130.72 | 8.59 | 33512 |
| `matrix_mul_int` | `gcc -O2` | 163.94 | 8.21 | 33512 |

### Verilog Generation
| Kernel | Gen Time (ms) | Size (B) | Lines | FPGA Synthesis (`yosys`) |
| :--- | ---: | ---: | ---: | :--- |
| `fir_4tap` | 8.94 | 5053 | 183 | `yosys_not_installed` |
| `gcd_iter` | 7.23 | 5833 | 207 | `yosys_not_installed` |
