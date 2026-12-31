"""Enumerations (exs Python)."""
__all__ = ['EnumMeta', 'EnumType', 'Enum', 'IntEnum', 'StrEnum', 'Flag', 'IntFlag', 'auto', 'unique']


class auto:
    _counter = 0

    def __init__(self):
        auto._counter += 1
        self._order = auto._counter
        self.value = None


def _is_dunder(name):
    return len(name) > 4 and name[:2] == name[-2:] == '__'


def _is_descriptor(obj):
    return hasattr(obj, '__get__') or hasattr(obj, '__set__') or hasattr(obj, '__delete__')


class EnumType(type):
    def __new__(metacls, cls, bases, classdict, **kwds):
        member_names = []
        for key, value in list(classdict.items()):
            if _is_dunder(key) or (key.startswith('_') and key.endswith('_')) or key.startswith('_' + cls + '__'):
                continue
            if _is_descriptor(value) and not isinstance(value, auto):
                continue
            if callable(value) and not isinstance(value, auto) and not isinstance(value, (int, str, float, tuple)):
                continue
            member_names.append(key)
        members = {k: classdict[k] for k in member_names}
        for k in member_names:
            del classdict[k]
        enum_class = super().__new__(metacls, cls, bases, classdict)
        enum_class._member_names_ = []
        enum_class._member_map_ = {}
        enum_class._value2member_map_ = {}
        base_enum = None
        for b in enum_class.__mro__[1:]:
            if isinstance(b, EnumType):
                base_enum = b
                break
        if base_enum is not None and getattr(base_enum, '_member_names_', None):
            raise TypeError(f"{cls!r} cannot extend {base_enum.__name__!r}")
        member_type = object
        for b in enum_class.__mro__[1:]:
            if b in (int, str, float):
                member_type = b
                break
        enum_class._member_type_ = member_type
        is_flag = any(getattr(b, '_is_flag_', False) for b in enum_class.__mro__)
        last = None
        count = 0
        for name in member_names:
            value = members[name]
            if isinstance(value, auto):
                gnv = getattr(enum_class, '_generate_next_value_')
                value = gnv(name, 1, count, [m._value_ for m in enum_class._member_map_.values()])
            args = value if isinstance(value, tuple) and member_type is not object else (value,)
            if member_type is object:
                member = object.__new__(enum_class)
            else:
                member = member_type.__new__(enum_class, *args)
            if '__init__' in classdict and callable(classdict['__init__']):
                classdict['__init__'](member, *(value if isinstance(value, tuple) else (value,)))
            member._value_ = value if member_type is object else member_type(*args)
            member._name_ = name
            member.__objclass__ = enum_class
            canonical = enum_class._value2member_map_.get(member._value_)
            if canonical is not None:
                enum_class._member_map_[name] = canonical
                type.__setattr__(enum_class, name, canonical)
            else:
                type.__setattr__(enum_class, name, member)
                enum_class._member_names_.append(name)
                enum_class._member_map_[name] = member
                enum_class._value2member_map_[member._value_] = member
            count += 1
        return enum_class

    def __call__(cls, value, names=None, *, module=None, qualname=None, type=None, start=1, boundary=None):
        if names is not None:
            if isinstance(names, str):
                names = names.replace(',', ' ').split()
            if names and isinstance(names[0], str):
                names = [(n, i) for i, n in enumerate(names, start)]
            ns = dict(names.items() if isinstance(names, dict) else names)
            bases = (type, cls) if type else (cls,)
            return EnumType.__new__(EnumType, value, bases, ns)
        if isinstance(value, cls):
            return value
        try:
            return cls._value2member_map_[value]
        except (KeyError, TypeError):
            pass
        missing = cls._missing_(value)
        if missing is not None:
            return missing
        raise ValueError(f"{value!r} is not a valid {cls.__qualname__}")

    def __getitem__(cls, name):
        return cls._member_map_[name]

    def __iter__(cls):
        return (cls._member_map_[name] for name in cls._member_names_)

    def __reversed__(cls):
        return (cls._member_map_[name] for name in reversed(cls._member_names_))

    def __len__(cls):
        return len(cls._member_names_)

    def __contains__(cls, member):
        if isinstance(member, cls):
            return True
        return member in cls._value2member_map_

    def __repr__(cls):
        return f"<enum {cls.__name__!r}>"

    @property
    def __members__(cls):
        return dict(cls._member_map_)


EnumMeta = EnumType


class Enum(metaclass=EnumType):
    @staticmethod
    def _generate_next_value_(name, start, count, last_values):
        for v in reversed(last_values):
            try:
                return v + 1
            except TypeError:
                pass
        return start

    @classmethod
    def _missing_(cls, value):
        return None

    def __repr__(self):
        v_repr = self._member_type_.__repr__ if self._member_type_ is not object else repr
        return f"<{self.__class__.__name__}.{self._name_}: {v_repr(self._value_)}>"

    def __str__(self):
        return f"{self.__class__.__name__}.{self._name_}"

    def __format__(self, spec):
        return format(str(self), spec)

    def __hash__(self):
        return hash(self._name_)

    def __eq__(self, other):
        return self is other

    def __reduce_ex__(self, proto):
        return self.__class__, (self._value_,)

    @property
    def name(self):
        return self._name_

    @property
    def value(self):
        return self._value_


class ReprEnum(Enum):
    pass


class IntEnum(int, ReprEnum):
    def __str__(self):
        return int.__repr__(self._value_)

    def __format__(self, spec):
        return format(self._value_, spec)

    def __eq__(self, other):
        return int(self) == other

    def __hash__(self):
        return hash(self._value_)

    def __lt__(self, other):
        return int(self) < other

    def __gt__(self, other):
        return int(self) > other


class StrEnum(str, ReprEnum):
    @staticmethod
    def _generate_next_value_(name, start, count, last_values):
        return name.lower()

    def __str__(self):
        return str.__str__(self._value_)

    def __format__(self, spec):
        return format(self._value_, spec)

    def __eq__(self, other):
        return str(self) == other

    def __hash__(self):
        return hash(self._value_)


class Flag(Enum):
    _is_flag_ = True

    @staticmethod
    def _generate_next_value_(name, start, count, last_values):
        if not count:
            return start if start is not None else 1
        high = max(last_values).bit_length()
        return 2 ** high

    @classmethod
    def _missing_(cls, value):
        if not isinstance(value, int):
            return None
        pseudo = object.__new__(cls) if cls._member_type_ is object else cls._member_type_.__new__(cls, value)
        pseudo._value_ = value
        names = [m._name_ for m in cls if m._value_ and m._value_ & value == m._value_]
        pseudo._name_ = '|'.join(names) if names else None
        cls._value2member_map_[value] = pseudo
        return pseudo

    def __contains__(self, other):
        return other._value_ & self._value_ == other._value_

    def __iter__(self):
        return (m for m in self.__class__ if m._value_ and m._value_ & self._value_ == m._value_)

    def __len__(self):
        return bin(self._value_).count('1')

    def __bool__(self):
        return bool(self._value_)

    def __or__(self, other):
        return self.__class__(self._value_ | other._value_)

    def __and__(self, other):
        return self.__class__(self._value_ & other._value_)

    def __xor__(self, other):
        return self.__class__(self._value_ ^ other._value_)

    def __invert__(self):
        all_bits = 0
        for m in self.__class__:
            all_bits |= m._value_
        return self.__class__(all_bits & ~self._value_)

    def __repr__(self):
        return f"<{self.__class__.__name__}.{self._name_}: {self._value_!r}>"

    def __str__(self):
        return f"{self.__class__.__name__}.{self._name_}"


class IntFlag(int, Flag):
    def __str__(self):
        return int.__repr__(self._value_)

    def __eq__(self, other):
        return int(self) == other

    def __hash__(self):
        return hash(self._value_)


def unique(enumeration):
    duplicates = [(name, member.name) for name, member in enumeration.__members__.items() if name != member.name]
    if duplicates:
        alias_details = ', '.join(f"{alias} -> {name}" for (alias, name) in duplicates)
        raise ValueError(f'duplicate values found in {enumeration!r}: {alias_details}')
    return enumeration


def verify(*checks):
    return lambda cls: cls
