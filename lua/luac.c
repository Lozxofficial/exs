// exs Lua: `luac`, the Lua compiler. Compiles Lua source to a bytecode file that `lua` runs
// directly (and loads faster, without the source).
//
//   luac [-l] [-o out] [-p] [-s] [-v] file.lua
#include "lua.h"

#include <stdlib.h>
#include <string.h>

static void writer(const void *p, size_t n, void *ud) {
    if (fwrite(p, 1, n, (FILE *)ud) != n) {
        perror("luac: write");
        exit(1);
    }
}

static void usage(const char *msg) {
    if (msg) fprintf(stderr, "luac: %s\n", msg);
    fprintf(stderr,
            "usage: luac [options] [filename]\n"
            "Available options are:\n"
            "  -l       list (use -l -l for full listing)\n"
            "  -o name  output to file 'name' (default is \"luac.out\")\n"
            "  -p       parse only\n"
            "  -s       strip debug information\n"
            "  -v       show version information\n"
            "  --       stop handling options\n"
            "  -        stop handling options and process stdin\n");
    exit(1);
}

int main(int argc, char **argv) {
    const char *out = "luac.out";
    int list = 0, parse_only = 0, strip = 0, i;
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] != '-' || strcmp(a, "-") == 0) break;
        if (strcmp(a, "--") == 0) {
            i++;
            break;
        }
        if (strcmp(a, "-l") == 0) list++;
        else if (strcmp(a, "-o") == 0) {
            if (++i >= argc || argv[i][0] == 0 || (argv[i][0] == '-' && argv[i][1])) usage("'-o' needs argument");
            out = argv[i];
        } else if (strcmp(a, "-p") == 0) parse_only = 1;
        else if (strcmp(a, "-s") == 0) strip = 1;
        else if (strcmp(a, "-v") == 0) {
            printf("%s  Copyright (C) the exs authors; a from-scratch Lua compiler for exs\n", LUA_RELEASE);
            if (i == argc - 1) return 0;
        } else {
            char msg[128];
            snprintf(msg, sizeof msg, "unrecognized option '%s'", a);
            usage(msg);
        }
    }
    if (i >= argc) {
        if (list) i = argc; // like luac -l with no file: nothing to do
        else usage("no input files given");
        return 0;
    }
    if (argc - i > 1) usage("give one source file (exs luac compiles one file at a time)");
    const char *path = strcmp(argv[i], "-") == 0 ? NULL : argv[i];
    lua_State *L = state_new();
    ErrJmp top;
    top.prev = NULL;
    L->errjmp = &top;
    if (setjmp(top.b) != 0) {
        Value *v = &S(L->top - 1);
        fprintf(stderr, "luac: %s\n", v->t == T_STR ? strv(v)->s : "error");
        return 1;
    }
    open_libs(L);
    int st = load_file(L, path, "bt");
    if (st != ST_OK) {
        Value *v = &S(L->top - 1);
        fprintf(stderr, "luac: %s\n", v->t == T_STR ? strv(v)->s : "error");
        return 1;
    }
    Proto *p = lclv(&S(L->top - 1))->p;
    if (list) proto_list(p, stdout, list > 1);
    if (!parse_only) {
        FILE *f = strcmp(out, "-") == 0 ? stdout : fopen(out, "wb");
        if (!f) {
            fprintf(stderr, "luac: cannot open %s\n", out);
            return 1;
        }
        lua_dump(L, p, strip, writer, f);
        if (f != stdout && fclose(f) != 0) {
            fprintf(stderr, "luac: cannot write %s\n", out);
            return 1;
        }
    }
    fflush(stdout);
    state_free(L);
    return 0;
}
