x = 5
y = [1 2 3; 4 5 6]
z = y';
disp(z)
s = 'hello';
fprintf('%s world %d\n', s, 42);
a = 1:5;
b = a.^2
c = {1, 'two', [3 4]}
st.name = 'Ada';
st.age = 36
f = @(t) t.^2 + 1;
f(3)
for i = 1:3
  if mod(i, 2) == 0
    disp('even')
  else
    fprintf('odd %d\n', i)
  end
end
k = 0;
while k < 3, k = k + 1; end
k
switch 'abc'
  case {'x', 'abc'}
    disp('matched')
  otherwise
    disp('no')
end
try
  error('my:id', 'bad %d', 7);
catch err
  disp(err.message)
  disp(err.identifier)
end
v = [];
for i=1:4, v(end+1) = i*10; end
v
[m, idx] = max([3 9 2])
A = magic(4)
sum(A)
inv([2 1; 1 3])
x = [4 -2; 1 1] \ [2; 3]
num2str(pi)
sprintf('%5.2f|', [1.5 2.25])
mat2str([1 2;3 4])
strsplit('a,b,c', ',')
upper('abc')
"Hi " + 3
isequal([1 2], [1 2])
pi
format long
pi
format short
