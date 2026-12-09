#ifndef CFABRIC_EXAMPLE_NATIVE_DELEGATE_RESULTS_H
#define CFABRIC_EXAMPLE_NATIVE_DELEGATE_RESULTS_H

typedef int (*NativeTransform)(int number, void *target, double scale);
typedef void (*NativeTransformDestroy)(void *target);

NativeTransform make_transform(int offset, void **target, NativeTransformDestroy *destroy);
NativeTransform make_positioned_transform(void **target, int first,
                                          NativeTransformDestroy *destroy, int second);
NativeTransform return_transform(NativeTransform transform, void *target, NativeTransformDestroy destroy,
                                 void **result_target, NativeTransformDestroy *result_destroy);
int released_transforms(void);
void install_borrowed_transform(int offset);
NativeTransform borrow_transform(void **target, int first, int second);
void release_borrowed_transform(void);

#endif
