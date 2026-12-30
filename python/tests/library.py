# The library: collections, itertools, functools, json, random, dataclasses, enum, string, copy, heapq...
from collections import Counter, defaultdict, deque, namedtuple, OrderedDict, ChainMap
import itertools, functools, json, random, string, copy, heapq, bisect, math, operator
from dataclasses import dataclass, field, asdict
from enum import Enum, IntEnum, auto, Flag
from typing import List, Optional, Dict
from collections.abc import Mapping, Iterable, Sequence
import os.path, io, contextlib, textwrap

c = Counter("abracadabra")
print(c, c.most_common(2), c["a"], c["z"], sorted(c.elements())[:5], c.total())
c.update("aaz")
print(c["a"], c["z"], (c + Counter("zz"))["z"], c - Counter(a=10))
dd = defaultdict(list)
for k, v in [("x", 1), ("y", 2), ("x", 3)]:
    dd[k].append(v)
print(dd, dict(dd), dd["new"], len(dd))
dq = deque([1, 2, 3], maxlen=4)
dq.append(4); dq.append(5); dq.appendleft(0); dq.rotate(1)
print(dq, dq.popleft(), dq.pop(), list(dq), len(dq), dq[0])
Point = namedtuple("Point", "x y")
p = Point(1, y=2)
print(p, p.x, p[1], p._asdict(), p._replace(x=9), Point._fields, isinstance(p, tuple), sum(p))
x, y = p
print(x, y, p == (1, 2))
od = OrderedDict(a=1, b=2)
od.move_to_end("a")
print(od, list(od), od.popitem())
cm = ChainMap({"a": 1}, {"a": 2, "b": 3})
print(cm["a"], cm["b"], len(cm), sorted(cm))
print(list(itertools.permutations([1, 2, 3], 2)), list(itertools.combinations("abcd", 2))[:4])
print(list(itertools.product("ab", repeat=2)), list(itertools.accumulate([1, 2, 3, 4])), list(itertools.chain([1], (2, 3))))
print([(k, list(g)) for k, g in itertools.groupby("aabbbc")], list(itertools.zip_longest("ab", "xyz", fillvalue="-")))
print(list(itertools.takewhile(lambda v: v < 3, [1, 2, 3, 1])), list(itertools.dropwhile(lambda v: v < 3, [1, 2, 3, 1])))
print(list(itertools.islice(itertools.count(10, 2), 3)), list(itertools.starmap(pow, [(2, 3), (3, 2)])), list(itertools.pairwise("abc")))
print(functools.reduce(operator.add, [1, 2, 3, 4]), functools.partial(int, base=2)("101"))


@functools.lru_cache(maxsize=None)
def fibo(n):
    return n if n < 2 else fibo(n - 1) + fibo(n - 2)


print(fibo(80), sorted([3, 1, 2], key=functools.cmp_to_key(lambda a, b: b - a)))
data = {"name": "exs", "list": [1, 2.5, None, True], "nested": {"k": "vä"}, "esc": "a\"b\n"}
s = json.dumps(data)
print(s)
print(json.dumps(data, indent=2, sort_keys=True))
print(json.loads(s) == data, json.loads('[1, 2.0, "x", {"a": null}, false, -3e2]'), json.dumps("ünï", ensure_ascii=False))
try:
    json.loads("{bad}")
except json.JSONDecodeError as e:
    print("JSONDecodeError", e)
random.seed(42)
print(random.random(), random.randint(1, 100), random.choice("abcdef"), random.randrange(0, 1000, 7))
l = list(range(10))
random.shuffle(l)
print(l, random.sample(range(100), 5), round(random.uniform(1, 2), 6), random.getrandbits(70))
random.seed(12345678901234567890)
print(random.random(), random.choices("abc", weights=[1, 5, 1], k=5), round(random.gauss(0, 1), 10))


@dataclass
class Item:
    name: str
    price: float = 0.0
    tags: List[str] = field(default_factory=list)


@dataclass(frozen=True, order=True)
class Ver:
    major: int
    minor: int = 0


it = Item("pen", 1.5)
it.tags.append("office")
print(it, asdict(it), it == Item("pen", 1.5, ["office"]), Ver(1, 2) < Ver(1, 3), sorted([Ver(2), Ver(1, 5)]), hash(Ver(1)) == hash(Ver(1)))
try:
    Ver(1).major = 3
except Exception as e:
    print(type(e).__name__, e)


class Color(Enum):
    RED = 1
    GREEN = 2
    BLUE = auto()


class Prio(IntEnum):
    LOW = 1
    HIGH = 2


class Perm(Flag):
    R = auto()
    W = auto()
    X = auto()


print(Color.RED, repr(Color.GREEN), Color(3), Color["RED"], Color.RED.name, Color.BLUE.value, list(Color), len(Color))
print(Color.RED is Color(1), Color.RED == Color.RED, Color.RED in Color, Prio.HIGH > Prio.LOW, Prio.LOW + 1, isinstance(Prio.LOW, int))
print(Perm.R | Perm.W, Perm.R in (Perm.R | Perm.X), bool(Perm.W & Perm.X))
print(string.ascii_uppercase, string.Template("$who likes ${what}").substitute(who="tim", what="pie"), string.capwords("hello big world"))
orig = {"a": [1, 2], "b": {"c": 3}}
sh, dp = copy.copy(orig), copy.deepcopy(orig)
orig["a"].append(9)
print(sh["a"], dp["a"], dp == {"a": [1, 2], "b": {"c": 3}})
h = [5, 1, 8, 3, 2]
heapq.heapify(h)
print([heapq.heappop(h) for _ in range(5)], heapq.nlargest(2, [4, 9, 1, 7]), heapq.nsmallest(2, [4, 9, 1, 7]))
srt = [1, 3, 5, 7]
bisect.insort(srt, 4)
print(srt, bisect.bisect_left(srt, 5), bisect.bisect(srt, 5))
print(math.sqrt(16), math.floor(-2.5), math.ceil(2.1), math.gcd(12, 18), math.factorial(20), math.pi, math.isclose(0.1 + 0.2, 0.3), math.log(100, 10), math.hypot(3, 4), math.comb(10, 3), math.inf)
print(isinstance({}, Mapping), isinstance([], Sequence), isinstance(5, Iterable), isinstance("s", Iterable), issubclass(list, Iterable))
print(os.path.join("a", "b", "c.txt"), os.path.splitext("x/y.tar.gz"), os.path.basename("/a/b"), os.path.dirname("/a/b"), os.path.normpath("a//b/../c"))
buf = io.StringIO()
buf.write("hello\nworld\n")
buf.seek(0)
print(buf.readline().strip(), buf.read().strip(), repr(buf.getvalue()))
with contextlib.redirect_stdout(io.StringIO()) as captured:
    print("hidden")
print("captured:", repr(captured.getvalue()))


@contextlib.contextmanager
def tag(name):
    print(f"<{name}>")
    yield name
    print(f"</{name}>")


with tag("b") as t:
    print("bold", t)
with contextlib.suppress(KeyError):
    {}["x"]
print(textwrap.fill("The quick brown fox jumps over the lazy dog " * 3, 30))
print(textwrap.dedent("    a\n      b\n    c"))
print(operator.itemgetter(1, 0)("ab"), operator.attrgetter("real")(5), sorted([("b", 2), ("a", 2), ("c", 1)], key=operator.itemgetter(1, 0)))
