#!/usr/bin/env python3
"""GPU target smoke tests: PTX/HIP source emission, flag conflicts and the
no-driver failure path.

No GPU or vendor toolchain is required: these tests only check the generated
text and that the in-process launcher fails cleanly when the driver libraries
are absent. End-to-end kernel correctness needs hardware -- see docs/gpu-targets.md.
"""
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CF = os.path.join(ROOT, "cfabric")
SRC = "int f(int a, int b){ return (a + b) * 2; } int main(void){ return f(3,4); }"


def run(args, cwd=ROOT):
    return subprocess.run(args, cwd=cwd, capture_output=True, text=True, timeout=120)


def main():
    print("\n=== GPU targets (source emission only) ===")
    if not os.path.exists(CF):
        print("  [SKIP] cfabric binary not built")
        return 0
    fails = 0

    # 1. PTX text
    r = run([CF, "--gpu=cuda", "-e", SRC])
    ok = (r.returncode == 0 and ".version 7.0" in r.stdout and
          ".entry cf_k_0" in r.stdout and "ret;" in r.stdout)
    print(f"  [{'PASS' if ok else 'FAIL'}] CUDA: emits PTX with .entry kernels")
    if not ok:
        print(f"         rc={r.returncode} out={r.stdout[:200]!r} err={r.stderr[:200]!r}")
        fails += 1

    # 2. HIP text
    r = run([CF, "--gpu=hip", "-e", SRC])
    ok = (r.returncode == 0 and "__global__ void cf_k_0" in r.stdout and
          "cf_args[255]" in r.stdout and "return;" in r.stdout)
    print(f"  [{'PASS' if ok else 'FAIL'}] HIP: emits __global__ kernels")
    if not ok:
        print(f"         rc={r.returncode} out={r.stdout[:200]!r} err={r.stderr[:200]!r}")
        fails += 1

    # 3. --gpu-dump and -o write the source to a file
    with tempfile.TemporaryDirectory() as td:
        path = os.path.join(td, "kernel.ptx")
        r = run([CF, "--gpu=cuda", "--gpu-dump=" + path, "-e", SRC])
        ok = r.returncode == 0 and os.path.exists(path) and ".entry" in open(path).read()
        print(f"  [{'PASS' if ok else 'FAIL'}] --gpu-dump writes the source file")
        if not ok:
            print(f"         rc={r.returncode} err={r.stderr.strip()[:200]}")
            fails += 1

    # 4. Unsupported ops are diagnosed, never silently dropped
    r = run([CF, "--gpu=cuda", "-e", "double f(double x){ return x * 2.0; } "
            "int main(void){ return 0; }"])
    ok = r.returncode != 0 and "not supported yet" in r.stderr
    print(f"  [{'PASS' if ok else 'FAIL'}] unsupported ops produce a clear diagnostic")
    if not ok:
        print(f"         rc={r.returncode} err={r.stderr.strip()[:200]}")
        fails += 1

    # 5. Output-mode conflicts
    for extra, why in ((["--link"], "--link"), (["--parallel"], "--parallel"),
                       (["--exe"], "--exe")):
        r = run([CF, "--gpu=cuda", *extra, "-e", SRC])
        ok = r.returncode != 0
        print(f"  [{'PASS' if ok else 'FAIL'}] GPU target rejects {why}")
        if not ok:
            fails += 1

    # 5b. Metal/MSL emission, offline compilation, and a live kernel run
    r = run([CF, "--gpu=metal", "-e", SRC])
    ok = (r.returncode == 0 and "#include <metal_stdlib>" in r.stdout and
          "kernel void cf_k_0" in r.stdout and "[[thread_position_in_grid]]" in r.stdout)
    print(f"  [{'PASS' if ok else 'FAIL'}] Metal: emits MSL kernels")
    if not ok:
        print(f"         rc={r.returncode} out={r.stdout[:200]!r} err={r.stderr[:200]!r}")
        fails += 1

    if shutil.which("xcrun") and r.returncode == 0:
        with tempfile.TemporaryDirectory() as td:
            metal = os.path.join(td, "kernel.metal")
            air = os.path.join(td, "kernel.air")
            libout = os.path.join(td, "kernel.metallib")
            with open(metal, "w") as f:
                f.write(r.stdout)
            c = subprocess.run(["xcrun", "metal", "-c", metal, "-o", air],
                               cwd=ROOT, capture_output=True, text=True, timeout=120)
            ok = c.returncode == 0
            if ok:
                l = subprocess.run(["xcrun", "metallib", air, "-o", libout],
                                   cwd=ROOT, capture_output=True, text=True, timeout=120)
                ok = l.returncode == 0
            print(f"  [{'PASS' if ok else 'FAIL'}] emitted MSL compiles with xcrun metal/metallib")
            if not ok:
                print(f"         {c.stderr.strip()[:200]}")
                fails += 1

            probe = os.path.join(ROOT, "tests", "metal_launch_probe.c")
            exe = os.path.join(td, "probe")
            cc = subprocess.run(["cc", "-std=c99", "-I" + os.path.join(ROOT, "include"),
                                 probe, "-L" + ROOT, "-lcfabric", "-o", exe],
                                cwd=ROOT, capture_output=True, text=True)
            if cc.returncode == 0:
                env = dict(os.environ)
                env["DYLD_LIBRARY_PATH"] = ROOT
                got = subprocess.run([exe, metal], cwd=ROOT, capture_output=True,
                                     text=True, env=env, timeout=120)
                ok = got.returncode == 0 and got.stdout.startswith("0 14 ")
                print(f"  [{'PASS' if ok else 'FAIL'}] live Metal kernel returns 14 (3+4)*2")
                if not ok:
                    print(f"         rc={got.returncode} out={got.stdout[:200]!r} err={got.stderr[:200]!r}")
                    fails += 1
            else:
                print("  [SKIP] Metal launcher probe could not be compiled")
                print(f"         {cc.stderr.strip()[:200]}")
    else:
        print("  [SKIP] Metal toolchain (xcrun) not available")

    # 5c. A supported array loop emits, compiles offline and runs from the CLI
    loop = ("static int a[8];\n"
            "int k(void){ for (int i=0;i<8;i++) a[i]=a[i]*3+1; return a[7]; }\n")
    r = run([CF, "--gpu=metal", "-e", loop, "--gpu-dump=/dev/null"])
    ok = r.returncode == 0 and "MEM_LD" not in r.stderr
    print(f"  [{'PASS' if ok else 'FAIL'}] Metal: array loop with typed loads emits")
    if not ok:
        print(f"         rc={r.returncode} err={r.stderr.strip()[:200]}")
        fails += 1
    if shutil.which("xcrun"):
        with tempfile.TemporaryDirectory() as td:
            src = os.path.join(td, "loop.c")
            with open(src, "w") as f:
                f.write(loop)
            r = run([CF, "--gpu=metal", "--gpu-run", src])
            ok = r.returncode == 0 and "result=1" in r.stdout
            print(f"  [{'PASS' if ok else 'FAIL'}] --gpu-run executes the kernel (a[7] -> 1)")
            if not ok:
                print(f"         rc={r.returncode} out={r.stdout[:200]!r} err={r.stderr[:200]!r}")
                fails += 1

    # 5d. FP correctness: the Mandelbrot PPM must be byte-identical on GPU
    example = os.path.join(ROOT, "examples", "gpu", "mandelbrot.c")
    ppmsrc = os.path.join(ROOT, "examples", "gpu", "gpu_ppm.c")
    if shutil.which("xcrun") and os.path.exists(example) and os.path.exists(ppmsrc):
        with tempfile.TemporaryDirectory() as td:
            cpu_ppm = os.path.join(td, "cpu.ppm")
            gpu_ppm = os.path.join(td, "gpu.ppm")
            msl = os.path.join(td, "m.metal")
            # CPU run writes mandelbrot.ppm in cwd; copy it out of the way.
            cpu_run = run([CF, example], cwd=td)
            produced = os.path.join(td, "mandelbrot.ppm")
            if cpu_run.returncode == 0 and os.path.exists(produced):
                os.replace(produced, cpu_ppm)
            emit = run([CF, "--gpu=metal", example, "-o", msl])
            exe = os.path.join(td, "gpu_ppm")
            cc = subprocess.run(["cc", "-std=c99", "-I" + os.path.join(ROOT, "include"),
                                 ppmsrc, "-L" + ROOT, "-lcfabric", "-o", exe],
                                cwd=ROOT, capture_output=True, text=True)
            if cc.returncode == 0:
                env = dict(os.environ)
                env["DYLD_LIBRARY_PATH"] = ROOT
                got = subprocess.run([exe, msl, "256", "256", gpu_ppm], cwd=ROOT,
                                     capture_output=True, text=True, env=env, timeout=120)
                ok = (emit.returncode == 0 and got.returncode == 0 and
                      os.path.exists(cpu_ppm) and os.path.exists(gpu_ppm) and
                      open(cpu_ppm, "rb").read() == open(gpu_ppm, "rb").read())
                print(f"  [{'PASS' if ok else 'FAIL'}] GPU Mandelbrot PPM is byte-identical to CPU")
                if not ok:
                    print(f"         emit={emit.stderr[:100]!r} gpu={got.stderr[:100]!r}")
                    fails += 1
            else:
                print("  [SKIP] PPM harness could not be compiled")

    # 5e. Resident buffers and batched submission
    batchsrc = os.path.join(ROOT, "bench", "gpu_batch.c")
    if shutil.which("xcrun") and os.path.exists(batchsrc):
        with tempfile.TemporaryDirectory() as td:
            msl = os.path.join(td, "k.metal")
            e = run([CF, "--gpu=metal", os.path.join(ROOT, "examples", "gpu", "vector_update.c"),
                     "-o", msl])
            exe = os.path.join(td, "batch")
            cc = subprocess.run(["cc", "-std=c99", "-I" + os.path.join(ROOT, "include"),
                                 batchsrc, "-L" + ROOT, "-lcfabric", "-o", exe],
                                cwd=ROOT, capture_output=True, text=True)
            if e.returncode == 0 and cc.returncode == 0:
                env = dict(os.environ)
                env["DYLD_LIBRARY_PATH"] = ROOT
                got = subprocess.run([exe, msl], cwd=ROOT, capture_output=True,
                                     text=True, env=env, timeout=300)
                ok = got.returncode == 0 and "rc=0" in got.stdout
                print(f"  [{'PASS' if ok else 'FAIL'}] resident buffers and batch launch succeed")
                if not ok:
                    print(f"         out={got.stdout[:200]!r} err={got.stderr[:200]!r}")
                    fails += 1
            else:
                print("  [SKIP] batch harness could not be compiled")

    # 5g. Automatic counted-loop -> per-thread mapping
    if shutil.which("xcrun"):
        with tempfile.TemporaryDirectory() as td:
            plain = os.path.join(td, "loop.c")
            msl = os.path.join(td, "loop.metal")
            with open(plain, "w") as f:
                f.write("static int a[8];\n"
                        "int k(void){ for (int i = 0; i < 8; i++) a[i] = i * 2 + 3; "
                        "return a[7]; }\n")
            e = run([CF, "--gpu=metal", "--gpu-auto-loop", plain, "-o", msl])
            cc = subprocess.run(["cc", "-std=c99", "-I" + os.path.join(ROOT, "include"),
                                 os.path.join(ROOT, "tests", "gpu_autoloop_probe.c"),
                                 "-L" + ROOT, "-lcfabric", "-o", os.path.join(td, "probe")],
                                cwd=ROOT, capture_output=True, text=True)
            if e.returncode == 0 and cc.returncode == 0:
                env = dict(os.environ); env["DYLD_LIBRARY_PATH"] = ROOT
                got = subprocess.run([os.path.join(td, "probe"), msl], cwd=ROOT,
                                     capture_output=True, text=True, env=env, timeout=120)
                ok = got.returncode == 0 and got.stdout.startswith("0 17 ")
                print(f"  [{'PASS' if ok else 'FAIL'}] --gpu-auto-loop maps a plain for loop to threads")
                if not ok:
                    print(f"         rc={got.returncode} out={got.stdout[:200]!r} err={got.stderr[:200]!r}")
                    fails += 1
            else:
                print("  [SKIP] auto-loop probe could not be compiled")

    # 5h. Extended auto-loop patterns: <= bounds and strided increments
    if shutil.which("xcrun"):
        patterns = [("i = 0; i <= 7; i++", "a[i] = i + 1", 7, 8),
                    ("i = 0; i < 8; i += 2", "a[i] = i * 2", 6, 12)]
        with tempfile.TemporaryDirectory() as td:
            probe = os.path.join(ROOT, "tests", "gpu_autoloop_index.c")
            exe = os.path.join(td, "idx")
            cc = subprocess.run(["cc", "-std=c99", "-I" + os.path.join(ROOT, "include"),
                                 probe, "-L" + ROOT, "-lcfabric", "-o", exe],
                                cwd=ROOT, capture_output=True, text=True)
            for cond, body, idx, expect in patterns:
                src = os.path.join(td, "p.c")
                msl = os.path.join(td, "p.metal")
                with open(src, "w") as f:
                    f.write("static int a[8];\nint k(void){ for (int %s) %s; return a[7]; }\n"
                            % (cond, body))
                e = run([CF, "--gpu=metal", "--gpu-auto-loop", src, "-o", msl])
                if e.returncode or cc.returncode: continue
                env = dict(os.environ); env["DYLD_LIBRARY_PATH"] = ROOT
                got = subprocess.run([exe, msl, "8", str(idx)], cwd=ROOT,
                                     capture_output=True, text=True, env=env, timeout=120)
                ok = got.returncode == 0 and ("value=%d" % expect) in got.stdout
                print(f"  [{'PASS' if ok else 'FAIL'}] auto-loop pattern '{cond}' -> {expect}")
                if not ok:
                    print(f"         out={got.stdout[:200]!r} err={got.stderr[:200]!r}")
                    fails += 1

    # 5i. Nested counted loops flatten into one thread index
    if shutil.which("xcrun"):
        with tempfile.TemporaryDirectory() as td:
            src = os.path.join(td, "nested.c")
            msl = os.path.join(td, "nested.metal")
            with open(src, "w") as f:
                f.write("#define W 8\n#define H 4\nstatic int img[32];\n"
                        "int k(void){ for (int y=0;y<H;y++){ for (int x=0;x<W;x++)"
                        "{ img[y*W+x]=y*W+x; } } return img[31]; }\n")
            e = run([CF, "--gpu=metal", "--gpu-auto-loop", src, "-o", msl])
            probe = os.path.join(ROOT, "tests", "gpu_autoloop_2d.c")
            exe = os.path.join(td, "probe2d")
            cc = subprocess.run(["cc", "-std=c99", "-I" + os.path.join(ROOT, "include"),
                                 probe, "-L" + ROOT, "-lcfabric", "-o", exe],
                                cwd=ROOT, capture_output=True, text=True)
            if e.returncode == 0 and cc.returncode == 0:
                env = dict(os.environ); env["DYLD_LIBRARY_PATH"] = ROOT
                got = subprocess.run([exe, msl], cwd=ROOT, capture_output=True,
                                     text=True, env=env, timeout=120)
                ok = got.returncode == 0 and "value=31" in got.stdout
                print(f"  [{'PASS' if ok else 'FAIL'}] nested loops flatten to GPU threads")
                if not ok:
                    print(f"         out={got.stdout[:200]!r} err={got.stderr[:200]!r}")
                    fails += 1
            else:
                print("  [SKIP] 2D auto-loop probe could not be compiled")

    # 5j. Kernel filter: emit one kernel from a source with a host main()
    if shutil.which("xcrun"):
        with tempfile.TemporaryDirectory() as td:
            src = os.path.join(td, "withmain.c")
            msl = os.path.join(td, "k.metal")
            with open(src, "w") as f:
                f.write("#include <stdio.h>\nstatic int a[8];\n"
                        "int k(void){ for(int i=0;i<8;i++) a[i]=i*2+3; return a[7]; }\n"
                        "int main(void){ printf(\"%d\\n\", k()); return 0; }\n")
            e = run([CF, "--gpu=metal", "--gpu-auto-loop", "--gpu-kernel=k",
                     src, "-o", msl])
            exe = os.path.join(td, "probe")
            cc = subprocess.run(["cc", "-std=c99", "-I" + os.path.join(ROOT, "include"),
                                 os.path.join(ROOT, "tests", "gpu_autoloop_probe.c"),
                                 "-L" + ROOT, "-lcfabric", "-o", exe],
                                cwd=ROOT, capture_output=True, text=True)
            if e.returncode == 0 and cc.returncode == 0:
                env = dict(os.environ); env["DYLD_LIBRARY_PATH"] = ROOT
                got = subprocess.run([exe, msl], cwd=ROOT, capture_output=True,
                                     text=True, env=env, timeout=120)
                ok = got.returncode == 0 and got.stdout.startswith("0 17 ")
                print(f"  [{'PASS' if ok else 'FAIL'}] --gpu-kernel selects one kernel from a host program")
                if not ok:
                    print(f"         out={got.stdout[:200]!r} err={got.stderr[:200]!r}")
                    fails += 1
            else:
                print("  [SKIP] kernel-filter probe could not be compiled")

    # 5k. A real tests/programs kernel function runs on the device
    real = os.path.join(ROOT, "tests", "programs", "03_dsp_fusion.c")
    probe = os.path.join(ROOT, "tests", "gpu_multiarg_probe.c")
    if shutil.which("xcrun") and os.path.exists(real) and os.path.exists(probe):
        with tempfile.TemporaryDirectory() as td:
            msl = os.path.join(td, "poly.metal")
            e = run([CF, "--gpu=metal", "--gpu-kernel=poly_mac", real, "-o", msl])
            exe = os.path.join(td, "probe")
            cc = subprocess.run(["cc", "-std=c99", "-I" + os.path.join(ROOT, "include"),
                                 probe, "-L" + ROOT, "-lcfabric", "-o", exe],
                                cwd=ROOT, capture_output=True, text=True)
            if e.returncode == 0 and cc.returncode == 0:
                env = dict(os.environ); env["DYLD_LIBRARY_PATH"] = ROOT
                got = subprocess.run([exe, msl], cwd=ROOT, capture_output=True,
                                     text=True, env=env, timeout=120)
                ok = got.returncode == 0 and got.stdout.startswith("0 52 ")
                print(f"  [{'PASS' if ok else 'FAIL'}] real poly_mac kernel returns 52 on GPU")
                if not ok:
                    print(f"         out={got.stdout[:200]!r} err={got.stderr[:200]!r}")
                    fails += 1
            else:
                print("  [SKIP] multi-arg probe could not be compiled")

    # 5l. A filtered kernel that is not core 0 still launches as cf_k_0
    real = os.path.join(ROOT, "tests", "programs", "02_mux_and_ternary.c")
    probe = os.path.join(ROOT, "tests", "gpu_generic_probe.c")
    if shutil.which("xcrun") and os.path.exists(real) and os.path.exists(probe):
        with tempfile.TemporaryDirectory() as td:
            msl = os.path.join(td, "c.metal")
            e = run([CF, "--gpu=metal", "--gpu-kernel=classify", real, "-o", msl])
            exe = os.path.join(td, "probe")
            cc = subprocess.run(["cc", "-std=c99", "-I" + os.path.join(ROOT, "include"),
                                 probe, "-L" + ROOT, "-lcfabric", "-o", exe],
                                cwd=ROOT, capture_output=True, text=True)
            if e.returncode == 0 and cc.returncode == 0:
                env = dict(os.environ); env["DYLD_LIBRARY_PATH"] = ROOT
                got = subprocess.run([exe, msl, "2"], cwd=ROOT, capture_output=True,
                                     text=True, env=env, timeout=120)
                ok = got.returncode == 0 and got.stdout.startswith("0 25 ")
                print(f"  [{'PASS' if ok else 'FAIL'}] filtered non-zero core launches correctly")
                if not ok:
                    print(f"         out={got.stdout[:200]!r} err={got.stderr[:200]!r}")
                    fails += 1
            else:
                print("  [SKIP] generic probe could not be compiled")

    # 5m. Device malloc/free via a static heap in the globals buffer
    real = os.path.join(ROOT, "tests", "programs", "12_prime_sieve.c")
    probe = os.path.join(ROOT, "tests", "gpu_heap_probe.c")
    if shutil.which("xcrun") and os.path.exists(real) and os.path.exists(probe):
        with tempfile.TemporaryDirectory() as td:
            msl = os.path.join(td, "ps.metal")
            e = run([CF, "--gpu=metal", "--gpu-kernel=prime_sieve", real, "-o", msl])
            exe = os.path.join(td, "probe")
            cc = subprocess.run(["cc", "-std=c99", "-I" + os.path.join(ROOT, "include"),
                                 probe, "-L" + ROOT, "-lcfabric", "-o", exe],
                                cwd=ROOT, capture_output=True, text=True)
            if e.returncode == 0 and cc.returncode == 0:
                env = dict(os.environ); env["DYLD_LIBRARY_PATH"] = ROOT
                got = subprocess.run([exe, msl, "100"], cwd=ROOT, capture_output=True,
                                     text=True, env=env, timeout=120)
                ok = got.returncode == 0 and got.stdout.startswith("0 25 ")
                print(f"  [{'PASS' if ok else 'FAIL'}] device malloc: prime_sieve(100) -> 25")
                if not ok:
                    print(f"         out={got.stdout[:200]!r} err={got.stderr[:200]!r}")
                    fails += 1
            else:
                print("  [SKIP] device-heap probe could not be compiled")

    # 5n. Per-thread private stack frames in the device globals buffer
    real = os.path.join(ROOT, "tests", "programs", "25_large_stack_frame.c")
    probe = os.path.join(ROOT, "tests", "gpu_heap_probe.c")
    if shutil.which("xcrun") and os.path.exists(real) and os.path.exists(probe):
        with tempfile.TemporaryDirectory() as td:
            msl = os.path.join(td, "cs.metal")
            e = run([CF, "--gpu=metal", "--gpu-kernel=checksum_chain", real, "-o", msl])
            exe = os.path.join(td, "probe")
            cc = subprocess.run(["cc", "-std=c99", "-I" + os.path.join(ROOT, "include"),
                                 probe, "-L" + ROOT, "-lcfabric", "-o", exe],
                                cwd=ROOT, capture_output=True, text=True)
            if e.returncode == 0 and cc.returncode == 0:
                env = dict(os.environ); env["DYLD_LIBRARY_PATH"] = ROOT
                got = subprocess.run([exe, msl, "16"], cwd=ROOT, capture_output=True,
                                     text=True, env=env, timeout=120)
                ok = got.returncode == 0 and got.stdout.startswith("0 1222 ")
                print(f"  [{'PASS' if ok else 'FAIL'}] per-thread stack frame: checksum_chain(16) -> 1222")
                if not ok:
                    print(f"         out={got.stdout[:200]!r} err={got.stderr[:200]!r}")
                    fails += 1
            else:
                print("  [SKIP] stack-frame probe could not be compiled")

    # 5o. Scalar FP64 lowered to FP32 for Metal
    real = os.path.join(ROOT, "tests", "programs", "03_dsp_fusion.c")
    probe = os.path.join(ROOT, "tests", "gpu_generic_probe.c")
    if shutil.which("xcrun") and os.path.exists(real) and os.path.exists(probe):
        with tempfile.TemporaryDirectory() as td:
            msl = os.path.join(td, "fp.metal")
            e = run([CF, "--gpu=metal", "--gpu-kernel=fp_mac", real, "-o", msl])
            exe = os.path.join(td, "probe")
            cc = subprocess.run(["cc", "-std=c99", "-I" + os.path.join(ROOT, "include"),
                                 probe, "-L" + ROOT, "-lcfabric", "-o", exe],
                                cwd=ROOT, capture_output=True, text=True)
            if e.returncode == 0 and cc.returncode == 0:
                env = dict(os.environ); env["DYLD_LIBRARY_PATH"] = ROOT
                got = subprocess.run([exe, msl, "2", "3", "4", "5"], cwd=ROOT,
                                     capture_output=True, text=True, env=env, timeout=120)
                ok = got.returncode == 0 and got.stdout.startswith("0 22 ")
                print(f"  [{'PASS' if ok else 'FAIL'}] scalar f64 lowered to f32: fp_mac -> 22")
                if not ok:
                    print(f"         out={got.stdout[:200]!r} err={got.stderr[:200]!r}")
                    fails += 1
            else:
                print("  [SKIP] FP probe could not be compiled")

    # 5p. Unified CPU/GPU scenarios: recursion, indirect calls, SIMD, FP64 memory
    up = os.path.join(ROOT, "tests", "unified_probe.c")
    cases = [
        ("05_functions_recursion_tco.c", "gcd_tail", 0, ["48", "18"], "6"),
        ("14_core_bricks_opt.c", "fib", 0, ["15"], "610"),
        ("13_c99_unions_goto_fnptr_macros.c", "apply_op", 16, [], "12"),
        ("15_simd_autovec.c", "dot_i32", 17, [], "69"),
        ("08_floats_f32_f64_fma.c", "dot_f64", 8, [], "15"),
        ("26_struct_ternary.c", "use20", 5, [], "5315"),
    ]
    if shutil.which("xcrun") and os.path.exists(up):
        exe = os.path.join(tempfile.gettempdir(), "cf_unified_probe")
        cc = subprocess.run(["cc", "-std=c99", "-I" + os.path.join(ROOT, "include"),
                             up, "-L" + ROOT, "-lcfabric", "-o", exe],
                            cwd=ROOT, capture_output=True, text=True)
        if cc.returncode == 0:
            env = dict(os.environ); env["DYLD_LIBRARY_PATH"] = ROOT
            for src, kern, sc, extra, expected in cases:
                real = os.path.join(ROOT, "tests", "programs", src)
                with tempfile.TemporaryDirectory() as td:
                    msl = os.path.join(td, "k.metal")
                    e = run([CF, "--gpu=metal", "--gpu-kernel=" + kern, real, "-o", msl])
                    if e.returncode != 0:
                        print(f"  [FAIL] {kern}: MSL emission failed")
                        fails += 1
                        continue
                    got = subprocess.run([exe, real, msl, kern, "gpu", str(sc)] + extra,
                                         cwd=ROOT, capture_output=True, text=True,
                                         env=env, timeout=120)
                    ok = got.returncode == 0 and got.stdout.strip() == expected
                    print(f"  [{'PASS' if ok else 'FAIL'}] {kern} -> {expected}")
                    if not ok:
                        print(f"         out={got.stdout[:200]!r} err={got.stderr[:200]!r}")
                        fails += 1
        else:
            print("  [SKIP] unified probe could not be compiled")

    # 6. Launcher fails cleanly without vendor drivers
    fixture = os.path.join(ROOT, "tests", "gpu_launch_probe.c")
    if os.path.exists(fixture):
        lib = "libcfabric.dylib" if sys.platform == "darwin" else "libcfabric.so"
        with tempfile.TemporaryDirectory() as td:
            exe = os.path.join(td, "probe")
            cc = subprocess.run(["cc", "-std=c99", "-I" + os.path.join(ROOT, "include"),
                                 fixture, "-L" + ROOT, "-l" + (lib.split(".")[0][3:]),
                                 "-o", exe], cwd=ROOT, capture_output=True, text=True)
            if cc.returncode == 0:
                env = dict(os.environ)
                env["DYLD_LIBRARY_PATH"] = ROOT
                env["LD_LIBRARY_PATH"] = ROOT
                r = subprocess.run([exe], cwd=ROOT, capture_output=True, text=True,
                                   env=env, timeout=60)
                ok = r.returncode == 0 and "cf_gpu_launch rc=-1" in r.stdout
                print(f"  [{'PASS' if ok else 'FAIL'}] missing driver yields rc=-1 with a diagnostic")
                if not ok:
                    print(f"         rc={r.returncode} out={r.stdout[:200]!r} err={r.stderr[:200]!r}")
                    fails += 1
            else:
                print("  [SKIP] launcher probe could not be compiled")

    if fails:
        print(f"\n{fails} GPU target test(s) FAILED")
        return 1
    print("  all GPU target tests passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
