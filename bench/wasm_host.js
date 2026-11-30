/* Host imports for CFabric-Wasm modules.
 *
 * A freestanding CFabric module has no libc: each `OP_EXTERN_CALL` becomes an
 * import from module "env" with the same name as the C extern. This file
 * provides the subset the test suite (and most freestanding programs) need:
 *
 *   stdio:   printf, fprintf(stdout), snprintf, sprintf, puts, putchar,
 *            fputs, fwrite, write
 *   string:  strlen, strcmp, strncmp, strcpy, strncpy, memcmp, memcpy,
 *            memmove, memset
 *   stdlib:  malloc, calloc, realloc, free, atoi, atol, atoll, strtol,
 *            getenv, qsort, exit
 *   math:    sin, cos, tan, exp, log, log2, log10, pow, sqrt, floor, ceil,
 *            fabs, fmod, round, trunc
 *
 * Integers and pointers are i64 on the wasm side, so i64 arguments arrive as
 * BigInt and i64 results must be returned as BigInt. The allocator starts
 * above the module's initial memory (so it can never collide with the data
 * arena or the shadow stack) and grows linear memory on demand.
 */
"use strict";

const PAGE = 65536;

function createHost(options = {}) {
  const state = { instance: null, memory: null };
  const heap = { next: 0 };
  const env = options.env || process.env;
  const out = options.out || ((s) => process.stdout.write(s));
  const decoder = new TextDecoder();
  const encoder = new TextEncoder();
  const envCache = new Map();
  let exited = null;

  const bytes = () => new Uint8Array(state.memory.buffer);

  function cstr(ptr) {
    const p = Number(BigInt.asUintN(32, ptr));
    const mem = bytes();
    let e = p;
    while (e < mem.length && mem[e] !== 0) e++;
    return decoder.decode(mem.subarray(p, e));
  }

  /* Write a 64-bit pointer/integer, for `char **endp` out-parameters.
   * Needs `state`, so it lives inside the factory with the other helpers. */
  function storePtr(addr, val) {
    new DataView(state.memory.buffer)
      .setBigInt64(Number(BigInt.asUintN(32, addr)), BigInt(val), true);
  }

  function alloc(size) {
    size = Math.max(1, Number(size));
    if (!heap.next) heap.next = state.memory.buffer.byteLength;
    const start = heap.next;
    const end = start + size;
    if (end > state.memory.buffer.byteLength) {
      state.memory.grow(Math.ceil((end - state.memory.buffer.byteLength) / PAGE));
    }
    heap.next = end;
    return BigInt(start);
  }

  function cformat(fmt, args) {
    let result = "";
    let ai = 0;
    for (let i = 0; i < fmt.length; i++) {
      if (fmt[i] !== "%") { result += fmt[i]; continue; }
      let j = i + 1;
      let flags = "";
      while (j < fmt.length && "-+ #0".includes(fmt[j])) flags += fmt[j++];
      let width = "";
      while (j < fmt.length && fmt[j] >= "0" && fmt[j] <= "9") width += fmt[j++];
      let precision = -1;
      if (fmt[j] === ".") {
        j++;
        let p = "";
        while (j < fmt.length && fmt[j] >= "0" && fmt[j] <= "9") p += fmt[j++];
        precision = p === "" ? 0 : Number(p);
      }
      let len = "";
      while (j < fmt.length && "hljztL".includes(fmt[j])) len += fmt[j++];
      const conv = fmt[j];
      if (conv === undefined) { result += "%"; break; }
      i = j;
      if (conv === "%") { result += "%"; continue; }

      const wide = len.includes("ll") || len.includes("l") || len.includes("z") ||
                   len.includes("j");
      const arg = args[ai++];
      let text;
      switch (conv) {
        case "d": case "i": {
          const n = wide ? BigInt.asIntN(64, arg) : BigInt.asIntN(32, arg);
          text = n.toString(10);
          if (n >= 0n && flags.includes("+")) text = "+" + text;
          else if (n >= 0n && flags.includes(" ")) text = " " + text;
          break;
        }
        case "u": {
          const n = wide ? BigInt.asUintN(64, arg) : BigInt.asUintN(32, arg);
          text = n.toString(10);
          break;
        }
        case "x": case "X": {
          const n = wide ? BigInt.asUintN(64, arg) : BigInt.asUintN(32, arg);
          text = n.toString(16);
          if (conv === "X") text = text.toUpperCase();
          break;
        }
        case "o": {
          const n = wide ? BigInt.asUintN(64, arg) : BigInt.asUintN(32, arg);
          text = n.toString(8);
          break;
        }
        case "c":
          text = String.fromCharCode(Number(BigInt.asUintN(32, arg)));
          break;
        case "s": {
          const ptr = BigInt.asUintN(64, arg);
          text = ptr === 0n ? "(null)" : cstr(ptr);
          if (precision >= 0) text = text.slice(0, precision);
          break;
        }
        case "f": case "F": case "e": case "E": case "g": case "G": {
          const n = Number(arg);
          const p = precision < 0 ? 6 : precision;
          if (conv === "e" || conv === "E") {
            text = n.toExponential(p);
            if (conv === "E") text = text.toUpperCase();
          } else if (conv === "g" || conv === "G") {
            text = Number(n.toPrecision(p || 1)).toString();
            if (conv === "G") text = text.toUpperCase();
          } else {
            text = formatFixed(n, p);
          }
          if (n >= 0 && flags.includes("+")) text = "+" + text;
          break;
        }
        default:
          text = "%" + conv;
      }
      if (width) {
        const w = Number(width);
        if (text.length < w) {
          if (flags.includes("-")) text = text.padEnd(w, " ");
          else if (flags.includes("0") && !"sc".includes(conv)) {
            const neg = text.startsWith("-");
            const body = neg ? text.slice(1) : text;
            text = (neg ? "-" : "") + body.padStart(w - (neg ? 1 : 0), "0");
          } else text = text.padStart(w, " ");
        }
      }
      result += text;
    }
    return result;
  }

  /* qsort: the comparator is a C function pointer (table slot + 1). */
  function qsort(base, nmemb, size, cmp) {
    const table = state.instance.exports.table;
    if (!table) throw new Error("qsort: module does not export its funcref table");
    const fn = table.get(Number(BigInt.asUintN(32, cmp)) - 1);
    if (typeof fn !== "function") throw new Error("qsort: bad comparator");
    const n = Number(nmemb), sz = Number(size);
    const addr = Number(BigInt.asUintN(32, base));
    /* C comparators receive pointers to the elements, not the values. */
    const ptr = (i) => BigInt(addr + i * sz);
    const items = Array.from({ length: n }, (_, i) => i);
    items.sort((a, b) => Number(BigInt.asIntN(32, fn(ptr(a), ptr(b)))));
    const copy = new Uint8Array(state.memory.buffer, addr, n * sz);
    const snapshot = new Uint8Array(copy);
    items.forEach((src, dst) => {
      copy.set(snapshot.subarray(src * sz, (src + 1) * sz), dst * sz);
    });
  }

  const impl = {
    printf: (fmt, ...args) => { const s = cformat(cstr(fmt), args); out(s); return BigInt(s.length); },
    fprintf: (stream, fmt, ...args) => { const s = cformat(cstr(fmt), args); out(s); return BigInt(s.length); },
    snprintf: (buf, n, fmt, ...args) => {
      const s = cformat(cstr(fmt), args);
      const limit = Number(n);
      const mem = bytes();
      const p = Number(BigInt.asUintN(32, buf));
      if (limit > 0) {
        const copy = encoder.encode(s).subarray(0, limit - 1);
        mem.set(copy, p);
        mem[p + copy.length] = 0;
      }
      return BigInt(s.length);
    },
    sprintf: (buf, fmt, ...args) => {
      const s = cformat(cstr(fmt), args);
      const mem = bytes();
      const p = Number(BigInt.asUintN(32, buf));
      const enc = encoder.encode(s);
      mem.set(enc, p);
      mem[p + enc.length] = 0;
      return BigInt(s.length);
    },
    puts: (s) => { const t = cstr(s); out(t + "\n"); return BigInt(t.length + 1); },
    putchar: (c) => { out(String.fromCharCode(Number(BigInt.asUintN(32, c)))); return c; },
    fputs: (s) => { out(cstr(s)); return 0n; },
    fwrite: (ptr, size, n, stream) => {
      const count = Number(size) * Number(n);
      out(decoder.decode(new Uint8Array(state.memory.buffer, Number(ptr), count)));
      return BigInt(n);
    },
    write: (fd, buf, count) => {
      out(decoder.decode(new Uint8Array(state.memory.buffer, Number(buf), Number(count))));
      return BigInt(count);
    },

    malloc: (n) => alloc(n),
    calloc: (n, size) => {
      const total = Number(n) * Number(size);
      const p = alloc(total);
      new Uint8Array(state.memory.buffer, Number(p), total).fill(0);
      return p;
    },
    realloc: (ptr, n) => {
      const p = alloc(n);
      if (ptr) {
        const old = new Uint8Array(state.memory.buffer, Number(ptr), Number(n));
        new Uint8Array(state.memory.buffer, Number(p), Number(n)).set(old);
      }
      return p;
    },
    free: () => 0n,
    memset: (dst, c, n) => {
      new Uint8Array(state.memory.buffer, Number(dst), Number(n))
        .fill(Number(BigInt.asUintN(8, c)));
      return dst;
    },
    memcpy: (dst, src, n) => {
      const d = new Uint8Array(state.memory.buffer, Number(dst), Number(n));
      d.set(new Uint8Array(state.memory.buffer, Number(src), Number(n)));
      return dst;
    },
    memmove: (dst, src, n) => impl.memcpy(dst, src, n),
    memcmp: (a, b, n) => {
      const x = new Uint8Array(state.memory.buffer, Number(a), Number(n));
      const y = new Uint8Array(state.memory.buffer, Number(b), Number(n));
      for (let i = 0; i < x.length; i++) if (x[i] !== y[i]) return BigInt(x[i] - y[i]);
      return 0n;
    },
    strlen: (p) => BigInt(cstr(p).length),
    memchr: (p, c, n) => {
      const mem = new Uint8Array(state.memory.buffer, Number(p), Number(n));
      const i = mem.indexOf(Number(BigInt.asUintN(8, c)));
      return i < 0 ? 0n : BigInt(Number(p) + i);
    },
    strcspn: (s, reject) => {
      const x = cstr(s), r = cstr(reject);
      let i = 0;
      while (i < x.length && !r.includes(x[i])) i++;
      return BigInt(i);
    },
    strspn: (s, accept) => {
      const x = cstr(s), a = cstr(accept);
      let i = 0;
      while (i < x.length && a.includes(x[i])) i++;
      return BigInt(i);
    },
    strpbrk: (s, accept) => {
      const x = cstr(s), a = cstr(accept);
      for (let i = 0; i < x.length; i++) if (a.includes(x[i])) return BigInt(Number(s) + i);
      return 0n;
    },
    strncat: (dst, src, n) => {
      const mem = bytes(), d = Number(dst);
      let len = 0;
      while (mem[d + len] !== 0) len++;
      const enc = encoder.encode(cstr(src)).subarray(0, Number(n));
      mem.set(enc, d + len);
      mem[d + len + enc.length] = 0;
      return dst;
    },
    strcmp: (a, b) => {
      const x = cstr(a), y = cstr(b);
      return BigInt(x < y ? -1 : x > y ? 1 : 0);
    },
    strncmp: (a, b, n) => {
      const x = cstr(a).slice(0, Number(n)), y = cstr(b).slice(0, Number(n));
      return BigInt(x < y ? -1 : x > y ? 1 : 0);
    },
    strcpy: (dst, src) => {
      const mem = bytes();
      const enc = encoder.encode(cstr(src));
      const p = Number(dst);
      mem.set(enc, p);
      mem[p + enc.length] = 0;
      return dst;
    },
    strncpy: (dst, src, n) => {
      const mem = bytes();
      const enc = encoder.encode(cstr(src)).subarray(0, Number(n));
      const p = Number(dst);
      mem.set(enc, p);
      return dst;
    },

    atoi: (p) => parseCInt(cstr(p)),
    atol: (p) => parseCInt(cstr(p)),
    atoll: (p) => parseCInt(cstr(p)),
    strtol: (p, endp, base) => {
      const r = parseIntBase(cstr(p), Number(base));
      if (endp) storePtr(endp, Number(p) + r.end);
      return r.value;
    },
    strtoll: (p, endp, base) => {
      const r = parseIntBase(cstr(p), Number(base));
      if (endp) storePtr(endp, Number(p) + r.end);
      return r.value;
    },
    strtoull: (p, endp, base) => {
      const r = parseIntBase(cstr(p), Number(base));
      if (endp) storePtr(endp, Number(p) + r.end);
      return r.value;
    },
    strtod: (p, endp) => {
      const s = cstr(p);
      const m = /^\s*[+-]?(\d+\.?\d*|\.\d+)([eE][+-]?\d+)?/.exec(s);
      if (endp) storePtr(endp, Number(p) + (m ? m[0].length : 0));
      return m ? parseFloat(m[0]) : 0;
    },
    getenv: (name) => {
      const key = cstr(name);
      if (envCache.has(key)) return envCache.get(key);
      const val = env[key];
      let ptr = 0n;
      if (val !== undefined) {
        ptr = alloc(val.length + 1);
        const mem = bytes();
        const enc = encoder.encode(val);
        mem.set(enc, Number(ptr));
        mem[Number(ptr) + enc.length] = 0;
      }
      envCache.set(key, ptr);
      return ptr;
    },
    qsort,
    exit: (code) => {
      const err = new Error("exit(" + code + ")");
      err.cfExit = Number(BigInt.asIntN(32, code)) & 0xff;
      throw err;
    },

    sin: (x) => Math.sin(x), cos: (x) => Math.cos(x), tan: (x) => Math.tan(x),
    exp: (x) => Math.exp(x), log: (x) => Math.log(x), log2: (x) => Math.log2(x),
    log10: (x) => Math.log10(x), pow: (x, y) => Math.pow(x, y),
    sqrt: (x) => Math.sqrt(x), floor: (x) => Math.floor(x), ceil: (x) => Math.ceil(x),
    fabs: (x) => Math.abs(x), fmod: (x, y) => x % y,
    round: (x) => Math.round(x), trunc: (x) => Math.trunc(x),
  };

  const cache = new Map();
  const envProxy = new Proxy({}, {
    has: (t, k) => typeof k === "string",
    get: (t, k) => {
      if (typeof k !== "string") return undefined;
      if (!cache.has(k)) {
        cache.set(k, (...args) => {
          const fn = impl[k];
          if (!fn) {
            throw new Error(`wasm: host has no implementation for extern '${k}'`);
          }
          return fn(...args);
        });
      }
      return cache.get(k);
    },
  });

  return {
    importObject: { env: envProxy },
    bind(instance) {
      state.instance = instance;
      state.memory = instance.exports.memory;
    },
    get exited() { return exited; },
  };
}

/* C strtol-ish: leading whitespace, optional sign, decimal digits, as BigInt
 * so 64-bit values (atoll) do not round-trip through a double. */
/* strtol/strtoll/strtoull: base-aware, with C's base-0 prefix rules.
 * Returns the value and the index just past the last converted digit. */
function parseIntBase(s, base) {
  let i = 0;
  while (i < s.length && /\s/.test(s[i])) i++;
  let neg = false;
  if (s[i] === "+" || s[i] === "-") { neg = s[i] === "-"; i++; }
  if ((base === 0 || base === 16) && s[i] === "0" && (s[i + 1] === "x" || s[i + 1] === "X")) {
    base = 16; i += 2;
  } else if (base === 0) {
    base = (s[i] === "0") ? 8 : 10;
  }
  const start = i;
  let v = 0n;
  for (; i < s.length; i++) {
    const d = parseInt(s[i], base);
    if (Number.isNaN(d)) break;
    v = v * BigInt(base) + BigInt(d);
  }
  if (i === start) return { value: 0n, end: 0 };
  return { value: neg ? -v : v, end: i };
}

/* Store a 64-bit pointer/integer, for the `char **endp` out-parameter. */

function parseCInt(s) {
  const m = /^\s*([+-]?\d+)/.exec(s);
  return m ? BigInt(m[1]) : 0n;
}

/* printf %.Nf: round to nearest, ties to even (glibc's default rounding). */
function formatFixed(x, p) {
  const neg = x < 0 || Object.is(x, -0);
  const a = Math.abs(x);
  if (!Number.isFinite(a)) return (neg ? "-" : "") + String(a);
  const scale = Math.pow(10, p);
  const scaled = a * scale;
  const fl = Math.floor(scaled);
  const frac = scaled - fl;
  let r = fl;
  if (frac > 0.5) r = fl + 1;
  else if (frac === 0.5) r = (fl % 2 === 0) ? fl : fl + 1;
  let digits = String(r);
  if (p > 0) {
    digits = digits.padStart(p + 1, "0");
    digits = digits.slice(0, -p) + "." + digits.slice(-p);
  }
  return (neg && r !== 0 ? "-" : "") + digits;
}

module.exports = { createHost };
