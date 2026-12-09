#ifndef CFABRIC_EXAMPLE_NATIVE_VALUES_H
#define CFABRIC_EXAMPLE_NATIVE_VALUES_H

#include <stdint.h>

typedef struct {
    double x;
    double y;
} NativeVector;

typedef struct __attribute__((packed)) {
    uint8_t tag;
    double value;
} NativePacked;

typedef struct __attribute__((packed)) {
    uint8_t tag;
    double checksum;
} NativeStamp;

typedef struct {
    int count;
    double single;
    double total;
    NativeStamp stamp;
} NativeBatch;

NativeVector native_values_vector(double x, double y);
NativePacked native_values_packed(uint8_t tag, double value);
void native_values_bump(NativePacked *packed);
NativeBatch native_values_mix(int count, NativeVector vector, NativePacked packed);
NativeVector native_values_unpack(NativeBatch batch);

#endif
