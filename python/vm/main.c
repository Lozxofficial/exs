// The python command: runs a script, a -c command or a module, shows the
// bytecode (--dis), or reads statements at the >>> prompt.
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "names.h"

static const char *home = "/usr";   // <home>/lib/python holds the library

static void usage(FILE *out) {
    fprintf(out,
            "usage: python [option] [file | -c cmd | -m mod | -] [arg ...]\n"
            "Options:\n"
            "  -c cmd     run the program in cmd\n"
            "  -m mod     run a library module as a script\n"
            "  -i         go to the >>> prompt after running the program\n"
            "  --dis file show the bytecode the compiler makes for file\n"
            "  -V, --version  print the version\n"
            "  -h, --help     print this help\n"
            "With no file, python reads statements at the >>> prompt.\n"
            "PYTHONPATH adds directories to the module search path.\n");
}

static void find_home(const char *argv0) {
    char path[1024];
    if (strchr(argv0, '/')) {
        snprintf(path, sizeof path, "%s", argv0);
    } else {
        const char *p = getenv("PATH");
        path[0] = 0;
        while (p && *p) {
            const char *colon = strchr(p, ':');
            size_t n = colon ? (size_t)(colon - p) : strlen(p);
            snprintf(path, sizeof path, "%.*s/%s", (int)n, p, argv0);
            if (!access(path, X_OK)) break;
            path[0] = 0;
            p = colon ? colon + 1 : 0;
        }
        if (!path[0]) return;
    }
    char *slash = strrchr(path, '/');
    if (!slash) return;
    *slash = 0;
    slash = strrchr(path, '/');
    if (slash && !strcmp(slash, "/bin")) {
        *slash = 0;
        home = strdup(path[0] ? path : "/");
    } else if (!slash && !strcmp(path, "bin")) {
        home = ".";
    }
}

static void path_add(const char *dir) { list_append(vm.path, new_strz(dir)); }

static int is_dir(const char *p) {
    struct stat st;
    return !stat(p, &st) && S_ISDIR(st.st_mode);
}

// SystemExit's code as an exit status (printing a message code)
static int exit_status(Obj *e) {
    Obj *code = LAYOUT(e) == L_INSTANCE ? dict_get_str(((InstanceObj *)e)->dict, "code") : NULL;
    if (vm.exc) vm.exc = NULL;
    if (!code) {
        Obj *a = exc_args(e);
        code = T(a)->n ? T(a)->items[0] : None;
    }
    if (code == None) return 0;
    if (is_int(code)) return (int)I(code)->v;
    Obj *s = str(code);
    fflush(stdout);
    if (s) fprintf(stderr, "%s\n", S(s)->s);
    vm.exc = NULL;
    return 1;
}

// an uncaught exception: print it, give the exit status
static int report(void) {
    Obj *e = vm.exc;
    vm.exc = NULL;
    fflush(stdout);
    if (isinstance(e, SystemExit)) return exit_status(e);
    print_exception(e);
    vm.exc = NULL;
    vm.tb = NULL;
    vm.nexc = 0;
    return 1;
}

static Obj *main_module(const char *file) {
    Obj *m = new_module(intern("__main__"));
    Obj *d = ((ModuleObj *)m)->dict;
    dict_set(d, N(__builtins__), vm.builtins);
    if (file) dict_set_str(d, "__file__", new_strz(file));
    dict_set_str(d, "__package__", None);
    dict_set(vm.modules, intern("__main__"), m);
    return d;
}

// --- the >>> prompt ---

// is the text so far still open (a block, brackets, a triple-quoted string, a backslash)?
static int needs_more(const char *src, int *block) {
    int depth = 0;
    char quote = 0;
    int triple = 0;
    const char *last = NULL;   // the last character outside strings and comments
    for (const char *p = src; *p; p++) {
        if (quote) {
            if (*p == '\\' && p[1]) {
                p++;
                continue;
            }
            if (triple && *p == quote && p[1] == quote && p[2] == quote) {
                quote = 0;
                p += 2;
            } else if (!triple && *p == quote) quote = 0;
            else if (!triple && *p == '\n') quote = 0;
            continue;
        }
        if (*p == '#') {
            while (*p && *p != '\n') p++;
            if (!*p) break;
            continue;
        }
        if (*p == '\'' || *p == '"') {
            quote = *p;
            triple = p[1] == *p && p[2] == *p;
            if (triple) p += 2;
            last = p;
            continue;
        }
        if (*p == '(' || *p == '[' || *p == '{') depth++;
        if ((*p == ')' || *p == ']' || *p == '}') && depth > 0) depth--;
        if (*p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') last = p;
    }
    if (quote && triple) return 1;
    if (depth > 0) return 1;
    if (last && *last == '\\') return 1;
    if (last && *last == ':') *block = 1;
    if (*block) {
        // a block ends at an empty line
        size_t n = strlen(src);
        return !(n >= 2 && src[n - 1] == '\n' && src[n - 2] == '\n');
    }
    return 0;
}

static char *read_line(const char *prompt) {
    fputs(prompt, stdout);
    fflush(stdout);
    Buf b = {0};
    int c, got = 0;
    while ((c = fgetc(stdin)) != EOF) {
        got = 1;
        buf_addc(&b, (char)c);
        if (c == '\n') break;
    }
    if (!got) {
        buf_free(&b);
        return NULL;
    }
    buf_addc(&b, 0);
    return b.s;
}

static void repl(Obj *globals) {
    if (isatty(0))
        printf("Python %s (exs Python) on exs\nType \"help\", \"copyright\", \"credits\" or \"license\" for more information.\n", PY_VERSION);
    while (1) {
        Buf src = {0};
        int block = 0;
        char *line = read_line(">>> ");
        if (!line) {
            if (isatty(0)) printf("\n");
            break;
        }
        buf_adds(&src, line);
        free(line);
        while (1) {
            buf_addc(&src, 0);
            src.len--;
            if (!needs_more(src.s, &block)) break;
            line = read_line("... ");
            if (!line) break;
            buf_adds(&src, line);
            free(line);
        }
        buf_addc(&src, 0);
        int blank = 1;
        for (char *p = src.s; *p; p++)
            if (*p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') blank = 0;
        if (!blank) {
            Obj *r = exec_source(src.s, "<stdin>", globals, globals, MODE_SINGLE);
            if (!r) {
                if (isinstance(vm.exc, SystemExit)) {
                    int code = exit_status(vm.exc);
                    vm.exc = NULL;
                    buf_free(&src);
                    fflush(stdout);
                    exit(code);
                }
                report();
            }
            fflush(stdout);
        }
        buf_free(&src);
    }
}

// --- start ---

typedef struct { int argc; char **argv; int status; } Args;

static int run_main(int argc, char **argv) {
    vm.maxdepth = 1000;
    vm.builtins = new_dict();
    vm.modules = new_dict();
    vm.path = new_list(0);
    vm.argv = new_list(0);
    names_init();
    types_init();
    exceptions_init();
    builtins_init();
    find_home(argv[0]);
    const char *ph = getenv("PYTHONHOME");
    if (ph && *ph) home = ph;
    vm.home = home;

    const char *cmd = NULL, *mod = NULL, *file = NULL;
    int dis = 0, inspect = 0, i = 1;
    for (; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-c") && i + 1 < argc) {
            cmd = argv[++i];
            i++;
            break;
        }
        if (!strcmp(a, "-m") && i + 1 < argc) {
            mod = argv[++i];
            i++;
            break;
        }
        if (!strcmp(a, "--dis")) dis = 1;
        else if (!strcmp(a, "-i")) inspect = 1;
        else if (!strcmp(a, "-u") || !strcmp(a, "-B") || !strcmp(a, "-E") || !strcmp(a, "-s") || !strcmp(a, "-I") || !strcmp(a, "-O")) continue;
        else if (!strcmp(a, "-V") || !strcmp(a, "--version")) {
            printf("Python %s (exs Python)\n", PY_VERSION);
            return 0;
        } else if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            usage(stdout);
            return 0;
        } else if (!strcmp(a, "-")) {
            i++;
            break;
        } else if (a[0] == '-' && a[1]) {
            fprintf(stderr, "Unknown option: %s\n", a);
            usage(stderr);
            return 2;
        } else {
            file = a;
            i++;
            break;
        }
    }

    // sys.argv and sys.path
    list_append(vm.argv, new_strz(cmd ? "-c" : mod ? mod : file ? file : ""));
    for (int k = i; k < argc; k++) list_append(vm.argv, new_strz(argv[k]));
    // like CPython: the script is known by its absolute path (tracebacks, __file__)
    static char absfile[4096];
    if (file && strcmp(file, "-") && file[0] != '/' && realpath(file, absfile)) file = absfile;
    if (file) {
        char *d = strdup(file);
        char *slash = strrchr(d, '/');
        if (slash) *slash = 0;
        path_add(slash ? (d[0] ? d : "/") : "");
        free(d);
    } else path_add("");
    const char *pp = getenv("PYTHONPATH");
    if (pp && *pp) {
        char *s = strdup(pp), *save = NULL;
        for (char *t = strtok_r(s, ":", &save); t; t = strtok_r(NULL, ":", &save)) path_add(t);
        free(s);
    }
    char lib[1100];
    snprintf(lib, sizeof lib, "%s/lib/python", home);
    if (is_dir(lib)) path_add(lib);
    // a build tree: python/lib next to the binary's directory
    snprintf(lib, sizeof lib, "%s/../python/lib", home);
    if (!is_dir(lib)) snprintf(lib, sizeof lib, "%s/../../python/lib", home); // build/host/python
    if (!is_dir(lib)) snprintf(lib, sizeof lib, "%s/python/lib", home);
    if (is_dir(lib)) path_add(lib);
    modules_init();

    if (dis) {
        if (!file) {
            fprintf(stderr, "python: --dis needs a file\n");
            return 2;
        }
        extern char *read_file(const char *path, int64_t *len);
        char *src = read_file(file, NULL);
        if (!src) {
            fprintf(stderr, "python: can't open file '%s': No such file or directory\n", file);
            return 2;
        }
        gc_paused++;
        Code *c = compile_source(src, file, MODE_EXEC);
        gc_paused--;
        if (!c) return report();
        disassemble(c, stdout);
        return 0;
    }

    Obj *g = main_module(file);
    int status = 0;
    if (cmd) {
        if (!exec_source(cmd, "<string>", g, g, MODE_EXEC)) status = report();
    } else if (mod) {
        Obj *runpy = import_module(intern(mod), NULL, tuple_pack(1, intern("*")), 0);
        // run it again as __main__: find its file
        if (!runpy) status = report();
        else {
            Obj *f = dict_get_str(((ModuleObj *)runpy)->dict, "__file__");
            if (!f) {
                fprintf(stderr, "python: No code object available for %s\n", mod);
                status = 1;
            } else {
                dict_set_str(g, "__file__", f);
                if (!run_file(S(f)->s, g)) status = report();
            }
        }
    } else if (file) {
        struct stat st;
        if (stat(file, &st)) {
            fprintf(stderr, "python: can't open file '%s': [Errno 2] No such file or directory\n", file);
            return 2;
        }
        if (!run_file(file, g)) status = report();
    } else {
        if (isatty(0)) repl(g);
        else {
            // a program on standard input
            Buf b = {0};
            char tmp[4096];
            size_t n;
            while ((n = fread(tmp, 1, sizeof tmp, stdin)) > 0) buf_add(&b, tmp, n);
            buf_addc(&b, 0);
            if (!exec_source(b.s, "<stdin>", g, g, MODE_EXEC)) status = report();
            buf_free(&b);
        }
    }
    if (inspect && (cmd || file)) repl(g);
    // flush sys.stdout if a program replaced it with something that buffers
    fflush(stdout);
    fflush(stderr);
    return status;
}

static void *thread_main(void *p) {
    Args *a = p;
    int base;
    gc_init(&base);
    a->status = run_main(a->argc, a->argv);
    return NULL;
}

int main(int argc, char **argv) {
    // the interpreter recurses on the C stack for every Python call; the
    // main thread's stack is small on exs, so run in a thread with a big one
    Args a = {argc, argv, 0};
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 64u << 20);
    pthread_t t;
    if (pthread_create(&t, &attr, thread_main, &a)) {
        thread_main(&a);
        return a.status;
    }
    pthread_join(t, NULL);
    fflush(stdout);
    return a.status;
}
