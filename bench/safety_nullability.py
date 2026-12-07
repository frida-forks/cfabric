#!/usr/bin/env python3
"""Compare SAF-017 nullability compile time and native execution time."""
import argparse
import math
import os
from pathlib import Path
import re
import statistics
import subprocess
import time


C_SOURCE = """
int load(int *p) __attribute__((nonnull(1), noinline));
int load(int *p) {
    if (!p) return -1;
    return *p;
}
int main(void) {
    int total = 0, value = 2;
    for (int i = 0; i < 10000000; i++) {
        total += load(&value);
        value ^= 1;
    }
    return total != 25000000;
}
"""

VALA_SOURCE = """
int load (int*? p) {
    if (p == null) return -1;
    if (p == null) return -2;
    return *p;
}
int main () {
    int total = 0, value = 2;
    for (int i = 0; i < 10000000; i++) {
        total += load (&value);
        value ^= 1;
    }
    return total == 25000000 ? 0 : 1;
}
"""

COMPILE = re.compile(r"compile=([\d.]+) us")
EXEC = re.compile(r"exec=([\d.]+) ms \| code=(\d+) B")


def sample(compiler, flags, source, env):
    args = [compiler, *flags, "--stats"]
    start = time.perf_counter_ns()
    result = subprocess.run([*args, "--emit-only", "-e", source], env=env, capture_output=True,
                            text=True, check=True, timeout=30)
    wall = (time.perf_counter_ns() - start) / 1e6
    compile_us = float(COMPILE.search(result.stderr)[1])
    result = subprocess.run([*args, "-e", source], env=env, capture_output=True,
                            text=True, check=True, timeout=30)
    elapsed, code_size = EXEC.search(result.stderr).groups()
    return wall, compile_us, float(elapsed), int(code_size)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("before", type=Path)
    parser.add_argument("after", type=Path)
    parser.add_argument("--warmups", type=int, default=5)
    parser.add_argument("--samples", type=int, default=25)
    args = parser.parse_args()
    if args.warmups < 0 or args.samples < 1:
        parser.error("warmups must be nonnegative and samples must be positive")
    compilers = [path.resolve() for path in (args.before, args.after)]
    for name, flags, source in (
        ("C", [], C_SOURCE),
        ("Vala", ["--lang=vala", "--profile=posix"], VALA_SOURCE),
    ):
        for optimized in (False, True):
            env = dict(os.environ)
            env.pop("CF_NO_OPT", None)
            if not optimized:
                env["CF_NO_OPT"] = "1"
            samples = [[], []]
            for run in range(args.warmups + args.samples):
                for side in (run % 2, 1 - run % 2):
                    reading = sample(compilers[side], flags, source, env)
                    if run >= args.warmups:
                        samples[side].append(reading)
            print(f"{name}, {'optimized' if optimized else 'unoptimized'}")
            for label, before, after in zip(
                ("compile wall ms", "compiler us", "execution ms", "code bytes"),
                zip(*samples[0]), zip(*samples[1]),
            ):
                middle = statistics.median(before), statistics.median(after)
                tail = tuple(sorted(values)[math.ceil(len(values) * 0.95) - 1]
                             for values in (before, after))
                change = 100 * (middle[1] / middle[0] - 1)
                print(f"  {label:15} {middle[0]:8.3f} -> {middle[1]:8.3f} ({change:+.1f}%)"
                      f"   p95 {tail[0]:8.3f} -> {tail[1]:8.3f}")


if __name__ == "__main__":
    main()
