#!/usr/bin/env node
/* Runs the CFabric-compiled Game Boy core (gb_core.c -> .wasm) in Node.
 *
 *   node examples/gameboy/gb_wasm.js build/gb.wasm rom.gb [frames]
 *   node examples/gameboy/gb_wasm.js build/gb.wasm rom.gb --cycles N
 *
 * Prints the same state hash the native gb_cli prints (plus an FNV-1a over the
 * framebuffer), so a Wasm run can be diffed against `gb_cli` exactly.
 */
const fs = require("fs");

const FNV_OFFSET = 0xcbf29ce484222325n;
const FNV_PRIME = 0x100000001b3n;

function fnv1a(bytes) {
  let h = FNV_OFFSET;
  for (let i = 0; i < bytes.length; i++) {
    h ^= BigInt(bytes[i]);
    h = BigInt.asUintN(64, h * FNV_PRIME);
  }
  return h;
}

(async () => {
  const [wasmPath, romPath, modeArg, budgetArg] = process.argv.slice(2);
  if (!wasmPath || !romPath) {
    console.error("usage: node gb_wasm.js core.wasm rom.gb [frames | --cycles N]");
    process.exit(2);
  }
  const cycleMode = modeArg === "--cycles";
  const frames = Number((cycleMode ? budgetArg : modeArg) || 120);
  const res = await WebAssembly.instantiate(
    new WebAssembly.Module(fs.readFileSync(wasmPath)), {});
  const e = (res.instance || res).exports;
  const memory = e.memory;

  const rom = fs.readFileSync(romPath);
  const romAddr = Number(e.gb_rom_store_addr());
  new Uint8Array(memory.buffer, romAddr, rom.length).set(rom);
  e.gb_attach_rom(BigInt(romAddr), BigInt(rom.length));
  e.gb_reset();

  const t0 = process.hrtime.bigint();
  let verdict = 0;
  if (cycleMode) {
    verdict = Number(e.gb_run(BigInt(frames)));
  } else {
    for (let i = 0; i < frames; i++) e.gb_run_frame();
  }
  const ms = Number(process.hrtime.bigint() - t0) / 1e6;

  const state = BigInt.asUintN(64, e.gb_state_hash());
  const fbAddr = Number(e.gb_framebuffer_addr());
  const fb = new Uint8Array(memory.buffer, fbAddr, Number(e.gb_frame_bytes()));

  if (cycleMode) {
    console.log(`hash=0x${state.toString(16).padStart(16, "0")}` +
                ` cycles=${BigInt.asUintN(64, e.gb_cycles())} verdict=${verdict}`);
  } else {
    console.log(`hash=0x${state.toString(16).padStart(16, "0")}` +
                ` fb=0x${fnv1a(fb).toString(16).padStart(16, "0")}` +
                ` frames=${frames} ${ms.toFixed(1)}ms`);
  }
})().catch((err) => { console.error(err.message); process.exit(1); });
