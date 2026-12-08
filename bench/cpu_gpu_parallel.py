#!/usr/bin/env python3
"""Compare CPU serial, CPU --parallel, GPU serial (1 thread) and GPU parallel.

Default target is Apple Metal; pass --target hip for AMD HIP. The one-thread
GPU column compiles a copy of the example with __CF_GPU__ undefined, so the
serial loop body runs on one GPU thread and the parallel column can be compared
against equivalent work.
"""
import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CF = os.path.join(ROOT, "cfabric")
CPUS = 8
THREADS = 1024


def rocm_libdir():
    for d in ([os.environ.get("CF_ROCM_LIB_DIR")] +
              ["/usr/lib/x86_64-linux-gnu", "/usr/lib64", "/opt/rocm/lib"]):
        if d and glob.glob(os.path.join(d, "libamdhip64.so*")):
            return d
    return None


def run(args, env=None):
    e = dict(os.environ)
    if env:
        e.update(env)
    return subprocess.run(args, cwd=ROOT, capture_output=True, text=True,
                          env=e, timeout=300)


def serial_source(path, out):
    """Copy the example with __CF_GPU__ undefined after its first #include."""
    lines = open(path).read().splitlines(True)
    done = False
    with open(out, "w") as f:
        for line in lines:
            f.write(line)
            if not done and line.lstrip().startswith("#include"):
                f.write("#undef __CF_GPU__\n")
                done = True
    return done


def main():
    target = "hip" if "--target" in sys.argv and "hip" in sys.argv else "metal"
    if not os.path.exists(CF):
        print("SKIP: cfabric unavailable")
        return 0
    if target == "metal" and not shutil.which("xcrun"):
        print("SKIP: xcrun unavailable")
        return 0
    if target == "hip" and not (os.path.exists("/dev/kfd") and rocm_libdir()):
        print("SKIP: /dev/kfd or ROCm library unavailable")
        return 0

    suffix = "hip" if target == "hip" else "metal"
    sources = sorted(p for p in glob.glob(os.path.join(ROOT, "examples", "c", "gpu", "*.c"))
                     if os.path.basename(p) != "gpu_ppm.c")
    with tempfile.TemporaryDirectory() as td:
        exe = os.path.join(td, "bench")
        c = run(["cc", "-std=c99", "-D_POSIX_C_SOURCE=200809L",
                 "-I" + os.path.join(ROOT, "include"),
                 os.path.join(ROOT, "bench", "cpu_gpu_parallel.c"),
                 "-L" + ROOT, "-lcfabric", "-o", exe])
        if c.returncode:
            print("FAIL: harness did not build", c.stderr[:300])
            return 1

        label = "HIP" if target == "hip" else "Metal"
        print(f"=== {label}: per-call time (ns) ===")
        print(f"{'example':22} {'CPU serial':>12} {'CPU par(%d)' % CPUS:>12} "
              f"{'GPU 1 thread':>14} {'GPU parallel':>14}")
        bad = 0
        for src in sources:
            name = os.path.basename(src)
            par = os.path.join(td, name + "." + suffix)
            ser_src = os.path.join(td, name + ".serial.c")
            ser = os.path.join(td, name + ".serial." + suffix)
            if not serial_source(src, ser_src):
                print(f"{name:22} FAIL: no #include in source")
                bad += 1
                continue
            e = run([CF, "--gpu=" + target, src, "-o", par])
            s = run([CF, "--gpu=" + target, "--gpu-kernel=k", ser_src, "-o", ser])
            if e.returncode or s.returncode:
                print(f"{name:22} emit failed: {(e.stderr or s.stderr)[:80]}")
                bad += 1
                continue

            big = name == "mandelbrot.c"
            gbytes = 256 * 256 * 3 if big else 4096
            gthreads = 256 * 256 if big else THREADS
            env = {"DYLD_LIBRARY_PATH": ROOT, "LD_LIBRARY_PATH": ROOT}
            if target == "hip":
                env["CF_GPU_TARGET"] = "hip"

            p = run([exe, src, par, str(CPUS), str(gbytes), str(gthreads)], env)
            # The serial-GPU Mandelbrot call is ~1.2 s; keep the average cheap.
            qenv = dict(env)
            qenv["CF_GPU_ITERS"] = "10"
            q = run([exe, src, ser, str(CPUS), str(gbytes), "1"], qenv)
            if p.returncode or q.returncode:
                print(f"{name:22} bench failed: {(p.stderr or q.stderr)[:80]}")
                bad += 1
                continue
            pf = dict(re.findall(r"(\w+)=(-?\d+)", p.stdout))
            qf = dict(re.findall(r"(\w+)=(-?\d+)", q.stdout))
            print(f"{name:22} {float(pf['cpu_serial_ns']):12.0f} "
                  f"{float(pf['cpu_parallel_ns']):12.0f} "
                  f"{float(qf['gpu_ns']):14.0f} {float(pf['gpu_ns']):14.0f}")
            if pf["serial"] != pf["parallel"]:
                print(f"  WARNING: CPU parallel result differs for {name}")
                bad += 1
        print("GPU columns use resident buffers; first-call hiprtc/MSL compilation is excluded.")
        return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
