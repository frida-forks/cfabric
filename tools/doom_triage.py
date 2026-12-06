#!/usr/bin/env python3
"""Triage: how much of Doom does the compiler actually accept today?

Compiles every Doom translation unit on its own -- wrapped as
`#include "<tu>.c"` plus an empty main -- and buckets the result:

  PASS   the TU compiles and needs nothing from another TU
  LINK   the TU compiles to code but references another TU's symbol
         (that is a *success* here: the missing piece is a linker)
  ERROR  the frontend rejects the TU; the first diagnostic is reported

Emission is done natively with `--emit-only`, i.e. code is generated (and every
extern is resolved through dlsym) but nothing is executed.  An unresolved
symbol at that point is exactly a symbol another translation unit would have to
provide, which is what makes LINK different from ERROR.  wasm is *not* used as
the oracle: it cannot represent extern function addresses, so it reports
failures the native backend handles fine.

Usage:
    DOOM_SRC=/path/to/doomgeneric python3 tools/doom_triage.py
    python3 tools/doom_triage.py --doom /path/to/doomgeneric --json out.json
    python3 tools/doom_triage.py --verbose        # print every TU

Exit status is 0 unless the harness itself fails, so it is safe to run in CI
without a Doom checkout (it reports "skipped").
"""
import argparse
import json
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CFABRIC = os.path.join(ROOT, "cfabric")

# Doom's own translation units, in Makefile order, when it can be read.
SRC_RE = re.compile(r"^SRC_DOOM\s*=\s*(.+)$", re.M)
DEFINES = ["-DNORMALUNIX", "-DLINUX"]


def find_units(doom_dir):
    """The library TUs: no `main`, and none of the platform port files."""
    mk = os.path.join(doom_dir, "Makefile.linuxvt")
    units = []
    if os.path.exists(mk):
        with open(mk, errors="ignore") as f:
            m = SRC_RE.search(f.read())
        if m:
            units = [s[:-2] + ".c" for s in m.group(1).split() if s.endswith(".o")]
    if not units:
        units = sorted(f for f in os.listdir(doom_dir) if f.endswith(".c"))

    keep = []
    for u in units:
        path = os.path.join(doom_dir, u)
        if not os.path.exists(path):
            continue
        try:
            text = open(path, errors="ignore").read()
        except OSError:
            continue
        if re.search(r"^\s*int\s+main\s*\(", text, re.M):
            continue  # the port's own main
        if re.match(r"^(doomgeneric_\w+|i_(sdl|allegro|win|xlib)\w*)\.c$", u):
            continue  # platform backends, not the engine
        keep.append(u)
    return keep


def declared_libc_names():
    """Names the compiler declares in its virtual headers (= dlsym/host-surface).

    Anything a TU imports beyond these is a symbol another translation unit
    would have to provide, i.e. a linker dependency rather than libc.
    """
    headers = os.path.join(ROOT, "src", "frontend", "c", "c_virtual_headers.c")
    names = set()
    try:
        text = open(headers, errors="ignore").read()
    except OSError:
        return names
    for decl in re.findall(r'"extern[^"]*"', text):
        head = decl.strip('"').rstrip(";").split("(")[0]
        toks = re.split(r"[\s\*]+", head.strip())
        if toks and re.match(r"^[A-Za-z_]\w*$", toks[-1]):
            names.add(toks[-1])
    names.add("cf_run_parallel")  # compiler-emitted runtime intrinsic
    return names


def wasm_imports(path):
    """Function names imported by a wasm module (import section, kind 0)."""
    try:
        data = open(path, "rb").read()
    except OSError:
        return []
    if data[:4] != b"\0asm":
        return []
    pos, names = 8, []
    def uleb(d, i):
        v = shift = 0
        while True:
            b = d[i]; i += 1
            v |= (b & 0x7F) << shift
            if not b & 0x80:
                return v, i
            shift += 7
    while pos < len(data):
        sid = data[pos]; pos += 1
        size, pos = uleb(data, pos)
        end = pos + size
        if sid == 2:  # import section
            p = pos
            count, p = uleb(data, p)
            for _ in range(count):
                mlen, p = uleb(data, p); p += mlen
                nlen, p = uleb(data, p)
                name = data[p:p + nlen].decode("utf-8", "replace"); p += nlen
                kind, p = uleb(data, p)
                if kind == 0:
                    names.append(name)
                    _, p = uleb(data, p)
                elif kind == 1:  # table
                    p += 1
                    _, p = uleb(data, p)
                    p += 1
                    _, p = uleb(data, p)
                elif kind == 2:  # memory
                    p += 1
                    _, p = uleb(data, p)
                    _, p = uleb(data, p)
                elif kind == 3:  # global
                    p += 2
                else:
                    break
        pos = end
    return names


def classify(stderr):
    """Map the compiler's last word to PASS/LINK/ERROR plus a short reason."""
    if "unresolved external symbol" in stderr or "cf_resolve: MISS" in stderr:
        m = re.search(r"unresolved external symbol '([^']+)'", stderr)
        if not m:
            m = re.search(r"cf_resolve: MISS '([^']+)'", stderr)
        return "LINK", (m.group(1) if m else "external symbol")
    for line in stderr.splitlines():
        line = line.strip()
        if not line:
            continue
        if line.startswith("cfabric: "):
            line = line[len("cfabric: "):]
        return "ERROR", line[:110]
    return "ERROR", "unknown failure"


def compile_unit(doom_dir, unit, tu):
    with open(tu, "w") as f:
        f.write('#include <stdio.h>\n#include "%s"\nint main(void){return 0;}\n' % unit)
    cmd = [CFABRIC, "--emit-only", "-I", doom_dir] + DEFINES + [tu]
    p = subprocess.run(cmd, capture_output=True, text=True, timeout=300)
    return p.returncode, (p.stderr or "") + (p.stdout or "")


def parse_jobs(argv):
    jobs = None
    for i, a in enumerate(argv):
        if a == "--jobs" and i + 1 < len(argv):
            jobs = int(argv[i + 1])
        elif a.startswith("--jobs="):
            jobs = int(a.split("=", 1)[1])
    if jobs is None and os.environ.get("CF_TEST_JOBS"):
        jobs = int(os.environ["CF_TEST_JOBS"])
    if jobs is None:
        jobs = min(8, os.cpu_count() or 4)
    return max(1, jobs)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--doom", default=os.environ.get("DOOM_SRC"),
                    help="doomgeneric source tree (or set DOOM_SRC)")
    ap.add_argument("--json", help="write the full result as JSON")
    ap.add_argument("--verbose", action="store_true", help="list passing TUs too")
    ap.add_argument("--jobs", type=int, default=0,
                    help="parallel compile workers (default: min(8, CPUs))")
    args = ap.parse_args()

    if not args.doom:
        print("doom_triage: set DOOM_SRC (or --doom) to a doomgeneric checkout",
              file=sys.stderr)
        return 0
    if not os.path.isdir(args.doom):
        print("doom_triage: no such directory: %s" % args.doom, file=sys.stderr)
        return 2
    if not os.path.exists(CFABRIC):
        print("doom_triage: build the compiler first (make)", file=sys.stderr)
        return 2

    units = find_units(args.doom)
    if not units:
        print("doom_triage: found no translation units in %s" % args.doom,
              file=sys.stderr)
        return 2

    results = []
    jobs = args.jobs if args.jobs > 0 else parse_jobs([])
    with tempfile.TemporaryDirectory() as tmp:
        def one(idx_unit):
            idx, unit = idx_unit
            tu = os.path.join(tmp, "tu%03d.c" % idx)
            try:
                rc, log = compile_unit(args.doom, unit, tu)
            except subprocess.TimeoutExpired:
                return {"unit": unit, "status": "ERROR", "reason": "timeout"}
            if rc != 0:
                status, reason = classify(log)
            else:
                status, reason = "PASS", ""
            return {"unit": unit, "status": status, "reason": reason}

        if jobs > 1:
            from concurrent.futures import ThreadPoolExecutor
            with ThreadPoolExecutor(max_workers=jobs) as pool:
                results = list(pool.map(one, enumerate(units)))
        else:
            results = [one(x) for x in enumerate(units)]

    buckets = {"PASS": 0, "LINK": 0, "ERROR": 0}
    for r in results:
        buckets[r["status"]] += 1

    for r in results:
        if args.verbose or r["status"] != "PASS":
            extra = ("  <- %s" % r["reason"]) if r["reason"] else ""
            print("%-10s %-26s%s" % (r["status"], r["unit"], extra))

    total = len(results)
    print("\n%d TUs: %d PASS, %d LINK, %d ERROR  (%d compile = %.0f%%)"
          % (total, buckets["PASS"], buckets["LINK"], buckets["ERROR"],
             buckets["PASS"] + buckets["LINK"],
             100.0 * (buckets["PASS"] + buckets["LINK"]) / total))

    if args.json:
        with open(args.json, "w") as f:
            json.dump({"doom": args.doom, "results": results}, f, indent=2)
        print("wrote %s" % args.json)
    return 0


if __name__ == "__main__":
    sys.exit(main())
