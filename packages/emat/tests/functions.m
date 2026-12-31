function main_test
  r = fact(5);
  fprintf('fact(5) = %d\n', r);
  [s, p] = sumprod([1 2 3 4]);
  fprintf('%d %d\n', s, p);
  disp(fib(10))
  x = varfun(1, 2, 3);
  disp(x)
  c = cellfun(@numel, {'a', 'bb', 'ccc'})
  d = cellfun(@(s) [s '!'], {'hi', 'yo'}, 'UniformOutput', false)
  a = arrayfun(@(k) k^2, 1:4)
  q = counter(); q = counter(); q = counter()
end

function r = fact(n)
  if n <= 1
    r = 1;
  else
    r = n * fact(n - 1);
  end
end

function [s, p] = sumprod(v)
  s = sum(v);
  p = prod(v);
end

function f = fib(n)
  f = zeros(1, n);
  f(1) = 1; f(2) = 1;
  for k = 3:n
    f(k) = f(k-1) + f(k-2);
  end
end

function out = varfun(varargin)
  out = nargin + numel(varargin);
end

function n = counter()
  persistent count
  if isempty(count), count = 0; end
  count = count + 1;
  n = count;
end
