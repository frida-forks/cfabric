import std.stdio;

long gcd(long a, long b) {
    while (b != 0) {
        auto t = a % b;
        a = b;
        b = t;
    }
    return a;
}

void main() {
    long sum = 0;
    foreach (i; 1 .. 11) {
        sum += i * i;
    }
    writeln(sum);
    writeln(gcd(48, 18));
}
