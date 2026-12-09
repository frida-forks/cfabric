int main () {
    NativeValues.Vector vector = NativeValues.vector (18.0, 20.0);
    NativeValues.Packed packed = NativeValues.packed (2, 2.0);
    NativeValues.bump (ref packed);
    if (packed.tag != 2 || packed.value != 3.0) return 1;
    NativeValues.Batch batch = NativeValues.mix (vector, 1, packed);
    if (batch.count != 3 || batch.single != 21.0 || batch.total != 42.0 ||
        batch.stamp.tag != 2 || batch.stamp.checksum != 60.0)
        return 2;
    NativeValues.Vector unpacked = NativeValues.unpack (batch);
    if (unpacked.x != 42.0 || unpacked.y != 60.0) return 3;
    print ("native struct values: %d\n", (int) batch.total);
    return 0;
}
