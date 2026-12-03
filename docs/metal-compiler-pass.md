# Running a CFabric compiler pass on Metal

Run the experiment on an Apple Silicon Mac with `make bench-gpu-compile`.
It uses the in-process Metal launcher and compiles the shader at runtime.

```sh
make bench-gpu-compile
make bench-gpu-compile GPU_COMPILE_CASES='1024:8 1024:64' GPU_COMPILE_SAMPLES=31
```

Each case specifies a function count and the number of arithmetic statements
per function. The benchmark executable is `build/gpu_compile_demo`. It takes
those two numbers and a sample count as positional arguments.

## What ran on the GPU

CFabric lexes and synthesizes distinct C functions on the CPU. The harness
packs their real, pre-optimization netlists into contiguous records. The Metal
grid assigns one thread to each function. Each thread walks its function in
wire order and folds known integer operands. The same loop is compiled as C
for the CPU and as Metal Shading Language for the GPU. The subset includes
straight-line arithmetic, bit operations, and scalar locals. The generated
functions also take an input so that part of each function stays dynamic.

The harness compares the entire folded packet byte for byte across serial CPU,
parallel CPU, and both Metal modes. It also imports the GPU folds into
CFabric's live IR, runs the regular optimizer and ARM64 backend on the CPU,
and executes every emitted function on two inputs against an independent
integer reference. The standalone harness keeps the Metal pipeline and buffers
warm across launches in one process.

## Results on Apple M1 Max

Measured on macOS 27.2.1 (26B131), on an M1 Max with 10 CPU cores and 24 GPU
cores. The tables record one complete sweep with `GPU_COMPILE_SAMPLES=31`.

**Folding pass only**, median wall time in milliseconds. One dispatch covers
the whole packet, even when the frontend produced it in several slices. The
CPU pool uses up to eight chunks on a warm Grand Central Dispatch queue.
Metal copy includes both host copies and command completion. Metal resident
reuses the shared packet and still waits for each command to finish.

| Functions × statements | IR nodes | CPU serial | CPU pool | Metal copy | Metal resident |
|---|---:|---:|---:|---:|---:|
| 32 × 32 | 6,048 | 0.011 | 0.020 | 0.637 | 0.636 |
| 1,024 × 8 | 52,224 | 0.095 | 0.066 | 0.669 | 0.613 |
| 1,024 × 64 | 381,952 | 0.679 | 0.204 | 2.393 | 1.893 |
| 4,096 × 64 | 1,527,808 | 2.646 | 0.605 | 5.035 | 3.460 |

**C source to runnable ARM64 code**, median of three warm runs in
milliseconds. Each prepass column includes packing, folding, importing, the
regular optimizer, and native emission. Scope and slicing are identical across
the three columns. The hybrid path dispatches once per source slice so that
the corresponding live IR can be rewritten immediately. Verification calls
and benchmark source generation are outside the timed interval.

| Functions × statements | Source slices | Production CPU | CPU prepass | Metal prepass |
|---|---:|---:|---:|---:|
| 32 × 32 | 1 | 0.761 | 0.805 | 1.726 |
| 1,024 × 8 | 1 | 6.873 | 7.167 | 7.887 |
| 1,024 × 64 | 6 | 46.540 | 48.312 | 61.090 |
| 4,096 × 64 | 24 | 191.222 | 195.265 | 255.563 |

The 1,024-function shallow workload fit into one dispatch and verified all
1,024 native functions. Its Metal prepass added about 1 ms to the standard
compile. For the deeper 1,024-function batch, the CPU pool folded the packet in
0.204 ms and resident Metal took 1.893 ms. Packing that packet took another
1.362 ms, and CPU lexing and synthesis took 34.615 ms. The first Metal launch
per process took 24.7–28.4 ms in this sweep, including pipeline setup and buffer
allocation.

Repeated sweeps varied, especially on the largest packet. Resident Metal
sometimes beat one CPU thread at 4,096 functions. The CPU pool won at that size
in every sweep, and the Metal prepass increased end-to-end compile time in
every measured case. This experiment establishes that the GPU can transform
CFabric IR and hand it back for native compilation. A separate service running
the same launcher would add interprocess communication. A persistent GPU
worker that polls for jobs would change the submission path and needs its own
benchmark. A different workload could test a more expensive pass or a packet
layout that lets adjacent GPU lanes read adjacent records.

## Profiling the slowdown

Run the measured layer breakdown and the controlled kernel variants with:

```sh
make profile-gpu-compile GPU_COMPILE_SAMPLES=31
make profile-gpu-compile GPU_COMPILE_PROFILE_CASES='1024:64 4096:64' GPU_COMPILE_SAMPLES=31
```

The profiler times the two CPU `memcpy` calls separately and reads Metal's
`GPUStartTime` and `GPUEndTime` after each command buffer completes. The host
remainder is the elapsed wall time less device execution and the explicit
copies. It includes setup, encoding, queuing and completion notification.
Metal's driver scheduling timestamps are printed separately as a diagnostic
within the submission interval. Each column has its own median, so rounded
columns need not sum to the wall-time median. [Metal device timestamps](https://developer.apple.com/documentation/metal/mtlcommandbuffer/gpustarttime) · [Metal scheduling timestamps](https://developer.apple.com/documentation/metal/mtlcommandbuffer/kernelstarttime)

A separate Instruments Metal System Trace captured 169 active GPU intervals
for the benchmark process. Its hardware-counter table contained zero samples.
The figures below come from the benchmark run with Instruments idle.

### Where one dispatch spends its time

These are median microseconds from a 31-sample run on the same M1 Max with
32 GB of unified memory. The original launch uses 256 lanes per threadgroup
and copies the entire packet in and out.

| Functions × statements | CPU pool | Metal GPU | Both host copies | Metal host remainder | Metal wall |
|---|---:|---:|---:|---:|---:|
| 1,024 × 8 | 56 | 312 | 42 | 238 | 591 |
| 1,024 × 64 | 181 | 822 | 388 | 245 | 1,461 |
| 4,096 × 64 | 430 | 1,474 | 1,409 | 282 | 3,176 |
| 65,536 × 8 | 881 | 1,569 | 2,356 | 621 | 4,577 |

An empty dispatch took 222–252 µs wall, with only 5–12 µs inside the GPU
command buffer. This fixed cost already exceeds the CPU pool's whole folding
pass for the 1,024-function shallow workload. At 1,024 × 64, GPU execution is
the largest component and the host copies account for about a quarter of wall
time. At 65,536 functions, the host copies alone account for about half of
wall time, despite both buffers residing in unified memory.

### Which GPU changes help

The rows below time GPU execution with resident buffers. They vary one factor
at a time through the first four rows. The tiled layout stores the same node
position of 32 jobs contiguously, so neighboring lanes access neighboring
records. The grouped version also places functions with the same generated
opcode sequence in the same SIMD group. All variants agree with the CPU on
every folded node.

| Variant | 1,024 × 64 | 4,096 × 64 | 65,536 × 8 |
|---|---:|---:|---:|
| Original layout, 256 lanes per group | 822 µs | 1,471 µs | 1,536 µs |
| Original layout, 32 lanes per group | 488 µs | 706 µs | 1,419 µs |
| Tiled layout, 32 lanes per group | 485 µs | 502 µs | 686 µs |
| Tiled and opcode-grouped, 32 lanes per group | 304 µs | 339 µs | 370 µs |
| Coalesced streaming read/write control | 215 µs | 227 µs | 275 µs |

1. **Grid distribution.** The original 1,024-job launch formed four groups.
   Switching to 32 lanes per group formed 32 groups and cut device time from
   822 to 488 µs. At 4,096 jobs the same change cut device time from 1,471 to
   706 µs. The hardware reported a 32-lane SIMD width and a 1,024-thread
   per-group limit for this kernel. [Metal threadgroup sizing](https://developer.apple.com/documentation/metal/calculating-threadgroup-and-grid-sizes)
2. **Device memory access and control flow.** At 65,536 jobs, tiling cut
   1,419 to 686 µs, and grouping the opcode sequences cut that to 370 µs. At
   1,024 × 64, grouping helped more than tiling. The streaming control simply
   reads and rewrites every 64-bit word. Its faster result establishes what
   this dispatch can do with regular access, while the folding loop also
   performs dependent operand reads and branches. The controlled variants
   measure the effect of those changes. Cache-miss rates and exact hardware
   occupancy require hardware counters.
3. **Practical crossover.** The 4,096-job tuned kernel took 339 µs on-device
   and 586 µs including the resident dispatch. The CPU pool took 430 µs. At
   65,536 jobs, the tiled and grouped resident variant with 64 lanes per group
   took 616 µs wall versus 881 µs for the CPU pool. Converting the existing
   packet into the grouped layout took 8.52 ms, and the tuned copy path took
   3.59 ms. The speedup applies to one pass with data already in the GPU-friendly
   layout. The source-to-native benchmark still includes CPU frontend and backend
   work.

### How many compiler jobs fit

One dispatch on this Mac successfully folded **65,536 independent functions**
in a 54.0 MB packet. At 64 lanes per group that is 1,024 scheduled groups in
one grid. A grid can contain far more jobs than the GPU has lanes executing at
the same instant. This run measures the number of submitted fold jobs the
prototype handled and verifies all their results.

The runtime reported a 20.10 GB single-buffer limit and a 26.80 GB recommended
working set. The 65,536-job limit is the benchmark's configuration limit.
These capacities describe one compiler pass. A full compiler port would need
per-job state for lexing, parsing, optimization and emission. For comparison,
the existing CPU linker notes estimate about 10 MB per host compiler worker,
which would put 1,024 equally sized arenas at roughly 10 GB of state alone.
[CFabric linker measurements](compile-parallelism.md#3-parallel---link)
