% Compile with: plc hello.pl    then run: ./hello world
:- initialization(main, main).

main :-
    current_prolog_flag(argv, Args),
    (   Args = [Name|_] -> true ; Name = 'exs' ),
    format("Hello, ~w!~n", [Name]).
