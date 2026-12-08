import NativeMath from "./native/NativeMath.js";

function main(): number {
    const scaled = NativeMath.scale(20.5, true);
    if (NativeMath.accepts(scaled) && NativeMath.increment(-43) === -42) {
        console.log("C, Fab, and Vala are linked into this program.");
        return NativeMath.increment(scaled);
    }
    return 1;
}
