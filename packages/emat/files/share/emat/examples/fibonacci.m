function f = fibonacci(n)
% FIBONACCI the first n Fibonacci numbers, as a row
    f = ones(1, n);
    for k = 3:n
        f(k) = f(k - 1) + f(k - 2);
    end
end
