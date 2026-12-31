// js: a JavaScript engine for exs.
//
//   js file.js [args...]   run a program (Node-style: console, process,
//                          require('fs'), timers, promises, async/await)
//   js -e 'code'           run code from the command line
//   js -p 'expr'           print the value of an expression
//   js                     interactive prompt (or the program on stdin)
//   js --dump file.js      show the bytecode the compiler makes
//
// The engine compiles JavaScript to bytecode for a stack machine; its
// parts are in ../engine and are compiled here as one unit.

#include "../engine/js.h"

#include "../engine/gc.c"
#include "../engine/str.c"
#include "../engine/lex.c"
#include "../engine/parse.c"
#include "../engine/compile.c"
#include "../engine/obj.c"
#include "../engine/regex.c"
#include "../engine/vm.c"
#include "../engine/lib_core.c"
#include "../engine/lib_array.c"
#include "../engine/lib_string.c"
#include "../engine/lib_json.c"
#include "../engine/lib_misc.c"
#include "../engine/inspect.c"
#include "../engine/prelude.h"

static Value native_inspect(Value thisv, int argc, Value *argv, Obj *self) {
    int depth = 2;
    if (argc > 1 && argv[1].tag == T_NUM) depth = argv[1].n > 1000 ? 1000 : (int)argv[1].n;
    return V_STR(inspect(ARG(0), depth, false));
}

static Value native_format(Value thisv, int argc, Value *argv, Obj *self) {
    Str *s;
    format_args(argc, argv, &s);
    return V_STR(s);
}

static Value iterator_ctor_getter(Value thisv, int argc, Value *argv, Obj *self) { return self->u.nat.data[0]; }

static void fail_syntax(const char *file, const char *src, size_t n, const char *err, uint32_t line, uint32_t col) {
    fflush(stdout);
    // the line with the error and a caret under the column
    const char *p = src, *end = src + n;
    for (uint32_t l = 1; l < line && p < end; p++)
        if (*p == '\n') l++;
    const char *e = p;
    while (e < end && *e != '\n') e++;
    fprintf(stderr, "%s:%u\n%.*s\n", file, line, (int)(e - p), p);
    for (uint32_t i = 1; i < col; i++) fputc(p + i - 1 < e && p[i - 1] == '\t' ? '\t' : ' ', stderr);
    fprintf(stderr, "^\n\nSyntaxError: %s\n", err);
}

static Func *compile_or_report(const char *src, size_t n, const char *file, bool repl) {
    char err[400];
    uint32_t line = 0, col = 0;
    Func *f = compile_script(src, n, file, repl, err, sizeof(err), &line, &col);
    if (!f) fail_syntax(file, src, n, err, line, col);
    return f;
}

static void init_runtime(int argc, char **argv) {
    R.stack = xcalloc(STACK_SIZE, sizeof(Value));
    R.stack_end = R.stack + STACK_SIZE;
    R.sp = R.hwm = R.stack;
    R.threshold = 32u << 20;
    if (getenv("JS_GC_STRESS")) {
        R.gc_stress = true;
        R.threshold = 4096;
    }
    R.start_ms = now_ms();
    R.argc = argc;
    R.argv = argv;
    atoms_init();
    init_core();
    init_array();
    init_string();
    init_json();
    init_misc();
    // Iterator.prototype.constructor is an accessor (so printing shows
    // "Object [Array Iterator] {}" as Node does)
    Prop *cp = obj_find(R.IteratorProto, K(A_constructor));
    if (cp) {
        Value it = cp->v;
        obj_delete(R.IteratorProto, K(A_constructor));
        Obj *g = native_new("get constructor", iterator_ctor_getter, 0, 0);
        g->u.nat.data[0] = it;
        obj_define_accessor(R.IteratorProto, K(A_constructor), V_OBJ(g), V_UNDEF, PF_CONF);
    }
    // the parts written in JavaScript
    if (getenv("JS_NOPRELUDE")) return;
    Func *f = compile_or_report(prelude_js, strlen(prelude_js), "prelude.js", true);
    if (!f) exit(70);
    Value setup = run_script(f);
    Obj *natives = obj_new(NULL, CLS_OBJECT);
    defn(natives, "inspect", native_inspect, 2);
    defn(natives, "format", native_format, 0);
    defv(natives, "readline", get(V_OBJ(R.global), key_c("readline")));
    Value args[3] = {V_OBJ(R.global), V_OBJ(builtin_modules), V_OBJ(natives)};
    Value r = IS_EXC(setup) ? setup : call(setup, V_UNDEF, 3, args);
    if (IS_EXC(r)) {
        R.has_exc = false;
        print_uncaught(R.exc);
        exit(70);
    }
}

// Runs a compiled program, then the event loop. Returns the exit code.
static int run_program(Func *f) {
    Value r = run_script(f);
    if (IS_EXC(r)) {
        R.has_exc = false;
        print_uncaught(R.exc);
        return 1;
    }
    run_event_loop();
    Value pr = get(V_OBJ(R.global), key_c("process"));
    int code = R.exit_code;
    if (pr.tag == T_OBJ) {
        Value ec = get(pr, key_c("exitCode"));
        if (ec.tag == T_NUM) code = (int)ec.n;
    }
    process_emit_exit(code);
    return code;
}

static void set_main_module(const char *file) {
    char *full;
    if (file[0] == '/') full = strdup(file);
    else {
        char cwd[1024];
        if (!getcwd(cwd, sizeof(cwd))) strcpy(cwd, "/");
        full = path_join(cwd, file);
    }
    path_normalize(full);
    char *dir = dir_of(full);
    Obj *g = R.global;
    Obj *module = obj_plain();
    Obj *exports = obj_plain();
    obj_define(module, key_c("exports"), V_OBJ(exports), PF_DEFAULT);
    obj_define(module, key_c("id"), V_STR(intern_c(".")), PF_DEFAULT);
    obj_define(module, key_c("filename"), V_STR(str_c(full)), PF_DEFAULT);
    Value req = make_require(dir);
    obj_define(req.o, key_c("main"), V_OBJ(module), PF_DEFAULT);
    defv(g, "require", req);
    defv(g, "module", V_OBJ(module));
    defv(g, "exports", V_OBJ(exports));
    defv(g, "__filename", V_STR(str_c(full)));
    defv(g, "__dirname", V_STR(str_c(dir)));
    free(full);
    free(dir);
}

static char *read_file(const char *path, size_t *n) {
    FILE *f = strcmp(path, "-") ? fopen(path, "rb") : stdin;
    if (!f) return NULL;
    char *s = read_whole_fd(f, n);
    if (f != stdin) fclose(f);
    s = xrealloc(s, *n + 1);
    s[*n] = 0;
    return s;
}

// A #! line is kept as an empty line so line numbers stay right.
static void strip_hashbang(char *s, size_t n) {
    if (n > 1 && s[0] == '#' && s[1] == '!')
        for (size_t i = 0; i < n && s[i] != '\n'; i++) s[i] = ' ';
}

static int repl(void) {
    R.repl = true;
    set_main_module("[repl]");
    printf("exs JavaScript %s. Type .exit or press Ctrl+D to leave.\n", JS_VERSION);
    SB acc;
    char *buf = NULL;
    size_t bufn = 0;
    for (;;) {
        printf("%s", bufn ? "... " : "> ");
        fflush(stdout);
        bool eof;
        Str *line = read_line_stdin(&eof);
        if (eof) {
            printf("\n");
            break;
        }
        char *u = str_utf8(line, NULL);
        if (!bufn && (!strcmp(u, ".exit") || !strcmp(u, ".quit"))) {
            free(u);
            break;
        }
        if (!bufn && !strcmp(u, ".help")) {
            printf(".exit     leave\n.help     this text\nAnything else is run as JavaScript; its value is printed.\n");
            free(u);
            continue;
        }
        size_t l = strlen(u);
        buf = xrealloc(buf, bufn + l + 2);
        memcpy(buf + bufn, u, l);
        bufn += l;
        buf[bufn++] = '\n';
        buf[bufn] = 0;
        free(u);
        char err[400];
        uint32_t eline, ecol;
        Func *f = compile_script(buf, bufn, "[repl]", true, err, sizeof(err), &eline, &ecol);
        if (!f) {
            if (strstr(err, "end of input") || strstr(err, "Unterminated template")) continue;
            fprintf(stderr, "Uncaught SyntaxError: %s\n", err);
            bufn = 0;
            continue;
        }
        bufn = 0;
        Value r = run_script(f);
        if (IS_EXC(r)) {
            R.has_exc = false;
            print_uncaught(R.exc);
        } else {
            Str *s = inspect(r, 2, false);
            char *o = str_utf8(s, NULL);
            printf("%s\n", o);
            free(o);
        }
        run_jobs();
        gc_maybe();
    }
    (void)acc;
    free(buf);
    return 0;
}

static void usage(void) {
    printf("usage: js [options] [file.js | -] [arguments]\n"
           "  -e, --eval CODE    run CODE\n"
           "  -p, --print CODE   run CODE and print its value\n"
           "  -c, --check FILE   check the syntax only\n"
           "      --dump FILE    show the compiled bytecode\n"
           "  -v, --version      show the version\n"
           "  -h, --help         this text\n"
           "With no file, js reads a program from stdin, or starts a prompt on a terminal.\n");
}

int main(int argc, char **argv) {
    // the garbage collector scans the C stack from here down
    R.cstack_base = __builtin_frame_address(0);
    setvbuf(stdout, NULL, _IOFBF, 1 << 16);
    const char *eval = NULL, *file = NULL;
    bool print = false, check = false;
    int i = 1;
    for (; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-e") || !strcmp(a, "--eval") || !strcmp(a, "-p") || !strcmp(a, "--print")) {
            if (i + 1 >= argc) {
                fprintf(stderr, "js: %s needs an argument\n", a);
                return 9;
            }
            print = a[1] == 'p' || a[2] == 'p';
            eval = argv[++i];
            i++;
            break;
        } else if (!strcmp(a, "-c") || !strcmp(a, "--check"))
            check = true;
        else if (!strcmp(a, "--dump"))
            R.dump = true;
        else if (!strcmp(a, "-v") || !strcmp(a, "--version")) {
            printf("v%s\n", JS_VERSION);
            return 0;
        } else if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            usage();
            return 0;
        } else if (!strcmp(a, "--")) {
            i++;
            break;
        } else if (a[0] == '-' && a[1]) {
            fprintf(stderr, "js: unknown option %s\n", a);
            return 9;
        } else
            break;
    }
    if (!eval && i < argc) file = argv[i++];
    // process.argv: [js, script, args...]
    int pargc = 0;
    char **pargv = xmalloc((argc + 3) * sizeof(char *));
    pargv[pargc++] = argv[0];
    if (file) pargv[pargc++] = (char *)file;
    for (; i < argc; i++) pargv[pargc++] = argv[i];
    init_runtime(pargc, pargv);

    if (eval) {
        set_main_module("[eval]");
        Func *f = compile_or_report(eval, strlen(eval), "[eval]", print);
        if (!f) return 1;
        if (!print) {
            int code = run_program(f);
            fflush(stdout);
            return code;
        }
        Value r = run_script(f);
        if (IS_EXC(r)) {
            R.has_exc = false;
            print_uncaught(R.exc);
            return 1;
        }
        if (r.tag == T_STR) write_out(stdout, r.s, true);
        else write_out(stdout, inspect(r, 2, false), true);
        run_event_loop();
        fflush(stdout);
        return 0;
    }
    if (!file && isatty(0)) return repl();
    if (!file) file = "-";
    size_t n;
    char *src = read_file(file, &n);
    if (!src) {
        fprintf(stderr, "js: cannot open %s: %s\n", file, strerror(errno));
        return 1;
    }
    strip_hashbang(src, n);
    set_main_module(strcmp(file, "-") ? file : "[stdin]");
    Func *f = compile_or_report(src, n, file, false);
    free(src);
    if (!f) return 1;
    if (check) return 0;
    if (R.dump) {
        dump_func(f, 0);
        return 0;
    }
    int code = run_program(f);
    fflush(stdout);
    fflush(stderr);
    return code;
}
