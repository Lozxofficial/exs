% hello.m: a first script. Run it with: emat /usr/share/emat/examples/hello.m
name = 'exs';
fprintf('Hello from emat on %s!\n', name);

A = magic(4)                 % no semicolon: show the value
colsums = sum(A)
fprintf('Every row, column and diagonal adds up to %d.\n', sum(diag(A)));

squares = (1:6) .^ 2;
evens = squares(mod(squares, 2) == 0)
