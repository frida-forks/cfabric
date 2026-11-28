/* ============================================================================
 * CFabric — Embeddable Dual-ISA (ARM64 & x86-64) C99 Micro-JIT Header
 * Link with: -L. -lcfabric  (macOS: libcfabric.dylib, Linux: libcfabric.so)
 * ============================================================================ */
#ifndef CFABRIC_H
#define CFABRIC_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Compile C99 source directly into live executable JIT memory.
 * Previously compiled function pointers remain valid across calls.
 * Returns 0 on success, -1 on error (inspect cf_last_error()). */
int cf_compile(const char *c_src);

/* Look up a compiled C function by name and return a native C-ABI function
 * pointer (zero wrapper overhead: AAPCS64 on ARM64, SysV AMD64 on x86-64).
 * Returns NULL if not found. */
void *cf_get_fn(const char *name);

/* Register a host C/C++/Rust function or data symbol so JIT-compiled C code
 * can call it via `extern` declarations (checked before dlsym fallback).
 * Returns 0 on success, -1 if table is full. */
int cf_add_symbol(const char *name, void *addr);

/* Nanoseconds spent compiling the last cf_compile() call. */
int64_t cf_compile_ns(void);

/* Machine-code bytes emitted by the last cf_compile() call. */
int64_t cf_code_bytes(void);

/* NUL-terminated diagnostic string from the last failed cf_compile() call. */
const char *cf_last_error(void);

/* Zero-reset the 16 MB static global/data arena between independent runs. */
void cf_reset_globals(void);

#ifdef __cplusplus
}
#endif

#endif /* CFABRIC_H */
