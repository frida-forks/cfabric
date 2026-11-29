#!/usr/bin/env python3
"""--parallel correctness gate.

Automatic thread parallelization is a pure optimization, so every test here is
differential: a parallelized build must produce byte-identical output to the
serial build, deterministically, and loops that cannot be parallelized safely
must be rejected with a diagnostic rather than silently raced.
"""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CF = os.path.join(ROOT, "cfabric")

fails = 0


def run(args, timeout=120):
    return subprocess.run([CF] + args, capture_output=True, text=True, timeout=timeout)


def check(name, cond, detail=""):
    global fails
    if cond:
        print(f"  [PASS] {name}")
    else:
        print(f"  [FAIL] {name}{(': ' + detail) if detail else ''}")
        fails += 1


def main():
    print("\n=== Automatic parallelization (--parallel) ===")
    if not os.path.exists(CF):
        print(f"  [FAIL] missing {CF}")
        return 1

    # 1. Byte-identical output on every shipped example.
    examples = ["raytracer.c", "sort_merge.c", "sort_quick.c", "sudoku.c", "sudoku_dlx.c"]
    for ex in examples:
        path = os.path.join(ROOT, "examples", ex)
        serial = run([path])
        par = run(["--parallel", path])
        ok = (serial.returncode == par.returncode == 0 and
              serial.stdout == par.stdout)
        check(f"{ex}: serial == --parallel", ok,
              f"serial_rc={serial.returncode} par_rc={par.returncode}")

    # 2. Determinism: the reduction fold order is fixed by chunk index.
    ray = os.path.join(ROOT, "examples", "raytracer.c")
    outs = {run(["--parallel", ray]).stdout for _ in range(5)}
    check("raytracer: 5 runs produce 1 distinct output", len(outs) == 1,
          f"{len(outs)} distinct")

    # 3. --parallel=1 must behave exactly like the serial build (outlining only).
    serial = run([ray]).stdout
    one = run(["--parallel=1", ray]).stdout
    check("raytracer: --parallel=1 == serial (outlining is transparent)", serial == one)

    # 4. Unsafe loops are rejected loudly, never raced.
    cases = {
        "global store": (
            "static long g;\n"
            "int main(void){ int N=2000; for(int y=0;y<N;y++){ for(int x=0;x<100;x++) g += (y+x)&7; }"
            " printf(\"%ld\\n\", g); return 0; }\n",
            "stores to global memory"),
        "printf in loop": (
            "#include <stdio.h>\n"
            "int main(void){ int N=500; for(int y=0;y<N;y++){ for(int x=0;x<100;x++){ if(x==7) printf(\".\"); } }"
            " return 0; }\n",
            "impure extern 'printf'"),
        "impure callee": (
            "#include <stdio.h>\n"
            "static int g_hits;\n"
            "static int bump(int v){ g_hits++; return v+1; }\n"
            "int main(void){ int N=500; long acc=0; for(int y=0;y<N;y++){ for(int x=0;x<100;x++) acc += bump(x); }"
            " printf(\"%ld %d\\n\", acc, g_hits); return 0; }\n",
            "writes shared state"),
    }
    for name, (src, needle) in cases.items():
        with tempfile.NamedTemporaryFile("w", suffix=".c", delete=False) as f:
            f.write(src)
            path = f.name
        try:
            r = run(["--parallel", path])
            got = (r.stderr + r.stdout)
            check(f"rejects {name}", r.returncode != 0 and needle in got,
                  got.strip().splitlines()[-1] if got.strip() else "no diagnostic")
        finally:
            os.unlink(path)

    # 5. The same unsafe programs still compile and run correctly without the flag.
    with tempfile.NamedTemporaryFile("w", suffix=".c", delete=False) as f:
        f.write("#include <stdio.h>\nstatic long g;\n"
                "int main(void){ int N=2000; for(int y=0;y<N;y++){ for(int x=0;x<100;x++) g += (y+x)&7; }"
                " printf(\"%ld\\n\", g); return 0; }\n")
        path = f.name
    try:
        r = run([path])
        check("unsafe loop still compiles serially", r.returncode == 0 and r.stdout.strip() != "")
    finally:
        os.unlink(path)

    print(f"\n{'all parallel tests passed' if fails == 0 else f'{fails} failure(s)'}")
    return 0 if fails == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
