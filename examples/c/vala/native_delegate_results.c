#include "native_delegate_results.h"
#include <stdlib.h>

static int released;
static int *borrowed;

static int apply(int number, void *target, double scale) {
    return (int)(number * scale) + *(int *)target;
}

static void release(void *target) {
    released++;
    free(target);
}

NativeTransform make_transform(int offset, void **target, NativeTransformDestroy *destroy) {
    *target = NULL;
    *destroy = NULL;
    if (offset < 0) {
        return NULL;
    }
    int *data = malloc(sizeof(*data));
    if (!data) {
        abort();
    }
    *data = offset;
    *target = data;
    *destroy = release;
    return apply;
}

NativeTransform make_positioned_transform(void **target, NativeTransformDestroy *destroy,
                                          int first, int second) {
    return make_transform(first + second, target, destroy);
}

NativeTransform return_transform(NativeTransform transform, void *target, NativeTransformDestroy destroy,
                                 void **result_target, NativeTransformDestroy *result_destroy) {
    *result_target = target;
    *result_destroy = destroy;
    return transform;
}

int released_transforms(void) {
    return released;
}

void install_borrowed_transform(int offset) {
    if (borrowed) abort();
    borrowed = malloc(sizeof(*borrowed));
    if (!borrowed) abort();
    *borrowed = offset;
}

NativeTransform borrow_transform(void **target, int first, int second) {
    *target = borrowed;
    return borrowed && first == 1 && second == 2 ? apply : NULL;
}

void release_borrowed_transform(void) {
    if (!borrowed) return;
    release(borrowed);
    borrowed = NULL;
}
