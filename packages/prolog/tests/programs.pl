% Classic programs: queens, hanoi, primes, zebra puzzle, quicksort.
:- initialization(main, main).
queens(N, Qs) :- numlist(1, N, Ns), permutation(Ns, Qs), safe(Qs).
safe([]).
safe([Q|Qs]) :- no_attack(Q, Qs, 1), safe(Qs).
no_attack(_, [], _).
no_attack(Q, [Q1|Qs], D) :- Q =\= Q1 + D, Q =\= Q1 - D, D1 is D + 1, no_attack(Q, Qs, D1).
hanoi(0, _, _, _, []) :- !.
hanoi(N, A, B, C, Moves) :-
    N1 is N - 1, hanoi(N1, A, C, B, M1), hanoi(N1, C, B, A, M2), append(M1, [A-B|M2], Moves).
primes(N, Ps) :- numlist(2, N, L), sieve(L, Ps).
sieve([], []).
sieve([P|Xs], [P|Ps]) :- exclude([X]>>(0 is X mod P), Xs, Ys), sieve(Ys, Ps).
qsort([], []).
qsort([H|T], S) :- partition([X]>>(X < H), T, L, G), qsort(L, SL), qsort(G, SG), append(SL, [H|SG], S).
right_of(X, Y, [Y, X|_]).
right_of(X, Y, [_|T]) :- right_of(X, Y, T).
next_to(X, Y, L) :- right_of(X, Y, L) ; right_of(Y, X, L).
zebra(Owner) :-
    Hs = [h(_, norwegian, _, _, _), _, h(_, _, _, milk, _), _, _],
    member(h(red, english, _, _, _), Hs),
    member(h(_, spanish, dog, _, _), Hs),
    member(h(green, _, _, coffee, _), Hs),
    member(h(_, ukrainian, _, tea, _), Hs),
    right_of(h(green, _, _, _, _), h(ivory, _, _, _, _), Hs),
    member(h(_, _, snails, _, oldgold), Hs),
    member(h(yellow, _, _, _, kools), Hs),
    next_to(h(_, _, _, _, chesterfield), h(_, _, fox, _, _), Hs),
    next_to(h(_, _, _, _, kools), h(_, _, horse, _, _), Hs),
    member(h(_, _, _, orange_juice, luckystrike), Hs),
    member(h(_, japanese, _, _, parliament), Hs),
    next_to(h(_, norwegian, _, _, _), h(blue, _, _, _, _), Hs),
    member(h(_, Owner, zebra, _, _), Hs).
count(G, N) :- aggregate_all(count, G, N).
main :-
    queens(6, Q6), writeln(Q6),
    count(queens(6, _), N6), writeln(N6),
    hanoi(10, a, b, c, Ms), length(Ms, NM), writeln(NM),
    primes(100, Ps), writeln(Ps),
    qsort([3, 1, 4, 1, 5, 9, 2, 6, 5, 3, 5], S), writeln(S),
    zebra(Z), writeln(Z),
    numlist(1, 100000, Big), sum_list(Big, Sum), writeln(Sum),
    length(LL, 100000), maplist(=(x), LL), msort(LL, SL), length(SL, SLL), writeln(SLL).
