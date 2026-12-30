% Facts and rules. Try: prolog family.pl   then ask  ?- ancestor(X, carol).
parent(alice, bob).
parent(bob, carol).
parent(carol, dave).
parent(alice, eve).

ancestor(X, Y) :- parent(X, Y).
ancestor(X, Y) :- parent(X, Z), ancestor(Z, Y).

sibling(X, Y) :- parent(P, X), parent(P, Y), X \== Y.
