/* ============================================================================
 * CFabric — Apple Metal launcher, in pure C (no Objective-C source, no link flags)
 *
 * Metal is an Objective-C API. Everything here is reached with dlopen + dlsym:
 * libobjc supplies objc_getClass/objc_msgSend and the autorelease pool helpers,
 * Metal.framework supplies MTLCreateSystemDefaultDevice/MTLSizeMake. Kernel
 * source (MSL) is compiled in-process with newLibraryWithSource, so the model
 * matches the CUDA/HIP launchers. All object handles are void * and every
 * message is a typed cast of objc_msgSend -- no struct-returning messages.
 *
 * Missing frameworks or a missing device produce a clear cf_last_error().
 * ============================================================================ */
#include "cfabric.h"
#include "cfabric_ir.h"

#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

typedef void  *(*objc_get_class_fn)(const char *);
typedef void  *(*objc_get_sel_fn)(const char *);
typedef void  *(*objc_msg_fn)(void *, void *, ...);
typedef void  *(*objc_pool_push_fn)(void);
typedef void   (*objc_pool_pop_fn)(void *);
typedef void  *(*mtl_create_device_fn)(void);
typedef struct { unsigned long long width, height, depth; } MTLSize;
typedef void *(*msg_dispatch_fn)(void *, void *, MTLSize, MTLSize);

/* Compiling MSL costs ~ms; reuse the library/function/pipeline across launches
 * when the source text is unchanged. Keyed by length + FNV-1a (collisions are
 * harmless here: a wrong hit would only compile a stale kernel once). */
static struct {
    uint64_t hash;
    size_t   len;
    void    *library;
    void    *function;
    void    *pipeline;
} s_pipeline_cache;

/* Command queue and device buffers are reused across launches of the same
 * shape; allocating them each time cost ~0.7 ms per kernel call. */
static struct {
    void  *queue;
    void  *args_buf;
    size_t args_bytes;
    void  *globals_buf;
    size_t globals_bytes;
} s_res_cache;

static uint64_t metal_hash(const char *s) {
    uint64_t h = 1469598103934665603ULL;
    while (*s) { h ^= (unsigned char)*s++; h *= 1099511628211ULL; }
    return h;
}

static struct {
    void *objc_lib;
    void *metal_lib;
    objc_get_class_fn get_class;
    objc_get_sel_fn   get_sel;
    objc_msg_fn       msg;
    objc_pool_push_fn pool_push;
    objc_pool_pop_fn  pool_pop;
    mtl_create_device_fn create_device;
    void *device;
} s_metal;

#define OBJC(type) ((type)(void *)s_metal.msg)

#define MLOAD(sym, type, lib, name) do { \
    (sym) = (type)dlsym((lib), #name); \
    if (!(sym)) { \
        snprintf(g_cf.last_err, sizeof(g_cf.last_err), \
                 "GPU/Metal: %s not found", #name); \
        return -1; \
    } \
} while (0)

static MTLSize metal_size(unsigned long long w, unsigned long long h,
                          unsigned long long d) {
    MTLSize s;
    s.width = w; s.height = h; s.depth = d;
    return s;
}

static int metal_init(void) {
    if (s_metal.device) return 0;
    s_metal.objc_lib = dlopen("/usr/lib/libobjc.A.dylib", RTLD_LAZY);
    if (!s_metal.objc_lib) s_metal.objc_lib = dlopen("libobjc", RTLD_LAZY);
    if (!s_metal.objc_lib) {
        snprintf(g_cf.last_err, sizeof(g_cf.last_err),
                 "GPU/Metal: Objective-C runtime not available");
        return -1;
    }
    s_metal.metal_lib = dlopen("/System/Library/Frameworks/Metal.framework/Metal", RTLD_LAZY);
    if (!s_metal.metal_lib) {
        snprintf(g_cf.last_err, sizeof(g_cf.last_err),
                 "GPU/Metal: Metal.framework not available");
        return -1;
    }
    MLOAD(s_metal.get_class, objc_get_class_fn, s_metal.objc_lib, objc_getClass);
    MLOAD(s_metal.get_sel, objc_get_sel_fn, s_metal.objc_lib, sel_registerName);
    MLOAD(s_metal.msg, objc_msg_fn, s_metal.objc_lib, objc_msgSend);
    MLOAD(s_metal.pool_push, objc_pool_push_fn, s_metal.objc_lib, objc_autoreleasePoolPush);
    MLOAD(s_metal.pool_pop, objc_pool_pop_fn, s_metal.objc_lib, objc_autoreleasePoolPop);
    MLOAD(s_metal.create_device, mtl_create_device_fn, s_metal.metal_lib, MTLCreateSystemDefaultDevice);
    s_metal.device = s_metal.create_device();
    if (!s_metal.device) {
        snprintf(g_cf.last_err, sizeof(g_cf.last_err), "GPU/Metal: no Metal device");
        return -1;
    }
    return 0;
}

static void metal_error(void *err, const char *what) {
    const char *text = "unknown error";
    if (err) {
        void *desc = OBJC(void *(*)(void *, void *))(err, s_metal.get_sel("localizedDescription"));
        if (desc) {
            const char *utf8 = (const char *)OBJC(void *(*)(void *, void *))(
                desc, s_metal.get_sel("UTF8String"));
            if (utf8) text = utf8;
        }
    }
    snprintf(g_cf.last_err, sizeof(g_cf.last_err), "GPU/Metal: %s: %s", what, text);
}

int cf_metal_launch(const char *source, uint64_t *args, unsigned nargs,
                    unsigned char *globals, size_t globals_bytes,
                    unsigned blocks, unsigned threads) {
    if (metal_init() != 0) return -1;
    if (!source) {
        snprintf(g_cf.last_err, sizeof(g_cf.last_err), "GPU/Metal: null kernel source");
        return -1;
    }
    void *pool = s_metal.pool_push();
    int rc = -1;
    void *library = NULL, *function = NULL, *pipeline = NULL;
    void *args_buf = NULL, *globals_buf = NULL, *queue = NULL;
    bool keep_pipeline = false;

    uint64_t hash = metal_hash(source);
    size_t slen = strlen(source);
    if (s_pipeline_cache.pipeline && s_pipeline_cache.hash == hash &&
        s_pipeline_cache.len == slen) {
        library  = s_pipeline_cache.library;
        function = s_pipeline_cache.function;
        pipeline = s_pipeline_cache.pipeline;
        keep_pipeline = true;
    } else {
        void *nsstring = s_metal.get_class("NSString");
        if (!nsstring) { snprintf(g_cf.last_err, sizeof(g_cf.last_err),
                                  "GPU/Metal: NSString class missing"); goto done; }
        void *src_str = OBJC(void *(*)(void *, void *, const char *))(
            nsstring, s_metal.get_sel("stringWithUTF8String:"), source);
        void *name_str = OBJC(void *(*)(void *, void *, const char *))(
            nsstring, s_metal.get_sel("stringWithUTF8String:"), "cf_k_0");
        if (!src_str || !name_str) goto done;

        /* Explicit no fast math: FMA contraction changes escape-time boundary
         * pixels in Mandelbrot and breaks CPU/GPU bit equality. */
        void *opts_cls = s_metal.get_class("MTLCompileOptions");
        void *opts = OBJC(void *(*)(void *, void *))(opts_cls, s_metal.get_sel("alloc"));
        if (opts) {
            opts = OBJC(void *(*)(void *, void *))(opts, s_metal.get_sel("init"));
            OBJC(void (*)(void *, void *, bool))(opts, s_metal.get_sel("setFastMathEnabled:"), false);
        }
        void *err = NULL;
        library = OBJC(void *(*)(void *, void *, void *, void *, void **))(
            s_metal.device, s_metal.get_sel("newLibraryWithSource:options:error:"),
            src_str, opts, &err);
        if (opts) OBJC(void (*)(void *, void *))(opts, s_metal.get_sel("release"));
        if (!library || err) { metal_error(err, "MSL compilation failed"); goto done; }

        function = OBJC(void *(*)(void *, void *, void *))(
            library, s_metal.get_sel("newFunctionWithName:"), name_str);
        if (!function) { snprintf(g_cf.last_err, sizeof(g_cf.last_err),
                                  "GPU/Metal: kernel cf_k_0 not found"); goto done; }
        err = NULL;
        pipeline = OBJC(void *(*)(void *, void *, void *, void **))(
            s_metal.device, s_metal.get_sel("newComputePipelineStateWithFunction:error:"),
            function, &err);
        if (!pipeline || err) { metal_error(err, "pipeline creation failed"); goto done; }

        if (s_pipeline_cache.pipeline) {
            OBJC(void (*)(void *, void *))(s_pipeline_cache.pipeline,
                                           s_metal.get_sel("release"));
            OBJC(void (*)(void *, void *))(s_pipeline_cache.function,
                                           s_metal.get_sel("release"));
            OBJC(void (*)(void *, void *))(s_pipeline_cache.library,
                                           s_metal.get_sel("release"));
        }
        s_pipeline_cache.hash = hash;
        s_pipeline_cache.len = slen;
        s_pipeline_cache.library = library;
        s_pipeline_cache.function = function;
        s_pipeline_cache.pipeline = pipeline;
        keep_pipeline = true;
    }

    size_t arg_bytes = (size_t)(nargs ? nargs : 256u) * 8u;
    if (!s_res_cache.args_buf || s_res_cache.args_bytes != arg_bytes) {
        if (s_res_cache.args_buf)
            OBJC(void (*)(void *, void *))(s_res_cache.args_buf, s_metal.get_sel("release"));
        s_res_cache.args_buf = OBJC(void *(*)(void *, void *, unsigned long long, unsigned long long))(
            s_metal.device, s_metal.get_sel("newBufferWithLength:options:"),
            (unsigned long long)arg_bytes, 0ULL);
        s_res_cache.args_bytes = arg_bytes;
    }
    args_buf = s_res_cache.args_buf;
    if (!args_buf) { snprintf(g_cf.last_err, sizeof(g_cf.last_err),
                              "GPU/Metal: argument buffer allocation failed"); goto done; }
    /* Bind a buffer for every kernel argument, even when the program has no
     * globals: Metal requires all device arguments to be bound at encode time. */
    size_t gbytes = globals_bytes ? globals_bytes : 1u;
    if (!s_res_cache.globals_buf || s_res_cache.globals_bytes != gbytes) {
        if (s_res_cache.globals_buf)
            OBJC(void (*)(void *, void *))(s_res_cache.globals_buf, s_metal.get_sel("release"));
        s_res_cache.globals_buf = OBJC(void *(*)(void *, void *, unsigned long long, unsigned long long))(
            s_metal.device, s_metal.get_sel("newBufferWithLength:options:"),
            (unsigned long long)gbytes, 0ULL);
        s_res_cache.globals_bytes = gbytes;
    }
    globals_buf = s_res_cache.globals_buf;
    if (!globals_buf) { snprintf(g_cf.last_err, sizeof(g_cf.last_err),
                                 "GPU/Metal: globals buffer allocation failed"); goto done; }

    void *ap = OBJC(void *(*)(void *, void *))(args_buf, s_metal.get_sel("contents"));
    if (args) memcpy(ap, args, arg_bytes);  /* NULL args: use resident device buffer */
    if (globals_buf && globals) {
        void *gp = OBJC(void *(*)(void *, void *))(globals_buf, s_metal.get_sel("contents"));
        memcpy(gp, globals, globals_bytes);
    }

    if (!s_res_cache.queue)
        s_res_cache.queue = OBJC(void *(*)(void *, void *))(
            s_metal.device, s_metal.get_sel("newCommandQueue"));
    queue = s_res_cache.queue;
    if (!queue) { snprintf(g_cf.last_err, sizeof(g_cf.last_err),
                           "GPU/Metal: command queue creation failed"); goto done; }
    void *cb = OBJC(void *(*)(void *, void *))(queue, s_metal.get_sel("commandBuffer"));
    void *enc = OBJC(void *(*)(void *, void *))(cb, s_metal.get_sel("computeCommandEncoder"));
    OBJC(void (*)(void *, void *, void *))(enc, s_metal.get_sel("setComputePipelineState:"), pipeline);
    OBJC(void (*)(void *, void *, void *, unsigned long long, unsigned long long))(
        enc, s_metal.get_sel("setBuffer:offset:atIndex:"), args_buf, 0ULL, 0ULL);
    OBJC(void (*)(void *, void *, void *, unsigned long long, unsigned long long))(
        enc, s_metal.get_sel("setBuffer:offset:atIndex:"), globals_buf, 0ULL, 1ULL);

    /* Scalar [[thread_position_in_grid]] reads the X dimension only, so put
     * all workers there; a Y/Z grid would make every thread see tid == 0. */
    unsigned total = blocks * threads ? blocks * threads : 1u;
    unsigned tg = (total % 256u == 0) ? 256u : 1u;
    MTLSize group = metal_size(tg, 1, 1);
    MTLSize count = metal_size(total, 1, 1);
    OBJC(msg_dispatch_fn)(enc, s_metal.get_sel("dispatchThreads:threadsPerThreadgroup:"),
                           count, group);
    OBJC(void (*)(void *, void *))(enc, s_metal.get_sel("endEncoding"));
    OBJC(void (*)(void *, void *))(cb, s_metal.get_sel("commit"));
    OBJC(void (*)(void *, void *))(cb, s_metal.get_sel("waitUntilCompleted"));

    if (args) memcpy(args, ap, arg_bytes);
    if (globals_buf && globals) {
        void *gp = OBJC(void *(*)(void *, void *))(globals_buf, s_metal.get_sel("contents"));
        memcpy(globals, gp, globals_bytes);
    }
    rc = 0;

done:
    /* queue and buffers are owned by s_res_cache and reused across launches. */
    if (!keep_pipeline) {
        if (pipeline) OBJC(void (*)(void *, void *))(pipeline, s_metal.get_sel("release"));
        if (function) OBJC(void (*)(void *, void *))(function, s_metal.get_sel("release"));
        if (library)  OBJC(void (*)(void *, void *))(library, s_metal.get_sel("release"));
    }
    s_metal.pool_pop(pool);
    return rc;
}

void *cf_gpu_args_ptr(void) {
    if (!s_res_cache.args_buf) return NULL;
    return OBJC(void *(*)(void *, void *))(
        s_res_cache.args_buf, s_metal.get_sel("contents"));
}

void *cf_gpu_globals_ptr(void) {
    if (!s_res_cache.globals_buf) return NULL;
    return OBJC(void *(*)(void *, void *))(
        s_res_cache.globals_buf, s_metal.get_sel("contents"));
}

/* Batched submission: one command buffer, one wait, up to 64 kernels.
 * Buffers are created per call (static array, no allocator) and released after
 * the copy-back; the compiled pipeline and queue remain cached. */
int cf_gpu_launch_batch(const char *source, const void *calls_v, int ncalls,
                        unsigned blocks, unsigned threads) {
    const CfGpuCall *calls = (const CfGpuCall *)calls_v;
#define CF_METAL_MAX_BATCH 64
    if (metal_init() != 0) return -1;
    if (!source || !calls || ncalls < 1 || ncalls > CF_METAL_MAX_BATCH) {
        snprintf(g_cf.last_err, sizeof(g_cf.last_err),
                 "GPU/Metal: invalid batch (max %d calls)", CF_METAL_MAX_BATCH);
        return -1;
    }
    void *pool = s_metal.pool_push();
    int rc = -1;
    void *library = NULL, *function = NULL, *pipeline = NULL;
    bool keep_pipeline = false;
    void *args_buf[CF_METAL_MAX_BATCH] = {0};
    void *globals_buf[CF_METAL_MAX_BATCH] = {0};

    uint64_t hash = metal_hash(source);
    size_t slen = strlen(source);
    if (s_pipeline_cache.pipeline && s_pipeline_cache.hash == hash &&
        s_pipeline_cache.len == slen) {
        library = s_pipeline_cache.library;
        function = s_pipeline_cache.function;
        pipeline = s_pipeline_cache.pipeline;
        keep_pipeline = true;
    } else {
        void *nsstring = s_metal.get_class("NSString");
        void *src_str = nsstring ? OBJC(void *(*)(void *, void *, const char *))(
            nsstring, s_metal.get_sel("stringWithUTF8String:"), source) : NULL;
        void *name_str = nsstring ? OBJC(void *(*)(void *, void *, const char *))(
            nsstring, s_metal.get_sel("stringWithUTF8String:"), "cf_k_0") : NULL;
        void *opts_cls = s_metal.get_class("MTLCompileOptions");
        void *opts = OBJC(void *(*)(void *, void *))(opts_cls, s_metal.get_sel("alloc"));
        if (opts) {
            opts = OBJC(void *(*)(void *, void *))(opts, s_metal.get_sel("init"));
            OBJC(void (*)(void *, void *, bool))(opts, s_metal.get_sel("setFastMathEnabled:"), false);
        }
        void *err = NULL;
        if (src_str) library = OBJC(void *(*)(void *, void *, void *, void *, void **))(
            s_metal.device, s_metal.get_sel("newLibraryWithSource:options:error:"),
            src_str, opts, &err);
        if (opts) OBJC(void (*)(void *, void *))(opts, s_metal.get_sel("release"));
        if (library) function = OBJC(void *(*)(void *, void *, void *))(
            library, s_metal.get_sel("newFunctionWithName:"), name_str);
        if (function) {
            err = NULL;
            pipeline = OBJC(void *(*)(void *, void *, void *, void **))(
                s_metal.device, s_metal.get_sel("newComputePipelineStateWithFunction:error:"),
                function, &err);
        }
        if (!pipeline) { metal_error(err, "batched MSL compilation failed"); goto done; }
        if (s_pipeline_cache.pipeline) {
            OBJC(void (*)(void *, void *))(s_pipeline_cache.pipeline, s_metal.get_sel("release"));
            OBJC(void (*)(void *, void *))(s_pipeline_cache.function, s_metal.get_sel("release"));
            OBJC(void (*)(void *, void *))(s_pipeline_cache.library, s_metal.get_sel("release"));
        }
        s_pipeline_cache.hash = hash; s_pipeline_cache.len = slen;
        s_pipeline_cache.library = library;
        s_pipeline_cache.function = function;
        s_pipeline_cache.pipeline = pipeline;
        keep_pipeline = true;
    }

    if (!s_res_cache.queue)
        s_res_cache.queue = OBJC(void *(*)(void *, void *))(
            s_metal.device, s_metal.get_sel("newCommandQueue"));
    void *cb = OBJC(void *(*)(void *, void *))(s_res_cache.queue,
                                               s_metal.get_sel("commandBuffer"));
    void *enc = OBJC(void *(*)(void *, void *))(cb, s_metal.get_sel("computeCommandEncoder"));
    OBJC(void (*)(void *, void *, void *))(enc, s_metal.get_sel("setComputePipelineState:"), pipeline);

    unsigned total = blocks * threads ? blocks * threads : 1u;
    unsigned tg = (total % 256u == 0) ? 256u : 1u;
    MTLSize group = metal_size(tg, 1, 1);
    MTLSize count = metal_size(total, 1, 1);

    for (int i = 0; i < ncalls; i++) {
        size_t abytes = (size_t)(calls[i].nargs ? calls[i].nargs : 256u) * 8u;
        args_buf[i] = OBJC(void *(*)(void *, void *, unsigned long long, unsigned long long))(
            s_metal.device, s_metal.get_sel("newBufferWithLength:options:"),
            (unsigned long long)abytes, 0ULL);
        if (!args_buf[i]) { snprintf(g_cf.last_err, sizeof(g_cf.last_err),
                                     "GPU/Metal: batch argument buffer failed"); goto done; }
        size_t gbytes = calls[i].globals_bytes ? calls[i].globals_bytes : 1u;
        globals_buf[i] = OBJC(void *(*)(void *, void *, unsigned long long, unsigned long long))(
            s_metal.device, s_metal.get_sel("newBufferWithLength:options:"),
            (unsigned long long)gbytes, 0ULL);
        if (!globals_buf[i]) { snprintf(g_cf.last_err, sizeof(g_cf.last_err),
                                        "GPU/Metal: batch globals buffer failed"); goto done; }
        void *ap = OBJC(void *(*)(void *, void *))(args_buf[i], s_metal.get_sel("contents"));
        memcpy(ap, calls[i].args, abytes);
        if (calls[i].globals) {
            void *gp = OBJC(void *(*)(void *, void *))(globals_buf[i], s_metal.get_sel("contents"));
            memcpy(gp, calls[i].globals, calls[i].globals_bytes);
        }
        OBJC(void (*)(void *, void *, void *, unsigned long long, unsigned long long))(
            enc, s_metal.get_sel("setBuffer:offset:atIndex:"), args_buf[i], 0ULL, 0ULL);
        OBJC(void (*)(void *, void *, void *, unsigned long long, unsigned long long))(
            enc, s_metal.get_sel("setBuffer:offset:atIndex:"), globals_buf[i], 0ULL, 1ULL);
        OBJC(msg_dispatch_fn)(enc, s_metal.get_sel("dispatchThreads:threadsPerThreadgroup:"),
                              count, group);
    }
    OBJC(void (*)(void *, void *))(enc, s_metal.get_sel("endEncoding"));
    OBJC(void (*)(void *, void *))(cb, s_metal.get_sel("commit"));
    OBJC(void (*)(void *, void *))(cb, s_metal.get_sel("waitUntilCompleted"));
    for (int i = 0; i < ncalls; i++) {
        void *ap = OBJC(void *(*)(void *, void *))(args_buf[i], s_metal.get_sel("contents"));
        memcpy(calls[i].args, ap, (size_t)(calls[i].nargs ? calls[i].nargs : 256u) * 8u);
        if (calls[i].globals) {
            void *gp = OBJC(void *(*)(void *, void *))(globals_buf[i], s_metal.get_sel("contents"));
            memcpy(calls[i].globals, gp, calls[i].globals_bytes);
        }
    }
    rc = 0;

done:
    for (int i = 0; i < ncalls; i++) {
        if (globals_buf[i]) OBJC(void (*)(void *, void *))(globals_buf[i], s_metal.get_sel("release"));
        if (args_buf[i]) OBJC(void (*)(void *, void *))(args_buf[i], s_metal.get_sel("release"));
    }
    if (!keep_pipeline) {
        if (pipeline) OBJC(void (*)(void *, void *))(pipeline, s_metal.get_sel("release"));
        if (function) OBJC(void (*)(void *, void *))(function, s_metal.get_sel("release"));
        if (library) OBJC(void (*)(void *, void *))(library, s_metal.get_sel("release"));
    }
    s_metal.pool_pop(pool);
    return rc;
#undef CF_METAL_MAX_BATCH
}
