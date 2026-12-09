#ifndef CF_VEC_H
#define CF_VEC_H

#include <stdint.h>
#include <stdlib.h>

#define CF_VEC(Type) struct { Type *data; size_t count, capacity; }

/* Start with a zero-initialized vector. On failure, data and capacity remain
 * valid. A successful growth invalidates pointers into the old allocation. */
static inline void *cf_vec_reserve_exact(void *data, size_t *capacity, size_t count, size_t element_size) {
    if (!element_size || count > SIZE_MAX / element_size) return NULL;
    if (count <= *capacity) return data;
    void *result = realloc(data, count * element_size);
    if (result) *capacity = count;
    return result;
}

static inline void *cf_vec_reserve(void *data, size_t *capacity, size_t count, size_t element_size) {
    if (!element_size || count > SIZE_MAX / element_size) return NULL;
    if (count <= *capacity) return data;

    size_t max_capacity = SIZE_MAX / element_size;
    size_t next = 8;
    if (*capacity) next = *capacity <= max_capacity / 2 ? *capacity * 2 : max_capacity;
    if (next > max_capacity) next = max_capacity;
    if (next < count) next = count;

    return cf_vec_reserve_exact(data, capacity, next, element_size);
}

#endif
