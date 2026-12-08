function main(): number {
    const midpoint = average(39, 44);
    const adjustment: number = .5;
    return midpoint + adjustment;
}

function average(a: number, b: number): number {
    return (a + b) / 2;
}
