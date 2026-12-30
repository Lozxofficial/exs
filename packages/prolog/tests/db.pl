% The database: assert, retract, the logical update view, clause/2, listing.
:- initialization(main, main).
:- dynamic fact/1, counter/1, edge/2.
counter(0).
fact(1). fact(2). fact(3).
inc :- retract(counter(N)), N1 is N + 1, assertz(counter(N1)).
grow :- fact(X), X < 10, Y is X + 10, assertz(fact(Y)), fail.
grow.
path(X, Y) :- edge(X, Y).
path(X, Y) :- edge(X, Z), path(Z, Y).
main :-
    forall(between(1, 1000, _), inc), counter(C), writeln(C),
    grow, findall(X, fact(X), L), writeln(L),
    retract(fact(11)), findall(X, fact(X), L2), writeln(L2),
    asserta(fact(0)), fact(F0), !, writeln(first(F0)),
    retractall(fact(_)), findall(X, fact(X), L3), writeln(L3),
    assertz((sq(X1, Y1) :- Y1 is X1 * X1)), sq(7, S), writeln(S),
    clause(sq(A, B), Body), A = 2, call(Body), writeln(B),
    forall(member(E-F, [a-b, b-c, c-d]), assertz(edge(E, F))),
    findall(T, path(a, T), Ts), writeln(Ts),
    ( catch(assertz(foo :- 1), Er, (print_message(error, Er), fail)) -> true ; writeln(bad_body) ),
    ( catch(assertz(atom(x)), error(Pe, _), (writeln(Pe), fail)) -> true ; true ),
    ( predicate_property(counter(_), dynamic) -> writeln(is_dynamic) ; true ),
    ( current_predicate(path/2) -> writeln(has_path) ; true ),
    retract((sq(_, _) :- _)), ( catch(sq(1, _), _, fail) -> true ; writeln(sq_gone) ),
    retractall(nothing(_)), ( nothing(_) -> true ; writeln(nothing_dynamic) ),
    abolish(edge/2), ( catch(edge(_, _), _, fail) -> true ; writeln(edge_gone) ),
    assertz(r(1)), assertz(r(2)), ( retract(r(X2)), writeln(retracted(X2)), X2 >= 2 -> true ; true ),
    findall(R, r(R), Rs), writeln(Rs),
    nb_setval(total, 0), forall(between(1, 10, I), (nb_getval(total, T0), T1 is T0 + I, nb_setval(total, T1))),
    nb_getval(total, Tot), writeln(Tot),
    portray_clause((path(X9, Y9) :- edge(X9, Z9), path(Z9, Y9))), clause(sq(_, _), _) -> true ; true.
