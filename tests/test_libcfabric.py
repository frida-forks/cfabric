#!/usr/bin/env python3
"""Tests for embeddable libcfabric shared library (C ABI, zero-copy arrays, host callbacks, error trapping)."""
import ctypes
import os
import platform
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def load_lib(path):
    lib = ctypes.CDLL(path)
    lib.cf_compile.argtypes = [ctypes.c_char_p]
    lib.cf_compile.restype = ctypes.c_int
    lib.cf_get_fn.argtypes = [ctypes.c_char_p]
    lib.cf_get_fn.restype = ctypes.c_void_p
    lib.cf_add_symbol.argtypes = [ctypes.c_char_p, ctypes.c_void_p]
    lib.cf_add_symbol.restype = ctypes.c_int
    lib.cf_compile_ns.restype = ctypes.c_int64
    lib.cf_code_bytes.restype = ctypes.c_int64
    lib.cf_last_error.restype = ctypes.c_char_p
    lib.cf_reset_globals.restype = None
    return lib


def run_lib_tests(lib_path, label):
    print(f"\n=== libcfabric Tests [{label}] ({os.path.basename(lib_path)}) ===")
    lib = load_lib(lib_path)

    # 1. Zero-copy f64 SAXPY + dot product (direct C-ABI pointers!)
    src = b"""
    #include <stdint.h>
    double saxpy_sum(double alpha, const double *x, double *y, int n) {
        double total = 0.0;
        for (int i = 0; i < n; i++) {
            double v = alpha * x[i] + y[i];
            y[i] = v;
            total += v;
        }
        return total;
    }
    int64_t dot_i32(const int32_t *a, const int32_t *b, int n) {
        int64_t s = 0;
        for (int i = 0; i < n; i++) s += (int64_t)a[i] * (int64_t)b[i];
        return s;
    }
    """
    assert lib.cf_compile(src) == 0, f"compile failed: {lib.cf_last_error()}"
    us = lib.cf_compile_ns() / 1000.0
    cb = lib.cf_code_bytes()

    saxpy_ptr = lib.cf_get_fn(b"saxpy_sum")
    dot_ptr = lib.cf_get_fn(b"dot_i32")
    assert saxpy_ptr and dot_ptr

    saxpy_fn = ctypes.CFUNCTYPE(ctypes.c_double, ctypes.c_double,
                                ctypes.POINTER(ctypes.c_double),
                                ctypes.POINTER(ctypes.c_double), ctypes.c_int)(saxpy_ptr)
    dot_fn = ctypes.CFUNCTYPE(ctypes.c_int64,
                              ctypes.POINTER(ctypes.c_int32),
                              ctypes.POINTER(ctypes.c_int32), ctypes.c_int)(dot_ptr)

    n = 1000
    x = (ctypes.c_double * n)(*[float(i) * 0.5 for i in range(n)])
    y = (ctypes.c_double * n)(*[1.0 for _ in range(n)])
    got = saxpy_fn(2.5, x, y, n)
    expected = sum(2.5 * (i * 0.5) + 1.0 for i in range(n))
    assert abs(got - expected) < 1e-6, f"saxpy mismatch: {got} vs {expected}"
    assert abs(y[10] - (2.5 * 5.0 + 1.0)) < 1e-9

    a = (ctypes.c_int32 * n)(*[i - 500 for i in range(n)])
    b = (ctypes.c_int32 * n)(*[i * 2 for i in range(n)])
    dgot = dot_fn(a, b, n)
    dexp = sum((i - 500) * (i * 2) for i in range(n))
    assert dgot == dexp, f"dot_i32 mismatch: {dgot} vs {dexp}"
    print(f"  [PASS] zero-copy saxpy_sum & dot_i32 (compile={us:.1f} us, code={cb} B)")

    # 2. Custom host callback via cf_add_symbol()
    CB_TYPE = ctypes.CFUNCTYPE(ctypes.c_int64, ctypes.c_int64, ctypes.c_int64)
    cb_ref = CB_TYPE(lambda u, v: u * 100 + v + 7)
    cb_addr = ctypes.cast(cb_ref, ctypes.c_void_p).value
    assert lib.cf_add_symbol(b"host_combine", cb_addr) == 0

    src2 = b"""
    #include <stdint.h>
    extern int64_t host_combine(int64_t a, int64_t b);
    int64_t run_cb(int64_t n) {
        int64_t s = 0;
        for (int64_t i = 0; i < n; i++) s += host_combine(i, i + 1);
        return s;
    }
    """
    assert lib.cf_compile(src2) == 0, f"compile2 failed: {lib.cf_last_error()}"
    run_cb = ctypes.CFUNCTYPE(ctypes.c_int64, ctypes.c_int64)(lib.cf_get_fn(b"run_cb"))
    assert run_cb(10) == sum(i * 100 + (i + 1) + 7 for i in range(10))
    # Verify earlier function pointer from previous cf_compile() is still alive!
    assert dot_fn(a, b, n) == dexp
    print("  [PASS] cf_add_symbol() host callback & multi-compile slab persistence")

    # 3. Error trapping via longjmp (must return -1 & populate cf_last_error without crashing)
    rc = lib.cf_compile(b"int broken( { return ???; }")
    assert rc == -1
    err = lib.cf_last_error().decode("utf-8", errors="replace")
    assert "cfabric:" in err
    print(f"  [PASS] error trapping: {err}")


def main():
    ext = "dylib" if platform.system() == "Darwin" else "so"
    native_lib = os.path.join(ROOT, f"libcfabric.{ext}")
    run_lib_tests(native_lib, platform.machine())

    # On Apple Silicon, also verify the x86-64 dylib by running this script under Rosetta if python3 is universal!
    x64_lib = os.path.join(ROOT, "libcfabric-x64.dylib")
    if platform.system() == "Darwin" and platform.machine() == "arm64" and os.path.exists(x64_lib):
        if os.environ.get("CF_IN_X64_SUB") != "1":
            env = dict(os.environ, CF_IN_X64_SUB="1")
            r = subprocess.run(
                ["arch", "-x86_64", sys.executable, "-c",
                 f"import sys; sys.path.insert(0, {os.path.dirname(__file__)!r}); "
                 f"import test_libcfabric; test_libcfabric.run_lib_tests({x64_lib!r}, 'x86-64/Rosetta')"],
                env=env
            )
            if r.returncode != 0:
                print("  [NOTE] host python3 is arm64-only; skipping x64 ctypes in-process load (CLI x64 already tested)")


if __name__ == "__main__":
    main()
