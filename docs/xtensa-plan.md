# ESP32 / ESP32-S2 / ESP32-S3 (Xtensa LX6/LX7) Backend — Plan & Progress

**Goal:** a CFabric target for the Xtensa ESP32 family, emitted as firmware
(AOT), usable both as a bare-metal image and as ESP-IDF-linkable objects.
Scope confirmed with the maintainer: **ESP32/S3 first**, **firmware**, **both
delivery modes**, **both milestones** (QEMU-bootable ELF + real IDF object).

> Status: **M0–M2 complete.** The 32-bit data model and `ARCH_XTENSA` plumbing
> are in, the core instruction encoder is validated byte-for-byte against
> `xtensa-esp-elf-as` (`make test-xtensa-enc`, 65/65), and the call0 PnR
> partition is wired. The emitter (`bitstream_xtensa.c`) and the ELF32 writer
> are the next milestone; `--arch=xtensa` is not user-selectable until they land.

---

## 1. Why Xtensa is a from-scratch backend

Unlike RV32 (which could fork `bitstream_rv64.c`), Xtensa shares no encoding with
any existing backend. It also differs from the LP64 targets in ways that reach the
front end:

| Property | ESP32/S2/S3 |
| :--- | :--- |
| Data model | **ILP32** — 4-byte pointers, `long`, `size_t`, `ptrdiff_t` |
| `char` | **unsigned** (`__CHAR_UNSIGNED__`) |
| Endianness | little (`__XTENSA_EL__`) |
| Instructions | 24-bit base + optional 16-bit density (not emitted yet) |
| Registers | 16 `a0..a15`; **no hardwired zero**, no condition codes |
| Comparisons | no `eq`/`lt` result instructions — lower through branches |
| ABI | **call0** first (simple), **windowed** later for ESP-IDF |
| FPU | none on ESP32/S2/S3 → `float`/`double` need soft-float |
| 64-bit ints | no 64-bit registers → pairs or soft helpers (not yet) |

Validated compiler macros (`xtensa-esp-elf-gcc -mabi=call0 -dM -E`):
`__SIZEOF_POINTER__ 4`, `__SIZEOF_LONG__ 4`, `__SIZEOF_SIZE_T__ 4`,
`__SIZEOF_WCHAR_T__ 2`, `__SIZEOF_LONG_LONG__ 8`, `__xtensa__`,
`__XTENSA__`, `__XTENSA_EL__`, `__XTENSA_CALL0_ABI__`, `__CHAR_UNSIGNED__`.

### call0 ABI (from GCC output)

- `a0` return address (save it in a non-leaf frame)
- `a1` stack pointer
- `a2..a7` integer arguments; `a2` returns the value
- `a12..a15` callee-saved
- `a2..a11` caller-saved
- arguments 7+ at `[sp + 0]`, `[sp + 4]`, … (caller reserves the outgoing area)
- 16-byte stack alignment at a call

## 2. Encoding model (validated)

`src/xtensa_enc.c` / `src/xtensa_enc.h` encode the core integer ISA. Every helper
is checked against the official assembler by `tests/test_xtensa_enc.py`; the
probe prints `"<asm>\t<word>"` and the test assembles the same text with
`xtensa-esp-elf-as --no-transform` and compares words.

Key layouts (all confirmed against real bytes):

- **RRR**: `(op8 << 16) | (r << 12) | (s << 8) | (t << 4)`
  (`add`=0x80, `sub`=0xC0, `and`=0x10, `or`=0x20, `xor`=0x30, `mull`=0x82,
  `quos`=0xD2, `quou`=0xC2, `rems`=0xF2, `remu`=0xE2, `min`=0x43, `max`=0x53)
- **ADDI**: `(imm8 << 16) | (0xC << 12) | (s << 8) | (dest << 4) | 2`
- **MOVI**: 12-bit signed, high nibble at bits 8..11
- **Loads/stores**: `(imm/scale << 16) | (op_hi << 12) | (base << 8) | (dest << 4) | 2`
  (`l32i`=0x2, `s32i`=0x6, `l8ui`=0x0, `s8i`=0x4, `l16ui`=0x1, `l16si`=0x9, `s16i`=0x5)
- **Branches (two-reg)**: `disp8` at bits 16..23, relative to `pc + 4`
- **BEQZ/BNEZ**: `disp12` at bits 12..23 (wider than the two-register forms)
- **J**: `imm18` in 4-byte units at bits 8..25; **CALL0**: `imm18` in bytes at bits 4..21
- **L32R**: `(imm16 << 8) | (dest << 4) | 1`, target `((pc+3)&~3) + (imm16<<2)`
- **SRL/SRA** encode the source in the `t` field (bits 4..7), unlike **SLL**
  (bits 8..11) — this was one of two real errors the oracle caught.
- Shifts: `SSL`/`SSR`/`SSAI` write SAR, then `SLL`/`SRL`/`SRA`.

## 3. Target plumbing (done)

- `src/cfabric_ir.h`: `ARCH_XTENSA = 7`, plus `cf_target_ilp32()`, `cf_ptr_size()`,
  `cf_long_size()`, `cf_char_is_unsigned()` as the single source of truth.
- `src/c_decl.c`: pointer size/alignment use `cf_ptr_size()`; `long` is 32-bit on
  ILP32 (only `long long` is 64-bit); plain `char` is unsigned; `size_t`,
  `ssize_t`, `intptr_t`, `uintptr_t`, `ptrdiff_t`, `wchar_t` remap to 32/16-bit.
- `src/c_lexer.c`: ILP32 `__SIZE_TYPE__`/`__PTRDIFF_TYPE__`/…, no `__LP64__`,
  `__xtensa__`/`__XTENSA__`/`__XTENSA_EL__`/`__XTENSA_CALL0_ABI__`,
  `__CHAR_UNSIGNED__`, and the `__SIZEOF_*` set.

Existing LP64 targets are unaffected (`make golden-check` 239/239 identical).

## 4. Next milestones

### M2 — PnR partition (call0) — **done**

Allocation now selected for `ARCH_XTENSA` in `src/pnr.c`:

- **PIN** (survives calls): `a12..a15` (4)
- **COMB** (caller-saved): `a8..a11` (4)
- **Reserved**: `a0` return, `a1` sp, `a2..a7` args / emitter scratch
- FP/vector slots spill until the soft-float milestone
- inlining/LICM budgets and the SIMD and if-conversion gates in `src/opt.c`
  and `src/c_synth.c` now treat Xtensa like a small-register, no-SIMD target

### M3 — emitter (`src/bitstream_xtensa.c`) — next

Port the RV64 lowering structure (it is already ISA-independent above the
register names):

- prologue: `addi a1,a1,-frame; s32i a0,a1,frame-4; save used a12..a15`
- epilogue: restore, `addi a1,a1,frame`, `ret`
- literals/globals: `l32r` from a pool placed before `.text` (±128 KB reach)
- calls: stage args in `a2..a7`, extras at `[sp+0..]`, `call0`
- comparisons: `OP_BR_CMP` → `beq/bne/blt/bge/bltu/bgeu`; `OP_CMP` (0/1) →
  branch + `movi`
- shifts: `ssai`/`ssl`/`ssr` + `sll`/`srl`/`sra`
- `OP_MUL`/`DIV`/`REM` → `mull`/`quos`/`quou`/`rems`/`remu`
- reject `i64`, `float`, varargs, vectors and atomics with a clear diagnostic
  until their milestones land (soft-float, register pairs, windowed ABI)

### M4 — ELF32 writer + QEMU harness (`src/bm_xtensa.c`)

- ELF32 little-endian, `EM_XTENSA` (94), 2 PT_LOAD segments
- `qemu-system-xtensa -M sim -kernel x.elf -semihosting`: the `sim` machine
  loads an ELF and `simcall` (`0x005100`) is QEMU's semihosting hook; use it for
  `write`/`exit` in the first differential harness
- the ESP32's real flash/XIP map is **not** used by the first ELF; that comes
  with the IDF object in M5

### M5 — ESP-IDF integration

- emit **windowed-ABI** functions (`entry a1,N`, `call8/callx8`, `retw`) for IDF
- ELF32 relocatable objects (`EM_XTENSA`, `e_flags` ILP32) + relocations
  (`R_XTENSA_SLOT0_OP`, `R_XTENSA_32`, literal-section relocations) so IDF's
  linker can consume them
- match IDF's newlib headers, `__global_pointer$`/`gp` assumptions, and TLS
- flash image path: ESP-IDF app + partition table via `esptool`/`espflash`

## 5. Verification strategy

1. **Encoder**: `make test-xtensa-enc` — every instruction vs the Espressif
   assembler (currently 65/65).
2. **Execution**: `qemu-system-xtensa -M sim` + `simcall` for integer kernels;
   `-M virt` (dc232b) for a second microarchitecture check.
3. **ABI**: link a mixed C program against `xtensa-esp-elf-gcc` output under
   call0 and, later, IDF.
4. **Real silicon**: ESP32/S3 board via `espflash`, once M4/M5 land; the
   Espressif QEMU fork (`esp32`/`esp32c3` machines) can fill the gap.

## 6. Known constraints / later work

- **No FPU** on ESP32/S2/S3: `float`/`double` need soft-float callbacks.
- **No 64-bit registers**: `int64_t`/`uint64_t` need register pairs or helpers.
- **No density instructions yet**: fixed 24-bit stream simplifies branches and
  fixups; add `.n` forms later for code size.
- **Windowed ABI** is required for ESP-IDF; call0 is the bare-metal bootstrap.
- **Atomics**: LX6 has `S32C1I`; implement `OP_ATOMIC_*` after the integer core.
- **ESP32 vs ESP32-S3**: same LX6/LX7 integer core for this subset; S3 adds
  vector instructions, out of scope until the base target works.
