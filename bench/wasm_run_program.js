#!/usr/bin/env node
/* Runs a freestanding CFabric-Wasm module's main() with host imports.
 *
 *   node bench/wasm_run_program.js prog.wasm
 *
 * Used by tests/run_tests.py --wasm to diff the same C programs that run
 * natively: stdout and the exit status come from the program's main(), with
 * printf/malloc/qsort/... provided by bench/wasm_host.js.
 */
"use strict";

const fs = require("fs");
const { createHost } = require("./wasm_host.js");

(async () => {
  const path = process.argv[2];
  if (!path) {
    console.error("usage: node bench/wasm_run_program.js prog.wasm");
    process.exit(2);
  }
  const host = createHost({ env: process.env });
  const module = new WebAssembly.Module(fs.readFileSync(path));
  const result = await WebAssembly.instantiate(module, host.importObject);
  const instance = result.instance || result;
  host.bind(instance);

  const main = instance.exports.main;
  if (typeof main !== "function") {
    console.error("wasm: module has no main() export");
    process.exit(2);
  }

  let code = 0;
  try {
    const ret = main.length === 0 ? main() : main(0n, 0n);
    code = Number(BigInt.asIntN(32, ret === undefined ? 0n : ret));
  } catch (err) {
    if (err && err.cfExit !== undefined) code = err.cfExit;
    else {
      process.stderr.write((err && err.stack ? err.stack : String(err)) + "\n");
      process.exit(1);
    }
  }
  process.exitCode = code & 0xff;
})().catch((err) => {
  console.error(err && err.stack ? err.stack : String(err));
  process.exit(1);
});
