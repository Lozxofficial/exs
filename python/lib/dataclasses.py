"""Data classes (exs Python)."""
import copy as _copy

__all__ = ['dataclass', 'field', 'Field', 'FrozenInstanceError', 'InitVar', 'KW_ONLY', 'MISSING', 'fields',
           'asdict', 'astuple', 'make_dataclass', 'replace', 'is_dataclass']


class FrozenInstanceError(AttributeError):
    pass


class _MissingType:
    def __repr__(self):
        return 'MISSING'


MISSING = _MissingType()


class _KW_ONLY_TYPE:
    pass


KW_ONLY = _KW_ONLY_TYPE()


class InitVar:
    def __init__(self, type):
        self.type = type

    def __class_getitem__(cls, type):
        return InitVar(type)


class Field:
    def __init__(self, default, default_factory, init, repr, hash, compare, metadata, kw_only):
        self.name = None
        self.type = None
        self.default = default
        self.default_factory = default_factory
        self.init = init
        self.repr = repr
        self.hash = hash
        self.compare = compare
        self.metadata = metadata or {}
        self.kw_only = kw_only

    def __repr__(self):
        return f'Field(name={self.name!r},type={self.type!r},default={self.default!r})'


def field(*, default=MISSING, default_factory=MISSING, init=True, repr=True, hash=None, compare=True,
          metadata=None, kw_only=MISSING):
    if default is not MISSING and default_factory is not MISSING:
        raise ValueError('cannot specify both default and default_factory')
    return Field(default, default_factory, init, repr, hash, compare, metadata, kw_only)


def fields(class_or_instance):
    try:
        fs = class_or_instance.__dataclass_fields__
    except AttributeError:
        raise TypeError('must be called with a dataclass type or instance') from None
    return tuple(f for f in fs.values() if not isinstance(f.type, InitVar))


def is_dataclass(obj):
    cls = obj if isinstance(obj, type) else type(obj)
    return hasattr(cls, '__dataclass_fields__')


def _process(cls, init, repr, eq, order, unsafe_hash, frozen, kw_only):
    all_fields = {}
    for b in cls.__mro__[-1:0:-1]:
        bf = b.__dict__.get('__dataclass_fields__')
        if bf:
            for f in bf.values():
                all_fields[f.name] = f
    anns = cls.__dict__.get('__annotations__', {})
    kw_only_now = kw_only
    for name, typ in anns.items():
        if typ is KW_ONLY or typ == 'KW_ONLY':
            kw_only_now = True
            continue
        if typ is _ClassVarMarker or (isinstance(typ, str) and typ.startswith('ClassVar')) or getattr(typ, '_is_classvar', False):
            continue
        default = cls.__dict__.get(name, MISSING)
        if isinstance(default, Field):
            f = default
        else:
            if isinstance(default, (list, dict, set)):
                raise ValueError(f'mutable default {type(default)} for field {name} is not allowed: use default_factory')
            f = field(default=default)
        f.name = name
        f.type = typ
        if f.kw_only is MISSING:
            f.kw_only = kw_only_now
        all_fields[name] = f
        if isinstance(default, Field):
            if f.default is MISSING:
                try:
                    delattr(cls, name)
                except AttributeError:
                    pass
            else:
                setattr(cls, name, f.default)
    cls.__dataclass_fields__ = all_fields
    flist = list(all_fields.values())
    init_fields = [f for f in flist if f.init]
    pos = [f for f in init_fields if not f.kw_only]
    kwo = [f for f in init_fields if f.kw_only]
    seen_default = False
    for f in pos:
        if f.default is not MISSING or f.default_factory is not MISSING:
            seen_default = True
        elif seen_default:
            raise TypeError(f'non-default argument {f.name!r} follows default argument')

    if init:
        def __init__(self, *args, **kwargs):
            if len(args) > len(pos):
                raise TypeError(f'{cls.__name__}.__init__() takes {len(pos) + 1} positional arguments but {len(args) + 1} were given')
            values = {}
            for f, a in zip(pos, args):
                values[f.name] = a
            for f in init_fields:
                if f.name in values:
                    if f.name in kwargs:
                        raise TypeError(f"{cls.__name__}.__init__() got multiple values for argument '{f.name}'")
                    continue
                if f.name in kwargs:
                    values[f.name] = kwargs.pop(f.name)
                elif f.default is not MISSING:
                    values[f.name] = f.default
                elif f.default_factory is not MISSING:
                    values[f.name] = f.default_factory()
                else:
                    raise TypeError(f"{cls.__name__}.__init__() missing 1 required positional argument: '{f.name}'")
            if kwargs:
                raise TypeError(f"{cls.__name__}.__init__() got an unexpected keyword argument '{next(iter(kwargs))}'")
            initvars = {}
            for name, v in values.items():
                if isinstance(all_fields[name].type, InitVar):
                    initvars[name] = v
                elif frozen:
                    object.__setattr__(self, name, v)
                else:
                    setattr(self, name, v)
            for f in flist:
                if not f.init and f.default_factory is not MISSING:
                    object.__setattr__(self, f.name, f.default_factory())
                elif not f.init and f.default is not MISSING:
                    object.__setattr__(self, f.name, f.default)
            post = getattr(self, '__post_init__', None)
            if post is not None:
                post(**initvars)
        __init__.__qualname__ = f'{cls.__qualname__}.__init__'
        cls.__init__ = __init__
    repr_fields = [f for f in flist if f.repr and not isinstance(f.type, InitVar)]
    if repr and '__repr__' not in cls.__dict__:
        def __repr__(self):
            return f"{type(self).__qualname__}(" + ', '.join(f'{f.name}={getattr(self, f.name)!r}' for f in repr_fields) + ')'
        cls.__repr__ = __repr__
    cmp_fields = [f for f in flist if f.compare and not isinstance(f.type, InitVar)]

    def _tuple(self):
        return tuple(getattr(self, f.name) for f in cmp_fields)
    if eq and '__eq__' not in cls.__dict__:
        def __eq__(self, other):
            if other.__class__ is self.__class__:
                return _tuple(self) == _tuple(other)
            return NotImplemented
        cls.__eq__ = __eq__
    if order:
        for name, op in (('__lt__', lambda a, b: a < b), ('__le__', lambda a, b: a <= b),
                         ('__gt__', lambda a, b: a > b), ('__ge__', lambda a, b: a >= b)):
            def method(self, other, op=op):
                if other.__class__ is self.__class__:
                    return op(_tuple(self), _tuple(other))
                return NotImplemented
            setattr(cls, name, method)
    if frozen:
        def __setattr__(self, name, value):
            raise FrozenInstanceError(f"cannot assign to field '{name}'")

        def __delattr__(self, name):
            raise FrozenInstanceError(f"cannot delete field '{name}'")
        cls.__setattr__ = __setattr__
        cls.__delattr__ = __delattr__
    if unsafe_hash or (eq and frozen):
        hash_fields = [f for f in flist if (f.compare if f.hash is None else f.hash)]
        cls.__hash__ = lambda self: hash(tuple(getattr(self, f.name) for f in hash_fields))
    elif eq and '__hash__' not in cls.__dict__ or cls.__dict__.get('__hash__', MISSING) is None:
        cls.__hash__ = None
    if '__match_args__' not in cls.__dict__:
        cls.__match_args__ = tuple(f.name for f in pos)
    return cls


class _ClassVarMarker:
    pass


def dataclass(cls=None, /, *, init=True, repr=True, eq=True, order=False, unsafe_hash=False, frozen=False,
              match_args=True, kw_only=False, slots=False, weakref_slot=False):
    def wrap(cls):
        return _process(cls, init, repr, eq, order, unsafe_hash, frozen, kw_only)
    if cls is None:
        return wrap
    return wrap(cls)


def asdict(obj, *, dict_factory=dict):
    if is_dataclass(obj) and not isinstance(obj, type):
        return dict_factory([(f.name, asdict(getattr(obj, f.name), dict_factory=dict_factory)) for f in fields(obj)])
    if isinstance(obj, tuple) and hasattr(obj, '_fields'):
        return type(obj)(*[asdict(v, dict_factory=dict_factory) for v in obj])
    if isinstance(obj, (list, tuple)):
        return type(obj)(asdict(v, dict_factory=dict_factory) for v in obj)
    if isinstance(obj, dict):
        return type(obj)((asdict(k, dict_factory=dict_factory), asdict(v, dict_factory=dict_factory)) for k, v in obj.items())
    return _copy.deepcopy(obj)


def astuple(obj, *, tuple_factory=tuple):
    if is_dataclass(obj) and not isinstance(obj, type):
        return tuple_factory([astuple(getattr(obj, f.name), tuple_factory=tuple_factory) for f in fields(obj)])
    if isinstance(obj, (list, tuple)):
        return type(obj)(astuple(v, tuple_factory=tuple_factory) for v in obj)
    if isinstance(obj, dict):
        return type(obj)((astuple(k), astuple(v)) for k, v in obj.items())
    return _copy.deepcopy(obj)


def replace(obj, /, **changes):
    for f in fields(obj):
        if f.init and f.name not in changes:
            changes[f.name] = getattr(obj, f.name)
    return obj.__class__(**changes)


def make_dataclass(cls_name, fields, *, bases=(), namespace=None, **kw):
    ns = dict(namespace or {})
    anns = {}
    for item in fields:
        if isinstance(item, str):
            anns[item] = 'typing.Any'
        elif len(item) == 2:
            anns[item[0]] = item[1]
        else:
            anns[item[0]] = item[1]
            ns[item[0]] = item[2]
    ns['__annotations__'] = anns
    return dataclass(type(cls_name, bases, ns), **kw)
