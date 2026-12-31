"""Text wrapping and filling (exs Python)."""


def _words(text):
    return text.split()


def wrap(text, width=70, *, initial_indent='', subsequent_indent='', break_long_words=True, **kw):
    words = _words(text.expandtabs())
    lines = []
    cur = initial_indent
    cur_empty = True
    for w in words:
        indent = initial_indent if not lines else subsequent_indent
        if cur_empty:
            candidate = indent + w
        else:
            candidate = cur + ' ' + w
        if len(candidate) <= width:
            cur = candidate
            cur_empty = False
            continue
        if not cur_empty:
            lines.append(cur)
            indent = subsequent_indent
        cur = indent + w
        while break_long_words and len(cur) > width:
            lines.append(cur[:width])
            cur = subsequent_indent + cur[width:]
        cur_empty = False
    if not cur_empty:
        lines.append(cur)
    return lines


def fill(text, width=70, **kwargs):
    return '\n'.join(wrap(text, width, **kwargs))


def shorten(text, width, *, placeholder=' [...]', **kw):
    text = ' '.join(text.split())
    if len(text) <= width:
        return text
    words = text.split()
    out = ''
    for w in words:
        cand = (out + ' ' + w) if out else w
        if len(cand) + len(placeholder) > width:
            break
        out = cand
    return out + placeholder if out else placeholder.lstrip()


def dedent(text):
    lines = text.split('\n')
    margin = None
    for line in lines:
        stripped = line.lstrip(' \t')
        if not stripped:
            continue
        indent = line[:len(line) - len(stripped)]
        if margin is None:
            margin = indent
        else:
            i = 0
            while i < len(margin) and i < len(indent) and margin[i] == indent[i]:
                i += 1
            margin = margin[:i]
    if margin:
        lines = [line[len(margin):] if line.strip() else line.strip(' \t') for line in lines]
    else:
        lines = [line if line.strip() else line.strip(' \t') for line in lines]
    return '\n'.join(lines)


def indent(text, prefix, predicate=None):
    if predicate is None:
        predicate = str.strip
    return ''.join(prefix + line if predicate(line) else line for line in text.splitlines(True))


class TextWrapper:
    def __init__(self, width=70, **kw):
        self.width = width
        self.kw = kw

    def wrap(self, text):
        return wrap(text, self.width, **self.kw)

    def fill(self, text):
        return fill(text, self.width, **self.kw)
