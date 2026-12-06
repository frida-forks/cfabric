int main(void) {
    auto a = 0;
    auto b = 1;
    for (int i = 0; i < 10; i++) {
        auto c = a + b;
        a = b;
        b = c;
    }
    std::cout << a << std::endl;
    return 0;
}
