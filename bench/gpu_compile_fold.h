/* Use the same fold loop on the host, in CUDA, and in Metal Shading Language. */
#ifndef CF_GPU_COMPILE_FOLD_H
#define CF_GPU_COMPILE_FOLD_H

#include <stdint.h>

#ifdef __CUDACC__
#define FOLD_DEVICE
#define FOLD_INLINE static __device__ __forceinline__
#define FOLD_SHARED(...) __VA_ARGS__
#elif defined(__APPLE__)
#define FOLD_DEVICE
#define FOLD_INLINE static inline
#define FOLD_SHARED(...) __VA_ARGS__ static const char fold_msl[] = #__VA_ARGS__;
#else
#define FOLD_DEVICE
#define FOLD_INLINE static inline
#define FOLD_SHARED(...) __VA_ARGS__
#endif
FOLD_SHARED(
typedef enum {
    FOLD_UNKNOWN, FOLD_CONST, FOLD_COPY, FOLD_ADD, FOLD_SUB, FOLD_MUL,
    FOLD_AND, FOLD_OR, FOLD_XOR, FOLD_SHL, FOLD_LSR, FOLD_NEG, FOLD_NOT, FOLD_BOOL_NOT,
    FOLD_SXTB, FOLD_SXTH, FOLD_SXTW, FOLD_UXTB, FOLD_UXTH, FOLD_UXTW,
} FoldOp;

enum { FOLD_NO_WIRE = 65535 };

typedef struct {
    uint64_t value;
    uint16_t left, right;
    uint8_t op, known;
    uint16_t padding;
} FoldNode;

typedef struct {
    uint32_t start, count;
} FoldJob;

FOLD_INLINE uint64_t fold_sign_extend(uint64_t a, uint32_t bits) {
    uint64_t sign = (uint64_t)1 << (bits - 1u);
    return ((a & (sign * 2u - 1u)) ^ sign) - sign;
}

FOLD_INLINE void fold_function_stride(FOLD_DEVICE FoldNode *nodes, uint32_t count, uint32_t stride) {
    for (uint32_t i = 0; i < count; i++) {
        FOLD_DEVICE FoldNode *n = nodes + i * stride;
        if (n->op == FOLD_CONST) {
            n->known = 1;
            continue;
        }
        n->known = 0;
        n->value = 0;
        if (n->left >= i || !nodes[n->left * stride].known) continue;
        uint64_t a = nodes[n->left * stride].value;
        uint64_t b = 0;
        if (n->right != FOLD_NO_WIRE) {
            if (n->right >= i || !nodes[n->right * stride].known) continue;
            b = nodes[n->right * stride].value;
        }
        switch (n->op) {
        case FOLD_COPY:     n->value = a; break;
        case FOLD_ADD:      n->value = a + b; break;
        case FOLD_SUB:      n->value = a - b; break;
        case FOLD_MUL:      n->value = a * b; break;
        case FOLD_AND:      n->value = a & b; break;
        case FOLD_OR:       n->value = a | b; break;
        case FOLD_XOR:      n->value = a ^ b; break;
        case FOLD_SHL:      n->value = a << (b & 63u); break;
        case FOLD_LSR:      n->value = a >> (b & 63u); break;
        case FOLD_NEG:      n->value = 0 - a; break;
        case FOLD_NOT:      n->value = ~a; break;
        case FOLD_BOOL_NOT: n->value = !a; break;
        case FOLD_SXTB:     n->value = fold_sign_extend(a, 8); break;
        case FOLD_SXTH:     n->value = fold_sign_extend(a, 16); break;
        case FOLD_SXTW:     n->value = fold_sign_extend(a, 32); break;
        case FOLD_UXTB:     n->value = (uint8_t)a; break;
        case FOLD_UXTH:     n->value = (uint16_t)a; break;
        case FOLD_UXTW:     n->value = (uint32_t)a; break;
        default: continue;
        }
        n->known = 1;
    }
}

FOLD_INLINE void fold_function(FOLD_DEVICE FoldNode *nodes, uint32_t count) {
    fold_function_stride(nodes, count, 1);
}
)
#undef FOLD_SHARED
#undef FOLD_DEVICE
#undef FOLD_INLINE

#endif
