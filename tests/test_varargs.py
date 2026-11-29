#!/usr/bin/env python3
"""C99 varargs: user-defined variadic functions and forwarding a va_list.

Darwin/ARM64 passes variadic arguments on the stack in a contiguous area, so
`va_list` there is a plain pointer (sizeof == 8, as clang reports) and the
callee can walk it.  That is implemented: va_start/va_arg/va_end/va_copy plus
OP_VA_BASE, which materialises the first variadic argument.

The strongest check is not `va_arg` of a scalar but handing the va_list to the
host's own `vsnprintf` -- that only works if the representation is exactly the
platform's, so it is compared against a clang build of identical source.

Other targets deliberately reject variadic *definitions* with a clear message
(they are different ABIs: SysV va_list is a struct, RV64 is LP64D); the test
asserts they fail loudly rather than miscompiling.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CF = os.path.join(ROOT, "cfabric")

SRC = r"""
#include <stdio.h>
#include <string.h>
#include <stdarg.h>

static int sum(int n, ...) {
    va_list ap;
    va_start(ap, n);
    int s = 0;
    for (int i = 0; i < n; i++) s += va_arg(ap, int);
    va_end(ap);
    return s;
}

static double dsum(int n, ...) {
    va_list ap;
    va_start(ap, n);
    double s = 0;
    for (int i = 0; i < n; i++) s += va_arg(ap, double);
    va_end(ap);
    return s;
}

/* mix integer, pointer and double varargs in one list: the layout must be the
 * platform's (8 bytes per slot), not something we invented */
static int describe(char *out, int cap, int n, ...) {
    va_list ap, copy;
    va_start(ap, n);
    va_copy(copy, ap);
    const char *tag = va_arg(ap, const char *);
    double d = va_arg(ap, double);
    int k = va_arg(ap, int);
    long long big = va_arg(ap, long long);
    int out_n = snprintf(out, (size_t)cap, "%s|%.2f|%d|%lld|%d", tag, d, k, big, sum(2, 3, 4));
    /* the copy still points at the start */
    int first = (int)strlen(va_arg(copy, const char *));
    va_end(ap);
    va_end(copy);
    return out_n + first;
}

/* Doom's shape exactly: a variadic wrapper forwards its va_list to a
 * non-variadic helper that takes one, which forwards to the host. */
static int my_vsnprintf(char *buf, int cap, const char *f, va_list args) {
    return vsnprintf(buf, (size_t)cap, f, args);
}

static int vfmt(char *buf, int cap, const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    int r = my_vsnprintf(buf, cap, f, ap);
    va_end(ap);
    return r;
}

int main(void) {
    char line[128];
    char fmt[64];
    printf("%d\n", sum(5, 1, 2, 3, 4, 5));
    printf("%.3f\n", dsum(4, 0.5, 1.25, 2.0, 3.0));
    printf("%d\n", describe(line, sizeof(line), 4, "tag", 2.5, 7, 1234567890123LL));
    printf("%s\n", line);
    vfmt(fmt, sizeof(fmt), "<%s:%d:%c>", "id", 99, 'z');
    printf("%s\n", fmt);
    return 0;
}
"""


def run(cmd, timeout=120):
    return subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)


def main():
    print("\n=== C99 varargs (va_list ABI) ===")
    if sys.platform != "darwin" or os.uname().machine != "arm64":
        print("  skipped: the va_list implementation is Darwin/ARM64 only")
        return 0

    clang = shutil.which("clang") or shutil.which("cc")
    with tempfile.TemporaryDirectory() as td:
        src = os.path.join(td, "va.c")
        with open(src, "w") as f:
            f.write(SRC)

        ours = run([CF, src])
        if ours.returncode != 0:
            print("  [FAIL] cfabric: %s" % (ours.stderr or ours.stdout).strip()[:300])
            return 1

        ref = os.path.join(td, "ref")
        built = run([clang, "-w", "-o", ref, src])
        if built.returncode != 0:
            print("  [FAIL] clang could not build the reference")
            return 1
        want = run([ref])

        if ours.stdout != want.stdout:
            print("  [FAIL] output differs from clang")
            print("    cfabric: %r" % ours.stdout)
            print("    clang:   %r" % want.stdout)
            return 1
        print("  [PASS] variadic functions match clang byte for byte")

        # Other targets must reject the construct loudly, never miscompile it.
        for arch in ("x64", "rv64"):
            cmd = [CF, "--arch=" + arch, "--emit-only", src] if arch == "rv64" else \
                  [os.path.join(ROOT, "cfabric-x64"), src]
            if arch == "x64" and not os.path.exists(cmd[0]):
                continue
            r = run(cmd)
            msg = (r.stderr or "") + (r.stdout or "")
            if r.returncode == 0 or "variadic" not in msg:
                print("  [FAIL] %s did not reject varargs clearly: rc=%d %s"
                      % (arch, r.returncode, msg.strip()[:160]))
                return 1
            print("  [PASS] %s rejects variadic definitions with a clear message" % arch)
    return 0


if __name__ == "__main__":
    sys.exit(main())
