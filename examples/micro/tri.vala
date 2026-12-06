using GLib;

public class SumSqApp {
    public static int main(string[] args) {
        var acc = 0;
        for (int i = 1; i <= 10; i++) {
            acc += i * i;
        }
        stdout.printf("%lld\n", (long long)acc);
        return 0;
    }
}
