// Kinex (D3 Engine) — JavaScript prelude, evaluated as "<kinex>" in every script
// realm before the script. It receives the natives (N) and the script's info and
// returns {fire, signals}. Nothing of it stays reachable as a global except the
// documented API (kinex, script, console, print, require, module, exports,
// performance) and the patched intrinsics (Math, Date, Function).
R"JS((function (N, info) {
'use strict';
const G = globalThis;
const lock = (obj, key, value) =>
  Object.defineProperty(obj, key, { value, writable: false, enumerable: false, configurable: false });

// ---- no code from strings: eval and the Function constructors are gone ----
const noCode = function Function() {
  throw new EvalError('creating code from strings (eval, new Function) is disabled in Kinex scripts');
};
Object.defineProperty(noCode, 'prototype', { value: Function.prototype });
for (const f of [function () {}, async function () {}, function* () {}, async function* () {}]) {
  lock(Object.getPrototypeOf(f), 'constructor', noCode);
}
lock(G, 'Function', noCode);
delete G.eval;

// ---- determinism: Math on d3::detmath, Math.random on the world's PCG32 ----
for (const k of Object.keys(N.math)) lock(Math, k, N.math[k]);
lock(Math, 'hypot', function hypot(...args) {
  let inf = false, nan = false, m = 0;
  const v = args.map(Number);
  for (const x of v) {
    const a = Math.abs(x);
    if (a === Infinity) inf = true;
    else if (a !== a) nan = true;
    else if (a > m) m = a;
  }
  if (inf) return Infinity;
  if (nan) return NaN;
  if (m === 0) return 0;
  let s = 0;
  for (const x of v) { const r = x / m; s += r * r; }
  return m * Math.sqrt(s);
});

// ---- no unbounded native loops ----
// Some Array.prototype methods loop over `length` in C without an interrupt check, so
// Array.prototype.join.call({length: 2 ** 53}) would hang past the time budget. Lengths
// above 2^24 (16.7 million) are refused; real arrays that long do not fit the heap anyway.
const kMaxLen = 2 ** 24;
const lenOf = (o) => {
  if (o === null || o === undefined) return 0;
  const n = Number(Object(o).length);
  return n > 0 ? n : 0;
};
const AP = Array.prototype;
for (const name of ['join', 'toString', 'toLocaleString', 'reverse', 'copyWithin', 'fill', 'concat', 'splice',
                    'slice', 'lastIndexOf', 'sort', 'flat', 'flatMap', 'with', 'toReversed', 'toSorted',
                    'toSpliced', 'findLast', 'findLastIndex', 'shift', 'unshift']) {
  const orig = AP[name];
  if (typeof orig !== 'function') continue;
  const guarded = {
    [name](...args) {
      if (lenOf(this) > kMaxLen) throw new RangeError(`Array.prototype.${name}: length above 2^24 is not allowed in Kinex scripts`);
      if (name === 'concat')
        for (const a of args) if (lenOf(a) > kMaxLen) throw new RangeError('Array.prototype.concat: length above 2^24');
      return orig.apply(this, args);
    },
  }[name];
  Object.defineProperty(AP, name, { value: guarded, writable: true, enumerable: false, configurable: true });
}
const realFrom = Array.from;
lock(Array, 'from', function from(src, ...rest) {
  if (src !== null && src !== undefined && typeof src[Symbol.iterator] !== 'function' && lenOf(src) > kMaxLen)
    throw new RangeError('Array.from: length above 2^24 is not allowed in Kinex scripts');
  return realFrom.call(this, src, ...rest);
});

// ---- determinism: the clock is simulation time ----
const RealDate = Date;
const now = N.now;
// A date string without a zone is read as UTC (the engine has no local time zone):
// "2020-01-01T10:00" gets "Z", other formats get " GMT"; what still does not parse is NaN.
const realParse = RealDate.parse;
const isoLocal = /^[+-]?\d{4,6}-\d{2}-\d{2}T\d{2}:\d{2}(:\d{2}(\.\d+)?)?$/;
const hasZone = /(Z|GMT|UTC|[+-]\d{2}:?\d{2})\s*(\(.*\))?$/i;
const parseUtc = (str) => {
  str = String(str).trim();
  if (isoLocal.test(str)) return realParse(str + 'Z');
  if (/^[+-]?\d{4,6}(-\d{2}(-\d{2})?)?$/.test(str) || hasZone.test(str)) return realParse(str);
  return realParse(str + ' GMT');
};
function SimDate(...a) {
  if (!new.target) return new RealDate(now()).toISOString();
  if (a.length === 0) return new RealDate(now());
  if (a.length >= 2) return new RealDate(RealDate.UTC(...a));  // components: UTC, not the machine's zone
  return new RealDate(typeof a[0] === 'string' ? parseUtc(a[0]) : a[0]);
}
lock(SimDate, 'prototype', RealDate.prototype);
lock(SimDate, 'now', now);
lock(SimDate, 'UTC', RealDate.UTC);
lock(SimDate, 'parse', function parse(str) { return parseUtc(str); });
const DP = RealDate.prototype;
lock(DP, 'constructor', SimDate);
for (const n of ['FullYear', 'Month', 'Date', 'Day', 'Hours', 'Minutes', 'Seconds', 'Milliseconds']) {
  lock(DP, 'get' + n, DP['getUTC' + n]);
  if (n !== 'Day') lock(DP, 'set' + n, DP['setUTC' + n]);
}
lock(DP, 'getTimezoneOffset', function getTimezoneOffset() { return 0; });
lock(DP, 'getYear', function getYear() { return this.getUTCFullYear() - 1900; });
lock(DP, 'setYear', function setYear(y) {
  y = Number(y);
  return this.setUTCFullYear(y >= 0 && y <= 99 && Number.isInteger(y) ? 1900 + y : y);
});
for (const n of ['toString', 'toLocaleString']) lock(DP, n, function () { return this.toISOString(); });
for (const n of ['toDateString', 'toLocaleDateString']) lock(DP, n, function () { return this.toISOString().slice(0, 10); });
for (const n of ['toTimeString', 'toLocaleTimeString']) lock(DP, n, function () { return this.toISOString().slice(11); });
lock(G, 'Date', SimDate);
lock(G, 'performance', Object.freeze({ now }));

// ---- log ----
const show = (a) => {
  if (typeof a === 'string') return a;
  if (a instanceof Error) return `${a.name}: ${a.message}`;
  if (typeof a === 'object' && a !== null) {
    try { const s = JSON.stringify(a); if (s !== undefined) return s; } catch (e) { /* cyclic: fall through */ }
  }
  return String(a);
};
const logAt = (level) => (...a) => N.print(level, a.map(show).join(' '));
lock(G, 'console', Object.freeze({ log: logAt(0), info: logAt(0), debug: logAt(0), warn: logAt(1), error: logAt(2) }));
lock(G, 'print', (...a) => N.print(0, a.map((x) => String(x)).join('\t')));

// ---- events ----
class Signal {
  #h = [];
  connect(fn) {
    if (typeof fn !== 'function') throw new TypeError('connect expects a function');
    const h = this.#h;
    const entry = { fn };
    h.push(entry);
    return Object.freeze({
      get connected() { return h.includes(entry); },
      disconnect() { const i = h.indexOf(entry); if (i >= 0) h.splice(i, 1); },
    });
  }
  once(fn) {
    if (typeof fn !== 'function') throw new TypeError('once expects a function');
    const c = this.connect((...a) => { c.disconnect(); return fn(...a); });
    return c;
  }
  static fire(sig, args) {
    const errors = [];
    for (const e of sig.#h.slice()) {
      try {
        const r = e.fn(...args);
        if (r && typeof r.then === 'function') r.then(undefined, (x) => { throw x; });  // async handler: report rejections
      } catch (x) { errors.push(x); }
    }
    return errors;
  }
}
Object.freeze(Signal.prototype);
Object.freeze(Signal);

// ---- kinex ----
const strict = function (k, v) {
  const t = typeof v;
  if (t === 'function' || t === 'symbol' || t === 'bigint') throw new TypeError(`cannot pass a ${t} to a command`);
  if (t === 'number' && !Number.isFinite(v)) throw new TypeError(`cannot pass ${v} to a command`);
  return v;
};
function call(name, params) {
  if (typeof name !== 'string') throw new TypeError('kinex.call: the command name must be a string');
  if (params !== undefined && params !== null && (typeof params !== 'object' || Array.isArray(params)))
    throw new TypeError(`kinex.call(${name}): params must be an object`);
  const text = params === undefined || params === null ? '{}' : JSON.stringify(params, strict);
  return JSON.parse(N.call(name, text));
}
const names = N.commands();
const kinex = { call, commands: () => names.slice() };
const signals = {};
const scriptObj = { Id: info.id, Name: info.name, File: info.file };
for (const [name, scope] of N.events()) {
  const s = new Signal();
  signals[name] = s;
  if (scope === 0) kinex[name] = s;
  else scriptObj[name] = s;
}
const reserved = new Set(Object.keys(kinex));
for (const name of names) {
  const dot = name.indexOf('.');
  if (dot < 0) continue;
  const g = name.slice(0, dot), a = name.slice(dot + 1);
  if (reserved.has(g)) continue;
  (kinex[g] ??= {})[a] = (params) => call(name, params);
}
for (const k of Object.keys(kinex)) if (typeof kinex[k] === 'object' && !(kinex[k] instanceof Signal)) Object.freeze(kinex[k]);
lock(G, 'kinex', Object.freeze(kinex));
lock(G, 'script', Object.freeze(scriptObj));

// ---- CommonJS require (project files only) ----
const cache = new Map();
const dirOf = (key) => key.slice(0, key.lastIndexOf('/') + 1);
function makeRequire(fromKey) {
  return function require(spec) {
    if (typeof spec !== 'string') throw new TypeError('require expects a string');
    const key = N.resolve(fromKey, spec);
    let m = cache.get(key);
    if (m) return m.exports;
    m = { exports: {}, id: key, loaded: false };
    cache.set(key, m);
    try {
      const fn = N.compile(key);
      fn.call(m.exports, m.exports, makeRequire(key), m, key, dirOf(key));
    } catch (e) {
      cache.delete(key);  // a later require retries (after the file is fixed)
      throw e;
    }
    m.loaded = true;
    return m.exports;
  };
}
const mainModule = { exports: {}, id: info.file, loaded: false };
G.require = makeRequire(info.file);
G.module = mainModule;
G.exports = mainModule.exports;

return { fire: Signal.fire, signals };
}))JS"
