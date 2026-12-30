// Closures, this, call/apply/bind, recursion, getters
function counter() { let n = 0; return { inc: () => ++n, get value() { return n; } }; }
const c1 = counter(); c1.inc(); c1.inc();
console.log(c1.value, c1);
const fns = [];
for (let i = 0; i < 3; i++) fns.push(() => i);
var vfns = [];
for (var j = 0; j < 3; j++) vfns.push(() => j);
console.log(fns.map((f) => f()), vfns.map((f) => f()));
const obj = { name: 'obj', greet(g) { return g + ' ' + this.name; }, arrow: () => typeof this };
console.log(obj.greet('hi'), obj.greet.call({ name: 'other' }, 'yo'), obj.greet.apply({ name: 'ap' }, ['hey']));
const bound = obj.greet.bind({ name: 'bound' }, 'bonjour');
console.log(bound(), bound.name, bound.length, obj.greet.length);
function fib(n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
console.log(fib(20));
const fact = (n) => (n <= 1 ? 1 : n * fact(n - 1));
console.log(fact(10), fact(20), fact(25));
function deep(n) { return n === 0 ? 0 : 1 + deep(n - 1); }
console.log(deep(5000));
try { (function inf() { inf(); })(); } catch (e) { console.log(e instanceof RangeError, e.message); }
console.log((function () { return typeof this; })(), (function () { 'use strict'; return typeof this; })());
const compose = (...fs) => (x) => fs.reduceRight((acc, f) => f(acc), x);
console.log(compose((x) => x + 1, (x) => x * 2)(5));
function Person(name) { this.name = name; }
Person.prototype.hello = function () { return 'I am ' + this.name; };
const pp = new Person('Ann');
console.log(pp.hello(), pp instanceof Person, Object.getPrototypeOf(pp) === Person.prototype, pp.constructor.name);
console.log(function named() {}.name, (() => {}).name, (function () {}).name, new Function('a', 'b', 'return a + b')(2, 3));
const memo = new Map();
const mfib = (n) => { if (n < 2) return n; if (memo.has(n)) return memo.get(n); const r = mfib(n - 1) + mfib(n - 2); memo.set(n, r); return r; };
console.log(mfib(90));
console.log([1, 2, 3].reduce((a, b) => a + b), Array.from({ length: 5 }, (_, i) => i * i));
const curry = (f) => (a) => (b) => f(a, b);
console.log(curry(Math.pow)(2)(8));
function args() { return Array.prototype.slice.call(arguments, 1); }
console.log(args(1, 2, 3));
const getset = { _v: 1, get v() { return this._v * 10; }, set v(x) { this._v = x; } };
getset.v = 5;
console.log(getset.v, Object.keys(getset), getset);
console.log(typeof globalThis);
