# CFabric Architecture Specification

## 1. Pipeline Overview

CFabric models C99 compilation as a 6-stage FPGA High-Level Synthesis (HLS) toolchain running in linear passes over static `.bss` tables (**zero `malloc`** in the compiler):

```mermaid
flowchart LR
    Src["C99 Source (1 MB)"] --> Lex["1. Preprocessor & Lexer (c_lexer.c)"]
    Lex --> Synth["2. C99 Type & HLS Synthesizer (c_synth.c)"]
    Synth --> Opt["3. Logic Optimizer (opt.c)"]
    Opt --> PnR["4. Dual-Bank PnR (pnr.c)"]
    PnR --> Arm["5a. ARM64 Bitstream (bitstream_arm64.c)"]
    PnR --> X64["5b. x86-64 Bitstream (bitstream_x64.c)"]
    PnR --> Vlg["5c. Verilog-2001 HLS (verilog.c)"]
    Arm --> Run["6. MAP_JIT / mprotect / Bare-Metal"]
    X64 --> Run
```

## 2. Module Inventory

| File | Responsibility |
| :--- | :--- |
| `src/cfabric_ir.h` | Packed 16-byte `Node` IR, `Token`, `CType`, `IPCore`, and static `CFState g_cf` capacities. |
| `src/runtime.c` | W^X executable slab (`MAP_JIT` on macOS ARM64; `mprotect` on Linux ARM64 & x86-64), 16 MB data arena, monotonic timer, `longjmp` error trapping, and `dlsym` + `cf_add_symbol()` resolver. |
| `src/c_lexer.c` | Zero-`malloc` preprocessor (`#define`, `#ifdef`, `#include "local.h"`, virtualized std headers) and C99 tokenizer (`tokens[131072]`). |
| `src/c_synth.c` | Two-pass C99 frontend: `struct` layout/alignment, `typedef`/`enum` tables, mini `addr_taken` escape analysis, SSA Flip-Flop tracking, branchless `OP_MUX` synthesis, pointer scaling, and O(1) tail-call optimization. |
| `src/opt.c` | 3-pass optimizer: copy bypass, constant folding, unsigned pow2 & odd-multiplier (`*3/*5/*9`) strength reduction, immediate ALU, fused compare-branch/MUX, memory base+offset folding, int+FP DSP slice fusion, and backwards DCE. |
| `src/pnr.c` | ISA-parameterized Dual-Bank Linear-Scan allocator: pins integer & FP Flip-Flops with swap safety, coalesces single-use ALU destinations into Flip-Flops, and spills cross-call wires. |
| `src/bitstream_arm64.c` | Direct 32-bit AArch64 encoder with native `d8..d31`/`s8..s31` FP ops, exact-width loads/stores, `madd`/`fmadd`/`csel`/`fcsel`, and Darwin stack-varargs / Linux AAPCS64 FFI. |
| `src/bitstream_x64.c` | Direct SysV AMD64 encoder with `rbx, r12..r15` int Flip-Flops, leaf-core `xmm4..xmm11` FP Flip-Flops, `movapd` full-reg FP moves, `lea` shifted-adds, `cmovcc` MUX, conflict-free call staging, and `al = #xmm` varargs. |
| `src/bm_arm64.c` | Bare-metal ARM64 EL1 boot header (`"ARM\x64"`, EL1 FP/SIMD enable, PL011 UART0, PSCI shutdown). |
| `src/bm_x64.c` | Bare-metal x86-64 Multiboot1 ELF32 container with 32-bit → 64-bit Long Mode trampoline (1 GB 2 MB identity page tables, SSE enable, COM1 `0x3F8` serial, QEMU ACPI poweroff). |
| `src/verilog.c` | ISA-independent 2-process FSMD Verilog-2001 HLS RTL emitter (`always @(*)` + `always @(posedge clk)`). |
| `src/api.c` & `include/cfabric.h` | Embeddable C-ABI library interface (`libcfabric.dylib` / `.so`). |
| `src/main.c` | CLI driver, netlist/disasm dumper, and nanosecond telemetry. |

## 3. Dual-ISA Register Partitions

| Role | ARM64 (AAPCS64) | x86-64 (SysV AMD64) |
| :--- | :--- | :--- |
| Pinned Int Flip-Flops | `x19`–`x28` (10, callee-saved) | `rbx`, `r12`–`r15` (5, callee-saved) |
| Combinational Int Wires | `x9`–`x15` (7) | `rsi`, `rdi`, `r8`–`r11` (6) |
| Emitter Int Scratch | `x8`, `x16`, `x17` (`x18` untouched) | `rax`, `rcx`, `rdx` (hazard-free `idiv`/`shl cl`) |
| Pinned FP Flip-Flops | `d8`–`d15` (8, callee-saved) | `xmm4`–`xmm11` (8 in leaf cores; 0 in non-leaf) |
| Combinational FP Wires | `d16`–`d31` (16) | `xmm4`–`xmm15` (12; unused pins + `xmm12`–`xmm15` in leaf cores) |
| Emitter FP Scratch | `d0`–`d2` | `xmm0`–`xmm2` |
