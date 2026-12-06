int main (string[] args) {
    var rate = 1.5;
    var count = 4;
    var total = rate * count;
    var unit = args.length > 1 ? args[1] : "units";

    print ("%.2f %s (%d whole)\n", total, unit, (int) total);
    return 0;
}
