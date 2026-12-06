using GLib;

public class TriApp {
    public static int main(string[] args) {
        var acc = 0;
        for (int i = 1; i <= 12; i++) {
            acc += i;
        }
        stdout.printf("%lld\n", (long long)acc);
        return 0;
    }
}
