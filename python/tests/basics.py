# Basics: numbers, strings, containers, control flow
print(1, -2, 3.0, 1e100, 1.5e-7, 123456789.123, float('inf'), -float('inf'), float('nan'))
print(7 // 2, -7 // 2, 7 % -3, 2 ** -1, 2 ** 0.5, 10 ** 20, (-2) ** 63, 1 << 70, -1 >> 3)
print(0.1 * 3, 1 / 3, 2 / 3, 100.0, 1e16, 1e15, 1.0e-5, 0.0001, -0.0, 5e-324)
print(int("42"), int("-0x1f", 16), int("  12  "), int(3.99), int(-3.99), float("1.5"), float(" -2e3 "))
print(hex(255), oct(8), bin(5), hex(-255), abs(-3), abs(-2.5), divmod(17, 5), divmod(-17, 5), divmod(7.5, 2))
print(round(3.14159, 2), round(2.675, 2), round(0.5), round(1.5), round(-2.5), round(1234, -2), round(1250, -2))
print(max(3, 1, 2), min([4, 2, 8]), max("abc"), min((1, 'a'), (1, 'b')), max([], default=None), max([1, 5, 3], key=lambda x: -x))
print(sum([1, 2, 3]), sum([0.1] * 10), sum([[1], [2]], []), pow(3, 4, 5), pow(2, -1, 7))
print(True + True, True * 3, bool(0), bool(""), bool([0]), None is None, 1 == 1.0, 2 < 3 < 4, 1 < 2 > 3)
print(isinstance(True, int), isinstance(1, (str, int)), issubclass(bool, int), type(1), type("s"), type(None))
s = "Hello, World"
print(s.lower(), s.upper(), s[0], s[-1], s[2:5], s[::-1], s[::2], len(s), s.find("o"), s.rfind("o"), s.count("l"))
print(s.split(", "), s.replace("l", "L"), s.startswith("He"), s.endswith("x"), "  pad ".strip(), "a,b,,c".split(","))
print("-".join(["a", "b", "c"]), "abc".center(9, "*"), "7".zfill(3), "x".ljust(3) + "|", "x".rjust(3), "%5.2f|%-4d|%s|%r" % (3.14159, 42, "s", "s"))
print("{} {:>5} {:<5}| {:^7} {:08.3f} {:,} {:x} {:#b} {:e} {:.3g} {:%}".format(1, "r", "l", "c", 3.14159, 1234567, 255, 5, 12345.678, 0.0001234, 0.25))
name, n = "Ann", 3
print(f"{name!r} has {n:03d} items, {n * 2 = }, {name:>6}, {3.14159:.2f}, {{literal}}")
print("ünïcödé", len("ünïcödé"), "ünïcödé".upper(), "ab" * 3, "a" in "cat", ord("A"), chr(97), chr(0x263A), repr("it's"), repr('say "hi"'), repr("tab\there\n"))
l = [3, 1, 4, 1, 5, 9, 2, 6]
l.sort()
print(l, sorted(l, reverse=True), l.index(4), l.count(1), l[1:3], l[-2:], list(reversed(l)))
l.append(7); l.extend([8, 8]); l.insert(0, 0); l.remove(8); print(l, l.pop(), l.pop(0), l)
l[1:3] = ["a", "b", "c"]; del l[0]; print(l)
t = (1, 2, 3)
a, *b = t
print(t, a, b, t + (4,), t * 2, t.index(2), 2 in t, len(t), t[::-1])
d = {"a": 1, "b": 2}
d["c"] = 3
print(d, d.get("x"), d.get("x", 0), list(d.keys()), list(d.values()), list(d.items()), "a" in d, len(d))
print(d.pop("a"), d, d.setdefault("z", 26), {k: v * 2 for k, v in d.items()}, dict(zip("xy", [1, 2])), dict(a=1, b=2))
d.update({"b": 20}, q=5); print(d, sorted(d), {**d, "new": 0})
st = {3, 1, 2}
st.add(5); st.discard(1)
print(st, st | {9}, st & {2, 3}, st - {2}, st ^ {3, 10}, {x % 3 for x in range(10)}, frozenset([1, 2]), set(), 2 in st)
print(list(range(5)), list(range(2, 10, 3)), list(range(10, 0, -3)), range(5), len(range(0, 100, 7)), range(10)[2:5])
for i, ch in enumerate("abc", 1):
    print(i, ch, end="; ")
print()
for x, y in zip([1, 2, 3], "ab"):
    print(x, y, sep="-", end=" ")
print()
i = 0
while True:
    i += 1
    if i == 3:
        continue
    if i > 5:
        break
    print(i, end=" ")
else:
    print("never")
print()
for i in range(3):
    pass
else:
    print("for-else ran", i)
print(list(map(str, [1, 2])), list(filter(None, [0, 1, "", "x"])), any([0, 1]), all([]), list(map(lambda a, b: a + b, [1, 2], [3, 4])))
print([(x, y) for x in range(3) for y in range(x)], [[c for c in w] for w in ["ab", "c"]])
g = (x * x for x in range(4))
print(g.__class__.__name__, list(g), list(g))
x = 10
x += 5; x -= 1; x *= 2; x //= 3; x **= 2; x %= 50; x <<= 2; x |= 1; x ^= 3; x &= 0xff; x >>= 1
print(x)
print(1_000_000, 0b1010, 0o17, 0xFF, 1e3, .5, 5., 1_0.5_0)
print(3 if x else 4, not x, x and 0, 0 or "default", [] or {} or None)
print("a" < "b", [1, 2] < [1, 3], (1, 2) == (1, 2), {1: 2} == {1: 2}, {1, 2} <= {1, 2, 3}, "abc" != "abd")
print(int.__name__, str(12), str(1.0), repr(1.0), str([1, "a"]), str(None), str(True), ascii("é"))
print(bytes([65, 66]), b"abc"[1], b"x" + b"y", bytearray(b"hi"), b"hello".decode(), "héllo".encode(), list(b"ab"))
print(hash(1) == hash(1.0), hash("a") == hash("a"), callable(len), callable(1))
print(sorted(["b", "A", "c"], key=str.lower), sorted([(2, "b"), (1, "z"), (2, "a")]))
print(*[1, 2, 3], sep=", ")
print(id(x) == id(x), type(x).__name__, (1).bit_length(), (255).to_bytes(2, "big"), int.from_bytes(b"\x01\x00", "little"))
print(1.5.is_integer(), (0.75).as_integer_ratio(), 3.0.hex() if False else "", int("101", 2), float.fromhex("0x1.8p1") if False else 3.0)
print("%d%%" % 50, "%x %o %e %g %10.4s|" % (255, 8, 1234.5, 0.00001234, "abcdefg"), "%(a)s-%(b)03d" % {"a": "A", "b": 7})
print(str.maketrans("ab", "xy") == {97: "x", 98: "y"}, "abc".translate(str.maketrans("ab", "xy")), "a b  c".split(), " a b ".rsplit(None, 1))
print("line1\nline2\r\nline3".splitlines(), "x".isalpha(), "12".isdigit(), "  ".isspace(), "Ab".istitle(), "hello world".title(), "ABC".swapcase())
print("abc".partition("b"), "abc".rpartition("x"), "a\tb".expandtabs(4), "prefix_x".removeprefix("prefix_"), "%s" % [1])
