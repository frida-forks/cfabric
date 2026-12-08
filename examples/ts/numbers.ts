function show(label: string, value: number): void {
    console.log(label + value);
}

export function main(): void {
    show("Exact integer = ", 1000000000000001);
    show("Negative zero = ", -0);
    show("Infinity = ", 1 / 0);
    show("NaN = ", 0 / 0);
    show("Fixed = ", 1e-6);
    show("Scientific = ", 1e-7);
    show("Smallest positive = ", 5e-324);
}
