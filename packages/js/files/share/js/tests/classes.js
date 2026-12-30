class Animal {
  #secret = 'hidden';
  static count = 0;
  static { Animal.registry = []; }
  constructor(name) { this.name = name; Animal.count++; Animal.registry.push(name); }
  speak() { return `${this.name} makes a sound`; }
  get secret() { return this.#secret; }
  #privateMethod() { return 'pm:' + this.name; }
  callPrivate() { return this.#privateMethod(); }
  static create(n) { return new this(n); }
  toString() { return `Animal(${this.name})`; }
}
class Dog extends Animal {
  constructor(name, breed) { super(name); this.breed = breed; }
  speak() { return super.speak() + ' (woof)'; }
  get description() { return `${this.name} the ${this.breed}`; }
  set nick(v) { this._nick = v; }
}
const d = new Dog('Rex', 'lab');
console.log(d.speak(), d.description, d.secret, d.callPrivate(), Animal.count, Animal.registry);
console.log(d instanceof Dog, d instanceof Animal, Object.getPrototypeOf(Dog) === Animal, String(d), `${d}`);
console.log(d, Dog.create('Fido'), Dog.name, typeof Dog);
console.log(Animal, Dog, class {}, Object.getOwnPropertyNames(Dog.prototype));
try { Dog(); } catch (e) { console.log(e.constructor.name, e.message); }
class Temp { static #n = 0; static next() { return ++Temp.#n; } has(o) { return #secretx in o; } #secretx = 1; }
console.log(Temp.next(), Temp.next(), new Temp().has(new Temp()), new Temp().has({}));
class MyErr extends Error { constructor(m) { super(m); this.name = 'MyErr'; this.code = 42; } }
try { throw new MyErr('bad'); } catch (e) { console.log(e instanceof MyErr, e instanceof Error, e.name, e.message, e.code, String(e)); }
class Arr extends Array { sum() { return this.reduce((a, b) => a + b, 0); } }
const ar = new Arr(); ar.push(1, 2, 3);
console.log(ar.sum(), ar.length, Array.isArray(ar));
const mixin = (Base) => class extends Base { mixed() { return 'mixed ' + this.name; } };
class M extends mixin(Animal) {}
console.log(new M('m').mixed());
class Point { constructor(x, y) { this.x = x; this.y = y; } [Symbol.toPrimitive](h) { return h === 'number' ? this.x : `P(${this.x},${this.y})`; } }
const pt = new Point(3, 4);
console.log(+pt, `${pt}`, pt + '');
class Acc { static [Symbol.hasInstance](x) { return x === 1; } }
console.log(1 instanceof Acc, 2 instanceof Acc);
const o = { __proto__: { inherited: true }, own: 1 };
console.log(o.inherited, Object.keys(o), { ...o });
class Counter { count = 0; inc = () => { this.count++; return this; }; }
const cc = new Counter(); const { inc } = cc; inc(); inc();
console.log(cc.count, cc);
