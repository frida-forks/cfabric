# Contributing to CFabric

Thanks for taking a look. CFabric is a small, deliberately zero-dependency
codebase; the most useful contributions are bug reports with a reduced C input
and fixes that come with a differential test.

## Before you start

- **Build:** a C99 compiler and `make`. The default build uses `cc`.
- **Warning gate:** `clang` (`make CC=clang check`).
- **Tests:** Python 3, and `clang` as the differential oracle.
- **Optional suites:** `qemu-system-riscv64` (RV64 bare-metal), Verilator
  (RTL lint), Node.js (Wasm), SDL2 (the TIGR window), Chromium (Game Boy web).
  Missing optional tools are reported as skips, not failures.

## Build and test

```sh
make                      # cfabric + libcfabric.so (or .dylib)
make CC=clang check       # rebuild clean with -Werror

# Linux / CI subset (native differential + portable suites):
make test-portable

# Full macOS matrix (TIGR/Juggler Cocoa hosts, --link, va_list, Rosetta x64,
# QEMU, Verilator, Game Boy, Wasm, fuzz):
make test
```

A change is ready when `make CC=clang check` is clean and the relevant suite
passes. If you touched code generation, also run the differential suite:

```sh
python3 tests/run_tests.py
python3 tests/run_tests.py --wasm
```

## What makes a good change

- **Show the failure first.** A miscompile should come with the smallest C file
  that reproduces it and the clang-compiled result it should match.
- **Prefer a differential test.** `tests/programs/` is diffed against
  `clang -O2`; new language features usually belong there.
- **Keep the design constraints.** C99, no new runtime dependencies, no
  `malloc` in the compiler pipeline (static tables in `g_cf`), one binary for
  every target.
- **Diagnose, don't truncate.** Capacity limits should produce a clear
  `cf_die()` message, not silent wrong code.
- **Keep platforms honest.** Linux paths are exercised by CI; if something is
  macOS-only, make it skip cleanly rather than fail.

## Style

The codebase is warning-clean under `-Wall -Wextra -Werror` with clang. Match
the surrounding style: C99 declarations, `static` helpers, explicit bounds, and
comments that explain *why* a non-obvious guard exists. Avoid drive-by
reformatting; keep diffs reviewable.

Commit messages use a short subsystem prefix and a sentence describing the
failure fixed, for example:

```
synth: struct-valued ternary no longer crashes the compiler
ci: run the parallel gate on Linux too
```

## Third-party code and licensing

Contributions are accepted under the repository's MIT license. Vendored code
must have a compatible license and an attribution note (see
`examples/tigr/README.md`, `examples/juggler/README.md` and
`examples/gameboy/roms/README.md`). Do **not** vendor ROMs, game data or other
artifacts whose license is unclear.

## Reporting bugs

Use the issue template and include:

- the command you ran and the C source (or a reduced version),
- expected vs actual output,
- `cfabric --version`, `uname -a`, host architecture,
- the target (`--arch=...`) and any flags such as `--parallel` or `--verilog`.

Security-sensitive reports should follow [`SECURITY.md`](SECURITY.md) instead of
opening a public issue.
