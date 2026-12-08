#!/usr/bin/env python3
"""Min-of-N stage timing for the compiler itself (uses CF_LINK_TRACE).

    python3 bench/compile_stages.py examples/c/gameboy/gb_cli.c --reps 20

Reports the fastest observed run, because a short compile is dominated by
scheduler noise and the minimum is the least contaminated estimate.  This is a
development aid, not part of the published benchmark tables.
"""
import argparse
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CF = os.path.join(ROOT, "cfabric")
PAT = re.compile(r"\[phase\] lex ([\d.]+) synth ([\d.]+) opt ([\d.]+) pnr ([\d.]+) emit ([\d.]+) ms")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("src")
    ap.add_argument("--reps", type=int, default=15)
    a = ap.parse_args()
    best = None
    best_total = None
    for _ in range(a.reps):
        env = dict(os.environ, CF_LINK_TRACE="1")
        r = subprocess.run([CF, "--emit-only", a.src], cwd=ROOT, env=env,
                           capture_output=True, text=True)
        m = PAT.search(r.stderr)
        if r.returncode != 0 or not m:
            print(r.stderr[-2000:], file=sys.stderr)
            return 1
        v = [float(x) for x in m.groups()]
        if best is None or sum(v) < sum(best):
            best = v
    total = sum(best)
    print("%-46s lex %6.2f synth %6.2f opt %6.2f pnr %6.2f emit %6.2f | total %6.2f ms"
          % (a.src, best[0], best[1], best[2], best[3], best[4], total))
    return 0


if __name__ == "__main__":
    sys.exit(main())
