#!/usr/bin/env python3
"""Time concurrent CFabric object builds and validate every linked function."""

import argparse
import ctypes
import os
from pathlib import Path
import platform
import shlex
import statistics
import subprocess
import tempfile
import time


MASK = (1 << 64) - 1


def expected(job, steps):
    value = 17 + 2 * job
    for step in range(steps):
        literal = 17 + 2 * job + 14 * (1 + step)
        phase = (job + step) % 4
        if phase == 0:
            value = (value + literal) ^ (value >> 7)
        elif phase == 1:
            value = value * literal + (value & 255)
        elif phase == 2:
            value = (value << 3) ^ (literal - value)
        else:
            value = (value ^ literal) - (value >> 11)
        value &= MASK
    return value


def verify_functions(library, values):
    compiled = ctypes.CDLL(str(library))
    for i, value in enumerate(values):
        fn = getattr(compiled, f"f_{i}")
        fn.argtypes = [ctypes.c_uint64]
        fn.restype = ctypes.c_uint64
        for arg in (7, 0x123456789ABCDEF0 ^ i):
            if fn(arg) != (value ^ arg):
                raise RuntimeError(f"linked object mismatch in f_{i}({arg})")


def verify_objects(directory, objects, values):
    library = directory / "check.so"
    paths = [directory / f"object-{i}.o" for i in range(objects)]
    cc = shlex.split(os.environ.get("CC", "cc"))
    flag = "-dynamiclib" if platform.system() == "Darwin" else "-shared"
    start = time.perf_counter()
    subprocess.run([*cc, flag, "-o", library, *paths], check=True)
    link_ms = (time.perf_counter() - start) * 1000
    verify_functions(library, values)
    return link_ms


def plan(objects, workers, gpu_share=0):
    cpu_objects = objects - gpu_share
    cpu_workers = min(workers - bool(gpu_share), cpu_objects)
    shards = [
        ("cpu", i * cpu_objects // cpu_workers, (i + 1) * cpu_objects // cpu_workers)
        for i in range(cpu_workers)
    ]
    return shards + ([("gpu", cpu_objects, objects)] if gpu_share else [])


def measure(args, objects, values, label, shards):
    with tempfile.TemporaryDirectory(prefix="cfabric-objects-") as tmp:
        directory = Path(tmp)
        children = []
        samples = []
        try:
            start = time.perf_counter()
            for mode, first, end in shards:
                children.append(subprocess.Popen(
                    [args.runner, "--object-worker", mode, str(first + 1), str(end - first),
                     str(args.functions), str(args.steps), tmp],
                    stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True,
                ))
            modes = [child.stdout.readline().strip() for child in children]
            if any(mode not in {"cpu", "staged", "mapped", "copy"} for mode in modes):
                raise RuntimeError(f"{label} worker failed during warm-up")
            warmup_ms = (time.perf_counter() - start) * 1000
            for _ in range(args.samples):
                start = time.perf_counter()
                for child in children:
                    child.stdin.write("build\n")
                    child.stdin.flush()
                for child in children:
                    if child.stdout.readline() != "done\n":
                        raise RuntimeError(f"{label} worker failed to finish a build")
                samples.append((time.perf_counter() - start) * 1000)
            for child in children:
                child.stdin.close()
                if child.wait():
                    raise RuntimeError(f"{label} worker failed on exit")
        finally:
            for child in children:
                if child.poll() is None:
                    child.kill()
                    child.wait()
                child.stdin.close()
                child.stdout.close()
        link_ms = verify_objects(directory, objects, values)

    elapsed = statistics.median(samples)
    gpu_objects = sum(end - first for mode, first, end in shards if mode != "cpu")
    backend = next((mode for mode in modes if mode != "cpu"), "-")
    print(f"  {label:<12} cpu_workers={modes.count('cpu'):2} gpu_objects={gpu_objects:4} "
          f"gpu={backend:<6} p50_ms={elapsed:8.2f} min_ms={min(samples):8.2f} "
          f"max_ms={max(samples):8.2f} objects/s={objects * 1000 / elapsed:8.1f} "
          f"warmup_ms={warmup_ms:8.2f} verify_link_ms={link_ms:.2f}", flush=True)


def measure_driver(args, objects, values, workers):
    with tempfile.TemporaryDirectory(prefix="cfabric-driver-") as tmp:
        directory = Path(tmp)
        subprocess.run([args.runner, "--object-worker", "source", "1", str(objects),
                        str(args.functions), str(args.steps), tmp], check=True)
        paths = [directory / f"object-{i}.c" for i in range(objects)]
        growth = ["--grow-buffers"] if any(path.stat().st_size >= 1 << 20 for path in paths) else []
        env = {**os.environ, "CF_OBJECT_JOBS": "1"}
        for jobs in workers:
            library = directory / f"driver-{jobs}.so"
            command = [args.driver, *growth, "--jobs", str(jobs), "-shared", "-fPIC", "-o", library, *paths]
            samples = []
            for _ in range(args.samples):
                start = time.perf_counter()
                subprocess.run(command, env=env, check=True)
                samples.append((time.perf_counter() - start) * 1000)
            verify_functions(library, values)
            elapsed = statistics.median(samples)
            print(f"  driver-{jobs:<5} compile+link p50_ms={elapsed:8.2f} min_ms={min(samples):8.2f} "
                  f"max_ms={max(samples):8.2f}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runner", required=True, type=Path)
    parser.add_argument("--objects", type=int, nargs="+", default=[8, 64, 256])
    parser.add_argument("--workers", type=int, nargs="+", default=[1, 4, 8])
    parser.add_argument("--functions", type=int, default=64)
    parser.add_argument("--steps", type=int, default=32)
    parser.add_argument("--samples", type=int, default=7)
    parser.add_argument("--gpu", action="store_true")
    parser.add_argument("--gpu-copy", action="store_true", help="time the copied GPU path separately")
    parser.add_argument("--gpu-mapped", action="store_true", help="time mapped memory on integrated CUDA")
    parser.add_argument("--driver", type=Path, help="also time hosted compile and link via --jobs")
    parser.add_argument("--gpu-percent", type=int, default=0,
                        help="percentage of objects assigned to the GPU in hybrid builds")
    args = parser.parse_args()
    args.runner = args.runner.resolve()
    if args.driver:
        args.driver = args.driver.resolve()
    if (not all(1 <= n <= 4096 for n in args.objects)
            or not all(1 <= n <= 64 for n in args.workers)
            or not 1 <= args.functions <= 4096 or not 1 <= args.steps <= 256
            or not 1 <= args.samples <= 101 or not 0 <= args.gpu_percent < 100
            or max(args.objects) * args.functions > 65536
            or max(args.objects) * args.functions * args.steps > 1048576):
        parser.error("workload exceeds the compiler benchmark limits")
    for objects in args.objects:
        values = [expected(i, args.steps) for i in range(objects * args.functions)]
        print(f"objects={objects} functions_per_object={args.functions} steps={args.steps} "
              f"samples={args.samples}", flush=True)
        worker_counts = sorted({min(objects, n) for n in args.workers})
        for workers in worker_counts:
            measure(args, objects, values, f"cpu-{workers}", plan(objects, workers))
            if args.gpu and workers > 1:
                share = objects * args.gpu_percent // 100 if args.gpu_percent else objects // workers
                measure(args, objects, values, f"hybrid-{workers}", plan(objects, workers, max(1, share)))
        if args.gpu:
            measure(args, objects, values, "gpu", plan(objects, 1, objects))
        if args.gpu_copy:
            measure(args, objects, values, "gpu-copy", [("gpu-copy", 0, objects)])
        if args.gpu_mapped:
            measure(args, objects, values, "gpu-mapped", [("gpu-mapped", 0, objects)])
        if args.driver:
            measure_driver(args, objects, values, worker_counts)
    print("Verified every linked function on two inputs.")


if __name__ == "__main__":
    main()
