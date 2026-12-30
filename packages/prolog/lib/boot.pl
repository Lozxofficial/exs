% The exs Prolog library: predicates written in Prolog. It is compiled into
% the prolog binary (vm/lib.h, made from this file by mklib.py) and loaded at
% startup. A program may define any of these predicates itself; its own
% definition then replaces the library's.

% --- internals ---
'$try_parse'(S, T) :- catch('$parse_text'(S, T), _, fail).
'$member'(X, [Y|Ys]) :- '$member_'(Ys, X, Y).
'$member_'(_, X, X).
'$member_'([Y|Ys], X, _) :- '$member_'(Ys, X, Y).
'$append'([], L, L).
'$append'([H|T], L, [H|R]) :- '$append'(T, L, R).
'$var_memberchk'(V, [X|Xs]) :- ( V == X -> true ; '$var_memberchk'(V, Xs) ).
'$strip_module'(_:G0, G) :- !, '$strip_module'(G0, G).
'$strip_module'(G, G).

% --- control ---
initialization(G) :- call(G).
apply(G, Args) :- G =.. L0, '$append'(L0, Args, L1), G2 =.. L1, call(G2).
setup_call_cleanup(S, G, C) :-
    once(S),
    catch(G, E, true)
    -> ignore(C), ( nonvar(E) -> throw(E) ; true )
    ;  ignore(C), fail.
call_cleanup(G, C) :- setup_call_cleanup(true, G, C).
assertion(G) :-
    (   \+ \+ catch(G, _, fail) -> true
    ;   throw(error(assertion_failed(G), _))
    ).
shell(C) :- shell(C, 0).
shell(C) :- shell(C, _), fail.
table(_).
A =@= B :-
    \+ \+ ( copy_term(A, A1), copy_term(B, B1),
            numbervars(A1, 0, N), numbervars(B1, 0, N),
            A1 == B1 ).
A \=@= B :- \+ A =@= B.
must_be(Type, X) :-
    (   '$has_type'(Type, X) -> true
    ;   var(X), Type \== var -> throw(error(instantiation_error, _))
    ;   '$type_name'(Type, T),
        (   '$is_domain'(Type, X) -> throw(error(domain_error(T, X), _))
        ;   throw(error(type_error(T, X), _))
        )
    ).
is_of_type(Type, X) :- '$has_type'(Type, X).
'$has_type'(integer, X) :- integer(X).
'$has_type'(atom, X) :- atom(X).
'$has_type'(atomic, X) :- atomic(X).
'$has_type'(callable, X) :- callable(X).
'$has_type'(var, X) :- var(X).
'$has_type'(nonneg, X) :- integer(X), X >= 0.
'$has_type'(positive_integer, X) :- integer(X), X >= 1.
'$has_type'(boolean, X) :- (X == true ; X == false), !.
'$has_type'(list, X) :- is_list(X).
'$has_type'(proper_list, X) :- is_list(X).
'$has_type'(list(T), X) :- is_list(X), forall('$member'(E, X), '$has_type'(T, E)).
'$has_type'(number, X) :- number(X).
'$has_type'(float, X) :- float(X).
'$has_type'(string, X) :- string(X).
'$has_type'(compound, X) :- compound(X).
'$has_type'(ground, X) :- ground(X).
'$has_type'(any, _).
'$has_type'(oneof(L), X) :- memberchk(X, L).
'$has_type'(between(L, H), X) :- number(X), X >= L, X =< H.
'$type_name'(nonneg, integer) :- !.
'$type_name'(positive_integer, integer) :- !.
'$type_name'(between(_, _), integer) :- !.
'$type_name'(oneof(_), atom) :- !.
'$type_name'(list(_), list) :- !.
'$type_name'(T, T).
'$is_domain'(nonneg, X) :- integer(X).
'$is_domain'(positive_integer, X) :- integer(X).
'$is_domain'(between(_, _), X) :- number(X).
'$is_domain'(oneof(_), X) :- atom(X).

% --- terms ---
arg(N, T, A) :- integer(N), !, '$arg'(N, T, A).
arg(N, T, A) :-
    var(N), !,
    (   compound(T) -> functor(T, _, Ar), between(1, Ar, N), '$arg'(N, T, A)
    ;   var(T) -> throw(error(instantiation_error, context(arg/3, _)))
    ;   throw(error(type_error(compound, T), context(arg/3, _)))
    ).
arg(N, _, _) :- throw(error(type_error(integer, N), context(arg/3, _))).

% --- the database ---
retract(C0) :-
    '$strip_module'(C0, C),
    (   nonvar(C), C = (H :- B) -> true ; H = C, B = true ),
    '$modifiable'(H),
    '$clauses'(H, B, L),
    '$member'(Ref-(H :- B), L),
    '$erase'(Ref).
retractall(H0) :-
    '$strip_module'(H0, H),
    (   '$pred_props'(H, _) -> true
    ;   functor(H, N, A), dynamic(N/A)
    ),
    '$modifiable'(H),
    '$clauses'(H, _, L),
    '$retract_each'(L, H).
'$retract_each'([], _).
'$retract_each'([Ref-(H0 :- _)|T], H) :-
    ( \+ H0 = H -> true ; '$erase'(Ref) ),
    '$retract_each'(T, H).
clause(H0, B) :-
    '$strip_module'(H0, H),
    '$clauses'(H, B, L),
    '$member'(_-(H :- B), L).
current_predicate(Spec) :-
    '$strip_module'(Spec, N/A),
    '$current_preds'(L),
    '$member'(N/A, L).
current_predicate(N, H) :-
    '$strip_module'(H, H1),
    current_predicate(N/A),
    functor(H1, N, A).
predicate_property(H0, P) :-
    '$strip_module'(H0, H),
    (   var(H) -> current_predicate(_, H) ; true ),
    '$pred_props'(H, L),
    '$member'(P, L).
current_op(P, T, N) :- '$ops'(L), '$member'(op(P, T, N), L).
current_prolog_flag(F, V) :- '$flags'(L), '$member'(F-V, L).
abolish(N, A) :- abolish(N/A).

% --- findall and friends ---
bagof(T, G0, L) :-
    '$strip_ex'(G0, G, Ex),
    term_variables(G, GV),
    term_variables(T-Ex, BV),
    '$var_subtract'(GV, BV, W),
    (   W == []
    ->  findall(T, G, L), L \== []
    ;   findall(W-T, G, Pairs), Pairs \== [],
        '$bag_groups'(Pairs, Groups),
        '$member'(W-L, Groups)
    ).
setof(T, G, S) :- bagof(T, G, L), sort(L, S).
_ ^ G :- call(G).
'$strip_ex'(G, G, []) :- var(G), !.
'$strip_ex'(V^G0, G, [V|Vs]) :- !, '$strip_ex'(G0, G, Vs).
'$strip_ex'(_:G0, G, Vs) :- !, '$strip_ex'(G0, G, Vs).
'$strip_ex'(G, G, []).
'$var_subtract'([], _, []).
'$var_subtract'([V|Vs], B, R) :-
    ( '$var_memberchk'(V, B) -> R = R1 ; R = [V|R1] ),
    '$var_subtract'(Vs, B, R1).
'$bag_groups'(Pairs, Groups) :- keysort(Pairs, Sorted), '$bag_pick'(Sorted, Groups).
'$bag_pick'([], []).
'$bag_pick'([K-V|T], [K-[V|Vs]|Gs]) :- '$bag_same'(T, K, Vs, Rest), '$bag_pick'(Rest, Gs).
'$bag_same'([K1-V|T], K, [V|Vs], Rest) :- K1 =@= K, !, K1 = K, '$bag_same'(T, K, Vs, Rest).
'$bag_same'(Rest, _, [], Rest).
aggregate_all(count, G, C) :- !, findall(x, G, L), length(L, C).
aggregate_all(count(T), G, C) :- !, findall(T, G, L), length(L, C).
aggregate_all(sum(E), G, S) :- !, findall(E, G, L), sum_list(L, S).
aggregate_all(max(E), G, M) :- !, findall(E, G, L), L \== [], max_list(L, M).
aggregate_all(min(E), G, M) :- !, findall(E, G, L), L \== [], min_list(L, M).
aggregate_all(max(E, W), G, max(M, MW)) :- !,
    findall(E-W, G, L), L = [H|T], '$max_pair'(T, H, M-MW).
aggregate_all(min(E, W), G, min(M, MW)) :- !,
    findall(E-W, G, L), L = [H|T], '$min_pair'(T, H, M-MW).
aggregate_all(bag(E), G, L) :- !, findall(E, G, L).
aggregate_all(set(E), G, S) :- !, findall(E, G, L), sort(L, S).
'$max_pair'([], P, P).
'$max_pair'([E-W|T], E0-W0, P) :- ( E > E0 -> '$max_pair'(T, E-W, P) ; '$max_pair'(T, E0-W0, P) ).
'$min_pair'([], P, P).
'$min_pair'([E-W|T], E0-W0, P) :- ( E < E0 -> '$min_pair'(T, E-W, P) ; '$min_pair'(T, E0-W0, P) ).

% --- numbers ---
between(L, H, X) :-
    must_be(integer, L),
    (   H == inf -> true ; H == infinite -> true ; must_be(integer, H) ),
    (   integer(X) -> X >= L, ( H == inf -> true ; H == infinite -> true ; X =< H )
    ;   var(X) -> ( H == inf -> '$between_inf'(L, X) ; H == infinite -> '$between_inf'(L, X) ; L =< H, '$between'(L, H, X) )
    ;   throw(error(type_error(integer, X), context(between/3, _)))
    ).
'$between'(L, L, X) :- !, X = L.
'$between'(L, _, L).
'$between'(L, H, X) :- L1 is L+1, '$between'(L1, H, X).
'$between_inf'(L, L).
'$between_inf'(L, X) :- L1 is L+1, '$between_inf'(L1, X).
numlist(L, H, R) :- must_be(integer, L), must_be(integer, H), L =< H, '$numlist'(L, H, R).
'$numlist'(H, H, R) :- !, R = [H].
'$numlist'(L, H, [L|T]) :- L1 is L+1, '$numlist'(L1, H, T).

% --- text ---
atom_concat(A, B, C) :- nonvar(A), nonvar(B), !, '$atom_concat'(A, B, C).
atom_concat(A, B, C) :- '$concat_split'(A, B, C, 0).
string_concat(A, B, C) :- nonvar(A), nonvar(B), !, '$string_concat'(A, B, C).
string_concat(A, B, C) :- '$concat_split'(A, B, C, 1).
'$concat_split'(A, B, C, M) :-
    (   var(C) -> throw(error(instantiation_error, _)) ; true ),
    '$text_length'(C, N),
    between(0, N, I), K is N - I,
    '$sub_text'(C, 0, I, A, M),
    '$sub_text'(C, I, K, B, M).
sub_atom(T, B, L, A, S) :- '$sub'(T, B, L, A, S, 0).
sub_string(T, B, L, A, S) :- '$sub'(T, B, L, A, S, 1).
'$sub'(T, B, L, A, S, M) :-
    (   var(T) -> throw(error(instantiation_error, _)) ; true ),
    '$text_length'(T, N),
    (   nonvar(S)
    ->  '$text_length'(S, L), Max is N - L, between(0, Max, B), A is N - B - L,
        '$sub_text'(T, B, L, S1, M), '$text_eq'(S1, S)
    ;   integer(B), integer(L)
    ->  A is N - B - L, A >= 0, '$sub_text'(T, B, L, S, M)
    ;   integer(B), integer(A)
    ->  L is N - B - A, L >= 0, '$sub_text'(T, B, L, S, M)
    ;   integer(L), integer(A)
    ->  B is N - L - A, B >= 0, '$sub_text'(T, B, L, S, M)
    ;   between(0, N, B),
        (   integer(A) -> L is N - B - A, L >= 0
        ;   Max is N - B, between(0, Max, L), A is N - B - L
        ),
        '$sub_text'(T, B, L, S, M)
    ).
'$text_eq'(X, Y) :- X == Y, !.
'$text_eq'(X, Y) :- atom_string(X, S), atom_string(Y, S).
concat_atom(L, R) :- atomic_list_concat(L, R).
concat_atom(L, Sep, R) :- atomic_list_concat(L, Sep, R).
term_to_string(T, S) :- term_string(T, S).
with_output_to(Sink, Goal) :-
    '$sink'(Sink, Kind, Out),
    current_output(Old),
    '$mem_out'(S),
    set_output(S),
    (   catch(Goal, E, true)
    ->  set_output(Old), '$mem_text'(S, Kind, Text),
        ( nonvar(E) -> throw(E) ; Out = Text )
    ;   set_output(Old), '$mem_text'(S, Kind, _), fail
    ).
'$sink'(atom(A), atom, A).
'$sink'(string(A), string, A).
'$sink'(codes(A), codes, A).
'$sink'(chars(A), chars, A).
format_atom(F, A, R) :- format(atom(R), F, A).
sformat(S, F, A) :- format(string(S), F, A).

% --- lists ---
append([], L, L).
append([H|T], L, [H|R]) :- append(T, L, R).
append(Ls, L) :- '$append_all'(Ls, L).
'$append_all'([], []).
'$append_all'([L|Ls], As) :- '$append'(L, Ws, As), '$append_all'(Ls, Ws).
member(X, [Y|Ys]) :- '$member_'(Ys, X, Y).
length(L, N) :-
    '$skip_list'(L, Len, Tail),
    (   Tail == [] -> N = Len
    ;   var(Tail)
    ->  (   Tail == N -> fail
        ;   integer(N) -> M is N - Len, M >= 0, '$make_list'(M, Tail)
        ;   var(N) -> '$len_gen'(Tail, Len, N)
        ;   throw(error(type_error(integer, N), context(length/2, _)))
        )
    ;   throw(error(type_error(list, L), context(length/2, _)))
    ).
'$len_gen'([], N, N).
'$len_gen'([_|T], N0, N) :- N1 is N0+1, '$len_gen'(T, N1, N).
nth0(I, L, E) :- integer(I), !, I >= 0, '$nth_det'(I, L, E).
nth0(I, L, E) :- var(I), !, '$nth_gen'(L, E, 0, I).
nth0(I, _, _) :- throw(error(type_error(integer, I), context(nth0/3, _))).
nth1(I, L, E) :- integer(I), !, I >= 1, I0 is I-1, '$nth_det'(I0, L, E).
nth1(I, L, E) :- var(I), !, '$nth_gen'(L, E, 1, I).
nth1(I, _, _) :- throw(error(type_error(integer, I), context(nth1/3, _))).
'$nth_det'(0, [E|_], E) :- !.
'$nth_det'(I, [_|T], E) :- I1 is I-1, '$nth_det'(I1, T, E).
'$nth_gen'([E|_], E, B, B).
'$nth_gen'([_|T], E, B0, B) :- B1 is B0+1, '$nth_gen'(T, E, B1, B).
nth0(I, L, E, R) :- integer(I), !, I >= 0, '$nth_del'(I, L, E, R).
nth0(I, L, E, R) :- var(I), '$nth_gen_del'(L, E, R, 0, I).
nth1(I, L, E, R) :- integer(I), !, I0 is I-1, nth0(I0, L, E, R).
nth1(I, L, E, R) :- var(I), '$nth_gen_del'(L, E, R, 1, I).
'$nth_del'(0, [E|T], E, T) :- !.
'$nth_del'(I, [H|T], E, [H|R]) :- I1 is I-1, '$nth_del'(I1, T, E, R).
'$nth_gen_del'([E|T], E, T, B, B).
'$nth_gen_del'([H|T], E, [H|R], B0, B) :- B1 is B0+1, '$nth_gen_del'(T, E, R, B1, B).
last([X|Xs], L) :- '$last'(Xs, X, L).
'$last'([], L, L).
'$last'([X|Xs], _, L) :- '$last'(Xs, X, L).
select(X, [X|T], T).
select(X, [H|T], [H|R]) :- select(X, T, R).
selectchk(X, L, R) :- select(X, L, R), !.
select(X, Xs, Y, Ys) :- '$select4'(Xs, X, Y, Ys).
'$select4'([X|T], X, Y, [Y|T]).
'$select4'([H|T], X, Y, [H|T2]) :- '$select4'(T, X, Y, T2).
exclude(_, [], []).
exclude(P, [X|Xs], R) :- ( call(P, X) -> R = R1 ; R = [X|R1] ), exclude(P, Xs, R1).
include(_, [], []).
include(P, [X|Xs], R) :- ( call(P, X) -> R = [X|R1] ; R = R1 ), include(P, Xs, R1).
partition(_, [], [], []).
partition(P, [X|Xs], I, E) :-
    (   call(P, X) -> I = [X|I1], E = E1 ; I = I1, E = [X|E1] ),
    partition(P, Xs, I1, E1).
partition(_, [], [], [], []).
partition(P, [H|T], L, E, G) :-
    call(P, O, H),
    '$partition5'(O, H, L, E, G, L1, E1, G1),
    partition(P, T, L1, E1, G1).
'$partition5'(<, H, [H|L], E, G, L, E, G).
'$partition5'(=, H, L, [H|E], G, L, E, G).
'$partition5'(>, H, L, E, [H|G], L, E, G).
delete([], _, []).
delete([H|T], X, R) :- ( H \= X -> R = [H|R1] ; R = R1 ), delete(T, X, R1).
subtract([], _, []).
subtract([H|T], L, R) :- ( memberchk(H, L) -> R = R1 ; R = [H|R1] ), subtract(T, L, R1).
intersection([], _, []).
intersection([H|T], L, R) :- ( memberchk(H, L) -> R = [H|R1] ; R = R1 ), intersection(T, L, R1).
union([], L, L).
union([H|T], L, R) :- ( memberchk(H, L) -> R = R1 ; R = [H|R1] ), union(T, L, R1).
list_to_set(L, S) :- '$lts'(L, [], S).
'$lts'([], _, []).
'$lts'([H|T], Seen, R) :-
    ( '$eq_memberchk'(H, Seen) -> R = R1 ; R = [H|R1] ),
    '$lts'(T, [H|Seen], R1).
'$eq_memberchk'(X, [Y|Ys]) :- ( X == Y -> true ; '$eq_memberchk'(X, Ys) ).
permutation(Xs, Ys) :-
    '$skip_list'(Xs, N, T),
    ( T == [] -> true ; '$skip_list'(Ys, N, _), length(Xs, N) ),
    length(Ys, N),
    '$perm'(Xs, Ys).
'$perm'([], []).
'$perm'(L, [X|P]) :- select(X, L, R), '$perm'(R, P).
flatten(L, F) :- '$flatten'(L, [], F0), !, F = F0.
'$flatten'(V, T, [V|T]) :- var(V), !.
'$flatten'([], T, T) :- !.
'$flatten'([H|Rest], T, F) :- !, '$flatten'(H, F1, F), '$flatten'(Rest, T, F1).
'$flatten'(A, T, [A|T]).
exclude_duplicates(L, S) :- list_to_set(L, S).
sumlist(L, S, _) :- sum_list(L, S).
max_list([H|T], M) :- '$max_list'(T, H, M).
'$max_list'([], M, M).
'$max_list'([H|T], M0, M) :- M1 is max(M0, H), '$max_list'(T, M1, M).
min_list([H|T], M) :- '$min_list'(T, H, M).
'$min_list'([], M, M).
'$min_list'([H|T], M0, M) :- M1 is min(M0, H), '$min_list'(T, M1, M).
max_member(M, L) :- '$max_member'(L, M).
'$max_member'([H|T], M) :- '$max_member_'(T, H, M).
'$max_member_'([], M, M).
'$max_member_'([H|T], M0, M) :- ( H @> M0 -> '$max_member_'(T, H, M) ; '$max_member_'(T, M0, M) ).
min_member(M, L) :- '$min_member'(L, M).
'$min_member'([H|T], M) :- '$min_member_'(T, H, M).
'$min_member_'([], M, M).
'$min_member_'([H|T], M0, M) :- ( H @< M0 -> '$min_member_'(T, H, M) ; '$min_member_'(T, M0, M) ).
nextto(X, Y, [X,Y|_]).
nextto(X, Y, [_|T]) :- nextto(X, Y, T).
pairs_keys_values([], [], []).
pairs_keys_values([K-V|T], [K|Ks], [V|Vs]) :- pairs_keys_values(T, Ks, Vs).
pairs_keys([], []).
pairs_keys([K-_|T], [K|Ks]) :- pairs_keys(T, Ks).
pairs_values([], []).
pairs_values([_-V|T], [V|Vs]) :- pairs_values(T, Vs).
transpose_pairs(P, T) :- '$flip'(P, F), keysort(F, T).
'$flip'([], []).
'$flip'([K-V|T], [V-K|R]) :- '$flip'(T, R).
predsort(P, L, Sorted) :-
    length(L, N),
    '$predsort'(P, N, L, _, S1), !,
    Sorted = S1.
'$predsort'(P, 2, [X1,X2|L], L, R) :- !,
    call(P, Delta, X1, X2),
    '$sort2'(Delta, X1, X2, R).
'$predsort'(_, 1, [X|L], L, [X]) :- !.
'$predsort'(_, 0, L, L, []) :- !.
'$predsort'(P, N, L1, L3, R) :-
    N1 is N // 2, plus(N1, N2, N),
    '$predsort'(P, N1, L1, L2, R1),
    '$predsort'(P, N2, L2, L3, R2),
    '$predmerge'(P, R1, R2, R).
'$sort2'(<, X1, X2, [X1,X2]).
'$sort2'(=, X1, _, [X1]).
'$sort2'(>, X1, X2, [X2,X1]).
'$predmerge'(_, [], R, R) :- !.
'$predmerge'(_, R, [], R) :- !.
'$predmerge'(P, [H1|T1], [H2|T2], Result) :-
    call(P, Delta, H1, H2), !,
    '$predmerge_'(Delta, P, H1, H2, T1, T2, Result).
'$predmerge_'(<, P, H1, H2, T1, T2, [H1|R]) :- '$predmerge'(P, T1, [H2|T2], R).
'$predmerge_'(=, P, H1, _, T1, T2, [H1|R]) :- '$predmerge'(P, T1, T2, R).
'$predmerge_'(>, P, H1, H2, T1, T2, [H2|R]) :- '$predmerge'(P, [H1|T1], T2, R).
list_to_ord_set(L, S) :- sort(L, S).
ord_union(A, B, C) :- '$append'(A, B, L), sort(L, C).
ord_union(Ls, S) :- '$append_all'(Ls, L), sort(L, S).
ord_subtract(A, B, C) :- '$ord_subtract'(A, B, C).
'$ord_subtract'([], _, []).
'$ord_subtract'([H|T], B, R) :- ( '$ord_memberchk'(H, B) -> R = R1 ; R = [H|R1] ), '$ord_subtract'(T, B, R1).
ord_intersection(A, B, C) :- '$ord_int'(A, B, C).
'$ord_int'([], _, []).
'$ord_int'([H|T], B, R) :- ( '$ord_memberchk'(H, B) -> R = [H|R1] ; R = R1 ), '$ord_int'(T, B, R1).
ord_memberchk(X, L) :- '$ord_memberchk'(X, L).
'$ord_memberchk'(X, [Y|Ys]) :- compare(O, X, Y), ( O = (=) -> true ; O = (>) -> '$ord_memberchk'(X, Ys) ).
ord_add_element(S, E, S2) :- ord_union(S, [E], S2).
ord_del_element(S, E, S2) :- ord_subtract(S, [E], S2).
ord_subset(A, B) :- ord_subtract(A, B, []).
ord_insert(S, E, S2) :- ord_add_element(S, E, S2).
ord_empty([]).

% --- apply ---
maplist(G, L) :- '$maplist'(L, G).
'$maplist'([], _).
'$maplist'([A|As], G) :- call(G, A), '$maplist'(As, G).
maplist(G, L1, L2) :- '$maplist'(L1, L2, G).
'$maplist'([], [], _).
'$maplist'([A|As], [B|Bs], G) :- call(G, A, B), '$maplist'(As, Bs, G).
maplist(G, L1, L2, L3) :- '$maplist'(L1, L2, L3, G).
'$maplist'([], [], [], _).
'$maplist'([A|As], [B|Bs], [C|Cs], G) :- call(G, A, B, C), '$maplist'(As, Bs, Cs, G).
maplist(G, L1, L2, L3, L4) :- '$maplist'(L1, L2, L3, L4, G).
'$maplist'([], [], [], [], _).
'$maplist'([A|As], [B|Bs], [C|Cs], [D|Ds], G) :- call(G, A, B, C, D), '$maplist'(As, Bs, Cs, Ds, G).
maplist(G, L1, L2, L3, L4, L5) :- '$maplist'(L1, L2, L3, L4, L5, G).
'$maplist'([], [], [], [], [], _).
'$maplist'([A|As], [B|Bs], [C|Cs], [D|Ds], [E|Es], G) :-
    call(G, A, B, C, D, E), '$maplist'(As, Bs, Cs, Ds, Es, G).
foldl(G, L, V0, V) :- '$foldl'(L, G, V0, V).
'$foldl'([], _, V, V).
'$foldl'([X|Xs], G, V0, V) :- call(G, X, V0, V1), '$foldl'(Xs, G, V1, V).
foldl(G, L1, L2, V0, V) :- '$foldl'(L1, L2, G, V0, V).
'$foldl'([], [], _, V, V).
'$foldl'([X|Xs], [Y|Ys], G, V0, V) :- call(G, X, Y, V0, V1), '$foldl'(Xs, Ys, G, V1, V).
foldl(G, L1, L2, L3, V0, V) :- '$foldl'(L1, L2, L3, G, V0, V).
'$foldl'([], [], [], _, V, V).
'$foldl'([X|Xs], [Y|Ys], [Z|Zs], G, V0, V) :- call(G, X, Y, Z, V0, V1), '$foldl'(Xs, Ys, Zs, G, V1, V).

% --- association lists (AVL trees) ---
empty_assoc(t).
get_assoc(K, t(K1, V1, _, L, R), V) :-
    compare(O, K, K1),
    (   O = (=) -> V = V1
    ;   O = (<) -> get_assoc(K, L, V)
    ;   get_assoc(K, R, V)
    ).
put_assoc(K, A, V, A2) :- '$put_assoc'(A, K, V, A2, _).
'$put_assoc'(t, K, V, t(K, V, <, t, t), yes).
'$put_assoc'(t(K1, V1, B, L, R), K, V, New, Grew) :-
    compare(O, K, K1),
    (   O = (=) -> New = t(K1, V, B, L, R), Grew = no
    ;   O = (<) -> '$put_assoc'(L, K, V, L1, G1), '$avl_left'(G1, t(K1, V1, B, L1, R), New, Grew)
    ;   '$put_assoc'(R, K, V, R1, G1), '$avl_right'(G1, t(K1, V1, B, L, R1), New, Grew)
    ).
% balance: < balanced, l left higher, r right higher
'$avl_left'(no, T, T, no).
'$avl_left'(yes, t(K, V, <, L, R), t(K, V, l, L, R), yes).
'$avl_left'(yes, t(K, V, r, L, R), t(K, V, <, L, R), no).
'$avl_left'(yes, t(K, V, l, L, R), New, no) :- '$avl_fix_left'(t(K, V, l, L, R), New).
'$avl_right'(no, T, T, no).
'$avl_right'(yes, t(K, V, <, L, R), t(K, V, r, L, R), yes).
'$avl_right'(yes, t(K, V, l, L, R), t(K, V, <, L, R), no).
'$avl_right'(yes, t(K, V, r, L, R), New, no) :- '$avl_fix_right'(t(K, V, r, L, R), New).
'$avl_fix_left'(t(K, V, _, t(LK, LV, l, LL, LR), R), t(LK, LV, <, LL, t(K, V, <, LR, R))) :- !.
'$avl_fix_left'(t(K, V, _, t(LK, LV, r, LL, t(XK, XV, XB, XL, XR)), R),
                t(XK, XV, <, t(LK, LV, B1, LL, XL), t(K, V, B2, XR, R))) :-
    '$avl_double'(XB, B1, B2).
'$avl_fix_right'(t(K, V, _, L, t(RK, RV, r, RL, RR)), t(RK, RV, <, t(K, V, <, L, RL), RR)) :- !.
'$avl_fix_right'(t(K, V, _, L, t(RK, RV, l, t(XK, XV, XB, XL, XR), RR)),
                 t(XK, XV, <, t(K, V, B1, L, XL), t(RK, RV, B2, XR, RR))) :-
    '$avl_double'(XB, B1, B2).
'$avl_double'(<, <, <).
'$avl_double'(l, <, r).
'$avl_double'(r, l, <).
list_to_assoc(L, A) :- '$list_to_assoc'(L, t, A).
'$list_to_assoc'([], A, A).
'$list_to_assoc'([K-V|T], A0, A) :- put_assoc(K, A0, V, A1), '$list_to_assoc'(T, A1, A).
assoc_to_list(t, []).
assoc_to_list(t(K, V, _, L, R), List) :-
    assoc_to_list(L, LL), assoc_to_list(R, RL), '$append'(LL, [K-V|RL], List).
assoc_to_keys(A, Ks) :- assoc_to_list(A, L), pairs_keys(L, Ks).
assoc_to_values(A, Vs) :- assoc_to_list(A, L), pairs_values(L, Vs).
max_assoc(A, K, V) :- assoc_to_list(A, L), last(L, K-V).
min_assoc(A, K, V) :- assoc_to_list(A, [K-V|_]).

% --- DCG ---
dcg_translate_rule((H, PB --> B), (H1 :- B1, B2)) :- !,
    '$dcg_head'(H, S0, S, H1),
    '$dcg_body'(B, S0, S1, B1),
    '$dcg_body'(PB, S, S1, B2).
dcg_translate_rule((H --> B), (H1 :- B1)) :-
    '$dcg_head'(H, S0, S, H1),
    '$dcg_body'(B, S0, S, B1).
'$dcg_head'(H, S0, S, H1) :-
    (   var(H) -> throw(error(instantiation_error, _)) ; true ),
    H =.. L, '$append'(L, [S0, S], L1), H1 =.. L1.
'$dcg_body'(V, S0, S, phrase(V, S0, S)) :- var(V), !.
'$dcg_body'((A, B), S0, S, (A1, B1)) :- !, '$dcg_body'(A, S0, S1, A1), '$dcg_body'(B, S1, S, B1).
'$dcg_body'((A ; B), S0, S, (A1 ; B1)) :- !, '$dcg_body'(A, S0, S, A1), '$dcg_body'(B, S0, S, B1).
'$dcg_body'((A | B), S0, S, (A1 ; B1)) :- !, '$dcg_body'(A, S0, S, A1), '$dcg_body'(B, S0, S, B1).
'$dcg_body'((A -> B), S0, S, (A1 -> B1)) :- !, '$dcg_body'(A, S0, S1, A1), '$dcg_body'(B, S1, S, B1).
'$dcg_body'(\+ A, S0, S, (\+ A1, S0 = S)) :- !, '$dcg_body'(A, S0, _, A1).
'$dcg_body'({}(G), S0, S, (call(G), S0 = S)) :- !.
'$dcg_body'(!, S0, S, (!, S0 = S)) :- !.
'$dcg_body'([], S0, S, S0 = S) :- !.
'$dcg_body'(L, S0, S, S0 = L1) :- is_list(L), !, '$append'(L, S, L1).
'$dcg_body'(L, S0, S, S0 = L1) :- string(L), !, string_codes(L, Cs), '$append'(Cs, S, L1).
'$dcg_body'(call(G0), S0, S, call(G0, S0, S)) :- !.
'$dcg_body'(G, S0, S, G1) :-
    G =.. [call|Args], !, '$append'(Args, [S0, S], Args1), G1 =.. [call|Args1].
'$dcg_body'(NT, S0, S, G) :-
    (   callable(NT) -> true ; throw(error(type_error(callable, NT), _)) ),
    NT =.. L, '$append'(L, [S0, S], L1), G =.. L1.
phrase(G, L) :- phrase(G, L, []).
phrase(G, L, R) :-
    (   var(G) -> throw(error(instantiation_error, context(phrase/3, _))) ; true ),
    '$dcg_body'(G, S0, S, Goal), S0 = L, S = R, call(Goal).
'$expand_term'(T, X) :-
    (   '$pred_props'(term_expansion(_, _), _), catch(term_expansion(T, X0), _, fail)
    ->  X = X0
    ;   nonvar(T), T = (_ --> _)
    ->  dcg_translate_rule(T, X)
    ;   X = T
    ).
expand_term(T, X) :- '$expand_term'(T, X).

% --- misc ---
read_term_from_atom(A, T) :- read_term_from_atom(A, T, []).

% --- lambdas (yall): [X,Y]>>Goal and Free/[X]>>Goal ---
'>>'(Ps, B) :- '$lambda'(Ps, B, []).
'>>'(Ps, B, A1) :- '$lambda'(Ps, B, [A1]).
'>>'(Ps, B, A1, A2) :- '$lambda'(Ps, B, [A1, A2]).
'>>'(Ps, B, A1, A2, A3) :- '$lambda'(Ps, B, [A1, A2, A3]).
'>>'(Ps, B, A1, A2, A3, A4) :- '$lambda'(Ps, B, [A1, A2, A3, A4]).
'>>'(Ps, B, A1, A2, A3, A4, A5) :- '$lambda'(Ps, B, [A1, A2, A3, A4, A5]).
'>>'(Ps, B, A1, A2, A3, A4, A5, A6) :- '$lambda'(Ps, B, [A1, A2, A3, A4, A5, A6]).
'$lambda'(Ps0, B0, Args) :-
    (   nonvar(Ps0), Ps0 = Free/Ps1
    ->  copy_term(Free/Ps1>>B0, Free1/Ps>>B), Free1 = Free
    ;   copy_term(Ps0>>B0, Ps>>B)
    ),
    '$lambda_bind'(Ps, Args, Rest),
    (   Rest == [] -> call(B) ; G =.. [call, B|Rest], call(G) ).
'$lambda_bind'(Ps, Rest, Rest) :- Ps == [], !.
'$lambda_bind'([P|Ps], [A|As], Rest) :- !, P = A, '$lambda_bind'(Ps, As, Rest).
'$lambda_bind'(_, [], []).
