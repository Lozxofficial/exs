%{
block comment
%}
format long
format short
disp hello
a = [1 -2 3]
b = [1 - 2 3]
c = [a' a']
d = 'it''s'
e = [d ' ok']
r = 10:-3:1
x = 1:0
fprintf('%d-%d\n', [1 2; 3 4]);
fprintf('%d\n', 1.5);
fprintf('value: %g\n');
n = num2str([1 2 3])
n2 = num2str([1.5 2.25])
h = @sin;
h(0)
g = @(x, y) x + y;
g(2, 3)
func2str(g)
global G
G = 5;
showg();
l = 1:10;
l(l > 5 & mod(l, 2) == 0)
s = struct('a', {1, 2, 3});
size(s)
[s.a]
mat = [1, 2
3, 4]
if ~isempty(mat) && mat(1) == 1, disp('yes'), end
z = ~[1 0 2]
w = -[1 2]'
p = 2^-1
q = -2^2
v = [1 2 3](2)
