"""Regular expressions (exs Python): a backtracking matcher written in Python.

Patterns compile to a small instruction list that a backtracking machine runs
with its own stack, so long subjects don't run into the recursion limit.
"""

__all__ = ["match", "fullmatch", "search", "sub", "subn", "split", "findall", "finditer", "compile", "purge",
           "escape", "error", "Pattern", "Match", "A", "I", "L", "M", "S", "X", "U", "ASCII", "IGNORECASE",
           "LOCALE", "MULTILINE", "DOTALL", "VERBOSE", "UNICODE", "NOFLAG"]

NOFLAG = 0
TEMPLATE = T = 1
IGNORECASE = I = 2
LOCALE = L = 4
MULTILINE = M = 8
DOTALL = S = 16
UNICODE = U = 32
VERBOSE = X = 64
DEBUG = 128
ASCII = A = 256


class error(Exception):
    def __init__(self, msg, pattern=None, pos=None):
        self.msg = msg
        self.pattern = pattern
        self.pos = pos
        if pattern is not None and pos is not None:
            msg = '%s at position %d' % (msg, pos)
        super().__init__(msg)


PatternError = error

# instructions: tuples (opcode, args...)
CHAR, ANY, ANYNL, SET, SPLIT, JMP, SAVE, MATCH, BOL, EOL, MBOL, MEOL, BEGIN, END, ENDZ, WORDB, NWORDB, \
    BACKREF, LOOK, MARK, PROGRESS, ATOMIC = range(22)

_DIGITS = '0123456789'
_SPACES = ' \t\n\r\f\v'


def _isword(c):
    return c.isalnum() or c == '_'


class _Set:
    """A character class: ranges, class escapes, negation."""

    def __init__(self, items, negate, icase):
        self.items = items          # list of ('r', lo, hi) or ('c', 'd'|'D'|'w'|...)
        self.negate = negate
        self.icase = icase

    def _has(self, c):
        for it in self.items:
            if it[0] == 'r':
                if it[1] <= c <= it[2]:
                    return True
            else:
                k = it[1]
                if k == 'd' and c in _DIGITS or k == 'D' and c not in _DIGITS:
                    return True
                if k == 'w' and _isword(c) or k == 'W' and not _isword(c):
                    return True
                if k == 's' and c in _SPACES or k == 'S' and c not in _SPACES:
                    return True
        return False

    def matches(self, c):
        r = self._has(c)
        if not r and self.icase:
            r = self._has(c.lower()) or self._has(c.upper())
        return r != self.negate


class _Parser:
    def __init__(self, pattern, flags):
        self.p = pattern
        self.i = 0
        self.flags = flags
        self.ngroups = 0
        self.names = {}

    def error(self, msg, pos=None):
        raise error(msg, self.p, self.i if pos is None else pos)

    def peek(self):
        return self.p[self.i] if self.i < len(self.p) else None

    def next(self):
        c = self.p[self.i]
        self.i += 1
        return c

    def skip_verbose(self):
        if not self.flags & VERBOSE:
            return
        while self.i < len(self.p):
            c = self.p[self.i]
            if c in ' \t\n\r\f\v':
                self.i += 1
            elif c == '#':
                while self.i < len(self.p) and self.p[self.i] != '\n':
                    self.i += 1
            else:
                break

    # alternation: ('alt', [seq, ...]); sequence: ('seq', [node, ...])
    def parse(self):
        # leading inline flags (?aiLmsux)
        node = self.alternation()
        if self.i < len(self.p):
            if self.p[self.i] == ')':
                self.error('unbalanced parenthesis')
            self.error('unexpected character')
        return node

    def alternation(self):
        alts = [self.sequence()]
        while self.peek() == '|':
            self.i += 1
            alts.append(self.sequence())
        return alts[0] if len(alts) == 1 else ('alt', alts)

    def sequence(self):
        items = []
        while True:
            self.skip_verbose()
            c = self.peek()
            if c is None or c in '|)':
                break
            atom = self.atom()
            if atom is None:
                continue
            self.skip_verbose()
            atom = self.quantifier(atom)
            items.append(atom)
        return ('seq', items)

    def quantifier(self, atom):
        c = self.peek()
        start = self.i
        if c in ('*', '+', '?'):
            self.i += 1
            lo, hi = {'*': (0, None), '+': (1, None), '?': (0, 1)}[c]
        elif c == '{':
            j = self.p.find('}', self.i)
            body = self.p[self.i + 1:j] if j > 0 else ''
            parts = body.split(',')
            if j < 0 or len(parts) > 2 or not all(x.strip() == '' or x.isdigit() for x in parts) or (len(parts) == 1 and not parts[0]):
                return atom      # a literal '{'
            self.i = j + 1
            lo = int(parts[0]) if parts[0] else 0
            hi = (int(parts[1]) if parts[1] else None) if len(parts) == 2 else lo
            if hi is not None and hi < lo:
                self.error('min repeat greater than max repeat', start + 1)
        else:
            return atom
        if atom[0] in ('bol', 'eol', 'begin', 'end', 'wordb', 'nwordb'):
            self.error('nothing to repeat', start)
        greedy, possessive = True, False
        if self.peek() == '?':
            self.i += 1
            greedy = False
        elif self.peek() == '+':
            self.i += 1
            possessive = True
        if self.peek() in ('*', '+', '?') and self.peek() is not None:
            self.error('multiple repeat', self.i)
        node = ('rep', atom, lo, hi, greedy)
        if possessive:
            node = ('atomic', node)
        return node

    def atom(self):
        c = self.next()
        icase = bool(self.flags & IGNORECASE)
        if c == '.':
            return ('any', bool(self.flags & DOTALL))
        if c == '^':
            return ('mbol',) if self.flags & MULTILINE else ('bol',)
        if c == '$':
            return ('meol',) if self.flags & MULTILINE else ('eol',)
        if c == '[':
            return self.charclass()
        if c == '(':
            return self.group()
        if c == '\\':
            return self.escape(False)
        if c in '*+?':
            self.error('nothing to repeat', self.i - 1)
        if c == '{':
            return ('char', c, icase)
        return ('char', c, icase)

    def group(self):
        start = self.i - 1
        if self.peek() == '?':
            self.i += 1
            c = self.next()
            if c == ':':
                node = self.alternation()
                self.close(start)
                return node
            if c == 'P':
                c2 = self.next()
                if c2 == '<':
                    j = self.p.find('>', self.i)
                    name = self.p[self.i:j]
                    if not name.isidentifier():
                        self.error("bad character in group name '%s'" % name, self.i)
                    if name in self.names:
                        self.error("redefinition of group name '%s' as group %d; was group %d" % (name, self.ngroups + 1, self.names[name]), self.i)
                    self.i = j + 1
                    return self.capture(start, name)
                if c2 == '=':
                    j = self.p.find(')', self.i)
                    name = self.p[self.i:j]
                    self.i = j + 1
                    if name not in self.names:
                        self.error("unknown group name '%s'" % name, self.i - len(name) - 1)
                    return ('backref', self.names[name], bool(self.flags & IGNORECASE))
                self.error('unknown extension ?P' + c2, start + 1)
            if c == '<' and self.peek() not in ('=', '!'):
                j = self.p.find('>', self.i)
                name = self.p[self.i:j]
                self.i = j + 1
                return self.capture(start, name)
            if c in '=!':
                node = self.alternation()
                self.close(start)
                return ('look', node, c == '!', False)
            if c == '<':
                neg = self.next() == '!'
                node = self.alternation()
                self.close(start)
                width = _width(node)
                if width is None:
                    self.error('look-behind requires fixed-width pattern', start)
                return ('look', node, neg, width)
            if c == '>':
                node = self.alternation()
                self.close(start)
                return ('atomic', node)
            if c == '#':
                j = self.p.find(')', self.i)
                self.i = j + 1
                return None
            if c in 'aiLmsux-':
                # inline flags: (?i) or scoped (?i:...)
                self.i -= 1
                on, off = 0, 0
                cur = 'on'
                fl = {'i': IGNORECASE, 'm': MULTILINE, 's': DOTALL, 'x': VERBOSE, 'a': ASCII, 'u': UNICODE, 'L': LOCALE}
                while self.peek() and self.peek() in 'aiLmsux-':
                    ch = self.next()
                    if ch == '-':
                        cur = 'off'
                    elif cur == 'on':
                        on |= fl[ch]
                    else:
                        off |= fl[ch]
                if self.peek() == ')':
                    self.i += 1
                    self.flags |= on
                    return None
                if self.peek() == ':':
                    self.i += 1
                    saved = self.flags
                    self.flags = (self.flags | on) & ~off
                    node = self.alternation()
                    self.flags = saved
                    self.close(start)
                    return node
                self.error('missing -, : or )')
            self.error('unknown extension ?' + c, start + 1)
        return self.capture(start, None)

    def capture(self, start, name):
        self.ngroups += 1
        n = self.ngroups
        if name:
            self.names[name] = n
        node = self.alternation()
        self.close(start)
        return ('group', n, node)

    def close(self, start):
        if self.peek() != ')':
            self.error('missing ), unterminated subpattern', start)
        self.i += 1

    def escape(self, inclass):
        if self.i >= len(self.p):
            self.error('bad escape (end of pattern)')
        c = self.next()
        icase = bool(self.flags & IGNORECASE)
        if c in 'dDwWsS':
            if inclass:
                return ('c', c)
            return ('set', _Set([('c', c)], False, False))
        simple = {'n': '\n', 't': '\t', 'r': '\r', 'f': '\f', 'v': '\v', 'a': '\a', '\\': '\\'}
        if c in simple:
            ch = simple[c]
            return ('r', ch, ch) if inclass else ('char', ch, icase)
        if c == 'b':
            return ('r', '\b', '\b') if inclass else ('wordb',)
        if not inclass:
            if c == 'B':
                return ('nwordb',)
            if c == 'A':
                return ('begin',)
            if c == 'Z':
                return ('end',)
            if c in '123456789':
                num = c
                if self.peek() and self.peek().isdigit():
                    num += self.next()
                n = int(num)
                if n > self.ngroups:
                    self.error('invalid group reference %d' % n, self.i - len(num))
                return ('backref', n, icase)
        if c == 'x':
            h = self.p[self.i:self.i + 2]
            self.i += 2
            ch = chr(int(h, 16))
        elif c == 'u':
            h = self.p[self.i:self.i + 4]
            self.i += 4
            ch = chr(int(h, 16))
        elif c == 'U':
            h = self.p[self.i:self.i + 8]
            self.i += 8
            ch = chr(int(h, 16))
        elif c == '0':
            o = '0'
            while len(o) < 3 and self.peek() and self.peek() in '01234567':
                o += self.next()
            ch = chr(int(o, 8))
        elif c.isalnum():
            self.error('bad escape \\' + c, self.i - 2)
        else:
            ch = c
        return ('r', ch, ch) if inclass else ('char', ch, icase)

    def charclass(self):
        start = self.i - 1
        negate = False
        if self.peek() == '^':
            self.i += 1
            negate = True
        items = []
        first = True
        while True:
            c = self.peek()
            if c is None:
                self.error('unterminated character set', start)
            if c == ']' and not first:
                self.i += 1
                break
            first = False
            self.i += 1
            if c == '\\':
                lo = self.escape(True)
            else:
                lo = ('r', c, c)
            if lo[0] == 'r' and self.peek() == '-' and self.i + 1 < len(self.p) and self.p[self.i + 1] != ']':
                self.i += 1
                c2 = self.next()
                if c2 == '\\':
                    hi = self.escape(True)
                    if hi[0] != 'r':
                        self.error('bad character range', self.i - 2)
                else:
                    hi = ('r', c2, c2)
                if hi[1] < lo[1]:
                    self.error('bad character range %s-%s' % (lo[1], hi[1]), self.i - 3)
                items.append(('r', lo[1], hi[1]))
            else:
                items.append(lo)
        return ('set', _Set(items, negate, bool(self.flags & IGNORECASE)))


def _width(node):
    """The fixed width of a node, or None."""
    k = node[0]
    if k in ('char', 'any', 'set'):
        return 1
    if k == 'seq':
        total = 0
        for n in node[1]:
            w = _width(n)
            if w is None:
                return None
            total += w
        return total
    if k == 'alt':
        ws = set(_width(n) for n in node[1])
        return ws.pop() if len(ws) == 1 else None
    if k == 'group':
        return _width(node[2])
    if k == 'rep':
        w = _width(node[1])
        return w * node[2] if w is not None and node[2] == node[3] else None
    if k in ('bol', 'eol', 'mbol', 'meol', 'begin', 'end', 'wordb', 'nwordb', 'look'):
        return 0
    return None


def _can_be_empty(node):
    k = node[0]
    if k in ('char', 'any', 'set'):
        return False
    if k == 'seq':
        return all(_can_be_empty(n) for n in node[1])
    if k == 'alt':
        return any(_can_be_empty(n) for n in node[1])
    if k == 'group':
        return _can_be_empty(node[2])
    if k == 'rep':
        return node[2] == 0 or _can_be_empty(node[1])
    if k == 'atomic':
        return _can_be_empty(node[1])
    return True


class _Compiler:
    def __init__(self):
        self.code = []
        self.nmarks = 0

    def emit(self, *ins):
        self.code.append(list(ins))
        return len(self.code) - 1

    def comp(self, node):
        k = node[0]
        if k == 'seq':
            for n in node[1]:
                self.comp(n)
        elif k == 'char':
            c, icase = node[1], node[2]
            if icase and c.lower() != c.upper():
                self.emit(SET, _Set([('r', c, c)], False, True))
            else:
                self.emit(CHAR, c)
        elif k == 'any':
            self.emit(ANY if node[1] else ANYNL)
        elif k == 'set':
            self.emit(SET, node[1])
        elif k == 'alt':
            jumps = []
            alts = node[1]
            for idx, a in enumerate(alts):
                if idx < len(alts) - 1:
                    split = self.emit(SPLIT, 0, 0)
                    self.code[split][1] = len(self.code)
                    self.comp(a)
                    jumps.append(self.emit(JMP, 0))
                    self.code[split][2] = len(self.code)
                else:
                    self.comp(a)
            for j in jumps:
                self.code[j][1] = len(self.code)
        elif k == 'group':
            n = node[1]
            self.emit(SAVE, 2 * n)
            self.comp(node[2])
            self.emit(SAVE, 2 * n + 1)
        elif k == 'rep':
            self.rep(node)
        elif k == 'bol':
            self.emit(BOL)
        elif k == 'eol':
            self.emit(EOL)
        elif k == 'mbol':
            self.emit(MBOL)
        elif k == 'meol':
            self.emit(MEOL)
        elif k == 'begin':
            self.emit(BEGIN)
        elif k == 'end':
            self.emit(END)
        elif k == 'wordb':
            self.emit(WORDB)
        elif k == 'nwordb':
            self.emit(NWORDB)
        elif k == 'backref':
            self.emit(BACKREF, node[1], node[2])
        elif k == 'look':
            sub = _Compiler()
            sub.nmarks = self.nmarks
            sub.comp(node[1])
            sub.emit(MATCH)
            self.nmarks = max(self.nmarks, sub.nmarks)
            self.emit(LOOK, sub.code, node[2], node[3])
        elif k == 'atomic':
            sub = _Compiler()
            sub.nmarks = self.nmarks
            sub.comp(node[1])
            sub.emit(MATCH)
            self.nmarks = max(self.nmarks, sub.nmarks)
            self.emit(ATOMIC, sub.code)
        else:
            raise error('internal: ' + k)

    def rep(self, node):
        _, atom, lo, hi, greedy = node
        for _ in range(lo):
            self.comp(atom)
        empty = _can_be_empty(atom)
        if hi is None:
            # L1: SPLIT L2, L3; L2: [MARK] atom [PROGRESS]; JMP L1; L3:
            l1 = self.emit(SPLIT, 0, 0)
            body = len(self.code)
            if empty:
                m = self.nmarks
                self.nmarks += 1
                self.emit(MARK, m)
            self.comp(atom)
            if empty:
                self.emit(PROGRESS, m)
            self.emit(JMP, l1)
            out = len(self.code)
            self.code[l1][1:] = [body, out] if greedy else [out, body]
        else:
            splits = []
            for _ in range(hi - lo):
                s = self.emit(SPLIT, 0, 0)
                splits.append(s)
                self.code[s][1] = len(self.code)
                self.comp(atom)
            out = len(self.code)
            for s in splits:
                body = s + 1
                self.code[s][1:] = [body, out] if greedy else [out, body]


def _run(code, s, pos, end, nsave, nmarks, start_saves=None):
    """Runs the program at pos; returns the saves list or None."""
    saves = start_saves[:] if start_saves is not None else [-1] * nsave
    marks = [-1] * nmarks
    stack = []
    pc = 0
    n = len(s)
    while True:
        ins = code[pc]
        op = ins[0]
        ok = True
        if op == CHAR:
            if pos < end and s[pos] == ins[1]:
                pos += 1
                pc += 1
            else:
                ok = False
        elif op == SET:
            if pos < end and ins[1].matches(s[pos]):
                pos += 1
                pc += 1
            else:
                ok = False
        elif op == ANYNL:
            if pos < end and s[pos] != '\n':
                pos += 1
                pc += 1
            else:
                ok = False
        elif op == ANY:
            if pos < end:
                pos += 1
                pc += 1
            else:
                ok = False
        elif op == SPLIT:
            stack.append((ins[2], pos, saves[:], marks[:]))
            pc = ins[1]
        elif op == JMP:
            pc = ins[1]
        elif op == SAVE:
            saves[ins[1]] = pos
            pc += 1
        elif op == MARK:
            marks[ins[1]] = pos
            pc += 1
        elif op == PROGRESS:
            if pos == marks[ins[1]]:
                ok = False
            else:
                pc += 1
        elif op == MATCH:
            return saves, pos
        elif op == BOL:
            if pos == 0:
                pc += 1
            else:
                ok = False
        elif op == MBOL:
            if pos == 0 or s[pos - 1] == '\n':
                pc += 1
            else:
                ok = False
        elif op == EOL:
            if pos == n or (pos == n - 1 and s[pos] == '\n'):
                pc += 1
            else:
                ok = False
        elif op == MEOL:
            if pos == n or s[pos] == '\n':
                pc += 1
            else:
                ok = False
        elif op == BEGIN:
            if pos == 0:
                pc += 1
            else:
                ok = False
        elif op == END:
            if pos == n:
                pc += 1
            else:
                ok = False
        elif op == WORDB or op == NWORDB:
            a = pos > 0 and _isword(s[pos - 1])
            b = pos < n and _isword(s[pos])
            if (a != b) == (op == WORDB):
                pc += 1
            else:
                ok = False
        elif op == BACKREF:
            g = ins[1]
            st, en = saves[2 * g], saves[2 * g + 1]
            if st < 0 or en < 0:
                ok = False
            else:
                text = s[st:en]
                cand = s[pos:pos + len(text)]
                if pos + len(text) <= end and (cand == text or (ins[2] and cand.lower() == text.lower())):
                    pos += len(text)
                    pc += 1
                else:
                    ok = False
        elif op == LOOK:
            sub, neg, behind = ins[1], ins[2], ins[3]
            if behind is False:
                r = _run(sub, s, pos, end, nsave, nmarks, saves)
            else:
                r = _run(sub, s, pos - behind, end, nsave, nmarks, saves) if pos - behind >= 0 else None
                if r is not None and r[1] != pos:
                    r = None
            if (r is not None) != neg:
                if r is not None and not neg:
                    saves = r[0]
                pc += 1
            else:
                ok = False
        elif op == ATOMIC:
            r = _run(ins[1], s, pos, end, nsave, nmarks, saves)
            if r is None:
                ok = False
            else:
                saves, pos = r[0], r[1]
                pc += 1
        if not ok:
            if not stack:
                return None
            pc, pos, saves, marks = stack.pop()


class Match:
    def __init__(self, pattern, string, pos, endpos, saves):
        self.re = pattern
        self.string = string
        self.pos = pos
        self.endpos = endpos
        self._saves = saves
        self.lastindex = None
        best = -1
        for g in range(1, pattern.groups + 1):
            if saves[2 * g + 1] >= 0 and saves[2 * g + 1] >= best:
                # the group that closed last
                if saves[2 * g + 1] > best or self.lastindex is None or g < self.lastindex:
                    pass
        # lastindex: the last group to be closed, i.e. with the largest end; ties go to the outer group
        last = None
        for g in range(1, pattern.groups + 1):
            if saves[2 * g + 1] >= 0:
                if last is None or saves[2 * g + 1] >= saves[2 * last + 1] and not (saves[2 * g] >= saves[2 * last] and saves[2 * g + 1] == saves[2 * last + 1] and g > last and saves[2 * last] <= saves[2 * g]):
                    last = g
        self.lastindex = last
        self.lastgroup = None
        if last is not None:
            for name, idx in pattern.groupindex.items():
                if idx == last:
                    self.lastgroup = name

    def _idx(self, g):
        if isinstance(g, str):
            try:
                return self.re.groupindex[g]
            except KeyError:
                raise IndexError('no such group') from None
        if not isinstance(g, int) or g < 0 or g > self.re.groups:
            raise IndexError('no such group')
        return g

    def group(self, *groups):
        if not groups:
            groups = (0,)
        out = []
        for g in groups:
            i = self._idx(g)
            st, en = self._saves[2 * i], self._saves[2 * i + 1]
            out.append(self.string[st:en] if st >= 0 and en >= 0 else None)
        return out[0] if len(out) == 1 else tuple(out)

    def __getitem__(self, g):
        return self.group(g)

    def groups(self, default=None):
        r = []
        for i in range(1, self.re.groups + 1):
            v = self.group(i)
            r.append(default if v is None else v)
        return tuple(r)

    def groupdict(self, default=None):
        d = {}
        for name, i in self.re.groupindex.items():
            v = self.group(i)
            d[name] = default if v is None else v
        return d

    def start(self, g=0):
        return self._saves[2 * self._idx(g)]

    def end(self, g=0):
        return self._saves[2 * self._idx(g) + 1]

    def span(self, g=0):
        return self.start(g), self.end(g)

    @property
    def regs(self):
        return tuple(self.span(i) for i in range(self.re.groups + 1))

    def expand(self, template):
        return _expand(self.re, template, self)

    def __bool__(self):
        return True

    def __repr__(self):
        return '<re.Match object; span=%r, match=%r>' % (self.span(), self.group())


class Pattern:
    def __init__(self, pattern, flags):
        self.pattern = pattern
        if isinstance(pattern, bytes):
            raise error("exs Python's re works on str patterns only")
        p = _Parser(pattern, flags)
        tree = p.parse()
        self.flags = p.flags | (UNICODE if not p.flags & ASCII else 0)
        self.groups = p.ngroups
        self.groupindex = dict(p.names)
        c = _Compiler()
        c.comp(tree)
        c.emit(MATCH)
        self._code = c.code
        self._nmarks = c.nmarks
        self._nsave = 2 * (self.groups + 1)
        # a literal first character speeds up search
        self._first = c.code[0][1] if c.code and c.code[0][0] == CHAR else None

    def _match_at(self, s, pos, endpos):
        r = _run(self._code, s, pos, endpos, self._nsave, self._nmarks)
        if r is None:
            return None
        saves = r[0]
        saves[0] = pos
        saves[1] = r[1]
        return Match(self, s, pos, endpos, saves)

    def _bounds(self, string, pos, endpos):
        n = len(string)
        if endpos is None or endpos > n:
            endpos = n
        if pos < 0:
            pos = 0
        return pos, endpos

    def match(self, string, pos=0, endpos=None):
        pos, endpos = self._bounds(string, pos, endpos)
        return self._match_at(string, pos, endpos)

    def fullmatch(self, string, pos=0, endpos=None):
        pos, endpos = self._bounds(string, pos, endpos)
        code = self._code[:-1] + [[END if endpos == len(string) else MATCH]] + [[MATCH]]
        if endpos != len(string):
            code = self._code
        r = _run(code, string[:endpos], pos, endpos, self._nsave, self._nmarks)
        if r is None:
            return None
        saves = r[0]
        saves[0], saves[1] = pos, r[1]
        return Match(self, string, pos, endpos, saves)

    def search(self, string, pos=0, endpos=None):
        pos, endpos = self._bounds(string, pos, endpos)
        first = self._first
        i = pos
        while i <= endpos:
            if first is not None:
                i = string.find(first, i, endpos)
                if i < 0:
                    return None
            m = self._match_at(string, i, endpos)
            if m is not None:
                return m
            i += 1
        return None

    def finditer(self, string, pos=0, endpos=None):
        pos, endpos = self._bounds(string, pos, endpos)
        i = pos
        while i <= endpos:
            m = self.search(string, i, endpos)
            if m is None:
                return
            yield m
            e = m.end()
            i = e + 1 if e == m.start() else e
            if e == m.start() and e < endpos:
                pass

    def findall(self, string, pos=0, endpos=None):
        out = []
        for m in self.finditer(string, pos, endpos):
            if self.groups == 0:
                out.append(m.group())
            elif self.groups == 1:
                out.append(m.group(1) or '')
            else:
                out.append(tuple(g or '' for g in m.groups()))
        return out

    def split(self, string, maxsplit=0):
        out = []
        last = 0
        n = 0
        for m in self.finditer(string):
            if maxsplit and n >= maxsplit:
                break
            if m.end() == m.start() and m.start() == last and last != 0 and False:
                continue
            out.append(string[last:m.start()])
            out.extend(m.groups())
            last = m.end()
            n += 1
        out.append(string[last:])
        return out

    def subn(self, repl, string, count=0):
        out = []
        last = 0
        n = 0
        if not callable(repl):
            template = repl
            repl = lambda m: _expand(self, template, m)
        for m in self.finditer(string):
            if count and n >= count:
                break
            out.append(string[last:m.start()])
            out.append(repl(m))
            last = m.end()
            n += 1
        out.append(string[last:])
        return ''.join(out), n

    def sub(self, repl, string, count=0):
        return self.subn(repl, string, count)[0]

    def __repr__(self):
        fl = []
        names = [(IGNORECASE, 're.IGNORECASE'), (MULTILINE, 're.MULTILINE'), (DOTALL, 're.DOTALL'), (VERBOSE, 're.VERBOSE'), (ASCII, 're.ASCII')]
        for v, nm in names:
            if self.flags & v:
                fl.append(nm)
        if fl:
            return 're.compile(%r, %s)' % (self.pattern, '|'.join(fl))
        return 're.compile(%r)' % (self.pattern,)

    def __eq__(self, other):
        return isinstance(other, Pattern) and self.pattern == other.pattern and self.flags == other.flags

    def __hash__(self):
        return hash((self.pattern, self.flags))


def _expand(pattern, template, m):
    out = []
    i = 0
    n = len(template)
    while i < n:
        c = template[i]
        if c != '\\' or i + 1 >= n:
            out.append(c)
            i += 1
            continue
        d = template[i + 1]
        if d == 'g':
            j = template.index('>', i)
            name = template[i + 3:j]
            g = int(name) if name.isdigit() else pattern.groupindex[name]
            out.append(m.group(g) or '')
            i = j + 1
        elif d.isdigit():
            j = i + 1
            while j < n and j < i + 3 and template[j].isdigit():
                j += 1
            g = int(template[i + 1:j])
            if g > pattern.groups:
                raise error('invalid group reference %d' % g, template, i + 1)
            out.append(m.group(g) or '')
            i = j
        else:
            simple = {'n': '\n', 't': '\t', 'r': '\r', '\\': '\\', 'f': '\f', 'v': '\v', 'a': '\a', 'b': '\b'}
            if d in simple:
                out.append(simple[d])
            elif d.isalpha():
                raise error('bad escape \\%s' % d, template, i)
            else:
                out.append('\\' + d)
            i += 2
    return ''.join(out)


_cache = {}


def compile(pattern, flags=0):
    if isinstance(pattern, Pattern):
        return pattern
    key = (type(pattern), pattern, flags)
    p = _cache.get(key)
    if p is None:
        if len(_cache) > 200:
            _cache.clear()
        p = _cache[key] = Pattern(pattern, flags)
    return p


def purge():
    _cache.clear()


def match(pattern, string, flags=0):
    return compile(pattern, flags).match(string)


def fullmatch(pattern, string, flags=0):
    return compile(pattern, flags).fullmatch(string)


def search(pattern, string, flags=0):
    return compile(pattern, flags).search(string)


def sub(pattern, repl, string, count=0, flags=0):
    return compile(pattern, flags).sub(repl, string, count)


def subn(pattern, repl, string, count=0, flags=0):
    return compile(pattern, flags).subn(repl, string, count)


def split(pattern, string, maxsplit=0, flags=0):
    return compile(pattern, flags).split(string, maxsplit)


def findall(pattern, string, flags=0):
    return compile(pattern, flags).findall(string)


def finditer(pattern, string, flags=0):
    return compile(pattern, flags).finditer(string)


_special = frozenset('()[]{}?*+-|^$\\.&~# \t\n\r\v\f')


def escape(pattern):
    if isinstance(pattern, str):
        return ''.join('\\' + c if c in _special else c for c in pattern)
    return bytes(escape(pattern.decode('latin-1')), 'latin-1')
