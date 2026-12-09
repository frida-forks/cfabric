#include "native_record_values.h"
#include <stdlib.h>

void native_records_copy(const NativeRecord *source, NativeRecord *result) {
    *result = *source;
    result->label = g_strdup(source->label);
}

void native_records_clear(NativeRecord *record) {
    g_clear_pointer(&record->label, g_free);
}

void native_records_make(int number, double multiplier, NativeRecord *result) {
    if (result->label) {
        abort();
    }
    *result = (NativeRecord){number, multiplier, g_strdup("before")};
}

void native_records_transform(NativeRecord *input, int increment, NativeRecord *result, GError **error) {
    if (increment < 0) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "negative increment");
        return;
    }
    *result = (NativeRecord){(int)(input->number * input->multiplier) + increment, input->multiplier,
                             g_strdup("after")};
    input->number = -1;
}
