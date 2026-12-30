// rustc for exs: the driver.
//
//   rustc [-o OUT] [--emit=ir] [-v] FILE.rs
//
// Compiles FILE.rs and the modules it names into an exs executable. The
// runtime (rt.elf) and the standard library source (prelude.rs) come from
// $EXS_RUST_LIB, <rustc's dir>/../lib/rust, or /usr/lib/rust.
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "rustc.h"

Module *parse_file(const char *path, const char *name, Module *parent, bool mod_rs);
IRFunc *lower_entry(Instance *main_inst, Loc loc);
int entry_func_inst;

static bool exists(const char *p) { return access(p, R_OK) == 0; }

static const char *find_lib(const char *argv0) {
    const char *env = getenv("EXS_RUST_LIB");
    if (env && *env) return env;
    if (strchr(argv0, '/')) {
        char *d = xstrdup(argv0);
        *strrchr(d, '/') = 0;
        const char *c = fmt("%s/../lib/rust", d);
        if (exists(fmt("%s/prelude.rs", c))) return c;
    }
    static const char *dirs[] = {"/usr/lib/rust", "/lib/rust", NULL};
    for (int i = 0; dirs[i]; i++)
        if (exists(fmt("%s/prelude.rs", dirs[i]))) return dirs[i];
    // on $PATH?
    const char *path = getenv("PATH");
    if (path) {
        char *p = xstrdup(path);
        for (char *s = strtok(p, ":"); s; s = strtok(NULL, ":"))
            if (exists(fmt("%s/rustc", s)) && exists(fmt("%s/../lib/rust/prelude.rs", s))) return fmt("%s/../lib/rust", s);
    }
    fatal("cannot find the Rust standard library (prelude.rs); set EXS_RUST_LIB");
}

static void usage(void) {
    fprintf(stderr, "usage: rustc [-o OUTPUT] [--emit=ir] [-v] FILE.rs\n"
                    "Compiles a Rust program for exs.\n");
    exit(1);
}

int main(int argc, char **argv) {
    const char *out = NULL, *in = NULL;
    bool emit_ir = false;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-o") && i + 1 < argc) out = argv[++i];
        else if (!strncmp(a, "-o", 2) && a[2]) out = a + 2;
        else if (!strcmp(a, "--emit=ir")) emit_ir = true;
        else if (!strcmp(a, "-v")) verbose = 1;
        else if (!strcmp(a, "--version") || !strcmp(a, "-V")) {
            printf("rustc 1.0.0-exs (exs Rust compiler)\n");
            return 0;
        } else if (!strcmp(a, "-h") || !strcmp(a, "--help")) usage();
        else if (!strcmp(a, "--edition") || !strcmp(a, "--crate-name") || !strcmp(a, "--crate-type") || !strcmp(a, "-C")) i++;
        else if (!strncmp(a, "--edition=", 10) || !strcmp(a, "-O") || !strncmp(a, "-C", 2) || !strcmp(a, "-g")) {
        } else if (a[0] == '-' && a[1]) {
            fprintf(stderr, "rustc: unknown option %s\n", a);
            usage();
        } else in = a;
    }
    if (!in) usage();
    if (!out) {
        const char *base = strrchr(in, '/') ? strrchr(in, '/') + 1 : in;
        int n = strlen(base);
        if (n > 3 && !strcmp(base + n - 3, ".rs")) n -= 3;
        out = xstrndup(base, n);
        if (!strcmp(out, base)) out = fmt("%s.out", base);
    }
    const char *lib = find_lib(argv[0]);
    std_root = parse_file(fmt("%s/prelude.rs", lib), "std", NULL, true);
    std_root->is_prelude = true;
    crate_root = parse_file(in, "main", NULL, true);
    resolve_crate(std_root);
    resolve_crate(crate_root);
    lookup_cache_on = true;
    Def d;
    if (!lookup_name(crate_root, intern0("main"), 1, &d) || d.kind != DEF_ITEM || d.item->kind != I_FN)
        fatal("`main` function not found in crate `%s`", out);
    FnDecl *mainfn = d.item->fn;
    Callee c = {.fn = mainfn};
    Instance *mi = instance_get(&c, mainfn->loc);
    IRFunc *entry = lower_entry(mi, mainfn->loc);
    for (int i = 0; i < inst_queue.len; i++) {
        Instance *ins = inst_queue.items[i];
        if (ins->kind == INST_FN) infer_instance(ins);
        lower_instance(ins);
    }
    Instance *ei = xmalloc(sizeof(Instance));
    ei->ir = entry;
    ei->key = "__rust_entry";
    ei->idx = instances.len;
    list_push(&instances, ei);
    entry_func_inst = ei->idx;
    if (emit_ir) {
        for (int i = 0; i < instances.len; i++) {
            Instance *ins = instances.items[i];
            if (ins->ir) ir_dump(ins->ir, stdout);
        }
        return 0;
    }
    if (verbose) fprintf(stderr, "rustc: %d functions\n", instances.len);
    emit_program(fmt("%s/rt.elf", lib), out, mi);
    chmod(out, 0755);
    return 0;
}
