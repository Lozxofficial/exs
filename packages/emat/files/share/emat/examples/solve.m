% solve.m: linear algebra. Solves A*x = b and checks the answer.
A = [4 -2 1; -2 4 -2; 1 -2 4];
b = [11; -16; 17];
x = A \ b
residual = norm(A * x - b);
fprintf('det(A) = %g, residual %.1e\n', det(A), residual);
p = polyfit(1:5, [2.1 3.9 6.2 7.8 10.1], 1);
fprintf('Best line: y = %.3f*x + %.3f\n', p(1), p(2));
