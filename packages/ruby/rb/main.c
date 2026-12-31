// The ruby command: options, the prelude, running a script, and a small REPL.
#include "ruby.h"

extern char *c_stack_top;
extern VALUE errinfo;

static VALUE main_to_s(VALUE self, int argc, VALUE *argv, VALUE blk) {
    (void)self, (void)argc, (void)argv, (void)blk;
    return str_cstr("main");
}

static const char *lib_dir(void) {
    const char *d = getenv("EXS_RUBY_LIB");
    return d && *d ? d : "/usr/lib/ruby";
}

// Prints an uncaught exception; returns the exit status it means.
static int handle_exit(void) {
    if (unw.kind == U_NONE) return 0;
    if (unw.kind == U_RAISE) {
        VALUE e = unw.val;
        unw.kind = U_NONE;
        if (obj_is_kind_of(e, cSystemExit)) {
            VALUE st = ivar_get(e, intern("@status"));
            return FIXNUM_P(st) ? (int)FIX2LONG(st) : 0;
        }
        error_print(e);
        return 1;
    }
    if (unw.kind == U_THROW) {
        VALUE s = obj_inspect(unw.ttag);
        unw.kind = U_NONE;
        flush_stdout();
        fprintf(stderr, "ruby: uncaught throw %s (UncaughtThrowError)\n", s == Qundef ? "?" : str_cz(s));
        return 1;
    }
    int k = unw.kind;
    unw.kind = U_NONE;
    flush_stdout();
    fprintf(stderr, "ruby: unexpected %s (LocalJumpError)\n", k == U_BREAK ? "break" : k == U_NEXT ? "next" : "return");
    return 1;
}

static int finish(int status) {
    unw.kind = U_NONE;
    run_at_exit();
    if (unw.kind != U_NONE) {
        int s = handle_exit();
        if (s) status = s;
    }
    flush_stdout();
    fflush(stderr);
    return status;
}

static char *read_all(FILE *fp, long *len) {
    long cap = 4096, n = 0;
    char *buf = malloc(cap);
    size_t r;
    while ((r = fread(buf + n, 1, cap - n, fp)) > 0) {
        n += r;
        if (n == cap) buf = realloc(buf, cap *= 2);
    }
    *len = n;
    return buf;
}

static int run_source(const char *src, long len, const char *file) {
    VALUE err;
    Iseq *is = compile_program(src, len, file, 1, &err);
    if (!is) {
        flush_stdout();
        fprintf(stderr, "%s\n", STRING_P(err) ? str_cz(err) : "syntax error");
        return 1;
    }
    VALUE v = vm_run_iseq(is, main_obj, top_cref);
    if (v == Qundef) return handle_exit();
    return 0;
}

// --- the REPL (irb-like): one statement at a time; locals live in globals-backed binding ---
static bool incomplete(VALUE err) {
    if (!STRING_P(err)) return false;
    const char *m = str_cz(err);
    return strstr(m, "end-of-input") || strstr(m, "unterminated") || strstr(m, "expecting 'end'") ||
           strstr(m, "unexpected end");
}

static int repl(void) {
    printf("exs-ruby %s (Ruby %s compatible). Type exit to leave.\n", EXS_RUBY_VERSION, RUBY_VERSION);
    VALUE buf = str_new("", 0);
    gc_register(&buf);
    char *line = 0;
    size_t cap = 0;
    int n = 1;
    for (;;) {
        printf(RSTR(buf)->len ? "irb(main):%03d* " : "irb(main):%03d> ", n);
        fflush(stdout);
        ssize_t got = getline(&line, &cap, stdin);
        if (got <= 0) {
            printf("\n");
            break;
        }
        str_cat(buf, line, got);
        const char *t = str_cz(buf);
        while (*t == ' ' || *t == '\t') t++;
        if (!strcmp(t, "exit\n") || !strcmp(t, "quit\n")) break;
        VALUE err;
        Iseq *is = compile_program(RSTR(buf)->ptr, RSTR(buf)->len, "(irb)", n, &err);
        if (!is && incomplete(err)) {
            n++;
            continue;
        }
        n++;
        RSTR(buf)->len = 0;
        if (!is) {
            fprintf(stderr, "%s\n", STRING_P(err) ? str_cz(err) : "syntax error");
            continue;
        }
        VALUE v = vm_run_iseq(is, main_obj, top_cref);
        if (v == Qundef) {
            if (unw.kind == U_RAISE && obj_is_kind_of(unw.val, cSystemExit)) break;
            handle_exit();
            continue;
        }
        VALUE s = obj_inspect(v);
        if (s == Qundef) {
            handle_exit();
            continue;
        }
        printf("=> %s\n", str_cz(s));
    }
    free(line);
    return 0;
}

static void usage(void) {
    printf("Usage: ruby [options] [file] [arguments]\n"
           "  -e 'code'      run code (may be given more than once)\n"
           "  -c             check syntax only\n"
           "  -I dir         add dir to $LOAD_PATH\n"
           "  -r lib         require lib before running\n"
           "  --dump         print the bytecode instead of running\n"
           "  -v, --version  print the version\n"
           "  -h, --help     show this help\n"
           "With no file, reads the program from standard input, or starts\n"
           "an interactive session when standard input is a terminal.\n");
}

static int ruby_main(int argc, char **argv);

int main(int argc, char **argv) {
    // the stack top is taken here, so all of ruby_main's locals are scanned
    char here;
    c_stack_top = &here;
    gc_init(&here);
    return ruby_main(argc, argv);
}

static int __attribute__((noinline)) ruby_main(int argc, char **argv) {
    gc_disabled++;
    ids_init();
    vm_init();
    init_object();
    init_exceptions();
    init_numeric();
    init_string();
    init_array();
    init_hash();
    init_regexp();
    init_core();
    init_io();
    main_obj = rb_obj_alloc(cObject);
    defs(main_obj, "to_s", main_to_s, 0, 0);
    defs(main_obj, "inspect", main_to_s, 0, 0);
    top_cref = xcalloc(1, sizeof(CRef));
    top_cref->klass = cObject;
    top_cref->visi = VIS_PRIVATE;

    VALUE load_path = ary_new();
    set_gvar_c("$LOAD_PATH", load_path);
    set_gvar_c("$:", load_path);
    set_gvar_c("$,", Qnil);
    set_gvar_c("$/", str_cstr("\n"));

    VALUE code = Qnil;
    VALUE requires = ary_new();
    const char *file = 0;
    bool check = false;
    int i = 1;
    for (; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] != '-' || !a[1]) break;
        if (!strcmp(a, "--")) {
            i++;
            break;
        }
        if (!strcmp(a, "-e") && i + 1 < argc) {
            if (code == Qnil) code = str_new("", 0);
            else str_cats(code, "\n");
            str_cats(code, argv[++i]);
        } else if (!strcmp(a, "-I") && i + 1 < argc) ary_push(load_path, str_cstr(argv[++i]));
        else if (!strncmp(a, "-I", 2)) ary_push(load_path, str_cstr(a + 2));
        else if (!strcmp(a, "-r") && i + 1 < argc) ary_push(requires, str_cstr(argv[++i]));
        else if (!strncmp(a, "-r", 2)) ary_push(requires, str_cstr(a + 2));
        else if (!strcmp(a, "-c")) check = true;
        else if (!strcmp(a, "--dump") || !strcmp(a, "--dump=insns")) vm_dump = true;
        else if (!strcmp(a, "-v") || !strcmp(a, "--version")) {
            printf("ruby %s (exs-ruby %s) [x86_64-exs]\n", RUBY_VERSION, EXS_RUBY_VERSION);
            if (!strcmp(a, "--version")) return 0;
            if (i + 1 >= argc && code == Qnil) return 0;
        } else if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            usage();
            return 0;
        } else if (!strcmp(a, "-w") || !strcmp(a, "-W") || !strncmp(a, "-W", 2) || !strcmp(a, "--disable-gems") ||
                   !strncmp(a, "--enable", 8) || !strncmp(a, "--disable", 9)) {
        } else {
            fprintf(stderr, "ruby: invalid option %s  (-h will show valid options) (RuntimeError)\n", a);
            return 1;
        }
    }
    ary_push(load_path, str_cstr(lib_dir()));
    if (code == Qnil && i < argc) file = argv[i++];
    VALUE av = ary_new();
    for (; i < argc; i++) ary_push(av, str_cstr(argv[i]));
    g_argv = av;
    defconst(cObject, "ARGV", av);
    const char *prog = file ? file : code != Qnil ? "-e" : "-";
    set_gvar_c("$0", str_cstr(prog));
    set_gvar_c("$PROGRAM_NAME", str_cstr(prog));
    gc_disabled--;

    // the prelude: the parts of the library written in Ruby
    char pre[1024];
    snprintf(pre, sizeof pre, "%s/prelude.rb", lib_dir());
    bool dump = vm_dump;
    vm_dump = false;
    if (load_file(pre, false) == Qundef) {
        fprintf(stderr, "ruby: failed to load %s\n", pre);
        return finish(handle_exit() ? 1 : 1);
    }
    vm_dump = dump;
    for (long r = 0; r < RARY(requires)->len; r++)
        if (funcall(main_obj, intern("require"), 1, RARY(requires)->ptr[r]) == Qundef) return finish(handle_exit());

    long len;
    char *src;
    if (code != Qnil) {
        src = malloc(RSTR(code)->len + 1);
        memcpy(src, RSTR(code)->ptr, RSTR(code)->len + 1);
        len = RSTR(code)->len;
    } else if (file) {
        FILE *fp = fopen(file, "r");
        if (!fp) {
            fprintf(stderr, "ruby: %s -- %s (LoadError)\n", strerror(errno), file);
            return 1;
        }
        src = read_all(fp, &len);
        fclose(fp);
    } else if (isatty(0) && !check && !vm_dump) {
        return finish(repl());
    } else {
        src = read_all(stdin, &len);
    }
    if (check) {
        VALUE err;
        Iseq *is = compile_program(src, len, prog, 1, &err);
        if (!is) {
            fprintf(stderr, "%s\n", STRING_P(err) ? str_cz(err) : "syntax error");
            return 1;
        }
        printf("Syntax OK\n");
        return 0;
    }
    int status = run_source(src, len, prog);
    return finish(status);
}
