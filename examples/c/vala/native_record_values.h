#ifndef CFABRIC_EXAMPLE_NATIVE_RECORD_VALUES_H
#define CFABRIC_EXAMPLE_NATIVE_RECORD_VALUES_H

#include <glib.h>

typedef struct {
    int number;
    double multiplier;
    char *label;
} NativeRecord;

void native_records_copy(const NativeRecord *source, NativeRecord *result);
void native_records_clear(NativeRecord *record);
void native_records_make(int number, double multiplier, NativeRecord *result);
void native_records_transform(NativeRecord *input, int increment, NativeRecord *result, GError **error);

#endif
