struct Counter {
    private int current;
    private int limit;

    public Counter (int limit) {
        this.limit = limit;
    }

    public int? next_value () {
        if (current >= limit) return null;
        return current++;
    }
}

class CountUp {
    public Counter iterator () {
        return Counter (4);
    }
}

void main () {
    int total = 0;
    foreach (var number in new CountUp ()) {
        total += (int)number;
    }
    print ("%d\n", total);
}
