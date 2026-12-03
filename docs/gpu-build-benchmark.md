# CPU and GPU compile throughput

The suite measures constant folding on CFabric's pre-optimization IR, then
measures how that pass affects native compilation. CPU workers handle the
frontend, the remaining optimization passes, register allocation, and object
emission. A GPU lane folds one straight-line integer function.

```sh
make bench-gpu-compile
make profile-gpu-compile GPU_COMPILE_SAMPLES=31
make bench-gpu-objects
make bench-gpu-objects GPU_OBJECT_ARGS='--objects 64 256 --workers 1 4 8 --samples 9 --gpu-copy'
```

The pass benchmark accepts workloads as `functions:statements` in
`GPU_COMPILE_CASES` or `GPU_COMPILE_PROFILE_CASES`. Set `GPU_COMPILE_WORKERS`
to vary the CPU thread count. For the CUDA pass split, set
`GPU_COMPILE_GPU_PERCENT` to a percentage from 1 to 99. The default assigns
half the functions to the GPU. The object suite uses `--gpu-percent` to
set the GPU's share of objects and defaults to an equal share per worker.
Run `python3 bench/gpu_compile_objects.py --help` for the other controls.

On Linux, CUDA builds require `nvcc` and default to `-arch=native`. Use
`GPU_COMPILE_BACKEND=cpu` to run CPU baselines without CUDA. Apple Silicon
uses the Metal launcher. The object suite requires ARM64. See the [Metal
experiment](metal-compiler-pass.md) for measurements on an M1 Max.

## What the timers include

- The pass timer starts with packed IR. The copied CUDA path moves the packet
  through pinned staging memory and device memory. The staged path writes
  and reads the pinned buffer directly, saving two CPU copies while keeping
  the two device transfers. The resident timer starts with the packet already
  on the device. Mapped memory lets the GPU operate on the host buffer
  directly on supported integrated CUDA devices. [CUDA memory API](https://docs.nvidia.com/cuda/cuda-runtime-api/cuda_runtime_api/group__CUDART__MEMORY.html)
- The CUDA hybrid pass dispatches a staged GPU packet, folds the other
  functions in the CPU pool while CUDA runs, and waits for both. The split
  and input resets happen outside the timer. The pass tests compare all
  folded records against the serial CPU.
- Warm object builds run independent compiler processes because CFabric's
  frontend and emitter keep process-global state. One process owns the GPU
  in a hybrid build. Each worker compiles its share of the sources to `.o`
  files. Source generation and process/GPU startup happen before timing.
  The suite links the last batch and checks every exported function on two
  inputs against a separate integer reference.
- The hosted driver rows include process startup, source reads, temporary
  object writes, and the system link. They use `CF_OBJECT_JOBS=1` to keep
  the comparison focused on parallelism across objects.

## NVIDIA Thor results

Ubuntu 24.04 ARM64, 14 CPU cores, NVIDIA Thor (compute capability 11.0),
CUDA 13.0, GCC 13.3 host build. Values are wall-clock medians.

### Folding pass

31 samples per row, in milliseconds. The hybrid column splits functions
equally between eight CPU threads and CUDA. The first copied dispatch after
device selection took 85–102 ms across these cases, including allocation.

| Functions × statements | CPU serial | CPU ×8 | CUDA copied | CUDA staged | CUDA resident | CPU + staged CUDA |
|---|---:|---:|---:|---:|---:|---:|
| 32 × 32 | 0.030 | 0.046 | 0.230 | 0.222 | 0.202 | 0.200 |
| 1,024 × 8 | 0.130 | 0.160 | 0.265 | 0.109 | 0.096 | 0.115 |
| 4,096 × 64 | 4.927 | 1.407 | 3.897 | 1.065 | 0.900 | 0.819 |

At 4,096 × 64, staging cut the transfer-inclusive pass time by 3.7× and
overlapping the split beat eight CPU threads by 1.7×. The complete JIT
compile for that case took 293 ms on the CPU and 387 ms with the staged
CUDA prepass. That case folds the whole packet in the pass benchmark and
dispatches 24 smaller packets when compiling from source. Lexing and IR
construction alone took 233 ms.

The profiling sweep used the same tiled layout and opcode grouping as the
Metal experiment. For 65,536 functions in a 54 MB packet, the resident pass
took 2.23 ms with the linear layout and 0.84 ms with the grouped layout.
Eight CPU threads took 2.51 ms. Repacking the grouped layout took 13.70 ms
and a copied grouped dispatch took 8.63 ms. Generating the layout during
IR construction and using it across several passes would directly test
whether the resident advantage carries over to entire builds.

### Object builds

Nine samples per row, in milliseconds. Each object has 64 functions with
32 statements per function. In the hybrid row, one of eight processes
used staged CUDA for one eighth of the objects.

| Objects | Warm CPU ×1 | Warm CPU ×4 | Warm CPU ×8 | Warm hybrid ×8 | Hosted --jobs 1 | Hosted --jobs 8 |
|---:|---:|---:|---:|---:|---:|---:|
| 8 | 19.25 | 6.51 | 3.54 | 6.36 | 65.13 | 23.52 |
| 64 | 153.49 | 39.51 | 19.64 | 28.59 | 431.67 | 85.14 |
| 256 | 612.64 | 156.00 | 78.76 | 112.16 | 1,726.49 | 286.43 |

In a second 256-object sweep, eight CPU workers took 78.77 ms. Adding a
GPU worker for 15 objects cut that to 74.77 ms. Nine CPU workers took
70.48 ms. The GPU added capacity alongside the eight CPU workers, and
the ninth CPU worker added more capacity on this workload.

`--jobs 8` made the 256-object hosted compile and link 6.0× faster. The
experimental GPU prepass is available through the benchmark suite.
