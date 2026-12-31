function* gen(n) { for (let i = 0; i < n; i++) { const r = yield i; if (r) console.log('got', r); } return 'done'; }
const g = gen(3);
console.log(g.next(), g.next('a'), g.next(), g.next(), g.next());
console.log([...gen(4)], Array.from(gen(2)));
function* inner() { yield 1; yield 2; return 3; }
function* outer() { const r = yield* inner(); yield r; yield* [4, 5]; }
console.log([...outer()]);
const it = { from: 1, to: 4, [Symbol.iterator]() { let c = this.from, t = this.to; return { next: () => (c <= t ? { value: c++, done: false } : { value: undefined, done: true }) }; } };
console.log([...it], Math.max(...it));
for (const [i, v] of ['a', 'b'].entries()) console.log(i, v);
const m = new Map([['x', 1], ['y', 2]]);
for (const [k, v] of m) console.log(k, v);
console.log([...m.keys()], [...m.values()], [...m.entries()]);
function* fibs() { let [a, b] = [0, 1]; for (;;) { yield a; [a, b] = [b, a + b]; } }
const first = []; for (const f of fibs()) { if (f > 50) break; first.push(f); }
console.log(first);
const g2 = gen(5); g2.next();
console.log(g2.return(42), g2.next());
function* tryGen() { try { yield 1; yield 2; } finally { console.log('cleanup'); } }
for (const v of tryGen()) { console.log(v); break; }
const g3 = tryGen(); g3.next();
try { g3.throw(new Error('boom')); } catch (e) { console.log('caught', e.message); }
console.log(Object.entries({ a: 1, b: 2 }), Object.fromEntries([['c', 3]]));
const s = new Set('hello');
console.log(s, s.size, s.has('l'), [...s].join(''));
console.log([1, [2, [3, [4]]]].flat(Infinity), [[1, 2], [3]].flatMap((x) => x));
const ga = gen(2);
console.log(ga[Symbol.iterator]() === ga, typeof ga.next, Object.prototype.toString.call(ga));
console.log([..."a😀b"].length, "a😀b".length);
const lazy = { *[Symbol.iterator]() { yield* 'xyz'; } };
console.log(Array.from(lazy, (c) => c.toUpperCase()));
