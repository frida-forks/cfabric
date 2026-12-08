function add(left: any, right: any): any {
    return left + right;
}

export function main(): void {
    let value: any = 40;
    value = add(value, 2);
    const count: number = value;
    console.log("Numeric + = " + count);

    value = add(value, " bolts");
    const description: string = value;
    console.log("String + = " + description);

    console.log("Boolean = " + add(false, ""));
    console.log("Null = " + add(null, ""));
    console.log("Undefined = " + add(undefined, ""));
}
