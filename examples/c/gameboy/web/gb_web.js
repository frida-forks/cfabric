/* Browser front end for the CFabric-compiled Game Boy core.
 *
 * The emulator itself is examples/c/gameboy/gb_core.c lowered to wasm32 by
 * `cfabric --wasm`. This file owns only presentation: canvas, WebAudio,
 * keyboard, file loading and frame pacing.
 */
import {
  createGameBoy, framebufferToRGBA, BUTTON, DPAD,
  SCREEN_WIDTH, SCREEN_HEIGHT, AUDIO_RATE,
} from "./gb_wasm_api.js";

const WASM_URL = new URL("../../../../build/gb_core.wasm", import.meta.url);
const DEFAULT_ROM = new URL("../roms/libbet.gb", import.meta.url);
const FPS_INTERVAL = 1000 / 59.7275;

const canvas = document.getElementById("screen");
const ctx = canvas.getContext("2d", { alpha: false });
const image = ctx.createImageData(SCREEN_WIDTH, SCREEN_HEIGHT);
const overlay = document.getElementById("overlay");
const romName = document.getElementById("rom-name");
const startBtn = document.getElementById("start");
const pauseBtn = document.getElementById("pause");
const muteBtn = document.getElementById("mute");
const loadBtn = document.getElementById("load");
const fileInput = document.getElementById("file");
const dropZone = document.getElementById("drop");
const fpsEl = document.getElementById("fps");
const hashEl = document.getElementById("hash");

let wasmBytes = null;
let gb = null;
let rafId = 0;
let running = false;      /* started by a user gesture (audio policy) */
let paused = false;
let muted = false;

let audioCtx = null;
let gainNode = null;
let nextAudioTime = 0;

let lastFrameTime = 0;
let accumulator = 0;
let fpsFrames = 0;
let fpsSince = performance.now();
let hashSince = performance.now();

const heldBtn = new Set();
const heldDpad = new Set();

/* ------------------------------------------------------------------ input */

const KEYMAP = {
  ArrowRight: ["dpad", DPAD.RIGHT],
  ArrowLeft:  ["dpad", DPAD.LEFT],
  ArrowUp:    ["dpad", DPAD.UP],
  ArrowDown:  ["dpad", DPAD.DOWN],
  KeyX:       ["btn", BUTTON.A],
  KeyZ:       ["btn", BUTTON.B],
  ShiftLeft:  ["btn", BUTTON.SELECT],
  ShiftRight: ["btn", BUTTON.SELECT],
  Enter:      ["btn", BUTTON.START],
};

function pushKeys() {
  if (!gb) return;
  let btn = 0, dpad = 0;
  for (const b of heldBtn) btn |= b;
  for (const d of heldDpad) dpad |= d;
  gb.setKeys(btn, dpad);
}

function keyBits(code) {
  const m = KEYMAP[code];
  if (!m) return null;
  return m;
}

window.addEventListener("keydown", (ev) => {
  const m = keyBits(ev.code);
  if (!m) return;
  ev.preventDefault();
  if (!running) start();
  (m[0] === "btn" ? heldBtn : heldDpad).add(m[1]);
  pushKeys();
});

window.addEventListener("keyup", (ev) => {
  const m = keyBits(ev.code);
  if (!m) return;
  ev.preventDefault();
  (m[0] === "btn" ? heldBtn : heldDpad).delete(m[1]);
  pushKeys();
});

window.addEventListener("blur", () => {
  heldBtn.clear();
  heldDpad.clear();
  pushKeys();
});

/* ------------------------------------------------------------------ audio */

function ensureAudio() {
  if (audioCtx) return;
  const Ctx = window.AudioContext || window.webkitAudioContext;
  if (!Ctx) return;
  audioCtx = new Ctx({ latencyHint: "interactive" });
  gainNode = audioCtx.createGain();
  gainNode.gain.value = muted ? 0 : 1.0;
  gainNode.connect(audioCtx.destination);
  nextAudioTime = audioCtx.currentTime + 0.08;
}

/* Schedule one frame of APU output (~738 stereo samples). */
function pumpAudio() {
  if (!gb) return;
  const a = gb.audio();
  if (a.frames === 0 || !audioCtx || muted || audioCtx.state !== "running") return;

  const buffer = audioCtx.createBuffer(2, a.frames, AUDIO_RATE);
  const left = buffer.getChannelData(0);
  const right = buffer.getChannelData(1);
  const s = a.samples;
  for (let i = 0; i < a.frames; i++) {
    left[i] = s[2 * i] / 32768;
    right[i] = s[2 * i + 1] / 32768;
  }

  if (nextAudioTime < audioCtx.currentTime + 0.02) {
    /* Underrun (tab throttled, or just resumed): restart the queue. */
    nextAudioTime = audioCtx.currentTime + 0.08;
  }
  const src = audioCtx.createBufferSource();
  src.buffer = buffer;
  src.connect(gainNode);
  src.start(nextAudioTime);
  nextAudioTime += a.frames / AUDIO_RATE;
}

/* ------------------------------------------------------------------ video */

function draw() {
  if (!gb) return;
  framebufferToRGBA(gb, image.data);
  ctx.putImageData(image, 0, 0);
}

/* ------------------------------------------------------------------- loop */

function tick(now) {
  rafId = requestAnimationFrame(tick);
  if (!running) return;

  let dt = now - lastFrameTime;
  lastFrameTime = now;
  if (!Number.isFinite(dt) || dt < 0) dt = 0;
  if (dt > 100) dt = 100;          /* do not fast-forward after a tab switch */

  if (!paused) {
    accumulator += dt;
    let ran = 0;
    while (accumulator >= FPS_INTERVAL && ran < 4) {
      gb.runFrame();
      pumpAudio();
      accumulator -= FPS_INTERVAL;
      ran++;
      fpsFrames++;
    }
    if (ran) draw();
  }

  if (now - fpsSince >= 500) {
    const fps = (fpsFrames * 1000) / (now - fpsSince);
    fpsEl.textContent = fps.toFixed(1);
    fpsFrames = 0;
    fpsSince = now;
  }
  if (now - hashSince >= 1000) {
    hashEl.textContent = "0x" + gb.stateHash().toString(16).padStart(16, "0");
    hashSince = now;
  }
}

/* ------------------------------------------------------------------- boot */

async function loadRom(bytes, label) {
  const next = await createGameBoy(wasmBytes, bytes);
  gb = next;                       /* swap only after a successful boot */
  romName.textContent = label;
  heldBtn.clear();
  heldDpad.clear();
  gb.setKeys(0, 0);
  nextAudioTime = audioCtx ? audioCtx.currentTime + 0.08 : 0;
  draw();
  hashEl.textContent = "0x" + gb.stateHash().toString(16).padStart(16, "0");
}

function start() {
  if (running || !gb) return;
  running = true;
  ensureAudio();
  if (audioCtx && audioCtx.state === "suspended") audioCtx.resume();
  overlay.classList.add("hidden");
  lastFrameTime = performance.now();
  accumulator = 0;
  fpsSince = lastFrameTime;
  if (!rafId) rafId = requestAnimationFrame(tick);
}

document.getElementById("start").addEventListener("click", start);
canvas.addEventListener("click", start);

/* Headless/kiosk mode: ?autostart=1 runs without a click (audio resumes on the
 * first real gesture, per the browser autoplay policy). */
const params = new URLSearchParams(location.search);
if (params.get("autostart") === "1") {
  const kick = () => { if (gb) start(); };
  const timer = setInterval(() => { if (!gb) return; clearInterval(timer); kick(); }, 50);
}

function resumeAudio() {
  if (audioCtx && audioCtx.state === "suspended") {
    audioCtx.resume().then(() => { nextAudioTime = audioCtx.currentTime + 0.08; });
  }
}
window.addEventListener("pointerdown", resumeAudio);
window.addEventListener("keydown", resumeAudio);

pauseBtn.addEventListener("click", () => {
  paused = !paused;
  pauseBtn.textContent = paused ? "Resume" : "Pause";
  lastFrameTime = performance.now();
  accumulator = 0;
});

muteBtn.addEventListener("click", () => {
  muted = !muted;
  muteBtn.textContent = muted ? "Unmute" : "Mute";
  if (gainNode) gainNode.gain.value = muted ? 0 : 1.0;
  if (!muted && audioCtx) nextAudioTime = audioCtx.currentTime + 0.08;
});

loadBtn.addEventListener("click", () => fileInput.click());
fileInput.addEventListener("change", () => {
  const f = fileInput.files && fileInput.files[0];
  if (f) readRom(f);
  fileInput.value = "";
});

function readRom(file) {
  file.arrayBuffer()
    .then((buf) => loadRom(new Uint8Array(buf), file.name))
    .catch((err) => { romName.textContent = "load failed: " + err.message; });
}

/* Drag & drop anywhere on the page. */
let dragDepth = 0;
window.addEventListener("dragenter", (ev) => {
  ev.preventDefault();
  dragDepth++;
  dropZone.classList.add("on");
});
window.addEventListener("dragover", (ev) => ev.preventDefault());
window.addEventListener("dragleave", (ev) => {
  ev.preventDefault();
  if (--dragDepth <= 0) { dragDepth = 0; dropZone.classList.remove("on"); }
});
window.addEventListener("drop", (ev) => {
  ev.preventDefault();
  dragDepth = 0;
  dropZone.classList.remove("on");
  const f = ev.dataTransfer && ev.dataTransfer.files && ev.dataTransfer.files[0];
  if (f) readRom(f);
});

/* ------------------------------------------------------------------- init */

(async () => {
  try {
    const res = await fetch(WASM_URL);
    if (!res.ok) throw new Error(`cannot fetch ${WASM_URL.pathname} (${res.status})`);
    wasmBytes = await res.arrayBuffer();

    let romBytes = null;
    let label = "libbet.gb";
    const romParam = params.get("rom");
    const romUrl = romParam ? new URL(romParam, document.baseURI) : DEFAULT_ROM;
    if (romParam) label = romUrl.pathname.split("/").pop() || label;
    try {
      const romRes = await fetch(romUrl);
      if (romRes.ok) romBytes = new Uint8Array(await romRes.arrayBuffer());
    } catch { /* file input / drag & drop still works */ }

    if (!romBytes) {
      romName.textContent = "drop a .gb ROM or use Load ROM…";
      startBtn.disabled = true;
      return;
    }
    await loadRom(romBytes, label);
    romName.textContent = `${label} · ready`;
    startBtn.disabled = false;

    /* Test hook: ?frames=N runs N frames synchronously, then renders, so a
     * headless browser can verify emulation + canvas without a compositor. */
    const preload = Number(params.get("frames") || 0);
    if (preload > 0) {
      for (let i = 0; i < preload; i++) { gb.runFrame(); gb.audio(); }
      draw();
      overlay.classList.add("hidden");   /* preview mode: show the frame */
      hashEl.textContent = "0x" + gb.stateHash().toString(16).padStart(16, "0");
      const r = canvas.getBoundingClientRect();
      romName.dataset.rect = [r.left, r.top, r.width, r.height].map(v => v.toFixed(1)).join(",");
      /* FNV over the canvas backing store, so a test can compare exact pixels
       * without depending on how the browser scales the element to the page. */
      const px = ctx.getImageData(0, 0, SCREEN_WIDTH, SCREEN_HEIGHT).data;
      let fh = 0xcbf29ce484222325n;
      for (let i = 0; i < px.length; i++) {
        fh ^= BigInt(px[i]);
        fh = BigInt.asUintN(64, fh * 0x100000001b3n);
      }
      romName.dataset.rgba = fh.toString(16).padStart(16, "0");
      romName.textContent = `${label} · ${preload} frames`;
    }
  } catch (err) {
    romName.textContent = err.message;
    romName.classList.add("err");
    startBtn.disabled = true;
    console.error(err);
  }
})();
