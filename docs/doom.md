# Can CFabric compile Doom?

Short answer: **not yet, but the frontend is not what stops it.** As of this
work, **78 of 80** of Doom's engine translation units compile to machine code
on ARM64/macOS. The remaining two both *define* variadic functions. What is
missing for a running game is separate compilation — a linker — not parsing.

Reproduce:

```sh
git clone --depth 1 https://github.com/ozkl/doomgeneric /tmp/doom
make doom-progress DOOM_SRC=/tmp/doom
```

`tools/doom_triage.py` wraps each TU as `#include "<tu>.c"` plus an empty
`main`, compiles it with `--emit-only` (code generation and extern resolution,
no execution) and buckets the result:

| Bucket | Meaning |
|---|---|
| `PASS` | compiles and is self-contained |
| `LINK` | compiles to code, but references a symbol another TU must provide |
| `ERROR` | the frontend rejects it; the verbatim first diagnostic is printed |

`LINK` counts as success here: the TU got through the frontend and both
backends, and what it needs is a linker.

## Measured

doomgeneric @ `SRC_DOOM` (82 `.c` files, 2 of which define `main`):

| | TUs |
|---|---|
| PASS | 19 |
| LINK | 59 |
| ERROR | 2 |
| **compiles** | **78 / 80 (98%)** |

The two residuals are `i_system.c` and `m_misc.c`, and both fail on the same
thing: they *define* variadic functions (`I_Error`, `M_snprintf`,
`M_vsnprintf`) and therefore call `va_start`. Declaring `...` already works
(extern calls have been variadic for a while, as have prototypes); reading a
`va_list` in the callee does not exist yet. That is M1 below.

Doom also needs a `doom1.wad` at runtime and a port, but those are not
compiler questions.

## What was missing (and is now implemented)

Each item below was a real rejection or a silent miscompile found by running the
triage tool, not by reading Doom:

| Construct | Where Doom uses it | Fix |
|---|---|---|
| `enum { false, true }` | `doomtype.h` | `true`/`false`/`NULL` lex as keywords; the enum parser now accepts them as names |
| Block-scope `enum { … };` with no declarator | `am_map.c` (`AM_clipMline`) | type-only local declaration |
| `register int i;` | `am_map.c` | storage-class keyword |
| `char *msg[] = { "…" }` | `dstrings.c`, `info.c`, `sounds.c` | string literals in global initializers (`OP_STR_ADDR` in `__cf_init_globals`) |
| `&array[i]` as a global initializer | `g_game.c`, `tables.c` | data-arena offset in the initializer (`OP_GLOB_ADDR`) |
| `sizeof("iddt")`, `sizeof(*tbl)` in a constant initializer | `am_map.c`, `m_config.c` | constant-context `sizeof` on literals, globals and dereferences |
| `char name[9]` field from a literal | `p_spec.c`, `p_switch.c`, `sounds.c` | string → char-array initializer for struct fields and rows |
| `char rows[3][8] = { "a", "b" }` | `d_main.c`, `m_menu.c` | string rows for char matrices (global and local) |
| Local `struct s x = { 1, {2,3} }` | `wi_stuff.c` | nested-brace initializers for local aggregates |
| `(p-1)->field = v`, `(x) \|= bit` | `p_maputl.c`, `am_map.c` | parenthesised lvalues as assignment targets |
| Multi-statement macro `DOOUTCODE` | `am_map.c` | the same fix: `(x) = 0;` is now an lvalue |
| Macro call spanning lines | `d_main.c` (`DEH_String`) | logical-line collection follows unbalanced parentheses |
| `\`-newline inside a string literal | `f_finale.c` | C99 line splicing |
| Macro bodies > 512 bytes | `d_englsh.h` (`E3TEXT`) | macro bodies live in a shared pool, no silent truncation |
| Block-scope `extern` prototype | `i_video.c` | registered as an extern, calls resolve |
| `extern` *variables* (`stdout`, `stderr`, `errno`) | `p_map.c`, `m_misc.c` | real extern-object support: address from `dlsym`, load at the object's type |

The last one is a genuine feature rather than a Doom patch: an `extern int x;`
used to reserve arena space and read zero. It now resolves the symbol and is a
proper lvalue, so `fprintf(stderr, …)` passes the host's `FILE *`.

Capacity constants were raised where Doom exceeded them — `MAX_INC_DEPTH` 4→12,
`MAX_MACROS` 512→4096, `MAX_ENUMS` 512→2048, `MAX_CORES` 512→1024,
`MAX_EXTERNS` 512→1024, `MAX_GLOB_INITS` 4096→65536 (Doom's sine tables are
12k entries), `MAX_STRUCT_FIELDS` 32→64. Only `MAX_TOKENS` matters for the
footprint and it did **not** need to grow: the heaviest Doom TU is 62k tokens
against a 131k cap. Node counts are also comfortable (3.3k for `v_video.c`
against 65,534).

## Why the remaining work is a linker, not a parser

Every `LINK` TU needs a symbol defined elsewhere. CFabric resolves externs with
`dlsym(RTLD_DEFAULT, …)`, so a cross-TU reference is a *runtime* miss, not a
link error — there is no way to combine two compiled TUs today. Doom is 80 such
TUs.

Amalgamating them into one file is not a shortcut: `clang` itself rejects the
80-file unity build (`anim_t` is defined differently in `p_*.c`), and the
whole-program caps (334k tokens, ~1M nodes) are far past the 16-bit wire-ID
ceiling by design.

So the sequence is:

- **M1 — varargs** (the last 2 TUs): `va_list` as a real type plus
  callee-side `va_start`/`va_arg`. `va_list` currently exists only as a
  declaration-time placeholder, so prototypes parse; using one is an error.
- **M2 — separate compilation + a static linker**: relocatable objects (calls,
  globals, string/FP literals, function pointers), a symbol table and a link
  step. This unblocks *any* program over ~60k tokens, not just Doom.
- **M3 — port**: doomgeneric's surface is six functions (`DG_Init`,
  `DG_DrawFrame`, `DG_SleepMs`, `DG_GetTicksMs`, `DG_GetKey`,
  `DG_SetWindowTitle`); TIGR is already in `examples/tigr` and opens a Cocoa
  window.

Doom is single-threaded and fixed-point, so `--parallel` does nothing for it
and there are no FP-rounding hazards.

## Debugging notes

- `CF_DUMP_PP=1 ./cfabric …` writes the preprocessed text exactly as tokenized
  to `/tmp/pp.txt`; compiler diagnostics report line numbers into that file.
  This is how the `E3TEXT` truncation and the line-spanning `DEH_String` call
  were found.
- `--emit-only` compiles and emits but does not run, which is what makes
  "compiles" observable without a `main` that works yet.
- The triage tool must not use the wasm backend as its oracle: wasm cannot
  represent extern function addresses (`OP_CORE_ADDR` with `aux == 1`), so it
  reports failures the native backend handles.
