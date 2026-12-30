% Arithmetic, including big integers and floats.
:- initialization(main, main).
e(Expr) :- catch((V is Expr, format("~q = ~q~n", [Expr, V])), error(E, _), format("~q: ~q~n", [Expr, E])).
fact(0, 1) :- !.
fact(N, F) :- N1 is N - 1, fact(N1, F1), F is N * F1.
fib(N, F) :- fib(N, 0, 1, F).
fib(0, A, _, A) :- !.
fib(N, A, B, F) :- N1 is N - 1, C is A + B, fib(N1, B, C, F).
main :-
    maplist(e, [1 + 2 * 3, 7 / 2, 6 / 2, 7 // 2, -7 // 2, 7 mod 3, -7 mod 3, 7 rem -3, -7 div 2,
                2 ** 10, 2 ** -1, 2 ^ 100, 9 ^ 0.5, 2.0 ** 3, sqrt(16), abs(-3), sign(-2.5), min(2, 3.0),
                max(1, 2), truncate(-3.7), round(2.5), ceiling(2.1), floor(-2.1), integer(7.5),
                float_integer_part(3.7), 1 << 70, 5 >> 1, -16 >> 2, 6 /\ 3, 6 \/ 3, 6 xor 3, \ 5,
                msb(1000), gcd(12, 18), gcd(2 ** 80, 6 ** 40), 1 / 0, 1.0 / 0, foo + 1, a, "a" + 0,
                9223372036854775807 + 1, -9223372036854775808 - 1, 123456789 * 987654321 * 1000000007,
                (2 ** 100) // (3 ** 20), (2 ** 100) mod 1000007, -(2 ** 64), abs(-(2 ** 64)),
                (10 ** 30) / (10 ** 10), atan2(1, 1), atan(1, 2),
                e, pi, 3.0e10, 1.0e-10, 123.456, 0.1 + 0.2, 1.0, -0.0, 100000000000000.0, 1.0e15,
                 0'a, 0x1F, 0o17, 0b101, 1_000_000]),
    fact(25, F25), writeln(F25),
    fact(100, F100), atom_length(F100, Len), writeln(Len),
    fib(300, Fib), writeln(Fib),
    X is 2 ** 200 - 2 ** 200 + 5, writeln(X), ( integer(X) -> writeln(small_again) ; true ),
    ( 2 ** 64 =:= 18446744073709551616 -> writeln(eq) ; writeln(ne) ),
    ( 1 =:= 1.0 -> writeln(num_eq) ; true ),
    ( 1 == 1.0 -> true ; writeln(not_identical) ),
    ( 2 ** 70 > 2 ** 69 -> writeln(gt) ; true ),
    ( 1.0 @< 1 -> writeln(float_first) ; writeln(int_first) ),
    format("~2f ~4e ~g ~d~n", [3.14159, 31415.9, 0.5, 42]),
    format("~a~t~15|~a~n~t~w~15|~n", [left, x, right]),
    format("[~t~w~t~11|]~n", [mid]),
    format("~D ~2d ~8r ~16R ~c~n", [12345678, 314, 255, 255, 65]),
    succ(S, 10), plus(3, P, 10), writeln(S/P).
