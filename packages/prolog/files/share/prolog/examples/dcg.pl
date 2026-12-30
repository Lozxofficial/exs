% A grammar for sums: prolog -g "calc('2*(3+4)-5')" -t halt dcg.pl
expr(V) --> term(T), expr_rest(T, V).
expr_rest(A, V) --> "+", !, term(T), { B is A + T }, expr_rest(B, V).
expr_rest(A, V) --> "-", !, term(T), { B is A - T }, expr_rest(B, V).
expr_rest(V, V) --> [].
term(V) --> factor(F), term_rest(F, V).
term_rest(A, V) --> "*", !, factor(F), { B is A * F }, term_rest(B, V).
term_rest(A, V) --> "/", !, factor(F), { B is A / F }, term_rest(B, V).
term_rest(V, V) --> [].
factor(V) --> "(", !, expr(V), ")".
factor(V) --> digits(Ds), { Ds \= [], number_codes(V, Ds) }.
digits([D|Ds]) --> [D], { code_type(D, digit) }, !, digits(Ds).
digits([]) --> [].

calc(Text) :-
    atom_codes(Text, Cs),
    (   phrase(expr(V), Cs) -> format("~w = ~w~n", [Text, V])
    ;   format("cannot read ~w~n", [Text])
    ).
