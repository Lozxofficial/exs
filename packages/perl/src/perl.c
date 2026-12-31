// perl: runs Perl 5 programs on exs. The program is compiled to bytecode,
// which a virtual machine then runs; the parts live in ../vm (see perl.h).
//
//   perl script.pl args...      run a file
//   perl -e 'code' args...      run code from the command line
//   perl -c script.pl           check the syntax only
//   perl -D script.pl           print the bytecode, then run
//   perl -n / -p / -l / -a -F   loop over input lines, like Perl's
//   perl -I dir, -M Module      add to @INC, use a module
//   perl -v                     version

#include "../vm/perl.h"
#include "../vm/core.c"
#include "../vm/lex.c"
#include "../vm/parse.c"
#include "../vm/regex.c"
#include "../vm/compile.c"
#include "../vm/run.c"
#include "../vm/text.c"
#include "../vm/io.c"
#include "../vm/builtins.c"
#include "../vm/modules.c"

extern char **environ;

static Proto *compile_source(const char *src, size_t len, const char *file, const char *pkg, bool want_value, FuncState *outer, Lexer *out_lexer) {
    Parser P;
    memset(&P, 0, sizeof P);
    P.L.src = src;
    P.L.len = len;
    P.L.line = 1;
    P.L.file = file;
    P.pkg = intern(pkg);
    P.file = file;
    const char *saved = cur_file;
    cur_file = file;
    Node *prog = parse_program(&P);
    // syntax trees stay: compiled code points into their strings
    static Node **trees;
    static size_t ntrees;
    trees = xrealloc(trees, (ntrees + 1) * sizeof(Node *));
    trees[ntrees++] = prog;
    cur_file = file;
    Proto *p = outer ? compile_sub(outer, prog, "(eval)", P.pkg, true, 1) : compile_program(prog, intern(pkg), want_value);
    cur_file = saved;
    setup_data_handle(&P.L, P.pkg);
    if (out_lexer) *out_lexer = P.L;
    return p;
}

static void set_std(GV *g, FILE *f, bool out) {
    IO *io = gv_io(g);
    io->f = f;
    io->out = out;
    io->in = !out;
    io->is_std = true;
}

static void init(int argc, char **argv, int first_arg, const char *script) {
    sv_yes = sv_pv("1");
    sv_yes->iv = 1;
    sv_yes->f |= F_IOK | F_RO;
    sv_no = sv_pvn("", 0);
    sv_no->iv = 0;
    sv_no->f |= F_IOK | F_RO;
    sv_undef_ro = sv_new();
    sv_undef_ro->f |= F_RO;
    errgv = gv_fetchs("main::@");
    sv_set_pvn(errsv, "", 0);
    gv_stdin = gv_fetchs("main::STDIN");
    gv_stdout = gv_fetchs("main::STDOUT");
    gv_stderr = gv_fetchs("main::STDERR");
    gv_argv_fh = gv_fetchs("main::ARGV");
    set_std(gv_stdin, stdin, false);
    set_std(gv_stdout, stdout, true);
    set_std(gv_stderr, stderr, true);
    selected_out = gv_stdout->io;
    HV *env = global_hv("main::ENV");
    for (char **e = environ; e && *e; e++) {
        const char *eq = strchr(*e, '=');
        if (!eq) continue;
        hv_store(env, *e, eq - *e, sv_pv(eq + 1));
    }
    AV *av = global_av("main::ARGV");
    for (int i = first_arg; i < argc; i++) av_push(av, sv_pv(argv[i]));
    AV *inc_av = global_av("main::INC");
    const char *home = getenv("PERL5LIB");
    if (home && *home) {
        char *c = xstrdup(home);
        for (char *t = strtok(c, ":"); t; t = strtok(NULL, ":")) av_push(inc_av, sv_pv(t));
        free(c);
    }
    av_push(inc_av, sv_pv("/usr/lib/perl5"));
    av_push(inc_av, sv_pv("/lib/perl5"));
    av_push(inc_av, sv_pv("."));
    sv_set_pv(global_sv("main::0"), script);
    sv_set_iv(global_sv("main::$"), getpid());
    sv_set_pv(global_sv("main::/"), "\n");
    sv_set_pv(global_sv("main::\""), " ");
    sv_set_pv(global_sv("main::;"), "\034");
    sv_set_iv(global_sv("main::^T"), (int64_t)time(NULL));
    sv_set_pv(global_sv("main::^O"), "exs");
    sv_set_pv(global_sv("main::^X"), "perl");
    sv_set_nv(global_sv("main::]"), PERL_VERSION_NUM);
    sv_set_pv(global_sv("main::^V"), "v" PERL_VERSION);
    sv_set_iv(global_sv("main::^W"), 0);
    sv_set_iv(global_sv("main::|"), 0);
    sv_set_iv(global_sv("main::?"), 0);
    set_errno_sv(0);
    register_builtin_modules();
    vm.started = true;
}

static void usage(void) {
    fprintf(stderr, "usage: perl [-c] [-D] [-n|-p] [-l] [-a] [-F pattern] [-i] [-I dir] [-M module] [-e code | file] [args...]\n");
    exit(2);
}

int main(int argc, char **argv) {
    Buf code = {0};
    bool have_e = false, check = false, dump = false, loop_n = false, loop_p = false, opt_l = false, opt_a = false;
    const char *split_pat = NULL;
    char **incdirs = xmalloc((argc + 1) * sizeof(char *));
    int nincdirs = 0;
    Buf pre = {0}; // -M modules
    int i = 1;
    for (; i < argc; i++) {
        char *a = argv[i];
        if (a[0] != '-' || !a[1]) break;
        if (!strcmp(a, "--")) {
            i++;
            break;
        }
        for (int k = 1; a[k]; k++) {
            char c = a[k];
            if (c == 'e' || c == 'E') {
                const char *v = a[k + 1] ? a + k + 1 : (++i < argc ? argv[i] : NULL);
                if (!v) usage();
                buf_adds(&code, v);
                buf_addc(&code, '\n');
                have_e = true;
                break;
            }
            if (c == 'I' || c == 'M' || c == 'm' || c == 'F') {
                const char *v = a[k + 1] ? a + k + 1 : (++i < argc ? argv[i] : NULL);
                if (!v) usage();
                if (c == 'I') incdirs[nincdirs++] = (char *)v;
                else if (c == 'F') {
                    split_pat = v;
                    opt_a = true;
                    loop_n = loop_n || !loop_p;
                } else {
                    const char *eq = strchr(v, '=');
                    bool neg = v[0] == '-';
                    if (neg) v++;
                    if (eq) buf_addf(&pre, "%s %.*s split(/,/, q\001%s\001);", neg ? "no" : "use", (int)(eq - v), v, eq + 1);
                    else buf_addf(&pre, "%s %s%s;", neg ? "no" : "use", v, c == 'm' ? " ()" : "");
                }
                break;
            }
            switch (c) {
            case 'c': check = true; break;
            case 'D': dump = true; break;
            case 'n': loop_n = true; break;
            case 'p': loop_p = true; break;
            case 'l': opt_l = true; break;
            case 'a': opt_a = true; loop_n = loop_n || !loop_p; break;
            case 'w': case 'W': case 'X': case 's': case 'T': case 't': case 'U': case 'S': break;
            case 'i': k = (int)strlen(a) - 1; break; // in-place editing: not supported, ignored
            case 'v':
                printf("\nThis is perl 5, version 36, subversion 0 (v%s) built for x86_64-exs\n"
                       "(a Perl 5 compiler and virtual machine written for exs)\n\n"
                       "Perl may be copied only under the terms of either the Artistic License or the\n"
                       "GNU General Public License.\n\n",
                       PERL_VERSION);
                free(code.p);
                free(incdirs);
                free(pre.p);
                return 0;
            case 'h': usage(); break;
            default:
                fprintf(stderr, "Unrecognized switch: -%c  (-h will show valid options).\n", c);
                free(code.p);
                free(incdirs);
                free(pre.p);
                return 29;
            }
        }
    }
    const char *script = "-e";
    char *src;
    size_t len;
    if (have_e) {
        src = code.p;
        len = code.len;
    } else {
        if (i < argc) script = argv[i++];
        else script = "-";
        if (!strcmp(script, "-")) {
            Buf b = {0};
            char tmp[8192];
            size_t r;
            while ((r = fread(tmp, 1, sizeof tmp, stdin)) > 0) buf_add(&b, tmp, r);
            src = b.p ? b.p : xstrdup("");
            len = b.len;
        } else {
            src = read_file(script, &len);
            if (!src) {
                fprintf(stderr, "Can't open perl script \"%s\": %s\n", script, strerror(errno));
                free(incdirs);
                free(pre.p);
                return 2;
            }
        }
    }
    init(argc, argv, i, script);
    if (nincdirs) {
        AV *inc_av = global_av("main::INC");
        SV **items = xmalloc(nincdirs * sizeof(SV *));
        for (int k = 0; k < nincdirs; k++) items[k] = sv_pv(incdirs[k]);
        av_unshift(inc_av, items, nincdirs);
        free(items);
    }
    free(incdirs);
    // -n / -p wrap the program in a loop over the input lines
    if (loop_n || loop_p || opt_l || pre.len) {
        Buf w = {0};
        if (pre.len) buf_add(&w, pre.p, pre.len);
        if (opt_l) buf_adds(&w, "BEGIN { $\\ = \"\\n\"; } ");
        if (loop_n || loop_p) {
            buf_adds(&w, "LINE: while (defined($_ = readline ARGV)) { ");
            if (opt_l) buf_adds(&w, "chomp; ");
            if (opt_a) {
                if (split_pat) {
                    const char *pp = split_pat;
                    size_t pl = strlen(pp);
                    if (pl >= 2 && (pp[0] == '/' || pp[0] == '"' || pp[0] == '\'') && pp[pl - 1] == pp[0])
                        buf_addf(&w, "our @F = split(/%.*s/, $_, -1); pop @F if @F && $F[-1] eq \"\\n\"; ", (int)pl - 2, pp + 1);
                    else
                        buf_addf(&w, "our @F = split(/%s/, $_, -1); pop @F if @F && $F[-1] eq \"\\n\"; ", pp);
                } else
                    buf_adds(&w, "our @F = split(' ', $_); ");
            }
            buf_add(&w, src, len);
            buf_adds(&w, "\n;}");
            if (loop_p) buf_adds(&w, " continue { die \"-p destination: $!\\n\" unless print $_; }");
            buf_adds(&w, "\n");
        } else
            buf_add(&w, src, len);
        src = w.p;
        len = w.len;
    }
    const char *file = intern(script);
    Lexer L;
    Proto *p = compile_source(src, len, file, "main", false, NULL, &L);
    if (check) {
        fprintf(stderr, "%s syntax OK\n", script);
        return 0;
    }
    if (dump) disassemble(p, 0);
    run_main(p, CTX_VOID);
    perl_exit(0);
    return 0;
}
