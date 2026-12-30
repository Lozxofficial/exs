# Classes: inheritance, properties, dunders, super, metaclasses, subclasses of built-ins
class Animal:
    kind = "animal"
    count = 0

    def __init__(self, name):
        self.name = name
        Animal.count += 1

    def speak(self):
        return f"{self.name} makes a sound"

    def __repr__(self):
        return f"{type(self).__name__}({self.name!r})"

    @classmethod
    def create(cls, name):
        return cls(name)

    @staticmethod
    def helper(x):
        return x * 2


class Dog(Animal):
    kind = "dog"

    def speak(self):
        return super().speak() + " (woof)"


d = Dog.create("Rex")
print(d, d.speak(), d.kind, Animal.kind, Animal.count, Dog.helper(4), isinstance(d, Animal), Dog.__mro__)
print(Dog.__name__, Dog.__qualname__, d.__class__.__name__, Dog.__bases__, hasattr(d, "name"), getattr(d, "zz", 5))


class Vec:
    __slots__ = ("x", "y")

    def __init__(self, x, y):
        self.x, self.y = x, y

    def __add__(self, o): return Vec(self.x + o.x, self.y + o.y)
    def __sub__(self, o): return Vec(self.x - o.x, self.y - o.y)
    def __mul__(self, k): return Vec(self.x * k, self.y * k)
    __rmul__ = __mul__
    def __neg__(self): return Vec(-self.x, -self.y)
    def __abs__(self): return (self.x ** 2 + self.y ** 2) ** 0.5
    def __eq__(self, o): return isinstance(o, Vec) and (self.x, self.y) == (o.x, o.y)
    def __hash__(self): return hash((self.x, self.y))
    def __lt__(self, o): return abs(self) < abs(o)
    def __repr__(self): return f"Vec({self.x}, {self.y})"
    def __len__(self): return 2
    def __getitem__(self, i): return (self.x, self.y)[i]
    def __iter__(self): yield self.x; yield self.y
    def __bool__(self): return bool(self.x or self.y)
    def __call__(self, z): return self.x + self.y + z
    def __contains__(self, v): return v in (self.x, self.y)
    def __format__(self, spec): return f"<{self.x:{spec}}, {self.y:{spec}}>"


a, b = Vec(1, 2), Vec(3, 4)
print(a + b, a - b, a * 3, 3 * a, -a, abs(b), a == Vec(1, 2), a != b, a < b, sorted([b, a]), len(a), a[1], list(a))
print(bool(Vec(0, 0)), a(10), 2 in a, {a, Vec(1, 2)}, f"{b:03}", max([a, b]), *a)
x, y = b
print(x, y)


class Temp:
    def __init__(self):
        self._c = 0

    @property
    def c(self):
        return self._c

    @c.setter
    def c(self, v):
        if v < -273:
            raise ValueError("too cold")
        self._c = v

    @property
    def f(self):
        return self._c * 9 / 5 + 32


t = Temp()
t.c = 100
print(t.c, t.f)
try:
    t.c = -300
except ValueError as e:
    print("ValueError", e)
try:
    t.f = 3
except AttributeError as e:
    print("AttributeError", e)


class A:
    def who(self): return "A"
class B(A):
    def who(self): return "B" + super().who()
class C(A):
    def who(self): return "C" + super().who()
class D(B, C):
    def who(self): return "D" + super().who()
print(D().who(), [k.__name__ for k in D.__mro__])


class Counter(dict):
    def __missing__(self, key):
        return 0

    def add(self, k):
        self[k] = self[k] + 1


cnt = Counter()
for ch in "hello":
    cnt.add(ch)
print(cnt, len(cnt), cnt["z"], isinstance(cnt, dict), type(cnt).__name__, sorted(cnt.items()))


class Stack(list):
    def push(self, x):
        self.append(x)

    def peek(self):
        return self[-1]


s = Stack([1, 2])
s.push(3)
s.label = "mine"
print(s, s.peek(), len(s), s.label, s + [4], isinstance(s, list), sum(s))


class Name(str):
    def shout(self):
        return self.upper() + "!"


n = Name("bob")
print(n, n.shout(), n + "x", len(n), n == "bob", repr(n), {n: 1}["bob"], n.title())


class Money(int):
    def __new__(cls, v, cur="EUR"):
        o = super().__new__(cls, v)
        o.cur = cur
        return o

    def __repr__(self):
        return f"{int(self)} {self.cur}"


m = Money(5, "USD")
print(m, m + 1, m * 2, m.cur, isinstance(m, int), repr(m), str(m), f"{m:>5}")


class Point(tuple):
    def __new__(cls, x, y):
        return super().__new__(cls, (x, y))

    @property
    def x(self):
        return self[0]


p = Point(3, 4)
print(p, p.x, p[1], len(p), p == (3, 4), hash(p) == hash((3, 4)))


class Meta(type):
    registry = []

    def __new__(mcs, name, bases, ns):
        cls = super().__new__(mcs, name, bases, ns)
        mcs.registry.append(name)
        return cls


class Base(metaclass=Meta):
    pass


class Sub(Base):
    pass


print(Meta.registry, type(Sub).__name__, isinstance(Sub, Meta))


class Desc:
    def __set_name__(self, owner, name):
        self.name = "_" + name

    def __get__(self, obj, objtype=None):
        if obj is None:
            return self
        return getattr(obj, self.name, "unset")

    def __set__(self, obj, value):
        setattr(obj, self.name, value * 10)


class UsesDesc:
    val = Desc()


u = UsesDesc()
print(u.val)
u.val = 4
print(u.val, u._val)


class Dyn:
    def __getattr__(self, name):
        return name.upper()


print(Dyn().hello)


class InitSub:
    subs = []

    def __init_subclass__(cls, tag="none", **kw):
        super().__init_subclass__(**kw)
        InitSub.subs.append((cls.__name__, tag))


class S1(InitSub, tag="one"):
    pass


class S2(InitSub):
    pass


print(InitSub.subs)


class Ctx:
    def __enter__(self):
        print("enter")
        return self

    def __exit__(self, et, ev, tb):
        print("exit", et.__name__ if et else None)
        return True


with Ctx() as c:
    print("inside")
    raise KeyError("x")
print("after with")
print(vars(Temp()), Animal.__dict__["kind"], type("X", (Animal,), {"kind": "x"})("n").kind)


class Cmp:
    def __init__(self, v): self.v = v
    def __eq__(self, o): return self.v == o.v


try:
    hash(Cmp(1))
except TypeError as e:
    print("TypeError", e)
print(Cmp(1) == Cmp(1), Cmp(1) != Cmp(2))


class Slotted:
    def __init__(self):
        self.a = 1


o = Slotted()
o.b = 2
del o.a
print(o.__dict__, hasattr(o, "a"))
print(str(object())[:8], repr(None), type(type), issubclass(D, A), D.__subclasses__ if False else "")


class Num:
    def __init__(self, v): self.v = v
    def __radd__(self, o): return Num(o + self.v)
    def __iadd__(self, o):
        self.v += o
        return self
    def __repr__(self): return f"Num({self.v})"


q = Num(1)
q += 5
print(q, 10 + q, sum([Num(1), Num(2)], 0) if False else sum([1, 2], 0))
