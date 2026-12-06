int dot_product (int[] left, int[] right) {
    var result = 0;
    for (var i = 0; i < left.length; i++) {
        result += left[i] * right[i];
    }
    return result;
}

void main () {
    int[] samples = { 1, 2, 3 };
    var weights = new int[3];
    for (var i = 0; i < weights.length; i++) {
        weights[i] = i + 4;
    }

    var total = 0;
    foreach (var sample in samples) {
        total += sample;
    }

    print ("sum=%d dot=%d\n", total, dot_product (samples, weights));
}
