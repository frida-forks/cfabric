/* Shared target selection for GPU probes: CF_GPU_TARGET=hip runs the same
 * probe against AMD HIP instead of Apple Metal. */
#ifndef CF_GPU_PROBE_TARGET_H
#define CF_GPU_PROBE_TARGET_H

#include "cfabric.h"
#include <stdlib.h>
#include <string.h>

static int gpu_probe_hip(void) {
    const char *t = getenv("CF_GPU_TARGET");
    return t && strcmp(t, "hip") == 0;
}

static int gpu_probe_launch(const char *src, uint64_t *args, unsigned nargs,
                            unsigned char *globals, size_t globals_bytes,
                            unsigned blocks, unsigned threads) {
    if (gpu_probe_hip())
        return cf_hip_launch(src, args, nargs, globals, globals_bytes, blocks, threads);
    return cf_metal_launch(src, args, nargs, globals, globals_bytes, blocks, threads);
}

static int gpu_probe_launch_batch(const char *src, const void *calls, int ncalls,
                                  unsigned blocks, unsigned threads) {
    if (gpu_probe_hip())
        return cf_hip_launch_batch(src, calls, ncalls, blocks, threads);
    return cf_gpu_launch_batch(src, calls, ncalls, blocks, threads);
}

static void *gpu_probe_args_ptr(void) {
    return gpu_probe_hip() ? cf_hip_args_ptr() : cf_gpu_args_ptr();
}

static void *gpu_probe_globals_ptr(void) {
    return gpu_probe_hip() ? cf_hip_globals_ptr() : cf_gpu_globals_ptr();
}

static int gpu_probe_persistent_start(const char *src, int njobs,
                                      unsigned threads_per_job, size_t gbytes) {
    if (gpu_probe_hip())
        return cf_hip_persistent_start(src, njobs, threads_per_job, gbytes);
    return cf_gpu_persistent_start(src, njobs, threads_per_job, gbytes);
}

static int gpu_probe_persistent_submit(int job, const uint64_t *args,
                                       const unsigned char *globals, size_t gbytes) {
    if (gpu_probe_hip())
        return cf_hip_persistent_submit(job, args, globals, gbytes);
    return cf_gpu_persistent_submit(job, args, globals, gbytes);
}

static int gpu_probe_persistent_wait(int job, uint64_t *args,
                                     unsigned char *globals, size_t gbytes) {
    if (gpu_probe_hip())
        return cf_hip_persistent_wait(job, args, globals, gbytes);
    return cf_gpu_persistent_wait(job, args, globals, gbytes);
}

static void gpu_probe_persistent_stop(void) {
    if (gpu_probe_hip()) cf_hip_persistent_stop();
    else cf_gpu_persistent_stop();
}

#endif
