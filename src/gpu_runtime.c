/* ============================================================================
 * CFabric — In-process GPU launcher (CUDA driver / HIP runtime compilation)
 *
 * The vendor libraries are loaded with dlopen at run time: the compiler keeps
 * no build-time GPU SDK dependency and stays zero-malloc. NVIDIA kernels are
 * PTX text handed straight to cuModuleLoadData(); AMD kernels are HIP C
 * compiled in-process with hiprtc and the resulting code object is handed to
 * hipModuleLoadData(). Missing libraries or devices produce a clear error.
 *
 * This module is deliberately small: kernel text comes from src/gpu_emitter.c
 * and argument/globals buffers are owned by the caller (static g_cf arenas).
 * Correctness of execution is untested here -- no GPU toolchain is available;
 * see docs/gpu-targets.md for the verification boundary.
 * ============================================================================ */
#include "cfabric_ir.h"

#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

typedef int  (*cuInit_fn)(unsigned);
typedef int  (*cuDeviceGet_fn)(int *, int);
typedef int  (*cuCtxCreate_fn)(void **, unsigned, int);
typedef int  (*cuModuleLoadData_fn)(void **, const void *);
typedef int  (*cuModuleGetFunction_fn)(void **, void *, const char *);
typedef int  (*cuMemAlloc_fn)(void **, size_t);
typedef int  (*cuMemFree_fn)(void *);
typedef int  (*cuMemcpyHtoD_fn)(void *, const void *, size_t);
typedef int  (*cuMemcpyDtoH_fn)(void *, const void *, size_t);
typedef int  (*cuLaunchKernel_fn)(void *, unsigned, unsigned, unsigned,
                                  unsigned, unsigned, unsigned, void **, void **);
typedef int  (*cuCtxSynchronize_fn)(void);

typedef struct {
    void *lib;
    cuInit_fn init;
    cuDeviceGet_fn device_get;
    cuCtxCreate_fn ctx_create;
    cuModuleLoadData_fn module_load;
    cuModuleGetFunction_fn module_fn;
    cuMemAlloc_fn mem_alloc;
    cuMemFree_fn mem_free;
    cuMemcpyHtoD_fn h2d;
    cuMemcpyDtoH_fn d2h;
    cuLaunchKernel_fn launch;
    cuCtxSynchronize_fn sync;
    void *ctx;
    void *module;
    void *function;
} CuApi;

typedef int  (*hiprtcCreateProgram_fn)(void **, const char *, const char *, int,
                                       const char *const *, const char *const *);
typedef int  (*hiprtcCompileProgram_fn)(void *, int, const char *const *);
typedef int  (*hiprtcGetCodeSize_fn)(void *, size_t *);
typedef int  (*hiprtcGetCode_fn)(void *, char *);
typedef int  (*hiprtcDestroyProgram_fn)(void **);
typedef int  (*hipInit_fn)(unsigned);
typedef int  (*hipModuleLoadData_fn)(void **, const void *);
typedef int  (*hipModuleGetFunction_fn)(void **, void *, const char *);
typedef int  (*hipMalloc_fn)(void **, size_t);
typedef int  (*hipFree_fn)(void *);
typedef int  (*hipMemcpy_fn)(void *, const void *, size_t, int);
typedef int  (*hipModuleLaunchKernel_fn)(void *, unsigned, unsigned, unsigned,
                                         unsigned, unsigned, unsigned, unsigned,
                                         void *, void **, void *);
typedef int  (*hipDeviceSynchronize_fn)(void);

typedef struct {
    void *rtc_lib;
    void *runtime_lib;
    hiprtcCreateProgram_fn create;
    hiprtcCompileProgram_fn compile;
    hiprtcGetCodeSize_fn code_size;
    hiprtcGetCode_fn get_code;
    hiprtcDestroyProgram_fn destroy;
    hipInit_fn init;
    hipModuleLoadData_fn module_load;
    hipModuleGetFunction_fn module_fn;
    hipMalloc_fn mem_alloc;
    hipFree_fn mem_free;
    hipMemcpy_fn mem_copy;
    hipModuleLaunchKernel_fn launch;
    hipDeviceSynchronize_fn sync;
    void *program;
    void *module;
    void *function;
} HipApi;

static CuApi s_cu;
static HipApi s_hip;

#define LOAD(sym, type, name) do { \
    (sym) = (type)dlsym((name), #sym); \
    if (!(sym)) { snprintf(g_cf.last_err, sizeof(g_cf.last_err), \
                  "GPU: %s not found in vendor library", #sym); return -1; } \
} while (0)

static int gpu_cuda_init(void) {
    if (s_cu.lib) return 0;
    s_cu.lib = dlopen("libcuda.so", RTLD_LAZY);
    if (!s_cu.lib) {
        snprintf(g_cf.last_err, sizeof(g_cf.last_err),
                 "GPU: libcuda.so not available (CUDA driver not installed)");
        return -1;
    }
    LOAD(s_cu.init, cuInit_fn, s_cu.lib);
    LOAD(s_cu.device_get, cuDeviceGet_fn, s_cu.lib);
    LOAD(s_cu.ctx_create, cuCtxCreate_fn, s_cu.lib);
    LOAD(s_cu.module_load, cuModuleLoadData_fn, s_cu.lib);
    LOAD(s_cu.module_fn, cuModuleGetFunction_fn, s_cu.lib);
    LOAD(s_cu.mem_alloc, cuMemAlloc_fn, s_cu.lib);
    LOAD(s_cu.mem_free, cuMemFree_fn, s_cu.lib);
    LOAD(s_cu.h2d, cuMemcpyHtoD_fn, s_cu.lib);
    LOAD(s_cu.d2h, cuMemcpyDtoH_fn, s_cu.lib);
    LOAD(s_cu.launch, cuLaunchKernel_fn, s_cu.lib);
    LOAD(s_cu.sync, cuCtxSynchronize_fn, s_cu.lib);
    int dev = 0;
    if (s_cu.init(0) != 0 || s_cu.device_get(&dev, 0) != 0 ||
        s_cu.ctx_create(&s_cu.ctx, 0, dev) != 0) {
        snprintf(g_cf.last_err, sizeof(g_cf.last_err), "GPU: no usable CUDA device");
        return -1;
    }
    return 0;
}

static int gpu_hip_init(void) {
    if (s_hip.rtc_lib && s_hip.runtime_lib) return 0;
    s_hip.rtc_lib = dlopen("libhiprtc.so", RTLD_LAZY);
    if (!s_hip.rtc_lib) {
        snprintf(g_cf.last_err, sizeof(g_cf.last_err),
                 "GPU: libhiprtc.so not available (ROCm HIP runtime compilation not installed)");
        return -1;
    }
    s_hip.runtime_lib = dlopen("libamdhip64.so", RTLD_LAZY);
    if (!s_hip.runtime_lib) {
        snprintf(g_cf.last_err, sizeof(g_cf.last_err), "GPU: libamdhip64.so not available");
        return -1;
    }
    LOAD(s_hip.create, hiprtcCreateProgram_fn, s_hip.rtc_lib);
    LOAD(s_hip.compile, hiprtcCompileProgram_fn, s_hip.rtc_lib);
    LOAD(s_hip.code_size, hiprtcGetCodeSize_fn, s_hip.rtc_lib);
    LOAD(s_hip.get_code, hiprtcGetCode_fn, s_hip.rtc_lib);
    LOAD(s_hip.destroy, hiprtcDestroyProgram_fn, s_hip.rtc_lib);
    LOAD(s_hip.init, hipInit_fn, s_hip.runtime_lib);
    LOAD(s_hip.module_load, hipModuleLoadData_fn, s_hip.runtime_lib);
    LOAD(s_hip.module_fn, hipModuleGetFunction_fn, s_hip.runtime_lib);
    LOAD(s_hip.mem_alloc, hipMalloc_fn, s_hip.runtime_lib);
    LOAD(s_hip.mem_free, hipFree_fn, s_hip.runtime_lib);
    LOAD(s_hip.mem_copy, hipMemcpy_fn, s_hip.runtime_lib);
    LOAD(s_hip.launch, hipModuleLaunchKernel_fn, s_hip.runtime_lib);
    LOAD(s_hip.sync, hipDeviceSynchronize_fn, s_hip.runtime_lib);
    if (s_hip.init(0) != 0) {
        snprintf(g_cf.last_err, sizeof(g_cf.last_err), "GPU: hipInit failed");
        return -1;
    }
    return 0;
}

/* Returns 0 on success, -1 with g_cf.last_err set on failure. */
int cf_gpu_launch(const char *source, uint64_t *args, unsigned nargs,
                  unsigned char *globals, size_t globals_bytes,
                  unsigned blocks, unsigned threads) {
    if (!source || !args) {
        snprintf(g_cf.last_err, sizeof(g_cf.last_err), "GPU: null kernel or argument buffer");
        return -1;
    }
    char kname[32];
    snprintf(kname, sizeof(kname), "cf_k_%u",
             g_cf.main_core_id >= 0 ? (unsigned)g_cf.main_core_id : 0u);
    void *d_args = NULL, *d_globals = NULL;
    size_t arg_bytes = (size_t)(nargs ? nargs : 256u) * 8u;

    if (g_cf.target_arch == ARCH_CUDA) {
        if (gpu_cuda_init() != 0) return -1;
        if (s_cu.module_load(&s_cu.module, source) != 0 ||
            s_cu.module_fn(&s_cu.function, s_cu.module, kname) != 0) {
            snprintf(g_cf.last_err, sizeof(g_cf.last_err), "GPU: cannot load PTX kernel '%s'", kname);
            return -1;
        }
        if (s_cu.mem_alloc(&d_args, arg_bytes) != 0) {
            snprintf(g_cf.last_err, sizeof(g_cf.last_err), "GPU: device argument allocation failed");
            return -1;
        }
        if (globals_bytes && s_cu.mem_alloc(&d_globals, globals_bytes) != 0) {
            s_cu.mem_free(d_args);
            snprintf(g_cf.last_err, sizeof(g_cf.last_err), "GPU: device globals allocation failed");
            return -1;
        }
        s_cu.h2d(d_args, args, arg_bytes);
        if (d_globals && globals) s_cu.h2d(d_globals, globals, globals_bytes);
        void *params[] = {&d_args, &d_globals};
        int rc = s_cu.launch(s_cu.function, blocks, threads, 1, 0, 0, 0, params, NULL);
        rc |= s_cu.sync();
        if (rc == 0 && globals && d_globals) s_cu.d2h(globals, d_globals, globals_bytes);
        if (rc == 0) s_cu.d2h(args, d_args, arg_bytes);
        s_cu.mem_free(d_args);
        if (d_globals) s_cu.mem_free(d_globals);
        if (rc != 0) {
            snprintf(g_cf.last_err, sizeof(g_cf.last_err), "GPU: CUDA kernel launch failed");
            return -1;
        }
        return 0;
    }

    if (g_cf.target_arch == ARCH_HIP) {
        if (gpu_hip_init() != 0) return -1;
        const char *opts[] = {"-O2"};
        if (s_hip.create(&s_hip.program, source, "cf_kernel.hip", 0, NULL, NULL) != 0 ||
            s_hip.compile(s_hip.program, 1, opts) != 0) {
            snprintf(g_cf.last_err, sizeof(g_cf.last_err), "GPU: hiprtc could not compile the kernel");
            return -1;
        }
        size_t code_len = 0;
        s_hip.code_size(s_hip.program, &code_len);
        char code_object[4096];
        if (code_len > sizeof(code_object)) {
            snprintf(g_cf.last_err, sizeof(g_cf.last_err), "GPU: HIP code object too large");
            return -1;
        }
        s_hip.get_code(s_hip.program, code_object);
        if (s_hip.module_load(&s_hip.module, code_object) != 0 ||
            s_hip.module_fn(&s_hip.function, s_hip.module, kname) != 0) {
            snprintf(g_cf.last_err, sizeof(g_cf.last_err), "GPU: cannot load HIP kernel '%s'", kname);
            return -1;
        }
        if (s_hip.mem_alloc(&d_args, arg_bytes) != 0) {
            snprintf(g_cf.last_err, sizeof(g_cf.last_err), "GPU: device argument allocation failed");
            return -1;
        }
        if (globals_bytes && s_hip.mem_alloc(&d_globals, globals_bytes) != 0) {
            s_hip.mem_free(d_args);
            snprintf(g_cf.last_err, sizeof(g_cf.last_err), "GPU: device globals allocation failed");
            return -1;
        }
        s_hip.mem_copy(d_args, args, arg_bytes, 1);
        if (d_globals && globals) s_hip.mem_copy(d_globals, globals, globals_bytes, 1);
        void *params[] = {&d_args, &d_globals};
        int rc = s_hip.launch(s_hip.function, blocks, threads, 1, 1, 1, 1, 0, NULL, params, NULL);
        rc |= s_hip.sync();
        if (rc == 0 && globals && d_globals) s_hip.mem_copy(globals, d_globals, globals_bytes, 2);
        if (rc == 0) s_hip.mem_copy(args, d_args, arg_bytes, 2);
        s_hip.mem_free(d_args);
        if (d_globals) s_hip.mem_free(d_globals);
        if (rc != 0) {
            snprintf(g_cf.last_err, sizeof(g_cf.last_err), "GPU: HIP kernel launch failed");
            return -1;
        }
        return 0;
    }

    if (g_cf.target_arch == ARCH_METAL) {
        return cf_metal_launch(source, args, nargs, globals, globals_bytes, blocks, threads);
    }

    snprintf(g_cf.last_err, sizeof(g_cf.last_err), "GPU: no CUDA/HIP/Metal target selected");
    return -1;
}
