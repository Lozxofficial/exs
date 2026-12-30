% Definite clause grammars and phrase/2,3.
:- initialization(main, main).
greeting --> [hello], name.
name --> [world].
name --> [prolog].
digits([D|T]) --> digit(D), digits(T).
digits([D]) --> digit(D).
digit(D) --> [D], { code_type(D, digit) }.
ws --> [C], { code_type(C, space) }, !, ws.
ws --> [].
expr(V) --> term(T), expr_rest(T, V).
expr_rest(Acc, V) --> "+", !, term(T), { A1 is Acc + T }, expr_rest(A1, V).
expr_rest(Acc, V) --> "-", !, term(T), { A1 is Acc - T }, expr_rest(A1, V).
expr_rest(V, V) --> [].
term(V) --> factor(F), term_rest(F, V).
term_rest(Acc, V) --> "*", !, factor(F), { A1 is Acc * F }, term_rest(A1, V).
term_rest(V, V) --> [].
factor(V) --> ws, "(", !, expr(V), ")", ws.
factor(V) --> ws, digits(Ds), ws, { number_codes(V, Ds) }.
anbn --> [].
anbn --> [a], anbn, [b].
list([]) --> [].
list([H|T]) --> [H], list(T).
any(X) --> call(eat, X).
eat(X, [X|T], T).
notx --> \+ [x], [_].
main :-
    ( phrase(greeting, [hello, prolog]) -> writeln(yes) ; writeln(no) ),
    ( phrase(greeting, [hello, there]) -> writeln(yes) ; writeln(no) ),
    phrase(expr(V), `2 + 3 * (4 - 1)`), writeln(V),
    ( phrase(anbn, [a, a, b, b]) -> writeln(anbn_ok) ; true ),
    ( phrase(anbn, [a, b, b]) -> true ; writeln(anbn_no) ),
    phrase(list(L), [x, y], Rest), writeln(L/Rest),
    findall(A-B, phrase((list(A), list(B)), [1, 2]), Splits), writeln(Splits),
    phrase(any(X), [q], []), writeln(X),
    ( phrase(notx, [y]) -> writeln(notx_ok) ; true ),
    dcg_translate_rule((a --> b, [c], {d}), R), portray_clause(R).
