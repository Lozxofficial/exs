"""Shallow and deep copies (exs Python)."""


class Error(Exception):
    pass


error = Error
_atomic = (type(None), int, float, bool, complex if False else int, str, bytes, tuple, frozenset, type, range,
           type(len), type(lambda: 0), type(Ellipsis), type(NotImplemented), property)


def copy(x):
    cls = type(x)
    if cls in (list, dict, set, bytearray):
        return cls(x) if cls is not dict else dict(x)
    if isinstance(x, _atomic) and cls in _atomic:
        return x
    copier = getattr(cls, '__copy__', None)
    if copier is not None:
        return copier(x)
    if cls in (list,) or isinstance(x, list):
        y = cls.__new__(cls)
        y.extend(x)
        if hasattr(x, '__dict__'):
            y.__dict__.update(x.__dict__)
        return y
    if isinstance(x, dict):
        y = cls.__new__(cls)
        y.update(x)
        if hasattr(x, '__dict__'):
            y.__dict__.update(x.__dict__)
        return y
    if isinstance(x, tuple):
        return x
    reductor = getattr(cls, '__reduce_ex__', None)
    y = object.__new__(cls) if not isinstance(x, (int, str, float)) else x
    if y is x:
        return x
    state = getattr(x, '__dict__', None)
    if hasattr(x, '__getstate__') and not isinstance(x, type):
        try:
            state = x.__getstate__()
        except Exception:
            pass
    if state:
        if hasattr(y, '__setstate__'):
            y.__setstate__(state)
        else:
            y.__dict__.update(state)
    return y


def deepcopy(x, memo=None, _nil=[]):
    if memo is None:
        memo = {}
    d = id(x)
    y = memo.get(d, _nil)
    if y is not _nil:
        return y
    cls = type(x)
    if cls in _atomic and cls is not tuple:
        return x
    copier = getattr(x, '__deepcopy__', None)
    if copier is not None and not isinstance(x, type):
        y = copier(memo)
    elif isinstance(x, list):
        y = cls() if cls is list else cls.__new__(cls)
        memo[d] = y
        for a in x:
            y.append(deepcopy(a, memo))
        if cls is not list and hasattr(x, '__dict__'):
            y.__dict__.update(deepcopy(x.__dict__, memo))
        return y
    elif isinstance(x, tuple):
        items = [deepcopy(a, memo) for a in x]
        if all(a is b for a, b in zip(items, x)):
            y = x
        elif cls is tuple:
            y = tuple(items)
        else:
            y = cls(*items) if hasattr(cls, '_fields') else cls(items)
    elif isinstance(x, dict):
        y = cls() if cls is dict else cls.__new__(cls)
        memo[d] = y
        for k, v in x.items():
            y[deepcopy(k, memo)] = deepcopy(v, memo)
        if cls is not dict and hasattr(x, '__dict__'):
            for k, v in x.__dict__.items():
                setattr(y, k, deepcopy(v, memo))
        return y
    elif isinstance(x, (set, frozenset)):
        y = cls(deepcopy(a, memo) for a in x)
    elif isinstance(x, bytearray):
        y = bytearray(x)
    elif hasattr(x, '__dict__') and not isinstance(x, type):
        y = object.__new__(cls)
        memo[d] = y
        state = x.__dict__
        if hasattr(x, '__getstate__'):
            try:
                state = x.__getstate__()
            except Exception:
                state = x.__dict__
        state = deepcopy(state, memo)
        if hasattr(y, '__setstate__'):
            y.__setstate__(state)
        else:
            y.__dict__.update(state)
        return y
    else:
        y = x
    memo[d] = y
    return y
