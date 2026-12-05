#!/usr/bin/env python3
"""Corpus-wide CFabric vs. Clang -O3 machine-code gap analyzer.

Identifies recurring, general compiler optimization opportunities across the
full benchmark corpus (bench/benchmark_vs_clang.py) or any standalone C file.

Usage:
    python3 tools/gap_diff.py --all
    python3 tools/gap_diff.py "DLX"
    python3 tools/gap_diff.py path/to/file.c
    python3 tools/gap_diff.py --all --reps 5 --json /tmp/gaps.json
"""
import argparse
import collections
import json
import math
import os
import re
import statistics
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CF = os.path.join(ROOT, "cfabric")

# ARM64 instruction-family classifiers
BR_COND_RE = re.compile(r"^(b\.[a-z]+|cbz|cbnz|tbz|tbnz)$")
SELECT_RE  = re.compile(r"^(csel|cset|csetm|csinc|csinv|csneg|cinc|cinv|cneg|fcsel)$")
MEM_RE     = re.compile(r"^(ldr|ldrb|ldrh|ldrsb|ldrsh|ldrsw|ldur|ldp|ldnp|str|strb|strh|stur|stp|stnp)$")
SIMD_OP_RE = re.compile(r"\.(2d|4s|2s|4h|8h|8b|16b)\b")
FP_MNEM_RE = re.compile(r"^f(add|sub|mul|div|madd|msub|nmadd|nmsub|sqrt|abs|neg|min|max|cmp|cvt|mov)")


def strip_static_for(src: str, keep_public: set) -> str:
    """Expose only the non-inlined hotspot functions so inlining matches the real build 1:1."""
    out = []
    for line in src.splitlines(keepends=True):
        if line.startswith("static ") and "(" in line and not line.lstrip().startswith("static const"):
            m = re.search(r"\b([A-Za-z_][A-Za-z0-9_]*)\s*\(", line)
            if m and m.group(1) in keep_public:
                out.append(line[len("static "):])
                continue
        out.append(line)
    return "".join(out)


def parse_heatmap(stderr: str):
    """Parse PGO --heatmap table -> list of (core, nodes, max_heat, crit_cost, spills, hot_spills, hot_calls)."""
    cores = []
    in_tbl = False
    for line in stderr.splitlines():
        if line.startswith("IP Core"):
            in_tbl = True
            continue
        if in_tbl:
            if line.startswith("---"):
                continue
            if not line.strip() or line.startswith("[PGO]"):
                in_tbl = False
                continue
            parts = [p.strip() for p in line.split("|")]
            if len(parts) >= 7:
                try:
                    cores.append({
                        "name": parts[0],
                        "nodes": int(parts[1]),
                        "max_heat": int(parts[2]),
                        "crit_cost": int(parts[3]),
                        "spills": int(parts[4]),
                        "hot_spills": int(parts[5]),
                        "hot_calls": int(parts[6]),
                    })
                except ValueError:
                    pass
    cores.sort(key=lambda c: c["crit_cost"], reverse=True)
    return cores


def parse_objdump_arm64(obj_path: str):
    """Parse `objdump -d` on a Mach-O ARM64 object -> dict[func_name] -> instruction-mix counters."""
    r = subprocess.run(["objdump", "-d", obj_path], capture_output=True, text=True, check=True)
    funcs = {}
    cur = None
    for line in r.stdout.splitlines():
        m = re.match(r"^[0-9a-fA-F]+\s+<_?([^>]+)>:", line)
        if m:
            name = m.group(1)
            cur = {
                "insns": 0, "br_cond": 0, "br_uncond": 0, "select": 0,
                "mem": 0, "spill": 0, "call": 0, "simd": 0, "fp": 0, "nop": 0,
            }
            funcs[name] = cur
            continue
        if cur is None:
            continue
        # Match: "    1320: a9ba7bfd     \tstp\tx29, x30, [sp, #-0x60]!"
        im = re.match(r"^\s*[0-9a-fA-F]+:\s+[0-9a-fA-F]{8}\s+(\S+)(?:\s+(.*))?$", line)
        if not im:
            continue
        mnem = im.group(1).lower()
        ops = (im.group(2) or "").lower()
        cur["insns"] += 1
        if mnem == "nop":
            cur["nop"] += 1
        elif mnem == "bl" or mnem == "blr":
            cur["call"] += 1
        elif mnem == "b":
            cur["br_uncond"] += 1
        elif BR_COND_RE.match(mnem):
            cur["br_cond"] += 1
        elif SELECT_RE.match(mnem):
            cur["select"] += 1
        elif MEM_RE.match(mnem):
            cur["mem"] += 1
            if "[sp" in ops:
                cur["spill"] += 1
        if SIMD_OP_RE.search(ops):
            cur["simd"] += 1
        elif FP_MNEM_RE.match(mnem):
            cur["fp"] += 1
    return funcs


def classify_gaps(cf_m, o3_m, hot_calls_ir):
    """Return list of general root-cause tags for a hotspot where CFabric lags Clang -O3."""
    tags = []
    if not cf_m or not o3_m:
        return tags
    if o3_m["simd"] >= 4 and cf_m["simd"] * 2 < o3_m["simd"]:
        tags.append(f"SIMD(cf={cf_m['simd']},o3={o3_m['simd']})")
    if cf_m["call"] > o3_m["call"] and (hot_calls_ir > 0 or cf_m["call"] >= 1):
        tags.append(f"INLINE(cf_bl={cf_m['call']},o3_bl={o3_m['call']})")
    if o3_m["select"] >= cf_m["select"] + 3 and cf_m["br_cond"] > o3_m["br_cond"]:
        tags.append(f"IFCONV(cf_sel={cf_m['select']},o3_sel={o3_m['select']})")
    if cf_m["spill"] >= o3_m["spill"] + 6:
        tags.append(f"SPILL(cf={cf_m['spill']},o3={o3_m['spill']})")
    if o3_m["mem"] > 0 and cf_m["mem"] > o3_m["mem"] * 1.25 and cf_m["mem"] - o3_m["mem"] >= 4:
        tags.append(f"MEM/LICM(cf={cf_m['mem']},o3={o3_m['mem']})")
    if cf_m["insns"] > 0 and o3_m["insns"] > cf_m["insns"] * 1.5 and o3_m["insns"] - cf_m["insns"] >= 40:
        tags.append(f"UNROLL(cf={cf_m['insns']},o3={o3_m['insns']})")
    elif o3_m["insns"] > 0 and cf_m["insns"] > o3_m["insns"] * 1.4 and cf_m["insns"] - o3_m["insns"] >= 30:
        tags.append(f"BLOAT(cf={cf_m['insns']},o3={o3_m['insns']})")
    return tags


def analyze_benchmark(name: str, src_code: str, reps: int):
    with tempfile.TemporaryDirectory() as td:
        src = os.path.join(td, "bench.c")
        pub = os.path.join(td, "bench_pub.c")
        prof = os.path.join(td, "bench.prof")
        cf_o = os.path.join(td, "cf.o")
        o3_o = os.path.join(td, "o3.o")
        o3_bin = os.path.join(td, "o3.bin")
        with open(src, "w") as f:
            f.write(src_code)

        # 1. Wall clock: CFabric vs Clang -O3
        subprocess.run(["clang", "-O3", "-lm", src, "-o", o3_bin], check=True)
        cf_times, o3_times = [], []
        cf_chk = o3_chk = None
        for _ in range(reps):
            rc = subprocess.run([CF, src], capture_output=True, text=True, check=True)
            p = rc.stdout.strip().splitlines()[-1].split()
            cf_chk, cf_t = p[0], float(p[1])
            cf_times.append(cf_t)
            ro = subprocess.run([o3_bin], capture_output=True, text=True, check=True)
            p2 = ro.stdout.strip().splitlines()[-1].split()
            o3_chk, o3_t = p2[0], float(p2[1])
            o3_times.append(o3_t)
        if cf_chk != o3_chk:
            raise RuntimeError(f"Checksum mismatch on {name}: cf={cf_chk} vs o3={o3_chk}")
        t_cf = statistics.median(cf_times)
        t_o3 = statistics.median(o3_times)

        # 2. PGO v2 heatmap on original source (with all `static` intact!)
        subprocess.run([CF, f"--profile-gen={prof}", src], capture_output=True, text=True, check=True)
        hm = subprocess.run([CF, f"--profile-use={prof}", "--heatmap", src],
                            capture_output=True, text=True, check=True)
        cores = parse_heatmap(hm.stderr)
        total_crit = sum(c["crit_cost"] for c in cores) or 1
        keep_pub = {c["name"] for c in cores if c["name"] not in ("main", "_now_ms", "__cf_init_globals")}
        with open(pub, "w") as f:
            f.write(strip_static_for(src_code, keep_pub))

        # 3. Compile both to .o and disassemble
        subprocess.run([CF, "-c", "-o", cf_o, pub], capture_output=True, text=True, check=True)
        subprocess.run(["clang", "-O3", "-c", pub, "-o", o3_o], capture_output=True, text=True, check=True)
        cf_asm = parse_objdump_arm64(cf_o)
        o3_asm = parse_objdump_arm64(o3_o)

        hotspots = []
        acc = 0.0
        for c in cores:
            if c["name"] in ("main", "_now_ms", "__cf_init_globals"):
                continue
            share = c["crit_cost"] / total_crit
            if share < 0.05 and hotspots:
                break
            cf_m = cf_asm.get(c["name"])
            o3_m = o3_asm.get(c["name"])
            tags = classify_gaps(cf_m, o3_m, c["hot_calls"])
            hotspots.append({
                "name": c["name"],
                "crit_share": share,
                "hot_spills": c["hot_spills"],
                "hot_calls": c["hot_calls"],
                "cf": cf_m,
                "o3": o3_m,
                "tags": tags,
            })
            acc += share
            if acc >= 0.90 or len(hotspots) >= 3:
                break

        return {
            "name": name,
            "t_cf": t_cf,
            "t_o3": t_o3,
            "ratio": t_cf / t_o3 if t_o3 > 0 else 1.0,
            "hotspots": hotspots,
        }


def main():
    ap = argparse.ArgumentParser(description="Corpus-wide CFabric vs. Clang -O3 gap analyzer")
    ap.add_argument("target", nargs="?", help="Benchmark substring or path to .c file")
    ap.add_argument("--all", action="store_true", help="Run all benchmarks in bench/benchmark_vs_clang.py")
    ap.add_argument("--reps", type=int, default=3, help="Timed runs per engine (default: 3)")
    ap.add_argument("--json", dest="json_out", help="Optional path to write JSON report")
    args = ap.parse_args()

    sys.path.insert(0, os.path.join(ROOT, "bench"))
    import benchmark_vs_clang as b

    items = []
    if args.all:
        for k, (w, t, code) in b.BENCHMARKS.items():
            items.append((k, b.build_source(w, t, code)))
    elif args.target and os.path.isfile(args.target):
        with open(args.target) as f:
            items.append((os.path.basename(args.target), f.read()))
    elif args.target:
        for k, (w, t, code) in b.BENCHMARKS.items():
            if args.target.lower() in k.lower():
                items.append((k, b.build_source(w, t, code)))
    else:
        ap.print_help()
        sys.exit(1)

    if not items:
        print(f"No matching benchmark for '{args.target}'", file=sys.stderr)
        sys.exit(1)

    print(f"{'Benchmark':<28} | {'CF ms':>7} | {'O3 ms':>7} | {'Ratio':>6} | {'Top Hotspot (%Crit)':<28} | Key Deltas")
    print("-" * 120)

    results = []
    cat_benches = collections.defaultdict(list)
    cat_excess_pct = collections.defaultdict(float)

    for name, src_code in items:
        res = analyze_benchmark(name, src_code, args.reps)
        results.append(res)
        top = res["hotspots"][0] if res["hotspots"] else None
        top_s = f"{top['name']} ({top['crit_share']*100:.0f}%)" if top else "-"
        all_tags = []
        for h in res["hotspots"]:
            all_tags.extend(h["tags"])
        # Deduplicate preserving order
        seen = set()
        uniq_tags = [t for t in all_tags if not (t in seen or seen.add(t))]
        tag_s = ", ".join(uniq_tags[:3]) if uniq_tags else "—"
        print(f"{name:<28} | {res['t_cf']:7.2f} | {res['t_o3']:7.2f} | {res['ratio']:5.3f}x | {top_s:<28} | {tag_s}")

        if res["ratio"] > 1.03:
            excess = (res["ratio"] - 1.0) * 100.0
            seen_cat = set()
            for t in uniq_tags:
                cat = t.split("(")[0]
                if cat not in seen_cat:
                    seen_cat.add(cat)
                    cat_benches[cat].append(f"{name} ({res['ratio']:.2f}x)")
                    cat_excess_pct[cat] += excess

    if len(results) > 1:
        gm = math.exp(sum(math.log(r["ratio"]) for r in results) / len(results))
        print("-" * 120)
        print(f"Geomean ({len(results)} benchmarks): {gm:.3f}x vs Clang -O3")

        print("\n=== Corpus-Wide Root-Cause Ranking (Benchmarks where CF > 1.03x Clang -O3) ===")
        if not cat_benches:
            print("  No benchmarks slower than 1.03x Clang -O3!")
        else:
            ranked = sorted(cat_benches.keys(), key=lambda c: cat_excess_pct[c], reverse=True)
            for cat in ranked:
                b_list = ", ".join(cat_benches[cat])
                print(f"  {cat:<10} | {len(cat_benches[cat]):2d} benches | sum_gap=+{cat_excess_pct[cat]:5.1f}% | {b_list}")

    if args.json_out:
        with open(args.json_out, "w") as f:
            json.dump(results, f, indent=2)


if __name__ == "__main__":
    main()
