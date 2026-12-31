// php: runs PHP 8 scripts on exs. The compiler and VM live in ../vm; this file
// builds them all as one program (the package Makefile builds each src/*.c).
#include "../vm/value.c"
#include "../vm/lexer.c"
#include "../vm/parser.c"
#include "../vm/compiler.c"
#include "../vm/vm.c"
#include "../vm/output.c"
#include "../vm/regex.c"
#include "../vm/lib_core.c"
#include "../vm/lib_str.c"
#include "../vm/lib_arr.c"
#include "../vm/lib_file.c"

#include <pthread.h>

void load_prelude(VM *vm);

static void usage(void) {
    printf("Usage: php [options] [-f] <file> [--] [args...]\n"
           "   php [options] -r <code> [--] [args...]\n"
           "  -f <file>   Parse and execute <file>\n"
           "  -r <code>   Run PHP <code> without using script tags <?..?>\n"
           "  -l          Syntax check only (lint)\n"
           "  -v          Version number\n"
           "  -h          This help\n"
           "With no file, the script is read from standard input.\n");
}

typedef struct {
    int argc;
    char **argv;
    int status;
} Job;

static bool read_file(const char *path, Buf *b) {
    FILE *f = strcmp(path, "-") ? fopen(path, "rb") : stdin;
    if (!f) return false;
    char tmp[8192];
    size_t n;
    while ((n = fread(tmp, 1, sizeof(tmp), f)) > 0) buf_put(b, tmp, n);
    if (f != stdin) fclose(f);
    return true;
}

static int run_php(int argc, char **argv) {
    const char *file = NULL, *code = NULL;
    bool lint = false;
    int i = 1;
    for (; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--")) {
            i++;
            break;
        }
        if (a[0] != '-' || !a[1]) {
            file = a;
            i++;
            break;
        }
        if (!strcmp(a, "-v") || !strcmp(a, "--version")) {
            printf("PHP %s (cli) (exs)\nexs PHP: a PHP 8 compiler and bytecode VM\n", PHP_VERSION_STR);
            return 0;
        }
        if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            usage();
            return 0;
        }
        if (!strcmp(a, "-l")) lint = true;
        else if (!strcmp(a, "-r") && i + 1 < argc) code = argv[++i];
        else if (!strcmp(a, "-f") && i + 1 < argc) {
            file = argv[++i];
            i++;
            break;
        } else if (!strcmp(a, "-n") || !strcmp(a, "-q")) {
        } else {
            fprintf(stderr, "php: unknown option %s\n", a);
            usage();
            return 1;
        }
    }
    if (!code && !file) file = "-";
    Buf src = {0};
    const char *name;
    if (code) {
        buf_puts(&src, "<?php ");
        buf_puts(&src, code);
        name = "Command line code";
    } else {
        if (!read_file(file, &src)) {
            printf("Could not open input file: %s\n", file);
            return 1;
        }
        static char full[4096];
        name = strcmp(file, "-") ? (realpath(file, full) ? full : file) : "Standard input code";
    }
    VM *vm = vm_new();
    load_prelude(vm);
    vm->script = name;
    vm->script_path = str_c(name);
    char *err = NULL;
    Node *prog = parse_program(src.s ? src.s : "", src.len, name, &err);
    if (!prog) {
        printf("%s\n", err);
        if (lint) printf("Errors parsing %s\n", name);
        return 255;
    }
    Func *main_fn = compile_program(vm, prog, name, &err);
    if (!main_fn) {
        printf("%s\n", err);
        return 255;
    }
    if (lint) {
        printf("No syntax errors detected in %s\n", name);
        return 0;
    }
    // $argv and $argc
    Arr *av = arr_new(argc);
    arr_push(av, v_strc(code ? "Standard input code" : file));
    for (int k = i; k < argc; k++) arr_push(av, v_strc(argv[k]));
    int64_t ac = av->count;
    arr_set_cs(vm->globals_extra, "argc", v_int(ac));
    Arr *server = arr_new(8);
    av->rc++;
    arr_set_cs(server, "argv", v_arr(av));
    arr_set_cs(server, "argc", v_int(ac));
    arr_set_cs(server, "SCRIPT_NAME", v_strc(name));
    arr_set_cs(server, "SCRIPT_FILENAME", v_strc(name));
    arr_set_cs(server, "PHP_SELF", v_strc(name));
    arr_set_cs(server, "REQUEST_TIME", v_int((int64_t)time(NULL)));
    arr_set_cs(server, "REQUEST_TIME_FLOAT", v_float((double)time(NULL)));
    const char *home = getenv("HOME");
    if (home) arr_set_cs(server, "HOME", v_strc(home));
    arr_set_cs(vm->globals_extra, "argv", v_arr(av));
    arr_set_cs(vm->globals_extra, "_SERVER", v_arr(server));
    arr_set_cs(vm->globals_extra, "_GET", v_arr(arr_new(0)));
    arr_set_cs(vm->globals_extra, "_POST", v_arr(arr_new(0)));
    arr_set_cs(vm->globals_extra, "_ENV", v_arr(arr_new(0)));
    return vm_run_main(vm, main_fn);
}

static void *job_main(void *p) {
    Job *j = p;
    j->status = run_php(j->argc, j->argv);
    return NULL;
}

int main(int argc, char **argv) {
    // PHP calls nest as C calls in the VM: run on a big stack
    Job j = {argc, argv, 0};
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 64u << 20);
    pthread_t t;
    if (pthread_create(&t, &attr, job_main, &j) != 0) return run_php(argc, argv);
    pthread_join(t, NULL);
    fflush(stdout);
    return j.status;
}
