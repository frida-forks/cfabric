#include "gpu_compile_cuda.h"
#include "gpu_compile_fold.h"

#include <cuda_runtime.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check(cudaError_t result, const char *action) {
    if (result == cudaSuccess) return;
    fprintf(stderr, "gpu-compile: CUDA %s: %s\n", action, cudaGetErrorString(result));
    exit(1);
}

static struct {
    cudaStream_t stream;
    cudaEvent_t start, finish;
    void *host, *mapped, *device;
    size_t host_capacity, device_capacity, bytes;
    int profile;
} fold;

static const cudaDeviceProp *device_properties(void) {
    static cudaDeviceProp info;
    if (!info.name[0]) {
        int device;
        check(cudaGetDevice(&device), "get device");
        check(cudaGetDeviceProperties(&info, device), "get device properties");
    }
    return &info;
}

const char *cuda_fold_device(void) {
    return device_properties()->name;
}

int cuda_fold_can_map(void) {
    return device_properties()->integrated && device_properties()->canMapHostMemory;
}

void *cuda_fold_buffer(size_t bytes) {
    if (bytes > fold.host_capacity) {
        if (fold.host) check(cudaFreeHost(fold.host), "release pinned storage");
        unsigned flags = cuda_fold_can_map() ? cudaHostAllocMapped : cudaHostAllocDefault;
        check(cudaHostAlloc(&fold.host, bytes, flags), "allocate pinned storage");
        if (flags) check(cudaHostGetDevicePointer(&fold.mapped, fold.host, 0), "map pinned storage");
        fold.host_capacity = bytes;
    }
    return fold.host;
}

static __global__ void fold_kernel(void *packet, unsigned jobs, unsigned stride) {
    unsigned tid = blockIdx.x * blockDim.x + threadIdx.x;
    if (tid >= jobs) return;
    const FoldJob *table = (const FoldJob *)packet;
    FoldNode *nodes = (FoldNode *)((char *)packet + jobs * sizeof(FoldJob));
    fold_function_stride(nodes + table[tid].start, table[tid].count, stride);
}

static __global__ void stream_kernel(uint64_t *packet, unsigned words) {
    unsigned tid = blockIdx.x * blockDim.x + threadIdx.x;
    unsigned grid = gridDim.x * blockDim.x;
    for (unsigned i = tid; i < words; i += grid) packet[i] ^= 0x5555555555555555ULL;
}

static void prepare_stream(void) {
    if (!fold.stream)
        check(cudaStreamCreateWithFlags(&fold.stream, cudaStreamNonBlocking), "create stream");
}

static void launch(void *buffer, unsigned jobs, unsigned stride, unsigned words,
                   unsigned grid, unsigned group, int profile) {
    fold.profile = profile;
    if (profile) {
        if (!fold.start) {
            check(cudaEventCreate(&fold.start), "create start event");
            check(cudaEventCreate(&fold.finish), "create finish event");
        }
        check(cudaEventRecord(fold.start, fold.stream), "record start event");
    }
    if (words)
        stream_kernel<<<grid / group, group, 0, fold.stream>>>((uint64_t *)buffer, words);
    else
        fold_kernel<<<grid / group, group, 0, fold.stream>>>(buffer, jobs, stride ? stride : 1);
    check(cudaGetLastError(), "submit kernel");
    if (profile) check(cudaEventRecord(fold.finish, fold.stream), "record finish event");
}

void cuda_fold_begin(const void *packet, size_t bytes, unsigned jobs,
                     unsigned stride, unsigned words, unsigned grid, unsigned group,
                     int profile) {
    prepare_stream();
    if (bytes > fold.device_capacity) {
        if (fold.device) check(cudaFree(fold.device), "release device storage");
        check(cudaMalloc(&fold.device, bytes), "allocate device storage");
        fold.device_capacity = bytes;
    }
    fold.bytes = bytes;
    if (packet) {
        void *staging = cuda_fold_buffer(bytes);
        if (staging != packet) memcpy(staging, packet, bytes);
        check(cudaMemcpyAsync(fold.device, fold.host, bytes, cudaMemcpyHostToDevice, fold.stream),
              "upload packet");
    }
    launch(fold.device, jobs, stride, words, grid, group, profile);
    if (packet)
        check(cudaMemcpyAsync(fold.host, fold.device, bytes, cudaMemcpyDeviceToHost, fold.stream),
              "download packet");
}

void cuda_fold_mapped_begin(unsigned jobs, unsigned group, unsigned stride, int profile) {
    prepare_stream();
    unsigned grid = ((jobs + group - 1) / group) * group;
    launch(fold.mapped, jobs, stride, 0, grid, group, profile);
}

int64_t cuda_fold_end(void *packet) {
    check(cudaStreamSynchronize(fold.stream), "wait for kernel");
    if (packet && packet != fold.host) memcpy(packet, fold.host, fold.bytes);
    if (!fold.profile) return 0;
    float ms;
    check(cudaEventElapsedTime(&ms, fold.start, fold.finish), "read device time");
    return (int64_t)(ms * 1000000.0);
}

void cuda_fold_read(void *packet, size_t bytes) {
    check(cudaMemcpy(packet, fold.device, bytes, cudaMemcpyDeviceToHost), "read resident packet");
}

void cuda_fold_close(void) {
    if (fold.finish) check(cudaEventDestroy(fold.finish), "destroy finish event");
    if (fold.start) check(cudaEventDestroy(fold.start), "destroy start event");
    if (fold.host) check(cudaFreeHost(fold.host), "release pinned staging storage");
    if (fold.device) check(cudaFree(fold.device), "release device storage");
    if (fold.stream) check(cudaStreamDestroy(fold.stream), "destroy stream");
}
