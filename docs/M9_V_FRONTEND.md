# MicroV Frontend (`src/micro/micro_v.c`)

**MicroV** (`.v` / `--lang v` / `--lang vlang`) lowers a static numeric and FPGA-HLS subset of the V programming language (Vlang) to C99 and CFabric's netlist IR.

## Supported Subset
- `module main` / `import ...` (ignored)
- `//` and block comments
- `fn name(a int, b int) int { ... }` and `fn main() { ... }`
- `mut x := expr`, `x := expr`, `arr := [1, 2, 3]`
- `if cond { ... } else if cond { ... } else { ... }`
- `for i in a..b { ... }`, `for cond { ... }`, `for { ... }`, `break`, `continue`, `return`
- `println(expr)`

## Limitations
- No structs, interfaces, sum types, generics, `or` blocks, channels, or V stdlib.

## Verification
- `./cfabric tests/programs/micro_v_example.v` -> `385`, `6`
- `python3 tests/test_micro_conformance.py` -> `v_sum_sq`, `v_fib`, `v_gcd`, `v_popcount`, `v_bsearch` (60/60 native + Verilator)
