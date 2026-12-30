// The prolog command: the interactive top level, running files and
// compiling them.
#include "pl.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <termios.h>

void core_init(void);
void ops_init(void);
void arith_init(void);
void streams_init(void);
void engine_init(void);
void engine_reset(void);
void free_graveyard(void);
void streams_flush_all(void);
bool consult_text(const char *text, const char *name, bool lib);
bool save_image(const char *path);
bool load_image(const char *path);
void message_of(Buf *b, term ball);
extern Block *main_goal;
extern Block **saved_inits;
extern size_t nsaved_inits;

char **pl_argv;
int pl_argc;
bool compile_mode;
static bool quiet;

void halt_now(int code) {
    streams_flush_all();
    exit(code);
}

// runs a goal; prints its error; returns 1 success, 0 failure, -1 exception
static int run_goal(term g, bool report) {
    int rc = solve_start(g);
    solve_end();
    if (rc < 0 && report) {
        term ball = block_to_heap(pl_ball);
        // halt/0,1 inside never get here
        print_exception(s_user_err, ball);
    }
    return rc;
}

static int run_text_goal(const char *text) {
    term g;
    term s = make_string(text, strlen(text));
    term v = new_var();
    term args[2] = {s, v};
    if (run_goal(make_struct(functor_of(intern_z("$parse_text"), 2), args), true) != 1) return -1;
    g = deref(v);
    int rc = run_goal(g, true);
    if (rc == 0) {
        s_flush(s_user_out);
        fprintf(stderr, "Warning: goal (%s) failed\n", text);
    }
    return rc;
}

// --- the top level ---
static void print_answer(term varnames, bool *any) {
    Buf b = {0};
    *any = false;
    for (term l = deref(varnames); TAG(l) == TAG_STR; l = deref(H[VAL(l) + 2])) {
        term eq = deref(H[VAL(l) + 1]);
        term name = deref(H[VAL(eq) + 1]);
        term val = deref(H[VAL(eq) + 2]);
        if (ANAME(name)[0] == '_') continue;
        // skip X = X (unbound, shown nowhere else)
        if (TAG(val) == TAG_REF) {
            bool other = false;
            for (term m = deref(varnames); TAG(m) == TAG_STR; m = deref(H[VAL(m) + 2])) {
                term e2 = deref(H[VAL(m) + 1]);
                if (e2 != eq && deref(H[VAL(e2) + 2]) == val) other = true;
            }
            if (!other) continue;
        }
        if (*any) buf_adds(&b, ",\n");
        buf_adds(&b, ANAME(name));
        buf_adds(&b, " = ");
        write_term(&b, val, W_QUOTED | W_NUMBERVARS | W_SPACING, 699);
        *any = true;
    }
    if (!*any) buf_adds(&b, "true");
    s_write(s_user_out, b.s, b.len);
    free(b.s);
}

// asks for more answers: one key in raw mode (";" n r space: more), else a line
static bool want_more(void) {
    s_flush(s_user_out);
    struct termios old, raw;
    if (tcgetattr(0, &old) == 0) {
        raw = old;
        raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
        raw.c_cc[VMIN] = 1;
        raw.c_cc[VTIME] = 0;
        if (tcsetattr(0, TCSANOW, &raw) == 0) {
            unsigned char c = 0;
            ssize_t n = read(0, &c, 1);
            tcsetattr(0, TCSANOW, &old);
            bool more = n == 1 && (c == ';' || c == 'n' || c == 'r' || c == ' ' || c == '\t');
            s_puts(s_user_out, more ? ";\n" : ".\n\n");
            return more;
        }
    }
    Stream *in = s_user_in;
    int c, first = -1;
    while ((c = s_getc(in)) >= 0 && c != '\n')
        if (first < 0 && c != ' ' && c != '\t') first = c;
    bool more = first == ';' || first == 'n' || first == 'r';
    if (!more) s_puts(s_user_out, ".\n\n");
    return more;
}

static void toplevel(void) {
    bool tty = isatty(0);
    if (!quiet) {
        s_puts(s_user_out, "Welcome to exs Prolog. Type a query and a full stop, like  member(X, [a,b]).\n");
        s_puts(s_user_out, "Press ; for more answers, Enter to stop. halt. leaves.\n\n");
    }
    for (;;) {
        engine_reset();
        free_graveyard();
        size_t h = Htop;
        if (tty || !quiet) s_puts(s_user_out, "?- ");
        s_flush(s_user_out);
        // read the query inside the engine, so syntax errors are caught
        term q = new_var(), vn = new_var();
        term opt = make_struct(functor_of(intern_z("variable_names"), 1), &vn);
        term args[3] = {ATOM("user_input"), q, make_list(&opt, 1, a_nil)};
        term rg = make_struct(functor_of(intern_z("read_term"), 3), args);
        int rc = solve_start(rg);
        solve_end();
        if (tty) s_user_out->col = 0;
        if (rc < 0) {
            print_exception(s_user_err, block_to_heap(pl_ball));
            Htop = h;
            continue;
        }
        if (rc == 0) continue;
        // the rest of the query's line, so ";" for more answers is read afresh
        while (s_peekc(s_user_in) == ' ' || s_peekc(s_user_in) == '\t' || s_peekc(s_user_in) == '\r') s_getc(s_user_in);
        if (s_peekc(s_user_in) == '\n') s_getc(s_user_in);
        if (tty) s_user_out->col = 0;
        term goal = deref(q);
        if (goal == a_end_of_file) {
            if (tty) s_puts(s_user_out, "\n");
            break;
        }
        if (!tty && !quiet) {
            // echo the query when input is not a terminal, so transcripts read well
            // with the query's own variable names
            size_t mark = TRtop;
            for (term l = deref(vn); TAG(l) == TAG_STR; l = deref(H[VAL(l) + 2])) {
                term eq = deref(H[VAL(l) + 1]); // Name = Var
                term v = deref(H[VAL(eq) + 2]);
                if (TAG(v) == TAG_REF) bind_always(VAL(v), make_struct(f_var, &H[VAL(eq) + 1]));
            }
            write_out(s_user_out, goal, W_QUOTED | W_NUMBERVARS);
            undo_trail_to(mark);
            s_puts(s_user_out, ".\n");
        }
        rc = solve_start(goal);
        for (;;) {
            if (rc < 0) {
                print_exception(s_user_err, block_to_heap(pl_ball));
                break;
            }
            if (rc == 0) {
                s_puts(s_user_out, "false.\n\n");
                break;
            }
            bool any;
            if (s_user_out->col) s_puts(s_user_out, "\n");
            print_answer(deref(vn), &any);
            if (solve_has_more() && tty) {
                s_puts(s_user_out, " ");
                if (want_more()) {
                    rc = solve_next();
                    continue;
                }
                break;
            }
            s_puts(s_user_out, ".\n\n");
            break;
        }
        solve_end();
        Htop = h;
    }
}

static void usage(void) {
    puts("usage: prolog [options] [file.pl ...] [-- args]\n"
         "  (no files)            start the interactive top level\n"
         "  file.pl               load the file, run its initialization(main, main) or start the top level\n"
         "  -g goal               run goal after loading (may be repeated)\n"
         "  -t goal               run goal instead of the top level (e.g. -t halt)\n"
         "  -q                    don't print the welcome message\n"
         "  -c file.pl -o prog    compile the files into the program prog (run it with ./prog)\n"
         "  -x prog [args]        run a compiled program\n"
         "  --version             show the version");
}

int main(int argc, char **argv) {
    core_init();
    ops_init();
    arith_init();
    streams_init();
    engine_init();
    builtins_init();
    consult_text(pl_library, "library", true);
    const char *goals[32], *top = NULL, *out = NULL, *image = NULL;
    int ngoals = 0;
    const char *files[64];
    int nfiles = 0;
    int i = 1;
    for (; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--")) {
            i++;
            break;
        }
        if (!strcmp(a, "-g") && i + 1 < argc) goals[ngoals < 32 ? ngoals++ : 31] = argv[++i];
        else if (!strcmp(a, "-t") && i + 1 < argc) top = argv[++i];
        else if (!strcmp(a, "-q")) quiet = true;
        else if (!strcmp(a, "-c")) compile_mode = true;
        else if (!strcmp(a, "-o") && i + 1 < argc) out = argv[++i];
        else if (!strcmp(a, "-x") && i + 1 < argc) {
            image = argv[++i];
            i++;
            break;
        } else if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            usage();
            return 0;
        } else if (!strcmp(a, "--version")) {
            puts("exs Prolog 1.0");
            return 0;
        } else if (a[0] == '-' && a[1]) {
            fprintf(stderr, "prolog: unknown option %s (try prolog --help)\n", a);
            return 2;
        } else {
            files[nfiles < 64 ? nfiles++ : 63] = a;
            // a script's own arguments follow it
            if (!compile_mode) {
                i++;
                break;
            }
        }
    }
    // argv flag: the arguments prolog didn't use (as SWI-Prolog 9 does)
    pl_argc = 0;
    pl_argv = malloc((size_t)(argc + 2) * sizeof(char *));
    for (; i < argc; i++) pl_argv[pl_argc++] = argv[i];

    if (image) {
        load_image(image);
        for (size_t k = 0; k < nsaved_inits; k++) {
            term g = block_to_heap(saved_inits[k]);
            if (run_goal(g, true) < 0) halt_now(1);
        }
        int rc;
        if (main_goal) rc = run_goal(block_to_heap(main_goal), true);
        else if (functors[functor_of(intern_z("main"), 0)].pred &&
                 functors[functor_of(intern_z("main"), 0)].pred->kind == P_USER)
            rc = run_goal(ATOM("main"), true);
        else
            rc = 1;
        if (rc == 0) {
            s_flush(s_user_out);
            fprintf(stderr, "Warning: %s: goal (main) failed\n", image);
        }
        halt_now(rc == 1 ? 0 : 1);
    }

    if (compile_mode) {
        if (!nfiles || !out) {
            fprintf(stderr, "prolog: -c needs files and -o program\n");
            return 2;
        }
        for (int k = 0; k < nfiles; k++) {
            term f = ATOM(files[k]);
            term g = make_struct(functor_of(intern_z("consult"), 1), &f);
            if (run_goal(g, true) != 1) return 1;
        }
        if (!save_image(out)) {
            fprintf(stderr, "prolog: can't write %s\n", out);
            return 1;
        }
        streams_flush_all();
        return 0;
    }

    for (int k = 0; k < nfiles; k++) {
        term f = ATOM(files[k]);
        term g = make_struct(functor_of(intern_z("consult"), 1), &f);
        if (run_goal(g, true) < 0) halt_now(1);
    }
    for (int k = 0; k < ngoals; k++)
        if (run_text_goal(goals[k]) != 1) halt_now(1);
    if (main_goal) {
        int rc = run_goal(block_to_heap(main_goal), true);
        if (rc == 0) {
            s_flush(s_user_out);
            fprintf(stderr, "Warning: goal (main) failed\n");
        }
        halt_now(rc == 1 ? 0 : 1);
    }
    if (top) {
        int rc = run_text_goal(top);
        halt_now(rc == 1 ? 0 : 1);
    }
    toplevel();
    halt_now(0);
}
