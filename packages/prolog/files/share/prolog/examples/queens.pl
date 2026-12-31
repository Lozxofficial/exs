% N queens: prolog queens.pl    (or: prolog -g "queens(10, Qs), print(Qs), nl" -t halt queens.pl)
:- initialization(main, main).

queens(N, Qs) :-
    numlist(1, N, Ns),
    permutation(Ns, Qs),
    safe(Qs).

safe([]).
safe([Q|Qs]) :- no_attack(Q, Qs, 1), safe(Qs).

no_attack(_, [], _).
no_attack(Q, [Q1|Qs], D) :-
    Q =\= Q1 + D,
    Q =\= Q1 - D,
    D1 is D + 1,
    no_attack(Q, Qs, D1).

main :-
    queens(8, Qs),
    format("8 queens: ~w~n", [Qs]),
    aggregate_all(count, queens(6, _), N),
    format("6 queens has ~d solutions~n", [N]).
