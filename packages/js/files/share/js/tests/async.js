console.log('start');
setTimeout(() => console.log('timeout 10'), 10);
setTimeout(() => console.log('timeout 0'), 0);
setImmediate(() => console.log('immediate'));
Promise.resolve().then(() => console.log('micro 1'));
queueMicrotask(() => console.log('micro 2'));
process.nextTick(() => console.log('tick'));
const sleep = (ms, v) => new Promise((r) => setTimeout(() => r(v), ms));
async function work(name, ms) { await sleep(ms); console.log('done', name); return name.toUpperCase(); }
(async () => {
  const r = await Promise.all([work('a', 30), work('b', 20), 5]);
  console.log('all', r);
  console.log('race', await Promise.race([sleep(50, 'slow'), sleep(15, 'fast')]));
  const settled = await Promise.allSettled([Promise.resolve(1), Promise.reject(new Error('no')), 3]);
  console.log(settled.map((s) => s.status), settled[1].reason.message);
  console.log('any', await Promise.any([Promise.reject(1), sleep(5, 'ok')]));
  try { await Promise.any([Promise.reject(1)]); } catch (e) { console.log(e.constructor.name, e.errors); }
  try { await (async () => { throw new TypeError('async throw'); })(); } catch (e) { console.log('caught', e.message); }
  const p = new Promise((_, rej) => rej('plain'));
  console.log(await p.catch((v) => 'handled ' + v));
  console.log(await Promise.resolve(1).finally(() => console.log('finally')).then((v) => v + 1));
  async function* agen() { for (let i = 0; i < 3; i++) { await sleep(1); yield i; } }
  for await (const v of agen()) console.log('agen', v);
  for await (const v of [sleep(3, 'x'), 'y']) console.log('fa', v);
  const thenable = { then(res) { res('thenable!'); } };
  console.log(await thenable);
  const { promise, resolve } = Promise.withResolvers();
  setTimeout(() => resolve('resolved later'), 5);
  console.log(await promise);
  let n = 0;
  const id = setInterval(() => { n++; if (n === 3) { clearInterval(id); console.log('interval done', n); } }, 2);
  const t = setTimeout(() => console.log('never'), 5);
  clearTimeout(t);
})();
console.log('end of script');
