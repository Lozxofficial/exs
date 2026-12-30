"""JSON encoder and decoder (exs Python)."""
__all__ = ['dump', 'dumps', 'load', 'loads', 'JSONDecodeError', 'JSONEncoder', 'JSONDecoder']


class JSONDecodeError(ValueError):
    def __init__(self, msg, doc, pos):
        lineno = doc.count('\n', 0, pos) + 1
        colno = pos - doc.rfind('\n', 0, pos)
        errmsg = '%s: line %d column %d (char %d)' % (msg, lineno, colno, pos)
        ValueError.__init__(self, errmsg)
        self.msg = msg
        self.doc = doc
        self.pos = pos
        self.lineno = lineno
        self.colno = colno


_ESCAPES = {'"': '\\"', '\\': '\\\\', '\n': '\\n', '\r': '\\r', '\t': '\\t', '\b': '\\b', '\f': '\\f'}


def _encode_str(s, ensure_ascii):
    out = ['"']
    for c in s:
        e = _ESCAPES.get(c)
        if e:
            out.append(e)
        elif c < ' ':
            out.append('\\u%04x' % ord(c))
        elif ensure_ascii and c > '~':
            n = ord(c)
            if n > 0xFFFF:
                n -= 0x10000
                out.append('\\u%04x\\u%04x' % (0xD800 | (n >> 10), 0xDC00 | (n & 0x3FF)))
            else:
                out.append('\\u%04x' % n)
        else:
            out.append(c)
    out.append('"')
    return ''.join(out)


def _float_repr(o, allow_nan):
    if o != o:
        text = 'NaN'
    elif o == float('inf'):
        text = 'Infinity'
    elif o == -float('inf'):
        text = '-Infinity'
    else:
        return repr(o)
    if not allow_nan:
        raise ValueError("Out of range float values are not JSON compliant: " + repr(o))
    return text


class JSONEncoder:
    item_separator = ', '
    key_separator = ': '

    def __init__(self, *, skipkeys=False, ensure_ascii=True, check_circular=True, allow_nan=True,
                 sort_keys=False, indent=None, separators=None, default=None):
        self.skipkeys = skipkeys
        self.ensure_ascii = ensure_ascii
        self.check_circular = check_circular
        self.allow_nan = allow_nan
        self.sort_keys = sort_keys
        self.indent = indent
        if separators is not None:
            self.item_separator, self.key_separator = separators
        elif indent is not None:
            self.item_separator = ','
        if default is not None:
            self.default = default

    def default(self, o):
        raise TypeError(f'Object of type {o.__class__.__name__} is not JSON serializable')

    def encode(self, o):
        return ''.join(self.iterencode(o))

    def iterencode(self, o, _one_shot=False):
        out = []
        self._enc(o, out, 0, set())
        return out

    def _key(self, k):
        if isinstance(k, str):
            return k
        if isinstance(k, bool):
            return 'true' if k else 'false'
        if k is None:
            return 'null'
        if isinstance(k, float):
            return _float_repr(k, self.allow_nan)
        if isinstance(k, int):
            return int.__repr__(k)
        if self.skipkeys:
            return None
        raise TypeError(f'keys must be str, int, float, bool or None, not {k.__class__.__name__}')

    def _enc(self, o, out, level, seen):
        if isinstance(o, str):
            out.append(_encode_str(o, self.ensure_ascii))
        elif o is None:
            out.append('null')
        elif o is True:
            out.append('true')
        elif o is False:
            out.append('false')
        elif isinstance(o, int):
            out.append(int.__repr__(o))
        elif isinstance(o, float):
            out.append(_float_repr(o, self.allow_nan))
        elif isinstance(o, (list, tuple, dict)):
            if self.check_circular:
                if id(o) in seen:
                    raise ValueError("Circular reference detected")
                seen.add(id(o))
            ind = self.indent
            if ind is not None and not isinstance(ind, str):
                ind = ' ' * ind
            if isinstance(o, dict):
                if not o:
                    out.append('{}')
                else:
                    items = list(o.items())
                    if self.sort_keys:
                        items.sort(key=lambda kv: kv[0])
                    out.append('{')
                    first = True
                    for k, v in items:
                        key = self._key(k)
                        if key is None:
                            continue
                        if not first:
                            out.append(self.item_separator)
                        first = False
                        if ind is not None:
                            out.append('\n' + ind * (level + 1))
                        out.append(_encode_str(key, self.ensure_ascii))
                        out.append(self.key_separator)
                        self._enc(v, out, level + 1, seen)
                    if ind is not None:
                        out.append('\n' + ind * level)
                    out.append('}')
            else:
                if not o:
                    out.append('[]')
                else:
                    out.append('[')
                    for i, v in enumerate(o):
                        if i:
                            out.append(self.item_separator)
                        if ind is not None:
                            out.append('\n' + ind * (level + 1))
                        self._enc(v, out, level + 1, seen)
                    if ind is not None:
                        out.append('\n' + ind * level)
                    out.append(']')
            if self.check_circular:
                seen.discard(id(o))
        else:
            self._enc(self.default(o), out, level, seen)


class JSONDecoder:
    def __init__(self, *, object_hook=None, parse_float=None, parse_int=None, parse_constant=None,
                 strict=True, object_pairs_hook=None):
        self.object_hook = object_hook
        self.parse_float = parse_float or float
        self.parse_int = parse_int or int
        self.parse_constant = parse_constant
        self.strict = strict
        self.object_pairs_hook = object_pairs_hook

    def decode(self, s):
        obj, end = self.raw_decode(s, _ws(s, 0))
        end = _ws(s, end)
        if end != len(s):
            raise JSONDecodeError("Extra data", s, end)
        return obj

    def raw_decode(self, s, idx=0):
        try:
            return self._value(s, idx)
        except IndexError:
            raise JSONDecodeError("Expecting value", s, len(s)) from None

    def _value(self, s, i):
        if i >= len(s):
            raise JSONDecodeError("Expecting value", s, i)
        c = s[i]
        if c == '"':
            return self._string(s, i + 1)
        if c == '{':
            return self._object(s, i + 1)
        if c == '[':
            return self._array(s, i + 1)
        if s.startswith('null', i):
            return None, i + 4
        if s.startswith('true', i):
            return True, i + 4
        if s.startswith('false', i):
            return False, i + 5
        for name, val in (('NaN', float('nan')), ('Infinity', float('inf')), ('-Infinity', float('-inf'))):
            if s.startswith(name, i):
                if self.parse_constant:
                    val = self.parse_constant(name)
                return val, i + len(name)
        j = i
        if j < len(s) and s[j] == '-':
            j += 1
        if j >= len(s) or not s[j].isdigit():
            raise JSONDecodeError("Expecting value", s, i)
        if s[j] == '0':
            j += 1
        else:
            while j < len(s) and s[j].isdigit():
                j += 1
        is_float = False
        if j < len(s) and s[j] == '.' and j + 1 < len(s) and s[j + 1].isdigit():
            is_float = True
            j += 1
            while j < len(s) and s[j].isdigit():
                j += 1
        if j < len(s) and s[j] in 'eE':
            k = j + 1
            if k < len(s) and s[k] in '+-':
                k += 1
            if k < len(s) and s[k].isdigit():
                is_float = True
                j = k
                while j < len(s) and s[j].isdigit():
                    j += 1
        text = s[i:j]
        return (self.parse_float(text) if is_float else self.parse_int(text)), j

    def _string(self, s, i):
        out = []
        start = i
        while True:
            j = i
            while j < len(s) and s[j] != '"' and s[j] != '\\':
                if s[j] < ' ' and self.strict:
                    raise JSONDecodeError("Invalid control character at", s, j)
                j += 1
            out.append(s[i:j])
            if j >= len(s):
                raise JSONDecodeError("Unterminated string starting at", s, start - 1)
            if s[j] == '"':
                return ''.join(out), j + 1
            esc = s[j + 1] if j + 1 < len(s) else ''
            if esc == 'u':
                code = int(s[j + 2:j + 6], 16)
                j += 6
                if 0xD800 <= code < 0xDC00 and s[j:j + 2] == '\\u':
                    low = int(s[j + 2:j + 6], 16)
                    if 0xDC00 <= low < 0xE000:
                        code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00)
                        j += 6
                out.append(chr(code))
                i = j
            else:
                m = {'"': '"', '\\': '\\', '/': '/', 'b': '\b', 'f': '\f', 'n': '\n', 'r': '\r', 't': '\t'}
                if esc not in m:
                    raise JSONDecodeError("Invalid \\escape", s, j)
                out.append(m[esc])
                i = j + 2

    def _object(self, s, i):
        pairs = []
        i = _ws(s, i)
        if s[i] == '}':
            return self._make_obj(pairs), i + 1
        while True:
            i = _ws(s, i)
            if s[i] != '"':
                raise JSONDecodeError("Expecting property name enclosed in double quotes", s, i)
            key, i = self._string(s, i + 1)
            i = _ws(s, i)
            if s[i] != ':':
                raise JSONDecodeError("Expecting ':' delimiter", s, i)
            value, i = self._value(s, _ws(s, i + 1))
            pairs.append((key, value))
            i = _ws(s, i)
            if s[i] == '}':
                return self._make_obj(pairs), i + 1
            if s[i] != ',':
                raise JSONDecodeError("Expecting ',' delimiter", s, i)
            i += 1

    def _make_obj(self, pairs):
        if self.object_pairs_hook is not None:
            return self.object_pairs_hook(pairs)
        d = dict(pairs)
        if self.object_hook is not None:
            return self.object_hook(d)
        return d

    def _array(self, s, i):
        values = []
        i = _ws(s, i)
        if s[i] == ']':
            return values, i + 1
        while True:
            value, i = self._value(s, _ws(s, i))
            values.append(value)
            i = _ws(s, i)
            if s[i] == ']':
                return values, i + 1
            if s[i] != ',':
                raise JSONDecodeError("Expecting ',' delimiter", s, i)
            i += 1


def _ws(s, i):
    while i < len(s) and s[i] in ' \t\n\r':
        i += 1
    return i


def dumps(obj, *, skipkeys=False, ensure_ascii=True, check_circular=True, allow_nan=True, cls=None,
          indent=None, separators=None, default=None, sort_keys=False, **kw):
    cls = cls or JSONEncoder
    return cls(skipkeys=skipkeys, ensure_ascii=ensure_ascii, check_circular=check_circular, allow_nan=allow_nan,
               indent=indent, separators=separators, default=default, sort_keys=sort_keys, **kw).encode(obj)


def dump(obj, fp, **kw):
    fp.write(dumps(obj, **kw))


def loads(s, *, cls=None, **kw):
    if isinstance(s, (bytes, bytearray)):
        s = s.decode('utf-8')
    if not isinstance(s, str):
        raise TypeError(f'the JSON object must be str, bytes or bytearray, not {s.__class__.__name__}')
    if s.startswith('\ufeff'):
        raise JSONDecodeError("Unexpected UTF-8 BOM (decode using utf-8-sig)", s, 0)
    return (cls or JSONDecoder)(**kw).decode(s)


def load(fp, **kw):
    return loads(fp.read(), **kw)
