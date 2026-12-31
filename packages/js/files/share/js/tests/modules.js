const fs = require('fs');
const path = require('node:path');
const util = require('util');
const assert = require('assert');
const EventEmitter = require('events');
const tmp = path.join(__dirname, 'tmp_module_test.js');
fs.writeFileSync(tmp, 'exports.add = (a, b) => a + b;\nmodule.exports.name = "mod";\n');
const mod = require('./tmp_module_test');
console.log(mod.add(2, 3), mod.name, require('./tmp_module_test.js') === mod);
fs.appendFileSync(tmp, '// more\n');
console.log(fs.readFileSync(tmp, 'utf8').split('\n').length, fs.existsSync(tmp), fs.statSync(tmp).isFile());
fs.unlinkSync(tmp);
console.log(fs.existsSync(tmp));
try { fs.readFileSync('/no/such/file'); } catch (e) { console.log(e.code); }
console.log(path.basename('/a/b/c.txt'), path.basename('/a/b/c.txt', '.txt'), path.dirname('/a/b/c.txt'), path.extname('x.tar.gz'), path.normalize('/a//b/../c/.'), path.isAbsolute('a'), path.parse('/home/u/f.js'), path.relative('/a/b/c', '/a/d'));
console.log(util.format('%s=%d', 'x', 5), util.inspect({ a: { b: { c: { d: {} } } } }, { depth: 0 }), util.inspect('str'), util.isDeepStrictEqual({ a: [1] }, { a: [1] }));
class Em extends EventEmitter {}
const em = new Em();
em.on('ev', (a, b) => console.log('ev', a, b));
em.once('ev', () => console.log('once'));
console.log(em.emit('ev', 1, 2), em.emit('ev', 3, 4), em.emit('nothing'), em.listenerCount('ev'));
assert.strictEqual(1, 1);
assert.deepStrictEqual({ a: [1, 2] }, { a: [1, 2] });
try { assert.strictEqual(1, 2); } catch (e) { console.log(e.name, e.code); }
assert.throws(() => { throw new TypeError('x'); }, TypeError);
console.log(typeof process.argv[0], process.argv.length >= 2, typeof process.env, process.exitCode, typeof performance.now());
console.log(typeof require('os').EOL, typeof module.exports, typeof __filename, path.basename(__filename));
const p = util.promisify((x, cb) => cb(null, x * 2));
p(21).then((v) => console.log('promisified', v));
