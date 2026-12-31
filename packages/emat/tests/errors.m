% errors: messages, identifiers, rethrow, and the workspace surviving them
x = [1 2 3];
try
    y = x(7);
catch e
    disp(e.message)
end
try
    [1 2] * [3 4];
catch e
    disp(e.message)
end
try
    undefined_function_here(1);
catch e
    disp(e.message)
end
try
    error('pkg:bad', 'value %d is %s', 3, 'wrong');
catch e
    fprintf('%s | %s\n', e.identifier, e.message);
end
try
    try
        error('inner');
    catch e1
        rethrow(e1);
    end
catch e2
    disp(['outer got: ' e2.message])
end
x(2) = 20;
disp(x)
r = eval('1 + ', '-1')
eval('bad syntax here +', 'disp(''eval caught it'')')
z = str2num('[1 2')
assert(true);
try
    assert(1 == 2, 'math is %s', 'broken');
catch e
    disp(e.message)
end
