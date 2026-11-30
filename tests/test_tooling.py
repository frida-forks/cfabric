#!/usr/bin/env python3
"""Debug/tooling smoke tests: --netlist, --stats, --wasm-names, table export.

These are the interfaces used while debugging codegen (and by the Game Boy
harness); a silent regression there is expensive, so keep them pinned.
"""
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CF = os.path.join(ROOT, "cfabric")

SRC = """static int g = 7;                       /* forces a __cf_init_globals core */
int add(int a, int b) { return a + b; }
int muladd(int a, int b, int c) { return a * b + c; }
int main(void) { return add(muladd(2, 3, 4), g); }
"""


def run(args, timeout=120):
    return subprocess.run(args, cwd=ROOT, capture_output=True, text=True, timeout=timeout)


def main():
    print("\n=== Debug tooling (netlist / stats / wasm names) ===")
    if not os.path.exists(CF):
        print("  [SKIP] cfabric binary not built")
        return 0
    fails = 0
    with tempfile.TemporaryDirectory() as td:
        src = os.path.join(td, "t.c")
        with open(src, "w") as f:
            f.write(SRC)

        # --netlist: one banner per core, and node lines with op + inputs.
        r = run([CF, "--netlist", src])
        out = r.stderr
        cores = re.findall(r"=== IP Core: (\S+) ", out)
        node_lines = re.findall(r"^\s+w\d+\s+(\S+)\s+in=\(", out, re.M)
        ok = (cores[:3] == ["add", "muladd", "main"] and len(node_lines) > 6 and
              "ADD" in node_lines and "RET" in node_lines)
        print(f"  [{'PASS' if ok else 'FAIL'}] --netlist: {len(cores)} cores, "
              f"{len(node_lines)} nodes ({','.join(cores[:3])})")
        if not ok:
            print(f"         stderr head: {out[:160]!r}")
            fails += 1

        # --stats: the telemetry line the benchmarks/README quote.
        r = run([CF, "--stats", src])
        m = re.search(r"\[CFabric (?:ARM64|x86-64)\] compile=([\d.]+) us .*?nodes=(\d+) "
                      r"live=(\d+) dead=(\d+) fold=(\d+)", r.stderr)
        ok = m is not None and int(m.group(2)) >= int(m.group(3))
        print(f"  [{'PASS' if ok else 'FAIL'}] --stats: "
              f"{'nodes=' + m.group(2) + ' live=' + m.group(3) if m else r.stderr.strip()[:120]}")
        if not ok:
            fails += 1

        node = shutil.which("node")
        if not node:
            print("  [SKIP] --wasm-names: node not found")
        else:
            plain = os.path.join(td, "plain.wasm")
            named = os.path.join(td, "named.wasm")
            r1 = run([CF, "--wasm", "-o", plain, src])
            r2 = run([CF, "--wasm-names", "-o", named, src])
            validate = shutil.which("wasm-validate")
            invalid = ""
            if validate and r1.returncode == 0 and r2.returncode == 0:
                for path in (plain, named):
                    v = run([validate, path])
                    if v.returncode != 0:
                        invalid = v.stderr.strip()[:200]
            if r1.returncode != 0 or r2.returncode != 0:
                print(f"  [FAIL] --wasm-names: build failed: {r1.stderr or r2.stderr}")
                fails += 1
            elif invalid:
                print(f"  [FAIL] --wasm-names: wasm-validate: {invalid}")
                fails += 1
            else:
                script = (
                    "const fs=require('fs');(async()=>{"
                    "const b=fs.readFileSync(process.argv[1]);"
                    "const m=new WebAssembly.Module(b);"
                    "const i=await WebAssembly.instantiate(m,{});"
                    "console.log(JSON.stringify({"
                    "table: i.exports.table instanceof WebAssembly.Table,"
                    "len: i.exports.table ? i.exports.table.length : -1,"
                    "hasName: b.includes(Buffer.from('\\x04name'))}));"
                    "})()")
                rr = run([node, "-e", script, named])
                try:
                    info = json.loads(rr.stdout.strip().splitlines()[-1])
                except (ValueError, IndexError):
                    info = {}
                ok = (info.get("table") is True and info.get("len", 0) >= 3 and
                      info.get("hasName") is True and os.path.getsize(named) >
                      os.path.getsize(plain))
                print(f"  [{'PASS' if ok else 'FAIL'}] --wasm-names: table exported "
                      f"({info.get('len')} slots), name section "
                      f"{'present' if info.get('hasName') else 'missing'}")
                if not ok:
                    print(f"         plain={os.path.getsize(plain)}B "
                          f"named={os.path.getsize(named)}B err={rr.stderr[:120]!r}")
                    fails += 1

                # Without the flag there must be no name section.
                rr = run([node, "-e", script, plain])
                try:
                    info = json.loads(rr.stdout.strip().splitlines()[-1])
                except (ValueError, IndexError):
                    info = {}
                ok = info.get("hasName") is False
                print(f"  [{'PASS' if ok else 'FAIL'}] --wasm keeps release modules "
                      f"name-free")
                if not ok:
                    fails += 1

        # Implicit declarations are rejected (C99) instead of miscompiling: the
        # ABI needs the fixed/variadic split to place arguments correctly.
        with tempfile.NamedTemporaryFile("w", suffix=".c", delete=False) as f:
            f.write("int main(void){ return strlen(\"abc\") == 3 ? 0 : 1; }\n")
            imp = f.name
        with tempfile.NamedTemporaryFile("w", suffix=".c", delete=False) as f:
            f.write("#include <string.h>\n"
                    "int main(void){ return strlen(\"abc\") == 3 ? 0 : 1; }\n")
            decl = f.name
        try:
            a = run([CF, imp])
            ok = (a.returncode != 0 and "implicit declaration" in a.stderr)
            print(f"  [{'PASS' if ok else 'FAIL'}] implicit declaration rejected")
            if not ok:
                fails += 1
            b = run([CF, decl])
            ok = (b.returncode == 0)
            print(f"  [{'PASS' if ok else 'FAIL'}] declared function still compiles")
            if not ok:
                fails += 1
        finally:
            os.unlink(imp)
            os.unlink(decl)

        # --disasm prints a hex bitstream.
        r = run([CF, "--disasm", src])
        ok = bool(re.search(r"^  [0-9a-f]{4}: ", r.stderr, re.M))
        print(f"  [{'PASS' if ok else 'FAIL'}] --disasm: hex bitstream present")
        if not ok:
            fails += 1

    if fails:
        print(f"\n{fails} tooling test(s) FAILED")
        return 1
    print("  all tooling tests passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
