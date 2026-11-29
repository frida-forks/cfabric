// Node/V8 runner for the WebAssembly benchmark modules.
// Usage: node wasm_runner.js module.wasm warmup_iters timed_iters reps
// Prints one JSON line: {imports, checksum, ms_per_iter, samples}.
const fs = require("fs");

(async () => {
  const [path, warmS, timedS, repsS] = process.argv.slice(2);
  if (!path) {
    console.error("usage: node wasm_runner.js module.wasm warmup_iters timed_iters reps");
    process.exit(2);
  }
  const warmup = Number(warmS || 1);
  const timed = Number(timedS || 1);
  const reps = Number(repsS || 5);

  const bytes = fs.readFileSync(path);
  const mod = new WebAssembly.Module(bytes);
  const imports = WebAssembly.Module.imports(mod).map((i) => `${i.module}.${i.name}`);
  if (imports.length) {
    console.error("unexpected imports:", imports);
    process.exit(1);
  }
  const instance = await WebAssembly.instantiate(mod, {});
  const run = instance.exports.run_batch;
  if (!run) {
    console.error("missing export run_batch");
    process.exit(1);
  }

  // clang maps C int to i32; CFabric's scalar backend uses i64 for all
  // integers, so accept either ABI without knowing the export signature.
  const invoke = (n) => {
    try { return run(n); } catch (e) { return run(BigInt(n)); }
  };
  invoke(warmup);                    // warm the engine / tier up
  const samples = [];
  let chk = 0n;
  for (let i = 0; i < reps; i++) {
    const t0 = process.hrtime.bigint();
    chk = invoke(timed);
    const t1 = process.hrtime.bigint();
    samples.push(Number(t1 - t0) / 1e6 / timed);
  }
  samples.sort((a, b) => a - b);
  const med = samples[Math.floor(samples.length / 2)];
  console.log(JSON.stringify({
    imports,
    checksum: chk.toString(),
    ms_per_iter: med,
    samples,
  }));
})();
