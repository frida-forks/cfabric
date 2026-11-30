# Changelog

All notable changes to CFabric are recorded here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and the project uses
[Semantic Versioning](https://semver.org/).

## [1.0.0] - 2026-11-30

First public release.

### Added

- Quad-target C99 compiler and in-process JIT for ARM64, x86-64, RV64
  (RV64IMAFD with optional `--zbb`) and wasm32, in one zero-dependency binary.
- FPGA-HLS style pipeline with a flat 16-byte netlist, zero `malloc` in the
  compiler, static capacity limits and clear diagnostics.
- Optimizer, exact-CFG interval-coloring PnR, and target backends with
  branchless MUX, DSP fusion, SIMD auto-vectorization, LICM and DCE.
- Verilog-2001 RTL emitter (`--verilog`), bare-metal kernels for ARM64 EL1,
  x86-64 Long Mode and RV64 M-Mode (`--bare-metal`).
- Automatic loop parallelization (`--parallel`) on hosted ARM64 and x86-64, and
  spatial unroll for RTL.
- Embeddable `libcfabric` C ABI, virtual libc headers backed by `dlsym`, and
  `--link` multi-translation-unit mode.
- Differential test suite: 27 programs against `clang -O2` on the host and
  Wasm, a 24-kernel RV64 bare-metal suite under QEMU, 13 blargg Game Boy ROMs,
  dmg-acid2, and a random fuzzer.
- TIGR rasteriser, Graham's 1987 Juggler raytracer, Game Boy (native, Wasm and
  browser) and Doom (82 translation units) demos.
- `make test-portable` for Linux/CI and a Linux portability gate in CI
  (clang `-Werror` build, native + Wasm differential, gcc smoke build).
- `make install` with `PREFIX`/`DESTDIR` and a `cfabric.pc` pkg-config file.
- `--version`.

### Fixed

- x86-64 `OP_MUX_CMP_IMM` lost the true value when it and the destination were
  both assigned RAX (a spilled constant), so `n < 252 ? 3 : 0` could always
  produce 0. This skipped every Game Boy scanline render on x86-64; the state
  hash still matched because the framebuffer is not hashed. Regression:
  `tests/programs/27_mux_cmp_imm_alias.c`.
- x86-64 prologue parameter marshalling copied incoming arguments in order into
  PnR-assigned registers, so a destination could clobber a later parameter still
  in its SysV argument register (`path` in rdi overwrote `ny` in r8, giving the
  Juggler camera a garbage vertical resolution). Integer parameters are now
  staged before they are moved; the Game Boy and Juggler suites run in
  `make test-portable`.

### Known limitations

- The full `make test` matrix is macOS-only; Linux runs `make test-portable`.
- Windows is not a supported build host.
- RV64 bare-metal multi-hart parallelism is scaffolding only (region path
  livelocks); `--parallel` is gated off there.
- The supported C subset is documented in the README; bitfields, VLAs,
  compound literals, `__VA_ARGS__` and inline assembly are out of scope.
