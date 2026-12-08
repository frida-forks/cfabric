import NativeMath from "./native/NativeMath.js";

function main(): number {
    const scaled = NativeMath.scale(20.5, true);
    if (NativeMath.accepts(scaled) && NativeMath.increment(-43) === -42) {
        console.log("C, Fab, and Vala are linked into this program.");
	const res = NativeMath.increment(scaled);
        console.log("Result = " + res);
	return 0;
    }
    return 1;
}
