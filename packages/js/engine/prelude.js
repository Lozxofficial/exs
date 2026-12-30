// The parts of the runtime written in JavaScript: Reflect, structuredClone
// and the node-style modules path, util, os, events, assert and readline.
// tools/gen_prelude.py turns this file into prelude.h; run it after an edit.
(function (global, modules, natives) {
'use strict';
const define = (o, name, v) => Object.defineProperty(o, name, { value: v, writable: true, configurable: true });

// --- Reflect ---
const Reflect = {
  apply: (f, t, args) => Function.prototype.apply.call(f, t, args),
  construct: (F, args, nt) => {
    if (nt === undefined || nt === F) return new F(...args);
    const o = Object.create(nt.prototype);
    const r = F.apply(o, args);
    return r !== null && (typeof r === 'object' || typeof r === 'function') ? r : o;
  },
  defineProperty: (o, k, d) => { try { Object.defineProperty(o, k, d); return true; } catch (e) { return false; } },
  deleteProperty: (o, k) => delete o[k],
  get: (o, k, r) => {
    if (r === undefined || r === o) return o[k];
    for (let p = o; p !== null; p = Object.getPrototypeOf(p)) {
      const d = Object.getOwnPropertyDescriptor(p, k);
      if (d) return d.get ? d.get.call(r) : d.value;
    }
    return undefined;
  },
  set: (o, k, v) => { try { o[k] = v; return true; } catch (e) { return false; } },
  has: (o, k) => k in o,
  ownKeys: (o) => [...Object.getOwnPropertyNames(o), ...Object.getOwnPropertySymbols(o)],
  getPrototypeOf: Object.getPrototypeOf,
  setPrototypeOf: (o, p) => { try { Object.setPrototypeOf(o, p); return true; } catch (e) { return false; } },
  getOwnPropertyDescriptor: Object.getOwnPropertyDescriptor,
  isExtensible: Object.isExtensible,
  preventExtensions: (o) => { Object.preventExtensions(o); return true; },
};
Object.defineProperty(Reflect, Symbol.toStringTag, { value: 'Reflect', configurable: true });
define(global, 'Reflect', Reflect);
define(global, 'global', global);

function structuredClone(v, seen = new Map()) {
  if (v === null || typeof v !== 'object') {
    if (typeof v === 'function' || typeof v === 'symbol') throw new Error('could not be cloned');
    return v;
  }
  if (seen.has(v)) return seen.get(v);
  let r;
  if (Array.isArray(v)) { r = []; seen.set(v, r); for (let i = 0; i < v.length; i++) r[i] = structuredClone(v[i], seen); return r; }
  if (v instanceof Date) return new Date(v.getTime());
  if (v instanceof RegExp) return new RegExp(v.source, v.flags);
  if (v instanceof Map) { r = new Map(); seen.set(v, r); for (const [k, x] of v) r.set(structuredClone(k, seen), structuredClone(x, seen)); return r; }
  if (v instanceof Set) { r = new Set(); seen.set(v, r); for (const x of v) r.add(structuredClone(x, seen)); return r; }
  if (v instanceof Error) { r = new v.constructor(v.message); seen.set(v, r); return r; }
  r = {};
  seen.set(v, r);
  for (const k of Object.keys(v)) r[k] = structuredClone(v[k], seen);
  return r;
}
define(global, 'structuredClone', (v) => structuredClone(v));

// --- path ---
function normalizeArray(parts, abs) {
  const res = [];
  for (const p of parts) {
    if (!p || p === '.') continue;
    if (p === '..') {
      if (res.length && res[res.length - 1] !== '..') res.pop();
      else if (!abs) res.push('..');
    } else res.push(p);
  }
  return res;
}
const path = {
  sep: '/',
  delimiter: ':',
  normalize(p) {
    if (p === '') return '.';
    const abs = p[0] === '/';
    const trail = p.endsWith('/');
    let r = normalizeArray(p.split('/'), abs).join('/');
    if (!r && !abs) r = '.';
    if (r && trail) r += '/';
    return (abs ? '/' : '') + r;
  },
  join(...parts) {
    const j = parts.filter((x) => x !== '').join('/');
    return j ? path.normalize(j) : '.';
  },
  resolve(...parts) {
    let r = '';
    for (let i = parts.length - 1; i >= 0 && r[0] !== '/'; i--) if (parts[i]) r = parts[i] + (r ? '/' + r : '');
    if (r[0] !== '/') r = process.cwd() + (r ? '/' + r : '');
    return '/' + normalizeArray(r.split('/'), true).join('/');
  },
  isAbsolute: (p) => p[0] === '/',
  dirname(p) {
    if (!p) return '.';
    let end = p.length;
    while (end > 1 && p[end - 1] === '/') end--;
    const i = p.lastIndexOf('/', end - 1);
    if (i < 0) return '.';
    if (i === 0) return '/';
    return p.slice(0, i);
  },
  basename(p, ext) {
    let end = p.length;
    while (end > 1 && p[end - 1] === '/') end--;
    p = p.slice(0, end);
    const b = p.slice(p.lastIndexOf('/') + 1);
    return ext && b.endsWith(ext) && b !== ext ? b.slice(0, -ext.length) : b;
  },
  extname(p) {
    const b = path.basename(p);
    const i = b.lastIndexOf('.');
    return i <= 0 ? '' : b.slice(i);
  },
  relative(from, to) {
    const f = path.resolve(from).split('/').filter(Boolean);
    const t = path.resolve(to).split('/').filter(Boolean);
    let i = 0;
    while (i < f.length && i < t.length && f[i] === t[i]) i++;
    return [...Array(f.length - i).fill('..'), ...t.slice(i)].join('/');
  },
  parse(p) {
    const root = p[0] === '/' ? '/' : '';
    const base = path.basename(p);
    const ext = path.extname(p);
    let dir = path.dirname(p);
    if (dir === '.' && !p.includes('/')) dir = '';
    return { root, dir, base, ext, name: ext ? base.slice(0, -ext.length) : base };
  },
  format(o) {
    const base = o.base || (o.name || '') + (o.ext || '');
    const dir = o.dir || o.root || '';
    return dir ? (dir === o.root ? dir + base : dir + '/' + base) : base;
  },
};
path.posix = path;
modules.path = path;

// --- util ---
function isDeepStrictEqual(a, b, seen = []) {
  if (Object.is(a, b)) return true;
  if (typeof a !== 'object' || typeof b !== 'object' || a === null || b === null) return false;
  if (Object.getPrototypeOf(a) !== Object.getPrototypeOf(b)) return false;
  for (const [x, y] of seen) if (x === a && y === b) return true;
  seen = [...seen, [a, b]];
  if (a instanceof Date) return a.getTime() === b.getTime();
  if (a instanceof RegExp) return a.source === b.source && a.flags === b.flags;
  if (a instanceof Map) {
    if (a.size !== b.size) return false;
    for (const [k, v] of a) if (!b.has(k) || !isDeepStrictEqual(v, b.get(k), seen)) return false;
    return true;
  }
  if (a instanceof Set) {
    if (a.size !== b.size) return false;
    outer: for (const v of a) {
      if (b.has(v)) continue;
      if (typeof v === 'object') for (const w of b) if (isDeepStrictEqual(v, w, seen)) continue outer;
      return false;
    }
    return true;
  }
  if (Array.isArray(a) && a.length !== b.length) return false;
  if (a instanceof Error && (a.message !== b.message || a.name !== b.name)) return false;
  const ka = Reflect.ownKeys(a).filter((k) => Object.prototype.propertyIsEnumerable.call(a, k));
  const kb = Reflect.ownKeys(b).filter((k) => Object.prototype.propertyIsEnumerable.call(b, k));
  if (ka.length !== kb.length) return false;
  for (const k of ka) {
    if (!Object.prototype.propertyIsEnumerable.call(b, k)) return false;
    if (!isDeepStrictEqual(a[k], b[k], seen)) return false;
  }
  return true;
}
function inspect(v, opts) {
  let depth = 2;
  if (opts && typeof opts === 'object' && 'depth' in opts) depth = opts.depth === null ? Infinity : opts.depth;
  return natives.inspect(v, depth);
}
const util = {
  inspect,
  format: natives.format,
  isDeepStrictEqual: (a, b) => isDeepStrictEqual(a, b),
  promisify: (fn) => (...args) => new Promise((res, rej) => fn(...args, (err, v) => (err ? rej(err) : res(v)))),
  inherits(ctor, sup) {
    Object.defineProperty(ctor, 'super_', { value: sup, writable: true, configurable: true });
    Object.setPrototypeOf(ctor.prototype, sup.prototype);
  },
  deprecate: (fn) => fn,
  types: {
    isPromise: (v) => v instanceof Promise,
    isDate: (v) => v instanceof Date,
    isRegExp: (v) => v instanceof RegExp,
    isMap: (v) => v instanceof Map,
    isSet: (v) => v instanceof Set,
  },
  isArray: Array.isArray,
};
inspect.custom = Symbol.for('nodejs.util.inspect.custom');
modules.util = util;

// --- os ---
modules.os = {
  EOL: '\n',
  platform: () => 'exs',
  type: () => 'exs',
  arch: () => 'x64',
  cpus: () => [{ model: 'cpu', speed: 0 }],
  homedir: () => process.env.HOME || '/',
  tmpdir: () => '/tmp',
  hostname: () => 'exs',
  endianness: () => 'LE',
};

// --- events ---
class EventEmitter {
  _ev() {
    if (!Object.prototype.hasOwnProperty.call(this, '_events'))
      Object.defineProperty(this, '_events', { value: Object.create(null), writable: true, configurable: true });
    return this._events;
  }
  on(name, fn) {
    const e = this._ev();
    if (e.newListener && name !== 'newListener') this.emit('newListener', name, fn);
    (e[name] || (e[name] = [])).push(fn);
    return this;
  }
  addListener(name, fn) { return this.on(name, fn); }
  prependListener(name, fn) {
    const e = this._ev();
    (e[name] || (e[name] = [])).unshift(fn);
    return this;
  }
  once(name, fn) {
    const w = (...a) => { this.off(name, w); return fn.apply(this, a); };
    w.listener = fn;
    return this.on(name, w);
  }
  off(name, fn) {
    const l = this._ev()[name];
    if (l) {
      const i = l.findLastIndex((x) => x === fn || x.listener === fn);
      if (i >= 0) l.splice(i, 1);
    }
    return this;
  }
  removeListener(name, fn) { return this.off(name, fn); }
  removeAllListeners(name) {
    if (name === undefined) this._events = Object.create(null);
    else delete this._ev()[name];
    return this;
  }
  emit(name, ...args) {
    const l = this._ev()[name];
    if (!l || !l.length) {
      if (name === 'error') throw args[0] instanceof Error ? args[0] : new Error('Unhandled error. (' + args[0] + ')');
      return false;
    }
    for (const f of [...l]) f.apply(this, args);
    return true;
  }
  listeners(name) { return (this._ev()[name] || []).map((f) => f.listener || f); }
  rawListeners(name) { return [...(this._ev()[name] || [])]; }
  listenerCount(name) { return (this._ev()[name] || []).length; }
  eventNames() { return Reflect.ownKeys(this._ev()).filter((k) => this._events[k].length); }
  setMaxListeners() { return this; }
  getMaxListeners() { return 10; }
}
EventEmitter.EventEmitter = EventEmitter;
EventEmitter.defaultMaxListeners = 10;
EventEmitter.once = (em, name) => new Promise((res) => em.once(name, (...a) => res(a)));
modules.events = EventEmitter;

// --- assert ---
class AssertionError extends Error {
  constructor(o) {
    super(o.message);
    this.name = 'AssertionError';
    this.code = 'ERR_ASSERTION';
    this.actual = o.actual;
    this.expected = o.expected;
    this.operator = o.operator;
    this.generatedMessage = !o.userMessage;
  }
}
const show = (v) => inspect(v);
function fail(message, actual, expected, operator, dflt) {
  if (message instanceof Error) throw message;
  throw new AssertionError({ message: message !== undefined ? message : dflt, actual, expected, operator, userMessage: message !== undefined });
}
function assert(v, message) { if (!v) fail(message, v, true, '==', 'The expression evaluated to a falsy value:\n\n  assert(' + show(v) + ')\n'); }
assert.ok = function ok(v, message) { if (!v) fail(message, v, true, '==', 'The expression evaluated to a falsy value:\n\n  assert.ok(' + show(v) + ')\n'); };
assert.AssertionError = AssertionError;
assert.fail = (message = 'Failed') => fail(message, undefined, undefined, 'fail', message);
assert.equal = (a, b, m) => { if (!(a == b || (a !== a && b !== b))) fail(m, a, b, '==', `${show(a)} == ${show(b)}`); };
assert.notEqual = (a, b, m) => { if (a == b) fail(m, a, b, '!=', `${show(a)} != ${show(b)}`); };
assert.strictEqual = (a, b, m) => { if (!Object.is(a, b)) fail(m, a, b, 'strictEqual', `Expected values to be strictly equal:\n\n${show(a)} !== ${show(b)}\n`); };
assert.notStrictEqual = (a, b, m) => { if (Object.is(a, b)) fail(m, a, b, 'notStrictEqual', `Expected "actual" to be strictly unequal to: ${show(b)}`); };
assert.deepStrictEqual = (a, b, m) => { if (!isDeepStrictEqual(a, b)) fail(m, a, b, 'deepStrictEqual', `Expected values to be strictly deep-equal:\n${show(a)}\n\nshould equal\n\n${show(b)}`); };
assert.deepEqual = assert.deepStrictEqual;
assert.notDeepStrictEqual = (a, b, m) => { if (isDeepStrictEqual(a, b)) fail(m, a, b, 'notDeepStrictEqual', `Expected "actual" not to be strictly deep-equal to: ${show(b)}`); };
assert.notDeepEqual = assert.notDeepStrictEqual;
function matches(e, expected) {
  if (expected === undefined) return true;
  if (typeof expected === 'function') {
    if (expected.prototype !== undefined && e instanceof expected) return true;
    if (Error.isPrototypeOf(expected) || expected === Error) return false;
    return expected(e) === true;
  }
  if (expected instanceof RegExp) return expected.test(String(e));
  if (typeof expected === 'object') return Object.keys(expected).every((k) => expected[k] instanceof RegExp ? expected[k].test(e[k]) : isDeepStrictEqual(e[k], expected[k]));
  return true;
}
assert.throws = (fn, expected, m) => {
  if (typeof expected === 'string') { m = expected; expected = undefined; }
  try { fn(); } catch (e) {
    if (!matches(e, expected)) throw e;
    return;
  }
  fail(m, undefined, expected, 'throws', 'Missing expected exception.');
};
assert.doesNotThrow = (fn, m) => { try { fn(); } catch (e) { fail(typeof m === 'string' ? m : undefined, e, undefined, 'doesNotThrow', 'Got unwanted exception.\nActual message: "' + (e && e.message) + '"'); } };
assert.rejects = async (p, expected, m) => {
  if (typeof p === 'function') p = p();
  try { await p; } catch (e) {
    if (!matches(e, expected)) throw e;
    return;
  }
  fail(m, undefined, expected, 'rejects', 'Missing expected rejection.');
};
assert.doesNotReject = async (p, m) => { if (typeof p === 'function') p = p(); await p; };
assert.match = (s, re, m) => { if (!re.test(s)) fail(m, s, re, 'match', `The input did not match the regular expression ${re}. Input:\n\n${show(s)}\n`); };
assert.doesNotMatch = (s, re, m) => { if (re.test(s)) fail(m, s, re, 'doesNotMatch', `The input was expected to not match the regular expression ${re}. Input:\n\n${show(s)}\n`); };
assert.ifError = (v) => { if (v !== null && v !== undefined) throw v; };
assert.strict = assert;
modules.assert = assert;
modules['assert/strict'] = assert;

// --- readline ---
const rawReadline = natives.readline;
class Interface extends EventEmitter {
  constructor(opts) {
    super();
    define(this, 'closed', false);
    define(this, '_started', false);
    define(this, '_prompt', (opts && opts.prompt) || '> ');
  }
  on(name, fn) {
    super.on(name, fn);
    if (name === 'line') this._start();
    return this;
  }
  _start() {
    if (this._started) return;
    this._started = true;
    setImmediate(() => this._pump());
  }
  _pump() {
    if (this.closed) return;
    const line = rawReadline();
    if (line === null) { this.close(); return; }
    this.emit('line', line);
    setImmediate(() => this._pump());
  }
  question(q, opts, cb) {
    if (typeof opts === 'function') cb = opts;
    process.stdout.write(q);
    const line = rawReadline();
    setImmediate(() => cb(line === null ? '' : line));
  }
  setPrompt(p) { this._prompt = p; }
  getPrompt() { return this._prompt; }
  prompt() { process.stdout.write(this._prompt); this._start(); }
  write(s) { process.stdout.write(s); }
  pause() { return this; }
  resume() { return this; }
  close() {
    if (this.closed) return;
    this.closed = true;
    this.emit('close');
  }
  [Symbol.asyncIterator]() {
    const self = this;
    return {
      next() {
        if (self.closed) return Promise.resolve({ value: undefined, done: true });
        const line = rawReadline();
        if (line === null) { self.close(); return Promise.resolve({ value: undefined, done: true }); }
        return Promise.resolve({ value: line, done: false });
      },
      return() { self.close(); return Promise.resolve({ value: undefined, done: true }); },
      [Symbol.asyncIterator]() { return this; },
    };
  }
}
modules.readline = {
  Interface,
  createInterface: (opts) => new Interface(opts),
  clearLine() {},
  cursorTo() {},
};
class PromiseInterface extends Interface {
  question(q) {
    process.stdout.write(q);
    const line = rawReadline();
    return Promise.resolve(line === null ? '' : line);
  }
}
modules['readline/promises'] = { Interface: PromiseInterface, createInterface: (opts) => new PromiseInterface(opts) };
modules['timers/promises'] = {
  setTimeout: (ms, v) => new Promise((res) => setTimeout(() => res(v), ms)),
  setImmediate: (v) => new Promise((res) => setImmediate(() => res(v))),
};
modules.timers = { setTimeout, setInterval, setImmediate, clearTimeout, clearInterval, clearImmediate };
modules.console = console;
})
