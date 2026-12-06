function fir(n) {
    let acc = 0;
    for (let i = 0; i < n; i++) {
        acc += i * 3 + 1;
    }
    return acc;
}

function main() {
    let r = fir(6);
    console.log(r);
    return 0;
}
