% stats.m: functions from other files in this folder, local functions,
% structs, cell arrays and error handling.
f = fibonacci(12);
fprintf('Fibonacci: %s\n', num2str(f));

s = describe(f);
fprintf('mean %.2f, median %g, largest %d\n', s.mean, s.median, s.max);

words = {'kernel', 'shell', 'window', 'pkg'};
lens = cellfun(@numel, words);
[~, longest] = max(lens);
fprintf('The longest word is "%s" (%d letters).\n', words{longest}, lens(longest));

try
    describe([]);
catch err
    fprintf('Caught: %s\n', err.message);
end

function s = describe(x)
    if isempty(x)
        error('stats:empty', 'describe needs at least one number');
    end
    s.mean = mean(x);
    s.median = median(x);
    s.max = max(x);
end
