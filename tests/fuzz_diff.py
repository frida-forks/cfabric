#!/usr/bin/env python3
"""Random differential fuzzing: CFabric vs clang on generated C.

    python3 tests/fuzz_diff.py [--cases N] [--seed S]
                               [--targets native,wasm,x64] [--keep DIR]

Each case is a deterministic, UB-free program built from random nested loops,
if/else chains, unsigned 8/16/32/64-bit arithmetic, casts, threshold
comparisons, structs (including by-value parameters/returns), bit-fields,
pointers into a fixed array, switch dispatch, and block-scoped
tags/typedefs/enumerators. The checksum printed by `main` must match a clang
-O1 build of the same source for every target.

Targets:
  native  ./cfabric <src>                       (host JIT)
  x64     arch -x86_64 ./cfabric-x64 <src>      (macOS/Rosetta)
  wasm    ./cfabric --wasm -o x.wasm <src> then node bench/wasm_run_program.js
"""
import argparse
import os
import random
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CF = os.path.join(ROOT, "cfabric")
RUNNER = os.path.join(ROOT, "bench", "wasm_run_program.js")

PRELUDE = """#include <stdint.h>
#include <stdio.h>

"""

POSTLUDE = """
int main(void) {
    printf("%llu\\n", (unsigned long long)k());
    return 0;
}
"""

THRESHOLDS = ["0x7Fu", "0x80u", "0x7FFFu", "0x8000u", "0xA000u", "0xC000u",
              "0xFE00u", "0xFFFEu", "0xFFFFu", "0x7FFFFFFFu", "0x80000000u",
              "0xC0000000u", "0xFFFFFFFFu"]
TYPES = ["uint8_t", "uint16_t", "uint32_t", "uint64_t", "int32_t", "int64_t"]


class Gen:
    def __init__(self, rng):
        self.rng = rng
        self.n = 0

    def name(self, prefix):
        self.n += 1
        return f"{prefix}{self.n}"

    def expr(self, vars_):
        r = self.rng.random()
        v = self.rng.choice(vars_)
        if r < 0.35:
            return v
        if r < 0.55:
            return f"({v} * {self.rng.randrange(1, 97)}u + {self.rng.randrange(0, 31)}u)"
        if r < 0.70:
            return f"((uint64_t){v} >> {self.rng.randrange(0, 33)})"
        if r < 0.82:
            return f"({v} ^ {self.rng.randrange(0, 65535)}u)"
        if r < 0.92:
            return f"((uint32_t){v} + (uint32_t){self.rng.choice(vars_)})"
        return f"({v} - {self.rng.choice(vars_)})"

    def block(self, depth, indent, in_loop, vars_):
        rng = self.rng
        pad = "    " * indent
        out = []
        for _ in range(rng.randrange(2, 6)):
            r = rng.random()
            if r < 0.20:
                v = rng.choice(vars_)
                out.append(f"{pad}{v} = {self.expr(vars_)};")
                out.append(f"{pad}h = h * 131u + (uint64_t)({v} & 0xFFFFu);")
            elif r < 0.30:
                v = rng.choice(vars_)
                t = rng.choice(TYPES)
                out.append(f"{pad}{v} = ({t})({self.expr(vars_)});")
            elif r < 0.42 and depth > 0:
                cond = self.cond(vars_)
                out.append(f"{pad}if ({cond}) {{")
                out.extend(self.block(depth - 1, indent + 1, in_loop, vars_))
                if rng.random() < 0.55:
                    out.append(f"{pad}}} else {{")
                    out.extend(self.block(depth - 1, indent + 1, in_loop, vars_))
                out.append(f"{pad}}}")
            elif r < 0.54 and depth > 0:
                i = self.name("i")
                out.append(f"{pad}for (uint32_t {i} = 0; {i} < {rng.randrange(1, 7)}u; {i}++) {{")
                out.append(f"{pad}    {rng.choice(vars_)} ^= {i} * {rng.randrange(1, 29)}u;")
                out.extend(self.block(depth - 1, indent + 1, True, vars_))
                if rng.random() < 0.5:
                    out.append(f"{pad}    if (({i} + {rng.choice(vars_)}) % "
                               f"{rng.randrange(2, 9)}u == 0) continue;")
                if rng.random() < 0.35:
                    out.append(f"{pad}    if ({i} > {rng.randrange(0, 3)}u) break;")
                out.append(f"{pad}}}")
            elif r < 0.62 and depth > 0:
                w = self.name("w")
                out.append(f"{pad}uint32_t {w} = {rng.choice(vars_)} % {rng.randrange(2, 11)}u;")
                out.append(f"{pad}while ({w} > 0) {{")
                out.append(f"{pad}    {w}--;")
                out.append(f"{pad}    h += {w} * {rng.randrange(1, 7)}u;")
                out.extend(self.block(depth - 1, indent + 1, True, vars_))
                if rng.random() < 0.4:
                    out.append(f"{pad}    if ({w} == {rng.randrange(0, 3)}u) break;")
                out.append(f"{pad}}}")
            elif r < 0.70:
                out.append(f"{pad}arr[{rng.randrange(0, 16)}] = "
                           f"(uint32_t){self.expr(vars_)};")
                out.append(f"{pad}h ^= arr[{rng.randrange(0, 16)}] * "
                           f"{rng.randrange(1, 13)}u;")
            elif r < 0.77:
                name = self.name("r")
                out.append(f"{pad}Rec {name} = {{ (uint32_t)({self.expr(vars_)}), "
                           f"(uint16_t)({self.expr(vars_)}), (uint8_t)({self.expr(vars_)}) }};")
                out.append(f"{pad}Rec {name}_c = {name};")
                out.append(f"{pad}{name}_c.a ^= (uint32_t)({self.expr(vars_)});")
                out.append(f"{pad}h += rec_sum({name}) + rec_sum({name}_c) + "
                           f"recs[({self.expr(vars_)}) & 1u].a;")
                if rng.random() < 0.5:
                    out.append(f"{pad}Rec {name}_m = rec_make((uint32_t)({self.expr(vars_)}));")
                    out.append(f"{pad}h ^= rec_sum({name}_m);")
            elif r < 0.83:
                name = self.name("bf")
                out.append(f"{pad}struct Bits {name} = {{ (unsigned)({self.expr(vars_)}) & 31u, "
                           f"(unsigned)({self.expr(vars_)}) & 127u }};")
                out.append(f"{pad}{name}.lo = ({name}.lo + (unsigned)({self.expr(vars_)})) & 31u;")
                out.append(f"{pad}{name}.hi ^= (unsigned)({self.expr(vars_)});")
                out.append(f"{pad}h += {name}.lo + {name}.hi;")
            elif r < 0.88:
                name = self.name("p")
                out.append(f"{pad}uint32_t *{name} = arr + (({self.expr(vars_)}) & 15u);")
                out.append(f"{pad}*{name} = (uint32_t)({self.expr(vars_)});")
                out.append(f"{pad}h ^= arr[({self.expr(vars_)}) & 15u] * "
                           f"{rng.randrange(1, 31)}u;")
            elif r < 0.92:
                out.append(f"{pad}switch ((uint32_t)({self.expr(vars_)}) & 7u) {{")
                for value in range(3):
                    out.append(f"{pad}case {value}u:")
                    out.append(f"{pad}    h += (uint64_t)({self.expr(vars_)}) + {value}u;")
                    out.append(f"{pad}    break;")
                out.append(f"{pad}default:")
                out.append(f"{pad}    h ^= (uint64_t)({self.expr(vars_)}) + 9u;")
                out.append(f"{pad}    break;")
                out.append(f"{pad}}}")
            elif r < 0.95:
                name = self.name("sh")
                out.append(f"{pad}{{")
                out.append(f"{pad}    typedef uint64_t FuzzT;")
                out.append(f"{pad}    struct Shadow {{ uint64_t b; }};")
                out.append(f"{pad}    enum {{ SHADOW = 7 }};")
                out.append(f"{pad}    FuzzT t = (FuzzT)({self.expr(vars_)});")
                out.append(f"{pad}    struct Shadow s = {{ (uint64_t)({self.expr(vars_)}) }};")
                out.append(f"{pad}    h += (uint64_t)t + s.b + SHADOW;")
                out.append(f"{pad}}}")
                out.append(f"{pad}struct Shadow {name} = {{ (uint32_t)({self.expr(vars_)}) }};")
                out.append(f"{pad}h += (uint64_t){name}.a + (uint64_t)(FuzzT)({self.expr(vars_)}) + SHADOW;")
            elif r < 0.98 and self.helpers:
                fn = rng.choice(self.helpers)
                out.append(f"{pad}h += {fn}((uint32_t){self.expr(vars_)}, "
                           f"(uint64_t){self.expr(vars_)});")
            elif in_loop:
                v = rng.choice(vars_)
                out.append(f"{pad}if (({v} % {rng.randrange(2, 13)}u) == 0) continue;")
            else:
                out.append(f"{pad}h ^= h >> {rng.randrange(3, 17)};")
                out.append(f"{pad}h += (uint64_t)({self.expr(vars_)} & 0xFFFFFFFFu);")
        return out

    def cond(self, vars_):
        rng = self.rng
        r = rng.random()
        v = rng.choice(vars_)
        if r < 0.45:
            return f"{v} < {rng.choice(THRESHOLDS)}"
        if r < 0.62:
            return f"{v} >= {rng.choice(THRESHOLDS)}"
        if r < 0.74:
            return f"({v} & {rng.randrange(1, 255)}u) == {rng.randrange(0, 8)}u"
        if r < 0.86:
            return f"(({v} >> {rng.randrange(0, 16)}) & 1u) != 0"
        return f"({v} % {rng.randrange(2, 11)}u) < {rng.randrange(0, 6)}u"

    def program(self):
        rng = self.rng
        self.helpers = []
        lines = [PRELUDE]
        for _ in range(rng.randrange(0, 3)):
            fn = self.name("hf")
            self.helpers.append(fn)
            ty = rng.choice(["uint32_t", "uint64_t"])
            lines.append(f"static uint64_t {fn}(uint32_t a, uint64_t b) {{\n")
            lines.append(f"    {ty} t = ({ty})a + ({ty})b;\n")
            lines.append(f"    t ^= t >> {rng.randrange(1, 25)};\n")
            lines.append(f"    return (uint64_t)t * {rng.randrange(3, 1001)}u;\n")
            lines.append("}\n\n")

        lines.append("typedef uint32_t FuzzT;\n")
        lines.append("struct Shadow { uint32_t a; };\n")
        lines.append("enum { SHADOW = 3 };\n")
        lines.append("typedef struct { uint32_t a; uint16_t b; uint8_t c; } Rec;\n")
        lines.append("struct Bits { unsigned lo:5; unsigned hi:7; };\n")
        lines.append("static Rec rec_make(uint32_t a) {\n"
                     "    Rec r = { a, (uint16_t)(a ^ 0x55u), (uint8_t)(a >> 3) };\n"
                     "    return r;\n"
                     "}\n")
        lines.append("static uint64_t rec_sum(Rec r) {\n"
                     "    return (uint64_t)r.a + r.b + r.c;\n"
                     "}\n")
        lines.append(f"static uint32_t tent;\nstatic uint32_t tent = {rng.randrange(0, 1 << 20)}u;\n")
        lines.append(f"static uint32_t tent2 = {rng.randrange(0, 1 << 20)}u;\nstatic uint32_t tent2;\n")
        lines.append("static uint32_t zero_tent;\nstatic uint32_t zero_tent;\n")

        nvars = rng.randrange(2, 5)
        init = []
        for _ in range(nvars):
            v = self.name("v")
            init.append(f"    uint32_t {v} = {rng.randrange(0, 1 << 20)}u;")
        vars_ = [s.split()[1] for s in init]
        lines.append("static uint32_t arr[16];\n")
        lines.append("static Rec recs[2] = {{1u,2u,3u},{4u,5u,6u}};\n\n")
        lines.append("static uint64_t k(void) {\n")
        lines.append("    uint64_t h = 1 + (uint64_t)tent + tent2 + zero_tent + "
                     "recs[0].a + recs[1].c;\n")
        lines.extend(x + "\n" for x in init)
        lines.extend(x + "\n" for x in self.block(rng.randrange(2, 5), 1, False, vars_))
        lines.append("    return h ^ ((uint64_t)arr[0] << 17);\n")
        lines.append("}\n")
        lines.append(POSTLUDE)
        return "".join(lines)


def run(cmd, timeout=60):
    return subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True, timeout=timeout)


def targets_available(targets):
    out = []
    for t in targets:
        if t == "native" and os.path.exists(CF):
            out.append(t)
        elif t == "wasm" and os.path.exists(CF) and shutil.which("node") and os.path.exists(RUNNER):
            out.append(t)
        elif t == "x64" and sys.platform == "darwin":
            x64 = os.path.join(ROOT, "cfabric-x64")
            if os.path.exists(x64) and shutil.which("arch"):
                out.append(t)
        elif t == "x64" and os.path.exists(CF):
            out.append(t)
    return out


def run_target(target, src, wasm_out):
    if target == "native":
        return run([CF, src])
    if target == "x64":
        if sys.platform == "darwin":
            return run(["arch", "-x86_64", os.path.join(ROOT, "cfabric-x64"), src])
        return run([CF, src])
    build = run([CF, "--wasm", "-o", wasm_out, src])
    if build.returncode != 0:
        return subprocess.CompletedProcess(build.args, 1, "", build.stderr)
    return run(["node", RUNNER, wasm_out])


def main(argv=None):
    ap = argparse.ArgumentParser(description="random differential fuzzing")
    ap.add_argument("--cases", type=int, default=16)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--targets", default="native,wasm")
    ap.add_argument("--keep", default="")
    args = ap.parse_args(argv)

    wanted = [t.strip() for t in args.targets.split(",") if t.strip()]
    targets = targets_available(wanted)
    if not targets:
        print("fuzz: no usable targets (build cfabric / cfabric-x64 and node)")
        return 2
    print(f"=== Differential fuzz: {args.cases} cases, seed {args.seed}, "
          f"targets {','.join(targets)} ===")
    if not shutil.which("clang"):
        print("fuzz: clang not found")
        return 2

    fails = 0
    keepdir = args.keep or os.path.join(ROOT, "build")
    with tempfile.TemporaryDirectory() as td:
        for case in range(args.cases):
            rng = random.Random((args.seed << 20) ^ case)
            src = os.path.join(td, f"case{case}.c")
            with open(src, "w") as f:
                f.write(Gen(rng).program())

            ref_bin = os.path.join(td, f"case{case}.ref")
            cc = run(["clang", "-O1", "-w", "-o", ref_bin, src])
            if cc.returncode != 0:
                print(f"  [SKIP] case {case}: generated program did not compile")
                continue
            ref = run([ref_bin])
            if ref.returncode != 0:
                print(f"  [SKIP] case {case}: reference exited {ref.returncode}")
                continue

            bad = []
            for t in targets:
                got = run_target(t, src, os.path.join(td, f"case{case}.wasm"))
                if got.returncode != ref.returncode or got.stdout != ref.stdout:
                    bad.append((t, got))
            if bad:
                fails += 1
                os.makedirs(keepdir, exist_ok=True)
                saved = os.path.join(keepdir, f"fuzz_fail_s{args.seed}_c{case}.c")
                shutil.copyfile(src, saved)
                print(f"  [FAIL] case {case} (seed {args.seed}) -> {saved}")
                for t, got in bad:
                    print(f"         {t}: rc={got.returncode} out={got.stdout.strip()!r} "
                          f"err={got.stderr.strip()[:160]!r}")
                print(f"         ref: rc={ref.returncode} out={ref.stdout.strip()!r}")
            else:
                print(f"  [PASS] case {case}")

    total = args.cases
    print(f"\n{total - fails}/{total} cases matched on {','.join(targets)}")
    return 0 if fails == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
