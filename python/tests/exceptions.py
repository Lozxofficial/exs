# Exceptions: try/except/else/finally, chaining, custom exceptions, tracebacks
class AppError(Exception):
    def __init__(self, msg, code=1):
        super().__init__(msg)
        self.code = code


class NotFound(AppError):
    pass


def risky(n):
    if n == 0:
        raise NotFound("missing", code=404)
    if n == 1:
        return 1 / 0
    if n == 2:
        return [][1]
    if n == 3:
        return {}["k"]
    if n == 4:
        return int("x")
    if n == 5:
        return undefined_name
    if n == 6:
        return None.attr
    if n == 7:
        return "a" + 1
    if n == 8:
        assert n < 0, "n must be negative"
    if n == 9:
        raise ValueError
    return "ok"


for i in range(11):
    try:
        r = risky(i)
    except AppError as e:
        print(type(e).__name__, e, e.code, e.args)
    except (ZeroDivisionError, IndexError) as e:
        print("arith/index:", type(e).__name__, e)
    except LookupError as e:
        print("lookup:", repr(e))
    except Exception as e:
        print("other:", type(e).__name__, str(e), repr(e))
    else:
        print("else:", r)
    finally:
        print("finally", i)


def f():
    try:
        return "try"
    finally:
        print("finally runs before return")


print(f())


def g():
    for i in range(3):
        try:
            if i == 1:
                continue
            if i == 2:
                break
        finally:
            print("loop finally", i)
    return i


print(g())
try:
    try:
        1 / 0
    except ZeroDivisionError as e:
        raise ValueError("converted") from e
except ValueError as e:
    print(e, type(e.__cause__).__name__, e.__cause__)
try:
    try:
        {}[1]
    except KeyError:
        raise RuntimeError("during")
except RuntimeError as e:
    print(e, repr(e.__context__))
try:
    raise TypeError("a", 2)
except TypeError as e:
    print(e.args, str(e))


def reraise():
    try:
        raise KeyError("inner")
    except KeyError:
        print("handling")
        raise


try:
    reraise()
except KeyError as e:
    print("reraised", e)
e = None
try:
    raise OSError(2, "No such file", "f.txt")
except OSError as err:
    print(err, err.errno, err.strerror, err.filename)
try:
    open("/nonexistent/file.txt")
except FileNotFoundError as err:
    print("FNF", err)
print(issubclass(FileNotFoundError, OSError), issubclass(KeyError, LookupError), isinstance(StopIteration(), Exception))
try:
    raise SystemExit(3)
except SystemExit as se:
    print("exit code", se.code)
try:
    x = 1
    del x
    print(x)
except NameError as ne:
    print("NameError", ne)


def unbound():
    print(y)
    y = 1


try:
    unbound()
except UnboundLocalError as ue:
    print("Unbound", ue)
try:
    raise ExceptionGroup("grp", [ValueError(1), TypeError(2)]) if False else ValueError("plain")
except ValueError as v:
    print(v)
with_notes = ValueError("base")
with_notes.add_note("a note")
print(with_notes.__notes__)
try:
    [1, 2].index(5)
except ValueError as e:
    print(e)
try:
    int("12a")
except ValueError as e:
    print(e)
try:
    float("abc")
except ValueError as e:
    print(e)
try:
    (1).foo
except AttributeError as e:
    print(e)
try:
    len(5)
except TypeError as e:
    print(e)
try:
    [] + ()
except TypeError as e:
    print(e)
try:
    1 < "a"
except TypeError as e:
    print(e)
try:
    {[]: 1}
except TypeError as e:
    print(e)
try:
    a, b = [1, 2, 3]
except ValueError as e:
    print(e)
try:
    a, b, c = [1]
except ValueError as e:
    print(e)
try:
    next(iter([]))
except StopIteration:
    print("StopIteration")
try:
    import nosuchmodule
except ImportError as e:
    print(type(e).__name__, e)
try:
    "abc"[10]
except IndexError as e:
    print(e)
try:
    print(10 % 0)
except ZeroDivisionError as e:
    print(e)
try:
    print(1.0 / 0)
except ZeroDivisionError as e:
    print(e)
try:
    raise AppError("x") from None
except AppError as e:
    print(e.__cause__, e.__suppress_context__)
print(repr(ValueError("v")), repr(KeyError("k")), str(KeyError("k")), repr(Exception()), str(Exception(1, 2)))


def deep_raise():
    def inner():
        raise ValueError("deep")
    inner()


try:
    deep_raise()
except ValueError as e:
    print("caught deep", e)
print("end")
deep_raise()
