#ifndef CF_GPU_COMPILE_CUDA_H
#define CF_GPU_COMPILE_CUDA_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

const char *cuda_fold_device(void);
int cuda_fold_can_map(void);
void *cuda_fold_buffer(size_t bytes);
void cuda_fold_begin(const void *packet, size_t bytes, unsigned jobs,
                     unsigned stride, unsigned words, unsigned grid, unsigned group,
                     int profile);
void cuda_fold_mapped_begin(unsigned jobs, unsigned group, unsigned stride, int profile);
int64_t cuda_fold_end(void *packet);
void cuda_fold_read(void *packet, size_t bytes);
void cuda_fold_close(void);

#ifdef __cplusplus
}
#endif
#endif
