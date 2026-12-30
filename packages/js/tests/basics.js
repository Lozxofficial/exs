// Values, operators, control flow
let a = 1, b = 2.5, c = 'str';
console.log(a + b, a - b, a * b, a / b, 7 % 3, -7 % 3, 2 ** 10, 1 / 3);
console.log(0.1 + 0.2, 1e21, 1e-7, 123456789012345680000, -0, [-0], 5e-324, 2 ** 53 + 1);
console.log(typeof a, typeof c, typeof null, typeof undefined, typeof {}, typeof [], typeof (() => 1), typeof Symbol());
console.log('5' * 2, '5' + 2, 5 + '2', true + 1, null + 1, undefined + 1, [] + {}, [1, 2] + [3]);
console.log(1 == '1', 1 === '1', null == undefined, null === undefined, NaN == NaN, Object.is(NaN, NaN));
console.log(5 & 3, 5 | 3, 5 ^ 3, ~5, 1 << 31, -1 >>> 0, -16 >> 2, 2 ** 32 | 0);
console.log(c.length, c[0], c.at(-1), `t ${a + 1} ${c}`);
let x = null;
console.log(x ?? 'dflt', x?.y, x?.[0], x?.f(), 0 || 'or', 0 ?? 'nn', 1 && 'and');
let o = { n: 0 };
o.n ||= 5; o.m ??= 7; o.n &&= o.n + 1;
console.log(o);
for (let i = 0; i < 3; i++) { if (i === 1) continue; console.log('for', i); }
let k = 0;
while (true) { if (++k > 3) break; }
do { k--; } while (k > 0);
console.log('k', k);
outer: for (const i of [1, 2, 3]) { for (const j of [1, 2, 3]) { if (j === 2) continue outer; if (i === 3) break outer; console.log(i, j); } }
for (const key in { p: 1, q: 2, 0: 'z' }) console.log('in', key);
switch (3) { case 1: console.log('one'); case 3: console.log('three'); case 4: console.log('four'); break; default: console.log('dflt'); }
switch ('x') { default: console.log('d'); case 'y': console.log('y'); }
console.log([1, 2, 3].map((v) => v * 2), [..."héllo"], [...new Set([1, 1, 2])]);
const [p, , q = 9, ...rest] = [1, 2, undefined, 4, 5];
const { u, v: { w } = { w: 'deep' }, ...others } = { u: 1, z: 2, y: 3 };
console.log(p, q, rest, u, w, others);
function f(m, n = m * 2, ...more) { return [m, n, more, arguments.length]; }
console.log(f(1), f(1, 2, 3, 4));
console.log(parseInt('42px'), parseInt('ff', 16), parseFloat('3.14abc'), Number('0x10'), Number(''), Number('12e3'), +'  7  ');
console.log((255).toString(16), (255).toString(2), (3.14159).toFixed(2), (1234.5678).toPrecision(6), (1e21).toFixed(2), (0.000001234).toExponential(2));
console.log(Number.MAX_SAFE_INTEGER, Number.EPSILON > 0, Number.isInteger(5.0), isNaN('x'), Number.isNaN('x'));
console.log(Math.max(1, 5, 3), Math.min(), Math.round(2.5), Math.round(-2.5), Math.sign(-3), Math.trunc(-4.7), Math.hypot(3, 4), Math.cbrt(27));
var hoisted = typeof later; function later() {}
console.log(hoisted, void 0, (1, 2), delete o.n, 'n' in o, o);
label: { console.log('in block'); break label; }
console.log([3, 1, 10, 2].sort(), [3, 1, 10, 2].sort((a, b) => a - b), ['b', 'a', 'C'].sort());
