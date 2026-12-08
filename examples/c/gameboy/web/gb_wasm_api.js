/* Shared loader for the CFabric-compiled Game Boy core (gb_core.c -> .wasm).
 *
 * Used by the browser front end (web/gb_web.js) and by the Node parity
 * harness (gb_wasm.js), so both exercise exactly the same ABI:
 *
 *   gb_rom_store_addr / gb_attach_rom / gb_reset
 *   gb_run_frame / gb_run / gb_set_keys
 *   gb_framebuffer_addr / gb_frame_bytes
 *   gb_audio_fill / gb_audio_buf_addr
 *   gb_state_hash / gb_cycles
 */

export const SCREEN_WIDTH = 160;
export const SCREEN_HEIGHT = 144;
export const ROM_MAX = 1024 * 1024;
export const AUDIO_CAPACITY = 4096;   /* stereo frames per gb_audio_fill call */
export const AUDIO_RATE = 44100;

/* Button bits (JOYP P15) and d-pad bits (P14), as gb_core.c uses them. */
export const BUTTON = { A: 0x01, B: 0x02, SELECT: 0x04, START: 0x08 };
export const DPAD = { RIGHT: 0x01, LEFT: 0x02, UP: 0x04, DOWN: 0x08 };

/* DMG palette, shade 0 (lightest) .. 3 (darkest). */
export const PALETTE = [
  [0xE0, 0xF8, 0xD0],
  [0x88, 0xC0, 0x70],
  [0x34, 0x68, 0x56],
  [0x08, 0x18, 0x20],
];

export class GameBoy {
  constructor(instance) {
    this.instance = instance;
    this.exports = instance.exports;
    const e = this.exports;
    if (!e.memory) throw new Error("Game Boy module does not export memory");
    this.romAddr = Number(e.gb_rom_store_addr());
    this.fbAddr = Number(e.gb_framebuffer_addr());
    this.audioAddr = Number(e.gb_audio_buf_addr());
    this.frameBytes = Number(e.gb_frame_bytes());
  }

  get memory() { return this.exports.memory; }

  /* Runs one frame (up to the VBlank edge) and returns the cycle counter. */
  runFrame() {
    this.exports.gb_run_frame();
    return this.cycleCount();
  }

  /* Runs a cycle budget; returns the blargg serial verdict (1/0/-1). */
  runCycles(cycles) {
    return Number(this.exports.gb_run(BigInt(Math.max(0, cycles | 0))));
  }

  setKeys(btn, dpad) {
    this.exports.gb_set_keys(BigInt(btn >>> 0), BigInt(dpad >>> 0));
  }

  /* Canvas-order shade indices (0..3), one byte per pixel. */
  framebuffer() {
    return new Uint8Array(this.memory.buffer, this.fbAddr, this.frameBytes);
  }

  /* Drains the APU ring; samples are interleaved stereo int16. */
  audio(maxFrames = AUDIO_CAPACITY) {
    const n = Number(this.exports.gb_audio_fill(BigInt(maxFrames)));
    return {
      ptr: this.audioAddr,
      frames: n,
      samples: new Int16Array(this.memory.buffer, this.audioAddr, n * 2),
    };
  }

  stateHash() { return BigInt.asUintN(64, this.exports.gb_state_hash()); }
  cycleCount() { return BigInt.asUintN(64, this.exports.gb_cycles()); }
}

/* wasmSource: ArrayBuffer / typed array / WebAssembly.Module.
 * romBytes:   ArrayBuffer / typed array (max 1 MiB). */
export async function createGameBoy(wasmSource, romBytes) {
  const module = wasmSource instanceof WebAssembly.Module
    ? wasmSource
    : new WebAssembly.Module(wasmSource);
  const result = await WebAssembly.instantiate(module, {});
  const gb = new GameBoy(result.instance || result);

  const rom = romBytes instanceof Uint8Array
    ? romBytes
    : new Uint8Array(romBytes.buffer || romBytes, romBytes.byteOffset || 0,
                     romBytes.byteLength);
  if (rom.length === 0) throw new Error("empty ROM");
  if (rom.length > ROM_MAX)
    throw new Error(`ROM is ${rom.length} bytes; this core supports ${ROM_MAX}`);

  new Uint8Array(gb.memory.buffer, gb.romAddr, rom.length).set(rom);
  gb.exports.gb_attach_rom(BigInt(gb.romAddr), BigInt(rom.length));
  gb.exports.gb_reset();
  return gb;
}

/* Copies the framebuffer into RGBA bytes using the DMG palette. */
export function framebufferToRGBA(gb, rgba) {
  const fb = gb.framebuffer();
  for (let i = 0, o = 0; i < fb.length; i++, o += 4) {
    const c = PALETTE[fb[i] & 3];
    rgba[o] = c[0]; rgba[o + 1] = c[1]; rgba[o + 2] = c[2]; rgba[o + 3] = 255;
  }
  return rgba;
}

export function fnv1a64(bytes) {
  let h = 0xcbf29ce484222325n;
  for (let i = 0; i < bytes.length; i++) {
    h ^= BigInt(bytes[i]);
    h = BigInt.asUintN(64, h * 0x100000001b3n);
  }
  return h;
}
