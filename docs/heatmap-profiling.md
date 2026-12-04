# Heat Maps & Profile-Guided Optimization (PGO)

CFabric computes per-component and per-wire **execution heat** directly on its flat FPGA circuit netlist (`g_cf_node_heat[]`). The same heat model drives:

1. **Compiler diagnostics** (`--heatmap` and `--netlist` `heat=` / `cost=` annotations)
2. **Thermal circuit visualizations** (`tools/netlist_graph.py` and `tools/netlist_svg.py`)
3. **Heat-guided optimizations** (inlining in `src/opt.c` and Flip-Flop register pinning in `src/pnr.c`)
4. **Dynamic Profile-Guided Optimization** (`--profile-gen` / `--profile-use` on ARM64)

---

## 1. Quick Start: Static Heat Map

Run `--heatmap` on any C source file to print a per-IP-core summary table without executing the program:

```bash
./cfabric --heatmap --emit-only examples/sudoku_dlx.c
```

Each row reports:

| Column | Meaning |
|---|---|
| `IP Core` | C function (synthesized IP core) |
| `Nodes` | Post-DCE live netlist nodes |
| `MaxHeat` | Peak execution heat inside the core (`10^loop_depth` statically, or real iteration count under `--profile-use`) |
| `CritCost` | Latency-weighted cycle estimate: $\sum (\text{heat} \times \text{op\_latency})$ |
| `HotSpills` | Spilled nodes at `heat >= 10` (register-allocation bottlenecks) |
| `HotCalls` | Un-inlined function calls at `heat >= 10` |
| `RegPressure` | Pinned Flip-Flops vs ISA callee-saved budget (`int/budget_i fp/budget_f`) |

### Latency Weights (`CritCost`)
`cf_op_latency()` weights each netlist opcode by approximate hardware cycle cost so expensive operations stand out from 1-cycle ALU ops:
- `FDIV`, `FSQRT`: **14**
- `SDIV`, `UDIV`, `SMOD`, `UMOD`: **10**
- `CORE_CALL`, `EXTERN_CALL`, `CALL_IND`: **6**
- `MEM_LD`, `MEM_ST`, `VLOAD`, `VSTORE`: **4**
- `MUL`, `FMUL`, `FADD`, `FSUB`, `DSP_*`, `VMUL`, `VFMA`: **3**
- `LABEL`, `NOP`, `CONST`, `ARG`: **0**
- All other ALU/branch ops: **1**

---

## 2. Dynamic PGO Profiling (`--profile-gen` / `--profile-use`)

Static `10^d` heat cannot distinguish a 3-iteration loop from a 200,000-iteration loop. Dynamic PGO instruments every core entry and loop header on ARM64 with a lightweight 4-instruction counter bump and writes real execution counts to a plain-text `.cfprof` file.

### Step 1: Generate a profile
```bash
./cfabric --profile-gen=/tmp/sudoku.cfprof examples/sudoku_dlx.c
```

The generated `/tmp/sudoku.cfprof` file is human-readable:
```text
# CFabric PGO profile v1
CORE propagate_grid 1181
LBL propagate_grid 0 2003
LBL propagate_grid 1 162243
LBL propagate_grid 2 485760
LBL propagate_grid 12 486045
```

### Step 2: Compile or inspect with real PGO heat
```bash
# Inspect the real PGO heat map
./cfabric --profile-use=/tmp/sudoku.cfprof --heatmap --emit-only examples/sudoku_dlx.c

# Run with PGO-guided inlining and Flip-Flop register pinning
./cfabric --profile-use=/tmp/sudoku.cfprof examples/sudoku_dlx.c
```

Example output on `examples/sudoku_dlx.c`:
```text
=== CFabric Component & Wire Heat Map ===
IP Core                    | Nodes | MaxHeat |   CritCost | HotSpills | HotCalls | RegPressure
-------------------------------------------------------------------------------------------------
propagate_grid             |   328 |  486045 |  154409001 |         0 |        1 | 10/10i 0/8f
dlx_search                 |   337 |  198207 |    7228073 |         0 |        1 | 9/10i 0/8f
run_digit_forcing_chains   |   301 |   23409 |    2499924 |         0 |        4 | 10/10i 0/8f
assign_in                  |   111 |   12545 |    1482819 |         0 |        0 | 0/10i 0/8f
dlx_cover                  |    57 |   15651 |     942624 |         0 |        0 | 1/10i 0/8f
```

With real PGO data, `CritCost` immediately identifies that `propagate_grid` accounts for ~92% of total cycles (`154.4M`) and is at `10/10i` register saturation — whereas static `10^d` heat previously ranked `run_digit_forcing_chains` higher due to deeper nesting.

---

## 3. Per-Wire Netlist Annotations

Combining `--heatmap` and `--netlist` annotates every live wire with its `heat=<N>` and latency-weighted `cost=<N>`:

```bash
./cfabric --profile-use=/tmp/sudoku.cfprof --heatmap --netlist --emit-only examples/sudoku_dlx.c 2> /tmp/sudoku_heat.ir
```

```text
  w16843 LABEL         in=(-,-,-) reg=-     L314 heat=485760 cost=0
  w16846 MEM_LD        in=(16845,16844,-) reg=x21   heat=485760 cost=1943040
  w16848 MEM_LD        in=(16847,16846,-) reg=x24   heat=485760 cost=1943040
  w16850 AND           in=(16848,16849,-) reg=x9    heat=485760 cost=485760
```

---

## 4. Thermal Circuit Visualizations (SVG)

Both netlist visualization tools automatically detect `heat=<N>` annotations and switch to a 5-band thermal palette:

| Heat | Color | Meaning |
|---|---|---|
| `1` | Blue (`#3B82F6`) | Cold (executed once / setup) |
| `10` | Green (`#10B981`) | Warm (1-deep loop or few calls) |
| `100` | Amber (`#F59E0B`) | Moderate hot path |
| `1,000` | Orange (`#F97316`) | Hot inner loop |
| `10,000+` | Red (`#EF4444`) | Critical hotspot |

### Single-Core Circuit & Wire Heat Map (`tools/netlist_graph.py`)
Draws every node (`w0..wN`) and directed operand wire for a specific function, with node fill/border and wire stroke width/opacity scaled by heat:

```bash
python3 tools/netlist_graph.py \
  --dump /tmp/sudoku_heat.ir \
  --label sudoku_dlx.c \
  --core propagate_grid \
  --core-svg /tmp/propagate_grid_heat.svg \
  --poster /tmp/sudoku_poster_heat.svg
```

### Summary Dashboard (`tools/netlist_svg.py`)
Draws the opcode-kind mosaic (left border = peak heat per opcode), RTL role breakdown, and IP core bars colored by peak heat:

```bash
python3 tools/netlist_svg.py --dump /tmp/sudoku_heat.ir -o /tmp/sudoku_summary_heat.svg
```

---

## 5. How the Compiler Uses Heat Automatically

Even without passing `--heatmap`, `cf_compute_core_heat()` runs inside the optimization and PnR pipeline:

- **Heat-guided inlining (`src/opt.c`)**: Hot call sites (`heat >= 10` / `>= 100`) unlock higher leaf-callee size budgets and relaxed ARM64 register-pressure caps (since leaf callees' short, call-free locals color into caller-saved `x12..x15`), while cold call sites stay compact.
- **Heat-weighted Flip-Flop pinning (`src/pnr.c`)**: Each local variable slot's priority weight is the sum of `g_cf_node_heat[i]` across its reads and writes, ensuring the hottest loop-carried variables win pinned hardware registers before cooler locals spill.
