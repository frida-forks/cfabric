function factorial(n: number): number {
    if (n <= 1) {
        return 1;
    }
    return n * factorial(n - 1);
}

function main(): number {
    const input = 5;
    const valid: boolean = input >= 0 && input <= 5;
    if (valid) {
        return factorial(input);
    } else {
        return 1;
    }
}
