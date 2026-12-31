% Unification, control constructs, cut, negation, exceptions.
:- initialization(main, main).

t(Name, G) :-
    (   catch(G, E, (( E = error(F, _) -> true ; F = E ), format("~w: caught ~q~n", [Name, F]), fail))
    ->  format("~w: yes~n", [Name])
    ;   format("~w: no~n", [Name])
    ).

a(1). a(2). a(3).
first(X) :- a(X), !.
ite(X, R) :- ( X > 1 -> R = big ; X =:= 1 -> R = one ; R = small ).
neg(X) :- \+ a(X).
soft(X) :- ( a(X) *-> true ; X = none ).
thrower(X) :- a(X), X >= 2, throw(found(X)).
cut_local :- call((a(X), !, X > 1)).
cut_through :- ( a(X), X > 1, ! ; true ), X == 2.
once_test(X) :- once(a(X)).

main :-
    t(unify, f(X, b) = f(a, Y)), writeln(X-Y),
    t(not_unify, f(a) \= f(b)),
    t(occurs, \+ unify_with_occurs_check(Z, f(Z))),
    t(first, (first(F), F == 1)),
    findall(R, (member(V, [0, 1, 5]), ite(V, R)), Rs), writeln(Rs),
    t(neg_yes, neg(7)), t(neg_no, neg(1)),
    findall(S, soft(S), Ss), writeln(Ss),
    catch(thrower(_), found(W), true), writeln(found(W)),
    t(cut_local, cut_local),
    t(cut_through, cut_through),
    findall(O, once_test(O), Os), writeln(Os),
    t(ignore, ignore(fail)),
    t(forall, forall(a(Q), Q > 0)),
    t(call_n, call(format, "~w~n", [hello])),
    G = member(M, [x, y]), findall(M, G, Ms), writeln(Ms),
    t(undefined, no_such_predicate(1)),
    t(inst, call(_)),
    t(type, call(1)),
    catch(catch(throw(inner), outer, writeln(wrong)), inner, writeln(right)),
    t(nested_findall, (findall(A-L, (a(A), findall(B, (a(B), B < A), L)), AL), writeln(AL))),
    t(between, (findall(N, between(1, 5, N), Ns), writeln(Ns))),
    t(not_eq, f(_) \== f(_)),
    compare(Ord, 1, a), writeln(Ord),
    msort([b, 1, "s", f(x), 2.0, a, Zv, g(a, b)], Sorted), length(Sorted, SL), writeln(SL),
    Sorted = [V1|_], ( var(V1) -> writeln(var_first) ; true ), Zv = z,
    writeln(done).
