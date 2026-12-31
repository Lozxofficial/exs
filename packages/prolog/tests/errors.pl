% How errors are reported: in directives, uncaught in goals, syntax errors.
:- initialization(main).
:- foo(1).
:- fail.
:- X is 1/0, writeln(X).
bad( :- .
good(1).
also_good(X) :- X > 0.
main :-
    catch(atom_length(1, 2, 3), E1, (print_message(error, E1))),
    catch(atom_length(_, _), E2, (print_message(error, E2))),
    catch(atom_length(f(x), _), E3, (print_message(error, E3))),
    catch(arg(0, foo, _), E4, (print_message(error, E4))),
    catch(throw(custom(ball)), E5, (print_message(error, E5))),
    catch(number_codes(_, "3x"), E6, (print_message(error, E6))),
    catch(succ(_, 0), E7, (print_message(error, E7))) -> true ; writeln(succ_failed),
    good(G), writeln(good(G)).
