function check(fn) { try { fn(); console.log('no error'); } catch (e) { console.log(e.name + ': ' + e.message); } }
check(() => undefinedVar);
check(() => null.x);
check(() => undefined.foo.bar);
check(() => (1)());
check(() => { const c = 1; c = 2; });
check(() => { let t = tdz; let tdz = 1; });
check(() => new Array(-1));
check(() => 'abc'.repeat(-1));
check(() => { throw new Error('custom', { cause: 'why' }); });
check(() => JSON.parse('{'));
check(() => { x.y = 1; let x; });
check(() => Symbol() + '');
check(() => new (class A { constructor() { throw new SyntaxError('in ctor'); } })());
check(() => [].reduce((a, b) => a));
check(() => ({}).x.y);
check(() => BigIntNotHere());
check(() => decodeURIComponent('%'));
check(() => { 'use strict'; Object.freeze({ a: 1 }).a = 2; });
check(() => Object.defineProperty(1, 'x', {}));
check(() => new Promise(1));
check(() => { class B extends Object { constructor() { this.x = 1; } } new B(); });
const e = new Error('msg', { cause: new Error('inner') });
console.log(e.cause.message, e instanceof Error, Object.prototype.toString.call(e), String(new TypeError('tt')));
function f() { try { return 'try'; } finally { console.log('finally runs'); } }
console.log(f());
function g() { try { throw 1; } catch { return 'catch'; } finally { console.log('finally 2'); } }
console.log(g());
function h() { for (const i of [1, 2, 3]) { try { if (i === 2) return i; } finally { console.log('f', i); } } }
console.log(h());
function k() { try { try { throw new Error('inner'); } finally { console.log('inner finally'); } } catch (err) { return 'outer caught ' + err.message; } }
console.log(k());
try { try { throw 1; } finally { throw 2; } } catch (v) { console.log('second wins', v); }
const err = new RangeError('r'); err.extra = 1;
console.log(err.name, err.message, Object.keys(err), err.stack.split('\n')[0]);
console.log(new AggregateError([1, 2], 'agg').errors, new Error().message === '', Error('no new') instanceof Error);
process.on('exit', (code) => console.log('exit event', code));
