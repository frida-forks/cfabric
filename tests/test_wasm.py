#!/usr/bin/env python3
"""CFabric WebAssembly backend smoke/differential tests.

Compiles a small C program to a freestanding .wasm module with `cfabric
--wasm`, validates it when wabt is available, runs it in Node, and checks
integer/array/struct/FP results against known values.

This is the scalar MVP: calls, loops, memory, address-taken locals and floats.
The bench kernels exercise the same path at a larger scale.
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CF = os.path.join(ROOT, "cfabric")

SOURCE = r"""
int add(int a, int b) { return a + b; }
int fib(int n) { if (n < 2) return n; return fib(n - 1) + fib(n - 2); }
typedef struct { int x, y; } Pair;
int arrays(void) {
    int a[5];
    for (int i = 0; i < 5; i++) a[i] = i * 2;
    int s = 0;
    for (int i = 0; i < 5; i++) s += a[i];
    return s;
}
int struct_test(void) { Pair p; p.x = 3; p.y = 4; return p.x * p.y; }
double fp(double x) { return x * x + 1.5; }
"""

NODE_RUNNER = r"""
const fs = require("fs");
(async () => {
  const bytes = fs.readFileSync(process.argv[2]);
  const inst = await WebAssembly.instantiate(new WebAssembly.Module(bytes), {});
  const e = inst.exports;
  const out = {
    add: e.add(2n, 3n).toString(),
    fib: e.fib(10n).toString(),
    arrays: e.arrays().toString(),
    struct_test: e.struct_test().toString(),
    fp: e.fp(2),
  };
  console.log(JSON.stringify(out));
})().catch((e) => { console.error(e.message); process.exit(1); });
"""


def main():
    print("\n=== CFabric WebAssembly backend (scalar MVP) ===")
    node = shutil.which("node")
    if not node:
        print("  [SKIP] node not found")
        return 0
    if not os.path.exists(CF):
        print("  [SKIP] cfabric binary not built")
        return 0

    fails = 0
    with tempfile.TemporaryDirectory() as td:
        src = os.path.join(td, "t.c")
        wasm = os.path.join(td, "t.wasm")
        runner = os.path.join(td, "run.js")
        with open(src, "w") as f:
            f.write(SOURCE)
        with open(runner, "w") as f:
            f.write(NODE_RUNNER)

        r = subprocess.run([CF, "--wasm", "-o", wasm, src],
                           capture_output=True, text=True, cwd=ROOT)
        if r.returncode != 0:
            print(f"  [FAIL] compile: {r.stderr.strip()[:200]}")
            return 1

        validate = shutil.which("wasm-validate")
        if validate:
            v = subprocess.run([validate, wasm], capture_output=True, text=True)
            if v.returncode != 0:
                print(f"  [FAIL] validate: {v.stderr.strip()[:200]}")
                fails += 1

        r = subprocess.run([node, runner, wasm], capture_output=True, text=True)
        if r.returncode != 0:
            print(f"  [FAIL] node: {r.stderr.strip()[:200]}")
            return 1
        got = json.loads(r.stdout)
        want = {"add": "5", "fib": "55", "arrays": "20", "struct_test": "12",
                "fp": 5.5}
        ok = got == want
        print(f"  [{'PASS' if ok else 'FAIL'}] wasm scalar: {got}")
        if not ok:
            print(f"         want: {want}")
            fails += 1

        # The module exports every defined core; the host can call them by name.
        mod = subprocess.run([node, "-e",
                              "const fs=require('fs');"
                              "WebAssembly.instantiate(fs.readFileSync(process.argv[1]),{}).then(i=>"
                              "console.log(Object.keys(i.instance.exports).join(',')))",
                              wasm], capture_output=True, text=True)
        exports = mod.stdout.strip()
        names_ok = all(n in exports for n in ("add", "fib", "arrays", "struct_test", "fp"))
        print(f"  [{'PASS' if names_ok else 'FAIL'}] exports: {exports}")
        if not names_ok:
            fails += 1

    if fails:
        print(f"\n{fails} wasm test(s) FAILED")
        return 1
    print("  all WebAssembly tests passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
