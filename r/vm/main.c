// Program entry: Rscript file.R, R -e expr, and the interactive R prompt.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "r.h"

Obj *cmd_args;
const char *prog_name = "R";
Obj *R_Srcfile;

Ctx *top_ctx(void);
void set_top_ctx(Ctx *c);
void cond_reset(void);
int has_pending_warnings(void);
char *stdin_line(size_t *len);
void prelude_load(void);
int vm_depth_get(void);
void vm_depth_set(int d);

static int script_mode; // errors end the program

// Evaluate each expression of a parsed list at the top level, printing
// visible values. Returns 0, or 1 if an error stopped it.
static int run_exprs(Obj *exprs, Obj *env) {
    protect(exprs);
    Ctx top;
    memset(&top, 0, sizeof top);
    top.kind = CTX_TOP;
    top.prev = NULL;
    Ctx *saved_top = top_ctx();
    Ctx *saved_ctx = ctx_top;
    int64_t i = 0;
    int failed = 0;
    int depth = vm_depth_get();
    top.sp = vm_sp;
    top.ph = protect_height();
    set_top_ctx(&top);
    ctx_top = &top;
    if (setjmp(top.jb)) {
        // an error came back to the top level
        ctx_top = &top;
        cond_reset();
        vm_depth_set(depth);
        in_assign = 0;
        failed = 1;
        if (has_pending_warnings()) { out_err("In addition: "); print_warnings(); }
        out_flush();
        if (script_mode) goto done;
        i++;
    }
    for (; i < LEN(exprs); i++) {
        Obj *e = OBJS(exprs)[i];
        R_Visible = 1;
        Obj *code = compile_expr(e, NULL);
        protect(code);
        Obj *v = eval_code(code, env);
        protect(v);
        if (R_Visible) print_value(v, env);
        unprotect(2);
        print_warnings();
        out_flush();
        gc_maybe();
    }
done:
    set_top_ctx(saved_top);
    ctx_top = saved_ctx;
    unprotect(1);
    return failed;
}

// parse and run text; for -e and files
Obj *eval_toplevel_text(const char *text, const char *filename, int echo) {
    int incomplete = 0;
    Obj *exprs = parse_text(text, filename, &incomplete);
    if (!exprs) {
        out_flush();
        Buf b = {0};
        buf_printf(&b, "Error: %s\n", parse_error_msg);
        out_err(b.s);
        buf_free(&b);
        return NULL;
    }
    return run_exprs(exprs, R_Global) ? NULL : R_Nil;
}

static int repl(void) {
    Buf src = {0};
    for (;;) {
        out_str(src.n ? "+ " : "> ");
        out_flush();
        size_t len;
        char *line = stdin_line(&len);
        if (!line) { out_str("\n"); break; }
        if (!R_Interactive) { out_str(line); out_str("\n"); } // R echoes piped input
        buf_add(&src, line, len);
        buf_add(&src, "\n", 1);
        free(line);
        int incomplete = 0;
        Obj *exprs = parse_text(src.s, "<stdin>", &incomplete);
        if (!exprs) {
            if (incomplete) continue;
            Buf b = {0};
            buf_printf(&b, "Error: %s\n", parse_error_msg);
            out_err(b.s);
            buf_free(&b);
            src.n = 0;
            if (script_mode) { buf_free(&src); return 1; }
            continue;
        }
        src.n = 0;
        if (run_exprs(exprs, R_Global) && script_mode) { buf_free(&src); return 1; }
    }
    buf_free(&src);
    return 0;
}

static void usage(void) {
    out_str("Usage: Rscript [options] file [args]\n"
            "   or: Rscript -e expr [-e expr2 ...] [args]\n"
            "   or: R [--vanilla] [-q] [-e expr] [-f file]\n");
    out_flush();
}

int r_main(int argc, char **argv) {
    const char *base = strrchr(argv[0], '/');
    base = base ? base + 1 : argv[0];
    int is_rscript = strstr(base, "Rscript") != NULL;
    prog_name = is_rscript ? "Rscript" : "R";

    mem_init();
    builtins_init();
    vm_init();
    arith_init();
    cond_builtins_init();
    str_init();
    stats_init();
    cond_init();
    prelude_load();

    // collect -e expressions and the file
    Buf exprs = {0};
    const char *file = NULL;
    int quiet = 0, nexpr = 0;
    int i = 1;
    for (; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-e") && i + 1 < argc) {
            buf_puts(&exprs, argv[++i]);
            buf_puts(&exprs, "\n");
            nexpr++;
        } else if (!strcmp(a, "-f") && i + 1 < argc) file = argv[++i];
        else if (!strncmp(a, "--file=", 7)) file = a + 7;
        else if (!strcmp(a, "-q") || !strcmp(a, "--quiet") || !strcmp(a, "--silent") || !strcmp(a, "--vanilla") ||
                 !strcmp(a, "--no-save") || !strcmp(a, "--slave") || !strcmp(a, "--no-echo") || !strcmp(a, "--default-packages=") ||
                 !strncmp(a, "--default-packages", 18) || !strcmp(a, "--verbose"))
            quiet = 1;
        else if (!strcmp(a, "--version")) {
            out_str("R scripting front-end version 4.3.3 (exs)\n");
            out_flush();
            return 0;
        } else if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            usage();
            return 0;
        } else if (!strcmp(a, "--args")) { i++; break; }
        else if (a[0] == '-' && a[1]) continue;
        else if (!file && !nexpr) { file = a; i++; break; }
        else break;
    }
    // commandArgs(): program, options, --args, the rest
    Obj *ca = alloc_vec(T_STR, argc + 1);
    protect(ca);
    int k = 0;
    OBJS(ca)[k++] = mk_char(argv[0]);
    for (int j = 1; j < i && j < argc; j++) OBJS(ca)[k++] = mk_char(argv[j]);
    OBJS(ca)[k++] = mk_char("--args");
    for (int j = i; j < argc; j++) OBJS(ca)[k++] = mk_char(argv[j]);
    vec_setlen(ca, k);
    cmd_args = ca;
    extern void gc_root(Obj **);
    gc_root(&cmd_args);
    unprotect(1);

    int status = 0;
    if (nexpr || file) {
        script_mode = 1;
        R_Interactive = 0;
        char *text;
        size_t len;
        const char *name;
        if (nexpr) { text = exprs.s; name = "<text>"; }
        else {
            text = read_file(file, &len);
            name = file;
            if (!text) {
                Buf b = {0};
                buf_printf(&b, "Fatal error: cannot open file '%s': No such file or directory\n", file);
                out_err(b.s);
                buf_free(&b);
                return 2;
            }
        }
        if (!eval_toplevel_text(text, name, 0)) {
            out_flush();
            out_err("Execution halted\n");
            status = 1;
        }
        if (!nexpr) free(text);
    } else {
        R_Interactive = isatty(0);
        if (!quiet && R_Interactive) {
            out_str("\nR for exs, version 4.3.3 compatible\n"
                    "A bytecode compiler and VM written for exs.\n"
                    "Type 'q()' to quit.\n\n");
        }
        script_mode = !R_Interactive; // piped input stops at the first error, as in R
        if (repl()) {
            out_flush();
            out_err("Execution halted\n");
            status = 1;
        }
    }
    buf_free(&exprs);
    out_flush();
    return status;
}

#ifndef R_NO_MAIN
int main(int argc, char **argv) { return r_main(argc, argv); }
#endif
