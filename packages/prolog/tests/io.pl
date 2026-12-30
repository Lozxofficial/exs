% Files and standard input: open/close, read_term, characters, lines.
:- initialization(main, main).
main :-
    File = 'io_test.tmp',
    open(File, write, Out),
    format(Out, "line one~nfact(~q, ~q).~n", [a, 'B c']),
    writeq(Out, point(1, "two")), write(Out, '.'), nl(Out),
    close(Out),
    open(File, read, In),
    read_line_to_string(In, L1), writeln(L1),
    read(In, T1), read_term(In, T2, []), read(In, T3),
    writeq([T1, T2, T3]), nl,
    close(In),
    open(File, append, A), write(A, extra), nl(A), close(A),
    open(File, read, In2), read_lines(In2, Lines), close(In2), length(Lines, NL), writeln(NL),
    open(File, read, In3), get_char(In3, C1), peek_char(In3, C2), get_code(In3, C3), close(In3),
    writeq([C1, C2, C3]), nl,
    delete_file(File), ( exists_file(File) -> writeln(still_there) ; writeln(deleted) ),
    catch(open('/no/such/file', read, _), error(E, _), (writeq(E), nl)),
    % standard input
    read(X), writeq(got(X)), nl,
    read_term(user_input, Y, [variable_names(Vs)]), Y = foo(P, Q, R), ( P == R, P \== Q -> true ; true ), findall(N, member(N=_, Vs), Ns), writeq(Ns), nl,
    read_line_to_codes(user_input, _), read_line_to_string(user_input, Line), writeq(Line), nl,
    get_char(Ch), writeq(Ch), nl,
    read(EOF), writeq(EOF), nl,
    current_output(S), format(S, "~w~n", [done]),
    with_output_to(string(Str), (current_output(O2), write(O2, inner))), writeln(Str).
read_lines(S, Ls) :-
    read_line_to_string(S, L),
    ( L == end_of_file -> Ls = [] ; Ls = [L|T], read_lines(S, T) ).
