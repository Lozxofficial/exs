// Bigger programs: a tokenizer/evaluator, sorting, primes, string building
function evaluate(src) {
  const toks = src.match(/\d+(?:\.\d+)?|[-+*/()]/g);
  let i = 0;
  const peek = () => toks[i], next = () => toks[i++];
  function expr() { let v = term(); while (peek() === '+' || peek() === '-') v = next() === '+' ? v + term() : v - term(); return v; }
  function term() { let v = factor(); while (peek() === '*' || peek() === '/') v = next() === '*' ? v * factor() : v / factor(); return v; }
  function factor() { const t = next(); if (t === '(') { const v = expr(); next(); return v; } if (t === '-') return -factor(); return parseFloat(t); }
  return expr();
}
console.log(evaluate('2 + 3 * (4 - 1) / 2'), evaluate('-(1.5 + 2.5) * 10'));
const sieve = (n) => { const is = new Array(n + 1).fill(true); is[0] = is[1] = false; for (let i = 2; i * i <= n; i++) if (is[i]) for (let j = i * i; j <= n; j += i) is[j] = false; return is.reduce((acc, p, i) => (p ? [...acc, i] : acc), []); };
console.log(sieve(100));
function quicksort(a) { if (a.length < 2) return a; const [p, ...r] = a; return [...quicksort(r.filter((x) => x < p)), p, ...quicksort(r.filter((x) => x >= p))]; }
let seed = 42; const rnd = () => (seed = (seed * 1103515245 + 12345) % 2147483648) / 2147483648;
const data = Array.from({ length: 2000 }, () => Math.floor(rnd() * 1000));
const sorted = quicksort(data);
console.log(sorted.slice(0, 10), sorted.length, sorted.every((v, i) => i === 0 || sorted[i - 1] <= v));
let str = ''; for (let i = 0; i < 1000; i++) str += String.fromCharCode(97 + (i % 26));
console.log(str.length, str.slice(0, 30));
const words = 'the quick brown fox jumps over the lazy dog the end'.split(' ');
const freq = words.reduce((m, w) => ((m[w] = (m[w] || 0) + 1), m), {});
console.log(Object.entries(freq).sort((a, b) => b[1] - a[1] || a[0].localeCompare(b[0])).slice(0, 3));
const objs = []; for (let i = 0; i < 200000; i++) objs.push({ i, s: 'v' + i });
console.log(objs.length, objs[199999].s, objs.filter((o) => o.i % 1000 === 0).length);
const tag = (strs, ...vals) => strs.raw.map((s, i) => s + (i < vals.length ? `[${vals[i]}]` : '')).join('');
console.log(tag`a${1}b${2}c\n`);
const deepObj = {}; let cur = deepObj; for (let i = 0; i < 100; i++) { cur.next = {}; cur = cur.next; }
console.log(JSON.stringify(deepObj).length);
console.log([0.1, 0.7, 1.005, 123.456, 1e-10, 2 ** 70, 1 / 7].map((x) => [String(x), x.toFixed(3)]));
console.log((1234567.891).toLocaleString(), (0.5).toString(2), (-255).toString(36), Number('1_000'), 1_000_000);
const lbl = []; for (const [k, v] of Object.entries({ a: 1 })) lbl.push(`${k}${v}`);
console.log(lbl, Array.prototype.concat.call([], 1), Math.abs(-5.5), Math.floor(-0.5), Math.ceil(0.2));
console.time !== undefined && console.log('console ok');
console.error('to stderr');
console.group('Group');
console.log('indented');
console.group();
console.log('more\nlines');
console.groupEnd();
console.groupEnd();
console.log('back');
console.count(); console.count(); console.count('x');
console.assert(1 === 1, 'not shown');
console.table([{ a: 1, b: 'x' }, { a: 2, c: true }]);
