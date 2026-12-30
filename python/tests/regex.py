import re
m = re.match(r'(\w+) (\w+)', 'hello world foo')
print(m.group(0), m.group(1), m.group(2), m.groups(), m.span(2), m.lastindex)
print(re.search(r'\d+', 'abc 123 def 45').group(), re.findall(r'\d+', 'a1b22c333'))
print(re.findall(r'(\w)(\d)', 'a1 b2 c3'), re.sub(r'(\w+)@(\w+)', r'\2 at \1', 'joe@home amy@work'))
print(re.split(r'[,;]\s*', 'a, b;c,  d'), re.split(r'(,)', 'x,y,z'), re.split(r'\s+', 'one two  three', maxsplit=1))
print(re.fullmatch(r'[a-z]+\d?', 'abc1') is not None, re.fullmatch(r'[a-z]+', 'abc1'))
p = re.compile(r'(?P<year>\d{4})-(?P<month>\d\d)-(?P<day>\d\d)')
m = p.search('date: 2026-12-30!')
print(m['year'], m.group('month', 'day'), m.groupdict(), m.start(), m.end(), m.lastgroup)
print(p.sub(r'\g<day>/\g<month>/\g<year>', 'on 2026-12-30 and 1999-01-02'))
print(re.findall(r'a*?b', 'aaab ab b'), re.findall(r'<.*?>', '<a><b></c>'), re.findall(r'<.*>', '<a><b></c>'))
print(re.findall(r'(?i)hello', 'Hello HELLO hello'), re.findall(r'^\w+', 'one\ntwo\nthree', re.M))
print(re.search(r'(\w+)\s+\1', 'the the cat').group(1), re.findall(r'\bcat\b', 'cat concat cat.'))
print(re.findall(r'\w+(?=!)', 'hi! there yes!'), re.findall(r'(?<=\$)\d+', 'cost $45 and $7'), re.findall(r'(?<!\d)\d\d(?!\d)', '1 22 333 44'))
print(re.sub(r'\s+', ' ', '  lots   of\n\tspace  '), re.subn(r'o', '0', 'foo boo'), re.escape('a.b*c'))
print(re.sub(r'\d', lambda m: str(int(m.group()) * 2), 'a1b2c9'), re.findall(r'x*', 'axxb'))
print(re.match(r'(a|ab)(c|bcd)(d*)', 'abcd').groups(), re.match(r'(a+)+b', 'aaab').group())
print(re.findall(r'[^aeiou\s]+', 'hello world'), re.findall(r'[\w.-]+@[\w-]+\.\w+', 'x a.b@c-d.org y@z.io'))
v = re.compile(r'''
    (\d+)   # number
    \s*
    ([a-z]+)  # unit
''', re.VERBOSE)
print(v.findall('10 kg 5m 3 cm'), repr(re.compile('ab', re.I)))
print(re.match(r'.', '\n'), re.match(r'.', '\n', re.S) is not None, re.search(r'a{2,3}', 'caaaat').group(), re.search('x{,2}y', 'xxxy').group())
print(re.match(r'(?:ab)+', 'ababc').group(), re.match(r'(a)?b', 'b').groups(), re.match(r'(a)?b', 'b').groups('-'))
for m in re.finditer(r'\d+', 'a12b345'):
    print(m, end=' ')
print()
try:
    re.compile('(abc')
except re.error as e:
    print('error:', e)
try:
    re.compile('a**')
except re.error as e:
    print('error:', e)
print(re.sub('', '-', 'abc'), re.split('x*', 'axbc'))
