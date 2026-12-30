# Functions: arguments, closures, generators, decorators, lambdas
def f(a, b=2, *args, c, d=4, **kw):
    return (a, b, args, c, d, kw)
print(f(1, c=3), f(1, 2, 3, 4, c=5, e=6), f(*[1, 2], **{"c": 0}))
def pos(a, b, /, c, *, d):
    return a + b + c + d
print(pos(1, 2, 3, d=4), pos(1, 2, c=3, d=4))
for call in (lambda: f(), lambda: f(1), lambda: pos(1, b=2, c=3, d=4), lambda: f(1, c=1, b=2, **{"b": 3}), lambda: len(1, 2)):
    try:
        call()
    except TypeError as e:
        print("TypeError:", e)
def counter():
    n = 0
    def inc(by=1):
        nonlocal n
        n += by
        return n
    return inc
c = counter()
print(c(), c(), c(10))
adders = [lambda x, i=i: x + i for i in range(3)]
print([a(10) for a in adders])
late = [lambda: i for i in range(3)]
print([l() for l in late])
G = 1
def setg():
    global G
    G = 2
setg(); print(G)
def gen(n):
    for i in range(n):
        x = yield i
        if x:
            print("got", x)
    return "done"
g = gen(3)
print(next(g), g.send("hi"), next(g))
try:
    next(g)
except StopIteration as e:
    print("stop", e.value)
def deleg():
    r = yield from gen(2)
    print("result", r)
    yield from [10, 20]
print(list(deleg()))
def fib():
    a, b = 0, 1
    while True:
        yield a
        a, b = b, a + b
import itertools
print(list(itertools.islice(fib(), 15)))
def deco(fn):
    def wrapper(*a, **k):
        print("calling", fn.__name__)
        return fn(*a, **k)
    return wrapper
@deco
def hello(name):
    return "hi " + name
print(hello("bob"))
def param_deco(times):
    def d(fn):
        def w(x):
            for _ in range(times):
                x = fn(x)
            return x
        return w
    return d
@param_deco(3)
def double(x):
    return x * 2
print(double(1))
def doc():
    "A docstring."
print(doc.__doc__, doc.__name__, f.__defaults__, f.__kwdefaults__)
print((lambda *a, **k: (a, k))(1, x=2))
def rec(n):
    return n if n <= 0 else rec(n - 1)
print(rec(500))
def deep(n):
    return deep(n + 1)
try:
    deep(0)
except RecursionError as e:
    print("RecursionError", str(e)[:30])
def g2():
    try:
        yield 1
        yield 2
    finally:
        print("cleanup")
for v in g2():
    print(v)
    break
x = g2()
next(x)
x.close()
gen_exp = sum(i for i in range(100))
print(gen_exp)
def kwonly(*, key=None):
    return key
print(kwonly(key=5), kwonly())
def anno(a: int, b: "str" = "x") -> list:
    return [a, b]
print(anno(1), anno.__annotations__)
print((lambda: (yield))().__class__.__name__ if False else "skip")
def outer():
    x = 1
    def mid():
        def inner():
            return x
        return inner
    x = 2
    return mid()()
print(outer())
def gen_throw():
    try:
        yield 1
    except ValueError as e:
        yield "caught " + str(e)
gt = gen_throw()
next(gt)
print(gt.throw(ValueError("boom")))
print(list(zip(*[(1, 'a'), (2, 'b')])))
print(sorted({"b": 1, "a": 2}.items(), key=lambda kv: kv[1]))
def varargs_unpack(a, b, c):
    return a * 100 + b * 10 + c
print(varargs_unpack(*(1, 2), 3), varargs_unpack(1, *[2, 3]))
print(list(map(lambda p: p[0] * p[1], [(1, 2), (3, 4)])))
nums = [5, 3, 8]
nums.sort(key=lambda n: -n)
print(nums)
