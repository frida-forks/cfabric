function describe(item: string, count: number, ready: boolean): string {
    const heading = "Inventory" + ": ";
    return heading + item + " x" + count + ", ready=" + ready;
}

export function main(): void {
    const message = describe("bolt", 42, true);
    console.log(message);
    console.log("Grouped sum = " + (4 + 2));
    console.log("Left to right = " + 4 + 2);

    const high = "\uD83C";
    const low = "\uDF55";
    console.log("Unicode = " + high + low);
}
