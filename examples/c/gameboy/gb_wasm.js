#!/usr/bin/env node
/* Runs the CFabric-compiled Game Boy core (gb_core.c -> .wasm) in Node.
 *
 *   node examples/c/gameboy/gb_wasm.js build/gb_core.wasm rom.gb [frames]
 *   node examples/c/gameboy/gb_wasm.js build/gb_core.wasm rom.gb --cycles N
 *
 * Prints the same state hash the native gb_cli prints (plus an FNV-1a over the
 * framebuffer), so a Wasm run can be diffed against `gb_cli` exactly. The
 * loader is shared with the browser front end (web/gb_wasm_api.js).
 */
const fs = require("fs");
const path = require("path");

(async () => {
  const { createGameBoy, fnv1a64 } = await import("./web/gb_wasm_api.js");

  const [wasmPath, romPath, modeArg, budgetArg] = process.argv.slice(2);
  if (!wasmPath || !romPath) {
    console.error("usage: node gb_wasm.js core.wasm rom.gb [frames | --cycles N]");
    process.exit(2);
  }
  const cycleMode = modeArg === "--cycles";
  const budget = Number((cycleMode ? budgetArg : modeArg) || 120);

  const gb = await createGameBoy(
    fs.readFileSync(path.resolve(wasmPath)),
    fs.readFileSync(path.resolve(romPath)),
  );

  const t0 = process.hrtime.bigint();
  let verdict = 0;
  if (cycleMode) {
    verdict = gb.runCycles(budget);
  } else {
    for (let i = 0; i < budget; i++) {
      gb.runFrame();
      gb.audio();                 /* keep the APU ring drained, as the CLI does */
    }
  }
  const ms = Number(process.hrtime.bigint() - t0) / 1e6;

  const state = gb.stateHash().toString(16).padStart(16, "0");
  if (cycleMode) {
    console.log(`hash=0x${state} cycles=${gb.cycleCount()} verdict=${verdict}`);
  } else {
    const fb = fnv1a64(gb.framebuffer()).toString(16).padStart(16, "0");
    console.log(`hash=0x${state} fb=0x${fb} frames=${budget} ${ms.toFixed(1)}ms`);
  }
})().catch((err) => { console.error(err.message); process.exit(1); });
