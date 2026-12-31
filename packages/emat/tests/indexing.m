% indexing and structs
A = reshape(1:12, 3, 4)
A(2, :) = []
A(:, [1 3]) = []
B = A(A > 8)'
A(A > 8) = 0
s(2).name = 'b';
s(1).name = 'a';
numel(s)
names = {s.name}
t.inner.deep = 5;
t.inner.deep
t.list{3} = 'x'
z = 'abc';
z(end:-1:1)
q = [];
q(3) = 1
w = true(2)
w(1, 2) = false
class(w)
n = numel('hello')
e = isempty([])
r = rem(-7, 3)
m = mod(-7, 3)
x = linspace(0, 1, 5)
y = round(2.567, 2)
u = unique([3 1 2 3 1])
[srt, ix] = sort([3 1 2], 'descend')
fl = find([0 1 0 1])
k = strrep('hello world', 'o', '0')
num = str2double('3.25')
c2 = num2cell([1 2])
f = fieldnames(t)
any([0 0 1])
all([1 1 0])
cumsum([1 2 3])
isfield(t, 'inner')
