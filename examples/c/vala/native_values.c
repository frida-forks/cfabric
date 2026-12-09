#include "native_values.h"

NativeVector native_values_vector(double x, double y) {
    return (NativeVector){x, y};
}

NativePacked native_values_packed(uint8_t tag, double value) {
    return (NativePacked){tag, value};
}

void native_values_bump(NativePacked *packed) {
    packed->value += 1.0;
}

NativeBatch native_values_mix(int count, NativeVector vector, NativePacked packed) {
    return (NativeBatch){count + packed.tag, vector.x + packed.value,
                         vector.x + vector.y + packed.value + count,
                         {packed.tag, vector.x + vector.y * packed.tag + packed.value - count}};
}

NativeVector native_values_unpack(NativeBatch batch) {
    return (NativeVector){batch.total, batch.stamp.checksum};
}
