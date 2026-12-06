# CFabric Milestone 6: Real FPGA Synthesis Validation

## Overview
CFabric's compiler remains 100% dependency-free: FPGA synthesis, place-and-route, and simulation tools are invoked optionally by [test_fpga_synth.py](file:///Users/lasarux/ai/projects/compilers/cfabric/tests/test_fpga_synth.py) and [test_fpga_hls.py](file:///Users/lasarux/ai/projects/compilers/cfabric/tests/test_fpga_hls.py).

## Simulation vs. Synthesis vs. Hardware Testing
- **Simulation (Verilator)**: `test_fpga_hls.py` compiles generated Verilog-2001 RTL with Verilator and checks cycle-accurate numerical outputs against C reference values.
- **Synthesis (Yosys `synth_ice40`)**: `test_fpga_synth.py` maps generated RTL to Lattice iCE40UP5K primitives (`SB_LUT4`, `SB_DFF*`, `SB_RAM*`, `SB_MAC16`).
- **Place & Route (`nextpnr-ice40`)**: `test_fpga_synth.py` runs `nextpnr-ice40 --up5k --package sg48` to collect logic/DSP/RAM utilization.
- **Actual Hardware Testing**: No physical FPGA board was programmed or tested in this milestone; all results are from simulation, synthesis, and PnR tooling.

## Results (`benchmarks/fpga_synth_report.json`)
| Kernel | Verilator Lint | Yosys `synth_ice40` | iCE40UP5K LUTs (`ICESTORM_LC`) | DSP | RAM | Notes |
| :--- | :---: | :---: | :---: | :---: | :---: | :--- |
| `dsp_fir` | Pass | Pass | 8 / 5280 | 0 / 8 | 0 / 30 | Constant-folded; `sg48` IO count exceeded by 64-bit `retval` port |
| `bitwise_popcount` | Pass | Pass | 123 / 5280 | 0 / 8 | 0 / 30 | `sg48` IO count exceeded by 64-bit `retval` port |
| `control_gcd` | Pass | Pass | 5808 / 5280 | 0 / 8 | 0 / 30 | 64-bit combinational `%` divider exceeds iCE40UP5K LUTs |
| `matrix_dot_2x2` | Pass | Pass | 8 / 5280 | 0 / 8 | 0 / 30 | Constant-folded; `sg48` IO count exceeded by 64-bit `retval` port |

## Tool Availability
- **Installed**: `verilator`, `yosys`, `nextpnr-ice40`
- **Not Installed**: `symbiyosys` (`sby` not available in Homebrew on this host)
