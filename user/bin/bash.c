// bash: a Bash-compatible shell for exs, written from scratch.
//
// exs's own /bin/sh is a small interactive shell. This is a separate program
// for running Bash scripts (#!/bin/bash) and for people who want Bash at the
// prompt. It reads the same language as GNU Bash 5:
//
//   if/elif/else, while, until, for (both forms), select-free case with ;; ;&
//   ;;&, { } and ( ) groups, functions (f() and `function f`), [[ ]] with
//   pattern and =~ regex matching, (( )) arithmetic, pipelines with ! and |&,
//   && ||, & background jobs and wait.
//   Expansions: brace {a,b} {1..9..2}, tilde, $var ${var} and every ${var op}
//   form (:- := :+ :? # ## % %% / // /# /% :off:len ^ ^^ , ,, @Q @U @L @E),
//   ${#var}, ${!var}, ${!prefix*}, indexed and associative arrays, $(...) and
//   backquotes, $((...)), word splitting on IFS, globbing (* ? [...]), quote
//   removal, $'...' strings.
//   Redirections: < > >> >| <> &> &>> n>&m n<&m n>&- << <<- <<< .
//   Builtins: : . [ alias break builtin cd command continue declare dirs echo
//   eval exec exit export false getopts hash help history let local mapfile
//   popd printf pushd pwd read readarray readonly return set shift shopt
//   source test trap true type typeset umask unalias unset wait.
//   set -e -u -x -n -f -o pipefail -o noglob, and $RANDOM $SECONDS $LINENO
//   $BASH_REMATCH $PIPESTATUS $FUNCNAME $BASH_SOURCE $PPID $UID ...
//
// Not here: job control (fg/bg/jobs), process substitution <(...),
// coprocesses, extglob, select, and the history ! expansion.
//
// Usage: bash [-ceuxnfil] [-o option] [--norc] [-c command [name [args]] |
//        script [args] | -s [args]]
// An interactive bash reads /etc/bash.bashrc and ~/.bashrc first (a login
// shell, -l, reads /etc/profile and ~/.bash_profile or ~/.profile), edits
// lines with arrow keys, Tab completion and history (~/.bash_history), and
// shows $PS1 (default "\u@\h:\w\$ ").
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#ifndef S_ISSOCK
#define S_ISSOCK(m) (((m) & 0170000) == 0140000)
#endif
#ifndef S_ISUID
#define S_ISUID 04000
#endif
#ifndef S_ISGID
#define S_ISGID 02000
#endif

#define BASH_VERSION_STR "5.2.0(1)-exs"

extern char **environ;

// --- memory and strings ---------------------------------------------------------

static void out_of_memory(void) __attribute__((noreturn));
static void out_of_memory(void) {
    write(2, "bash: out of memory\n", 20);
    _exit(2);
}
static void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) out_of_memory();
    return p;
}
static void *xrealloc(void *p, size_t n) {
    p = realloc(p, n ? n : 1);
    if (!p) out_of_memory();
    return p;
}
static void *xcalloc(size_t n, size_t s) {
    void *p = calloc(n ? n : 1, s ? s : 1);
    if (!p) out_of_memory();
    return p;
}
static char *xstrdup(const char *s) {
    char *d = strdup(s);
    if (!d) out_of_memory();
    return d;
}
static char *xstrndup(const char *s, size_t n) {
    char *d = strndup(s, n);
    if (!d) out_of_memory();
    return d;
}

// A growable string.
typedef struct {
    char *s;
    size_t n, cap;
} Str;

static void sb_grow(Str *b, size_t more) {
    if (b->s && b->n + more + 1 <= b->cap) return;
    size_t c = b->cap ? b->cap * 2 : 32;
    while (c < b->n + more + 1) c *= 2;
    b->s = xrealloc(b->s, c);
    b->cap = c;
}
static void sb_putn(Str *b, const char *s, size_t n) {
    sb_grow(b, n);
    if (n) memcpy(b->s + b->n, s, n);
    b->n += n;
    b->s[b->n] = 0;
}
static void sb_puts(Str *b, const char *s) { sb_putn(b, s, strlen(s)); }
static void sb_putc(Str *b, char c) {
    sb_grow(b, 1);
    b->s[b->n++] = c;
    b->s[b->n] = 0;
}
static void sb_printf(Str *b, const char *fmt, ...) {
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < (int)sizeof(tmp)) {
        sb_putn(b, tmp, n);
        return;
    }
    sb_grow(b, n);
    va_start(ap, fmt);
    vsnprintf(b->s + b->n, n + 1, fmt, ap);
    va_end(ap);
    b->n += n;
}
// Returns the string (never NULL) and leaves b empty.
static char *sb_take(Str *b) {
    char *s = b->s ? b->s : xstrdup("");
    b->s = 0;
    b->n = b->cap = 0;
    return s;
}

// A growable list of strings.
typedef struct {
    char **v;
    int n, cap;
} List;

static void list_add(List *l, char *s) {
    if (l->n + 2 > l->cap) {
        l->cap = l->cap ? l->cap * 2 : 8;
        l->v = xrealloc(l->v, l->cap * sizeof(char *));
    }
    l->v[l->n++] = s;
    l->v[l->n] = 0;
}
static void list_free(List *l) {
    for (int i = 0; i < l->n; i++) free(l->v[i]);
    free(l->v);
    l->v = 0;
    l->n = l->cap = 0;
}

static bool is_name_start(int c) { return isalpha(c) || c == '_'; }
static bool is_name_char(int c) { return isalnum(c) || c == '_'; }
static bool is_name(const char *s) {
    if (!is_name_start((unsigned char)*s)) return false;
    while (*++s)
        if (!is_name_char((unsigned char)*s)) return false;
    return true;
}
static int name_len(const char *s) {
    int i = 0;
    if (!is_name_start((unsigned char)s[0])) return 0;
    while (is_name_char((unsigned char)s[i])) i++;
    return i;
}

static void flush_out(void) {
    fflush(stdout);
    fflush(stderr);
}

// --- shell state ----------------------------------------------------------------

static int last_status;      // $?
static char *script_name;    // $0
static bool interactive;
static bool login_shell;
static int lineno;           // $LINENO of the command being run
static pid_t shell_pid;      // $$
static pid_t last_bg = 0;    // $!
static bool in_subshell;     // a forked child: exit instead of return at the end
static int subshell_level;   // $BASH_SUBSHELL
static time_t start_time;

// set -o options
static bool opt_errexit, opt_nounset, opt_xtrace, opt_noexec, opt_noglob, opt_pipefail, opt_allexport,
    opt_noclobber, opt_verbose, opt_hashall = true, opt_monitor;
// shopt options
static bool sh_nullglob, sh_failglob, sh_dotglob, sh_nocaseglob, sh_nocasematch, sh_expand_aliases, sh_lastpipe,
    sh_globstar, sh_extglob, sh_inherit_errexit;

// Control flow out of loops and functions.
enum { CTL_NONE, CTL_BREAK, CTL_CONTINUE, CTL_RETURN };
static int ctl, ctl_n;
static int loop_depth, func_depth;
static int errexit_off; // >0 while running a condition, where set -e does not apply

// An expansion error (${x:?}, unbound variable, bad arithmetic, bad
// substitution) aborts the command; a non-interactive shell then exits.
static bool exp_error;
static bool exp_fatal;

static void do_exit(int status) __attribute__((noreturn));

static const char *err_name(void) {
    if (interactive && !script_name) return "bash";
    return script_name ? script_name : "bash";
}

static void errmsg(const char *fmt, ...) {
    flush_out();
    Str b = {0};
    if (interactive) sb_printf(&b, "bash: ");
    else sb_printf(&b, "%s: line %d: ", err_name(), lineno);
    char tmp[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    sb_puts(&b, tmp);
    sb_putc(&b, '\n');
    write(2, b.s, b.n);
    free(b.s);
}

// --- variables ------------------------------------------------------------------

enum {
    V_EXPORT = 1,
    V_READONLY = 2,
    V_INTEGER = 4,
    V_ARRAY = 8,
    V_ASSOC = 16,
    V_LOWER = 32,
    V_UPPER = 64,
    V_NAMEREF = 128,
};

typedef struct Var {
    char *name;
    int flags;
    char *val;           // scalar value; NULL when declared but unset
    char **arr;          // indexed array: arr[i] NULL means unset
    long alen;           // slots in arr (highest set index + 1, roughly)
    char **keys, **vals; // associative array, in insertion order
    int an;
    struct Var *next;
} Var;

#define NBUCKET 64
typedef struct Scope {
    Var *b[NBUCKET];
    struct Scope *up;
} Scope;

static Scope global_scope;
static Scope *scope = &global_scope;

static unsigned hash_name(const char *s) {
    unsigned h = 5381;
    while (*s) h = h * 33 + (unsigned char)*s++;
    return h % NBUCKET;
}

static Var *scope_find(Scope *sc, const char *name) {
    for (Var *v = sc->b[hash_name(name)]; v; v = v->next)
        if (!strcmp(v->name, name)) return v;
    return 0;
}

static Var *var_find_raw(const char *name) {
    for (Scope *sc = scope; sc; sc = sc->up) {
        Var *v = scope_find(sc, name);
        if (v) return v;
    }
    return 0;
}

// Follows namerefs (declare -n).
static Var *var_find(const char *name) {
    Var *v = var_find_raw(name);
    for (int depth = 0; v && (v->flags & V_NAMEREF) && v->val && depth < 8; depth++) {
        Var *t = var_find_raw(v->val);
        if (!t) return 0;
        v = t;
    }
    return v;
}

static Var *scope_add(Scope *sc, const char *name) {
    Var *v = xcalloc(1, sizeof(Var));
    v->name = xstrdup(name);
    unsigned h = hash_name(name);
    v->next = sc->b[h];
    sc->b[h] = v;
    return v;
}

static void var_clear_values(Var *v) {
    free(v->val);
    v->val = 0;
    for (long i = 0; i < v->alen; i++) free(v->arr[i]);
    free(v->arr);
    v->arr = 0;
    v->alen = 0;
    for (int i = 0; i < v->an; i++) {
        free(v->keys[i]);
        free(v->vals[i]);
    }
    free(v->keys);
    free(v->vals);
    v->keys = v->vals = 0;
    v->an = 0;
}

static void scope_free(Scope *sc) {
    for (int i = 0; i < NBUCKET; i++) {
        Var *v = sc->b[i];
        while (v) {
            Var *n = v->next;
            var_clear_values(v);
            free(v->name);
            free(v);
            v = n;
        }
    }
    free(sc);
}

// Finds a variable to assign to, creating a global one if needed. A nameref
// that names a variable not yet set creates that variable.
static Var *var_for_write(const char *name) {
    Var *v = var_find_raw(name);
    for (int depth = 0; v && (v->flags & V_NAMEREF) && v->val && depth < 8; depth++) {
        Var *t = var_find_raw(v->val);
        if (!t) return scope_add(&global_scope, v->val);
        v = t;
    }
    if (!v) v = scope_add(&global_scope, name);
    return v;
}

static long long arith_eval(const char *s, bool *err);

static char *apply_case_attr(Var *v, const char *val) {
    char *s = xstrdup(val);
    if (v->flags & V_LOWER)
        for (char *p = s; *p; p++) *p = tolower((unsigned char)*p);
    if (v->flags & V_UPPER)
        for (char *p = s; *p; p++) *p = toupper((unsigned char)*p);
    return s;
}

// Turns an assigned value into what is stored: integer variables evaluate it.
static char *var_convert(Var *v, const char *val) {
    if (v->flags & V_INTEGER) {
        bool err = false;
        long long n = arith_eval(val, &err);
        if (err) return 0;
        char tmp[32];
        snprintf(tmp, sizeof(tmp), "%lld", n);
        return xstrdup(tmp);
    }
    return apply_case_attr(v, val);
}

static bool check_readonly(Var *v) {
    if (v->flags & V_READONLY) {
        errmsg("%s: readonly variable", v->name);
        exp_error = true;
        return false;
    }
    return true;
}

static void arr_set(Var *v, long idx, const char *val);
static void assoc_set(Var *v, const char *key, const char *val);

static void var_special_set(const char *name, const char *val);
static void hash_clear(void);

// Sets a scalar (or element 0 of an indexed array). append is +=.
static bool var_set_full(const char *name, const char *val, bool append) {
    Var *v = var_for_write(name);
    if (!check_readonly(v)) return false;
    if (v->flags & V_ASSOC) {
        if (append) {
            for (int i = 0; i < v->an; i++)
                if (!strcmp(v->keys[i], "0")) {
                    Str b = {0};
                    sb_puts(&b, v->vals[i]);
                    sb_puts(&b, val);
                    assoc_set(v, "0", b.s);
                    free(b.s);
                    return true;
                }
        }
        assoc_set(v, "0", val);
        return true;
    }
    if (v->flags & V_ARRAY) {
        if (append && v->alen > 0 && v->arr[0]) {
            Str b = {0};
            if (v->flags & V_INTEGER) {
                bool err = false;
                long long n = atoll(v->arr[0]) + arith_eval(val, &err);
                sb_printf(&b, "%lld", n);
            } else {
                sb_puts(&b, v->arr[0]);
                sb_puts(&b, val);
            }
            arr_set(v, 0, b.s);
            free(b.s);
        } else {
            arr_set(v, 0, val);
        }
        return true;
    }
    char *nv;
    if (append && v->val) {
        if (v->flags & V_INTEGER) {
            bool err = false;
            long long n = arith_eval(v->val, &err) + arith_eval(val, &err);
            if (err) return false;
            char tmp[32];
            snprintf(tmp, sizeof(tmp), "%lld", n);
            nv = xstrdup(tmp);
        } else {
            Str b = {0};
            sb_puts(&b, v->val);
            sb_puts(&b, val);
            nv = apply_case_attr(v, b.s);
            free(b.s);
        }
    } else {
        nv = var_convert(v, val);
        if (!nv) {
            exp_error = true;
            return false;
        }
    }
    free(v->val);
    v->val = nv;
    if (opt_allexport) v->flags |= V_EXPORT;
    var_special_set(v->name, v->val);
    return true;
}
static bool var_set(const char *name, const char *val) { return var_set_full(name, val, false); }

static void var_set_int(const char *name, long long n) {
    char tmp[32];
    snprintf(tmp, sizeof(tmp), "%lld", n);
    var_set(name, tmp);
}

// Declares a variable in the innermost function scope (local).
static Var *var_local(const char *name) {
    Var *v = scope_find(scope, name);
    if (v) return v;
    v = scope_add(scope, name);
    // A local copies nothing, but keeps the export of a same-named global
    // out of the way: it starts unset, as in bash.
    return v;
}

static bool var_unset(const char *name) {
    Var *v = var_find(name);
    if (!v) return true;
    if (v->flags & V_READONLY) {
        errmsg("%s: cannot unset: readonly variable", name);
        return false;
    }
    var_clear_values(v);
    if (v != var_find_raw(name)) return true;
    // Global variables are removed completely so `declare -p` forgets them.
    if (scope == &global_scope || scope_find(&global_scope, name) == v) {
        unsigned h = hash_name(v->name);
        for (Var **pp = &global_scope.b[h]; *pp; pp = &(*pp)->next)
            if (*pp == v) {
                *pp = v->next;
                free(v->name);
                free(v);
                break;
            }
    } else {
        v->flags &= ~(V_ARRAY | V_ASSOC | V_INTEGER);
    }
    if (!strcmp(name, "PATH")) hash_clear();
    return true;
}

// --- arrays

static void arr_set(Var *v, long idx, const char *val) {
    if (!(v->flags & V_ARRAY)) {
        // A scalar becomes element 0.
        char *old = v->val;
        v->val = 0;
        v->flags |= V_ARRAY;
        if (old) {
            v->arr = xcalloc(1, sizeof(char *));
            v->arr[0] = old;
            v->alen = 1;
        }
    }
    if (idx < 0) idx += v->alen;
    if (idx < 0) {
        errmsg("%s: bad array subscript", v->name);
        exp_error = true;
        return;
    }
    if (idx >= v->alen) {
        long n = idx + 1;
        v->arr = xrealloc(v->arr, n * sizeof(char *));
        for (long i = v->alen; i < n; i++) v->arr[i] = 0;
        v->alen = n;
    }
    char *nv = var_convert(v, val);
    if (!nv) {
        exp_error = true;
        return;
    }
    free(v->arr[idx]);
    v->arr[idx] = nv;
}

static const char *arr_get(Var *v, long idx) {
    if (!(v->flags & V_ARRAY)) return idx == 0 ? v->val : 0;
    if (idx < 0) idx += v->alen;
    if (idx < 0 || idx >= v->alen) return 0;
    return v->arr[idx];
}

static void arr_unset(Var *v, long idx) {
    if (!(v->flags & V_ARRAY)) {
        if (idx == 0) {
            free(v->val);
            v->val = 0;
        }
        return;
    }
    if (idx < 0) idx += v->alen;
    if (idx < 0 || idx >= v->alen) return;
    free(v->arr[idx]);
    v->arr[idx] = 0;
    while (v->alen > 0 && !v->arr[v->alen - 1]) v->alen--;
}

static int assoc_index(Var *v, const char *key) {
    for (int i = 0; i < v->an; i++)
        if (!strcmp(v->keys[i], key)) return i;
    return -1;
}

static void assoc_set(Var *v, const char *key, const char *val) {
    char *nv = var_convert(v, val);
    if (!nv) {
        exp_error = true;
        return;
    }
    int i = assoc_index(v, key);
    if (i >= 0) {
        free(v->vals[i]);
        v->vals[i] = nv;
        return;
    }
    v->keys = xrealloc(v->keys, (v->an + 1) * sizeof(char *));
    v->vals = xrealloc(v->vals, (v->an + 1) * sizeof(char *));
    v->keys[v->an] = xstrdup(key);
    v->vals[v->an] = nv;
    v->an++;
}

static const char *assoc_get(Var *v, const char *key) {
    int i = assoc_index(v, key);
    return i >= 0 ? v->vals[i] : 0;
}

static void assoc_unset(Var *v, const char *key) {
    int i = assoc_index(v, key);
    if (i < 0) return;
    free(v->keys[i]);
    free(v->vals[i]);
    memmove(&v->keys[i], &v->keys[i + 1], (v->an - i - 1) * sizeof(char *));
    memmove(&v->vals[i], &v->vals[i + 1], (v->an - i - 1) * sizeof(char *));
    v->an--;
}

// Sets an indexed array from a list, replacing what it held.
static void arr_assign_list(const char *name, char **vals, int n) {
    Var *v = var_for_write(name);
    if (!check_readonly(v)) return;
    var_clear_values(v);
    v->flags |= V_ARRAY;
    v->flags &= ~V_ASSOC;
    for (int i = 0; i < n; i++) arr_set(v, i, vals[i]);
}


// --- positional parameters

static char **pos_v; // $1.. (not $0)
static int pos_n;

static void pos_set(char **v, int n) {
    for (int i = 0; i < pos_n; i++) free(pos_v[i]);
    free(pos_v);
    pos_v = xmalloc((n + 1) * sizeof(char *));
    for (int i = 0; i < n; i++) pos_v[i] = xstrdup(v[i]);
    pos_v[n] = 0;
    pos_n = n;
}

// --- special variables

static unsigned rand_state; // $RANDOM

static void var_special_set(const char *name, const char *val) {
    if (!strcmp(name, "PATH")) hash_clear();
    if (!strcmp(name, "RANDOM") && val) {
        rand_state = (unsigned)atol(val);
    } else if (!strcmp(name, "SECONDS") && val) {
        start_time = time(0) - atol(val);
    }
}

static const char *var_get(const char *name);
// $IFS, looked up each time: a temporary IFS=... must not stick.
static const char *ifs(void) {
    const char *v = var_get("IFS");
    return v ? v : " \t\n";
}

// Returns a scalar value, or NULL when unset. buf holds dynamic values.
static const char *var_get_buf(const char *name, char *buf, size_t size) {
    if (!strcmp(name, "RANDOM")) {
        rand_state = rand_state * 1103515245 + 12345;
        snprintf(buf, size, "%u", (rand_state >> 16) & 0x7fff);
        return buf;
    }
    if (!strcmp(name, "SECONDS")) {
        snprintf(buf, size, "%ld", (long)(time(0) - start_time));
        return buf;
    }
    if (!strcmp(name, "LINENO")) {
        snprintf(buf, size, "%d", lineno);
        return buf;
    }
    if (!strcmp(name, "EPOCHSECONDS")) {
        snprintf(buf, size, "%ld", (long)time(0));
        return buf;
    }
    if (!strcmp(name, "BASHPID")) {
        snprintf(buf, size, "%d", (int)getpid());
        return buf;
    }
    if (!strcmp(name, "BASH_SUBSHELL")) {
        snprintf(buf, size, "%d", subshell_level);
        return buf;
    }
    Var *v = var_find(name);
    if (!v) return 0;
    if (v->flags & V_ASSOC) return assoc_get(v, "0");
    if (v->flags & V_ARRAY) return arr_get(v, 0);
    return v->val;
}

static char var_tmpbuf[64];
static const char *var_get(const char *name) { return var_get_buf(name, var_tmpbuf, sizeof(var_tmpbuf)); }

// Builds the environment for a new program from exported variables.
static char **build_env(void) {
    List env = {0};
    List seen = {0};
    for (Scope *sc = scope; sc; sc = sc->up)
        for (int i = 0; i < NBUCKET; i++)
            for (Var *v = sc->b[i]; v; v = v->next) {
                bool dup = false;
                for (int k = 0; k < seen.n; k++)
                    if (!strcmp(seen.v[k], v->name)) {
                        dup = true;
                        break;
                    }
                if (dup) continue;
                list_add(&seen, v->name);
                if (!(v->flags & V_EXPORT)) continue;
                const char *val = (v->flags & (V_ARRAY | V_ASSOC)) ? 0 : v->val;
                if (!val) continue;
                Str b = {0};
                sb_printf(&b, "%s=%s", v->name, val);
                list_add(&env, sb_take(&b));
            }
    free(seen.v);
    if (!env.v) list_add(&env, xstrdup("_=")), env.n = 0, env.v[0] = 0;
    return env.v;
}

static void free_env(char **env) {
    for (char **e = env; *e; e++) free(*e);
    free(env);
}

static void import_environ(void) {
    for (char **e = environ; e && *e; e++) {
        char *eq = strchr(*e, '=');
        if (!eq) continue;
        char *name = xstrndup(*e, eq - *e);
        if (is_name(name)) {
            Var *v = scope_add(&global_scope, name);
            v->val = xstrdup(eq + 1);
            v->flags = V_EXPORT;
            var_special_set(name, v->val);
        }
        free(name);
    }
}

// --- arithmetic -----------------------------------------------------------------
// The $(( )) language: C integer expressions on 64-bit values, with variables.

typedef struct {
    const char *s;
    int i;
    bool err;
    int noeval; // >0 in a branch that is not taken: no assignments, no errors
    int depth;
    const char *whole;
} Ar;

static long long ar_comma(Ar *a);
static long long ar_assign(Ar *a);

static void ar_error(Ar *a, const char *what) {
    if (a->err) return;
    a->err = true;
    const char *tok = a->s + a->i;
    while (*tok == ' ' || *tok == '\t' || *tok == '\n') tok++;
    if (!strcmp(what, "division by 0")) errmsg("%s: division by 0 (error token is \"%s\")", a->whole, tok);
    else if (*tok) errmsg("%s: %s (error token is \"%s\")", a->whole, what, tok);
    else errmsg("%s: %s", a->whole, what);
}

static void ar_ws(Ar *a) {
    while (a->s[a->i] == ' ' || a->s[a->i] == '\t' || a->s[a->i] == '\n' || a->s[a->i] == '\r') a->i++;
}

static bool ar_peek(Ar *a, const char *op) {
    ar_ws(a);
    return !strncmp(a->s + a->i, op, strlen(op));
}
static bool ar_eat(Ar *a, const char *op) {
    if (!ar_peek(a, op)) return false;
    a->i += strlen(op);
    return true;
}

static long long arith_value_of(const char *val, Ar *parent) {
    if (!val || !*val) return 0;
    if (parent->depth > 64) {
        ar_error(parent, "expression recursion level exceeded");
        return 0;
    }
    Ar b = {val, 0, false, parent->noeval, parent->depth + 1, val};
    long long r = ar_comma(&b);
    ar_ws(&b);
    if (!b.err && b.s[b.i]) ar_error(&b, "syntax error in expression");
    if (b.err) parent->err = true;
    return r;
}

// An lvalue: name, or name[subscript].
typedef struct {
    char name[256];
    char *sub; // subscript text, or NULL
} Lval;

static bool ar_lval(Ar *a, Lval *lv) {
    ar_ws(a);
    int n = name_len(a->s + a->i);
    if (!n || n >= (int)sizeof(lv->name)) return false;
    memcpy(lv->name, a->s + a->i, n);
    lv->name[n] = 0;
    a->i += n;
    lv->sub = 0;
    if (a->s[a->i] == '[') {
        int depth = 0, j = a->i;
        for (; a->s[j]; j++) {
            if (a->s[j] == '[') depth++;
            else if (a->s[j] == ']' && --depth == 0) break;
        }
        if (!a->s[j]) {
            ar_error(a, "bad array subscript");
            return true;
        }
        lv->sub = xstrndup(a->s + a->i + 1, j - a->i - 1);
        a->i = j + 1;
    }
    return true;
}

static long long ar_get_lval(Ar *a, Lval *lv) {
    char buf[64];
    if (!lv->sub) {
        const char *v = var_get_buf(lv->name, buf, sizeof(buf));
        if (!v && opt_nounset && !a->noeval) {
            errmsg("%s: unbound variable", lv->name);
            a->err = true;
            exp_fatal = true;
            return 0;
        }
        return arith_value_of(v, a);
    }
    Var *v = var_find(lv->name);
    if (!v) return 0;
    if (v->flags & V_ASSOC) return arith_value_of(assoc_get(v, lv->sub), a);
    long long idx = arith_value_of(lv->sub, a);
    return arith_value_of(arr_get(v, idx), a);
}

static void ar_set_lval(Ar *a, Lval *lv, long long val) {
    if (a->noeval || a->err) return;
    char tmp[32];
    snprintf(tmp, sizeof(tmp), "%lld", val);
    if (!lv->sub) {
        var_set(lv->name, tmp);
        return;
    }
    Var *v = var_for_write(lv->name);
    if (!check_readonly(v)) {
        a->err = true;
        return;
    }
    if (v->flags & V_ASSOC) assoc_set(v, lv->sub, tmp);
    else arr_set(v, arith_value_of(lv->sub, a), tmp);
}

static long long ar_number(Ar *a) {
    const char *s = a->s + a->i;
    long long v = 0;
    int base = 10, i = 0;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        i = 2;
    } else if (s[0] == '0') {
        base = 8;
    }
    // base#digits
    int j = 0;
    while (isdigit((unsigned char)s[j])) j++;
    if (s[j] == '#') {
        base = atoi(s);
        if (base < 2 || base > 64) {
            ar_error(a, "invalid arithmetic base");
            return 0;
        }
        i = j + 1;
    }
    int start = i;
    for (;; i++) {
        int c = (unsigned char)s[i], d;
        if (isdigit(c)) d = c - '0';
        else if (c >= 'a' && c <= 'z') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'Z') d = base <= 36 ? c - 'A' + 10 : c - 'A' + 36;
        else if (c == '@') d = 62;
        else if (c == '_') d = 63;
        else break;
        if (d >= base) {
            a->i += i;
            ar_error(a, "value too great for base");
            return 0;
        }
        v = v * base + d;
    }
    if (i == start && base != 8) {
        ar_error(a, "invalid number");
        return 0;
    }
    a->i += i;
    return v;
}

static long long ar_unary(Ar *a);

static long long ar_primary(Ar *a) {
    ar_ws(a);
    char c = a->s[a->i];
    if (c == '(') {
        a->i++;
        long long v = ar_comma(a);
        if (!ar_eat(a, ")")) ar_error(a, "missing `)'");
        return v;
    }
    if (isdigit((unsigned char)c)) return ar_number(a);
    if (is_name_start((unsigned char)c)) {
        Lval lv;
        ar_lval(a, &lv);
        long long v = ar_get_lval(a, &lv);
        // postfix ++ / --
        if (ar_peek(a, "++")) {
            a->i += 2;
            ar_set_lval(a, &lv, v + 1);
        } else if (ar_peek(a, "--")) {
            a->i += 2;
            ar_set_lval(a, &lv, v - 1);
        }
        free(lv.sub);
        return v;
    }
    if (!c) ar_error(a, "syntax error: operand expected");
    else ar_error(a, "syntax error: operand expected");
    return 0;
}

static long long ar_unary(Ar *a) {
    ar_ws(a);
    const char *s = a->s + a->i;
    if ((s[0] == '+' && s[1] == '+') || (s[0] == '-' && s[1] == '-')) {
        int save = a->i;
        a->i += 2;
        Lval lv;
        if (ar_lval(a, &lv)) {
            long long v = ar_get_lval(a, &lv) + (s[0] == '+' ? 1 : -1);
            ar_set_lval(a, &lv, v);
            free(lv.sub);
            return v;
        }
        a->i = save + 1; // "--5" is -(-5)
        long long v = ar_unary(a);
        return s[0] == '+' ? v : -v;
    }
    if (s[0] == '!') {
        a->i++;
        return !ar_unary(a);
    }
    if (s[0] == '~') {
        a->i++;
        return ~ar_unary(a);
    }
    if (s[0] == '-') {
        a->i++;
        return -ar_unary(a);
    }
    if (s[0] == '+') {
        a->i++;
        return ar_unary(a);
    }
    return ar_primary(a);
}

static long long ipow(long long b, long long e) {
    long long r = 1;
    while (e > 0) {
        if (e & 1) r *= b;
        b *= b;
        e >>= 1;
    }
    return r;
}

static long long ar_pow(Ar *a) {
    long long v = ar_unary(a);
    if (ar_peek(a, "**")) {
        a->i += 2;
        long long e = ar_pow(a); // right associative
        if (e < 0) {
            if (!a->noeval) ar_error(a, "exponent less than 0");
            return 0;
        }
        return ipow(v, e);
    }
    return v;
}

static long long ar_mul(Ar *a) {
    long long v = ar_pow(a);
    for (;;) {
        ar_ws(a);
        char c = a->s[a->i];
        if ((c == '*' || c == '/' || c == '%') && a->s[a->i + 1] != '=' && !(c == '*' && a->s[a->i + 1] == '*')) {
            a->i++;
            int at = a->i;
            long long r = ar_pow(a);
            if (c == '*') v *= r;
            else if (r == 0) {
                if (!a->noeval) {
                    a->i = at;
                    ar_error(a, "division by 0");
                }
                v = 0;
            } else if (r == -1) v = c == '/' ? -v : 0;
            else v = c == '/' ? v / r : v % r;
        } else return v;
    }
}

static long long ar_add(Ar *a) {
    long long v = ar_mul(a);
    for (;;) {
        ar_ws(a);
        char c = a->s[a->i];
        if ((c == '+' || c == '-') && a->s[a->i + 1] != '=' && a->s[a->i + 1] != c) {
            a->i++;
            long long r = ar_mul(a);
            v = c == '+' ? v + r : v - r;
        } else return v;
    }
}

static long long ar_shift(Ar *a) {
    long long v = ar_add(a);
    for (;;) {
        if (ar_peek(a, "<<") && a->s[a->i + 2] != '=') {
            a->i += 2;
            v = (long long)((unsigned long long)v << (ar_add(a) & 63));
        } else if (ar_peek(a, ">>") && a->s[a->i + 2] != '=') {
            a->i += 2;
            v >>= (ar_add(a) & 63);
        } else return v;
    }
}

static long long ar_rel(Ar *a) {
    long long v = ar_shift(a);
    for (;;) {
        if (ar_eat(a, "<=")) v = v <= ar_shift(a);
        else if (ar_eat(a, ">=")) v = v >= ar_shift(a);
        else if (ar_peek(a, "<") && a->s[a->i + 1] != '<') {
            a->i++;
            v = v < ar_shift(a);
        } else if (ar_peek(a, ">") && a->s[a->i + 1] != '>') {
            a->i++;
            v = v > ar_shift(a);
        } else return v;
    }
}

static long long ar_eq(Ar *a) {
    long long v = ar_rel(a);
    for (;;) {
        if (ar_eat(a, "==")) v = v == ar_rel(a);
        else if (ar_eat(a, "!=")) v = v != ar_rel(a);
        else return v;
    }
}

static long long ar_band(Ar *a) {
    long long v = ar_eq(a);
    while (ar_peek(a, "&") && a->s[a->i + 1] != '&' && a->s[a->i + 1] != '=') {
        a->i++;
        v &= ar_eq(a);
    }
    return v;
}
static long long ar_bxor(Ar *a) {
    long long v = ar_band(a);
    while (ar_peek(a, "^") && a->s[a->i + 1] != '=') {
        a->i++;
        v ^= ar_band(a);
    }
    return v;
}
static long long ar_bor(Ar *a) {
    long long v = ar_bxor(a);
    while (ar_peek(a, "|") && a->s[a->i + 1] != '|' && a->s[a->i + 1] != '=') {
        a->i++;
        v |= ar_bxor(a);
    }
    return v;
}
static long long ar_land(Ar *a) {
    long long v = ar_bor(a);
    while (ar_eat(a, "&&")) {
        if (!v) a->noeval++;
        long long r = ar_bor(a);
        if (!v) a->noeval--;
        v = v && r;
    }
    return v;
}
static long long ar_lor(Ar *a) {
    long long v = ar_land(a);
    while (ar_eat(a, "||")) {
        if (v) a->noeval++;
        long long r = ar_land(a);
        if (v) a->noeval--;
        v = v || r;
    }
    return v;
}

static long long ar_cond(Ar *a) {
    long long c = ar_lor(a);
    if (!ar_eat(a, "?")) return c;
    if (!c) a->noeval++;
    long long t = ar_comma(a);
    if (!c) a->noeval--;
    if (!ar_eat(a, ":")) {
        ar_error(a, "`:' expected for conditional expression");
        return 0;
    }
    if (c) a->noeval++;
    long long f = ar_assign(a);
    if (c) a->noeval--;
    return c ? t : f;
}

static long long ar_assign(Ar *a) {
    ar_ws(a);
    int save = a->i;
    Lval lv;
    if (is_name_start((unsigned char)a->s[a->i]) && ar_lval(a, &lv)) {
        ar_ws(a);
        static const char *ops[] = {"<<=", ">>=", "**=", "+=", "-=", "*=", "/=", "%=", "&=", "^=", "|=", "="};
        const char *s = a->s + a->i;
        for (int k = 0; k < 12; k++) {
            size_t n = strlen(ops[k]);
            if (strncmp(s, ops[k], n)) continue;
            if (n == 1 && s[1] == '=') break; // ==
            a->i += n;
            long long r = ar_assign(a);
            long long v = n == 1 ? r : ar_get_lval(a, &lv);
            switch (ops[k][0]) {
            case '<': v = (long long)((unsigned long long)v << (r & 63)); break;
            case '>': v >>= (r & 63); break;
            case '+': v += r; break;
            case '-': v -= r; break;
            case '*': v = ops[k][1] == '*' ? ipow(v, r) : v * r; break;
            case '/':
            case '%':
                if (r == 0) {
                    if (!a->noeval) ar_error(a, "division by 0");
                    v = 0;
                } else v = ops[k][0] == '/' ? v / r : v % r;
                break;
            case '&': v &= r; break;
            case '^': v ^= r; break;
            case '|': v |= r; break;
            }
            ar_set_lval(a, &lv, v);
            free(lv.sub);
            return v;
        }
        free(lv.sub);
        a->i = save;
    }
    return ar_cond(a);
}

static long long ar_comma(Ar *a) {
    long long v = ar_assign(a);
    while (ar_eat(a, ",")) v = ar_assign(a);
    return v;
}

// Evaluates an already-expanded arithmetic expression.
static long long arith_eval(const char *s, bool *err) {
    Ar a = {s, 0, false, 0, 0, s};
    ar_ws(&a);
    if (!s[a.i]) return 0;
    long long v = ar_comma(&a);
    ar_ws(&a);
    if (!a.err && a.s[a.i]) ar_error(&a, "syntax error in expression");
    if (a.err) *err = true;
    return v;
}

// --- syntax tree ----------------------------------------------------------------

enum { R_IN, R_OUT, R_APPEND, R_CLOBBER, R_RDWR, R_DUPIN, R_DUPOUT, R_ALL, R_ALLAPP, R_HEREDOC, R_HERESTR };

typedef struct Redir {
    int fd;     // -1: the default for the type
    int type;
    char *word; // target (raw, expanded when run); heredoc: the delimiter
    char *body; // heredoc text
    bool quoted; // heredoc delimiter was quoted: no expansion
    bool strip;  // <<-
    struct Redir *next;
} Redir;

enum {
    N_SIMPLE,
    N_PIPE,
    N_AND,
    N_OR,
    N_LIST,
    N_IF,
    N_WHILE,
    N_UNTIL,
    N_FOR,
    N_AFOR,
    N_CASE,
    N_GROUP,
    N_SUB,
    N_FUNC,
    N_ARITH,
    N_COND,
};

enum { C_AND, C_OR, C_NOT, C_UNARY, C_BINARY, C_WORD };
typedef struct Cond {
    int type;
    char *op;
    char *a, *b; // raw words
    struct Cond *l, *r;
} Cond;

typedef struct Node Node;
typedef struct {
    List pats;
    Node *body;
    int term; // 0 ;;  1 ;&  2 ;;&
} CaseItem;

struct Node {
    int type, line;
    Redir *redirs;
    List words, assigns;
    Node *a, *b, *c;
    Node **kids;
    bool *bg;      // N_LIST: run kid in the background
    bool *errpipe; // N_PIPE: |& after kid
    int nkids;
    bool bang;   // ! pipeline
    bool timed;  // time pipeline
    bool has_in; // for NAME in ...
    char *name;
    char *s1, *s2, *s3;
    CaseItem *items;
    int nitems;
    Cond *cond;
    char *src; // function definition text
};

static Node *new_node(int type, int line) {
    Node *n = xcalloc(1, sizeof(Node));
    n->type = type;
    n->line = line;
    return n;
}

static void node_add(Node *n, Node *kid, bool flag) {
    n->kids = xrealloc(n->kids, (n->nkids + 1) * sizeof(Node *));
    n->bg = xrealloc(n->bg, (n->nkids + 1) * sizeof(bool));
    n->kids[n->nkids] = kid;
    n->bg[n->nkids] = flag;
    n->nkids++;
}

static void cond_free(Cond *c) {
    if (!c) return;
    free(c->op);
    free(c->a);
    free(c->b);
    cond_free(c->l);
    cond_free(c->r);
    free(c);
}

// Frees a tree. Function bodies are kept: the function table owns them.
static void node_free(Node *n) {
    if (!n) return;
    for (Redir *r = n->redirs; r;) {
        Redir *nx = r->next;
        free(r->word);
        free(r->body);
        free(r);
        r = nx;
    }
    list_free(&n->words);
    list_free(&n->assigns);
    if (n->type != N_FUNC) node_free(n->a);
    node_free(n->b);
    node_free(n->c);
    for (int i = 0; i < n->nkids; i++) node_free(n->kids[i]);
    free(n->kids);
    free(n->bg);
    free(n->errpipe);
    free(n->name);
    free(n->s1);
    free(n->s2);
    free(n->s3);
    for (int i = 0; i < n->nitems; i++) {
        list_free(&n->items[i].pats);
        node_free(n->items[i].body);
    }
    free(n->items);
    cond_free(n->cond);
    if (n->type != N_FUNC) free(n->src);
    free(n);
}

// --- aliases

typedef struct Alias {
    char *name, *val;
    struct Alias *next;
} Alias;
static Alias *aliases;

static Alias *alias_find(const char *name) {
    for (Alias *a = aliases; a; a = a->next)
        if (!strcmp(a->name, name)) return a;
    return 0;
}

// --- parser ---------------------------------------------------------------------

typedef struct {
    char *s; // source (owned: alias expansion rewrites it)
    int i, len;
    int lc_pos, lc_line; // line counting checkpoint
    int base_line;
    jmp_buf jb;
    bool incomplete; // the error was running out of input
    char err[256];
    Redir *pending[32];
    int npending;
    int alias_guard_pos, alias_count;
    bool in_cond;
    bool more_input; // interactive: running out of input means "read more"
} Parser;

static int p_line(Parser *p) {
    if (p->i < p->lc_pos) {
        p->lc_pos = 0;
        p->lc_line = p->base_line;
    }
    for (; p->lc_pos < p->i && p->lc_pos < p->len; p->lc_pos++)
        if (p->s[p->lc_pos] == '\n') p->lc_line++;
    return p->lc_line;
}

static void p_fail(Parser *p, const char *fmt, ...) __attribute__((noreturn));
static void p_fail(Parser *p, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(p->err, sizeof(p->err), fmt, ap);
    va_end(ap);
    longjmp(p->jb, 1);
}
static void p_eof(Parser *p) __attribute__((noreturn));
static void p_eof(Parser *p) {
    p->incomplete = true;
    p_fail(p, "syntax error: unexpected end of file");
}

static bool is_meta(char c) { return !c || strchr(" \t\n;&|()<>", c); }

static void consume_newline(Parser *p);

// Skips blanks, \-newline and comments; stops at a newline.
static void skip_ws(Parser *p) {
    for (;;) {
        char c = p->s[p->i];
        if (c == ' ' || c == '\t' || c == '\r') p->i++;
        else if (c == '\\' && p->s[p->i + 1] == '\n') p->i += 2;
        else if (c == '#') {
            while (p->s[p->i] && p->s[p->i] != '\n') p->i++;
        } else break;
    }
}

// Skips blanks and newlines (reading any pending here-documents).
static void skip_linebreaks(Parser *p) {
    for (;;) {
        skip_ws(p);
        if (p->s[p->i] == '\n') consume_newline(p);
        else break;
    }
}

static const char *ops[] = {";;&", ";;", ";&", "&&", "||", "|&", "&>>", "&>", "<<<", "<<-", "<<", "<>", "<&",
                            ">>",  ">&", ">|", "\n", ";",  "&",  "|",  "(",   ")",  "<",   ">",   0};

static const char *peek_op(Parser *p) {
    const char *s = p->s + p->i;
    for (int k = 0; ops[k]; k++)
        if (!strncmp(s, ops[k], strlen(ops[k]))) return ops[k];
    return 0;
}

static int skip_cmdsub(Parser *p, int i);
static int skip_dq(Parser *p, int i);
static int skip_param(Parser *p, int i, bool in_dq);

static int skip_sq(Parser *p, int i) {
    i++;
    while (p->s[i] && p->s[i] != '\'') i++;
    if (!p->s[i]) p_eof(p);
    return i + 1;
}

static int skip_ansi(Parser *p, int i) { // at $'
    i += 2;
    while (p->s[i] && p->s[i] != '\'') {
        if (p->s[i] == '\\' && p->s[i + 1]) i++;
        i++;
    }
    if (!p->s[i]) p_eof(p);
    return i + 1;
}

static int skip_bq(Parser *p, int i) {
    i++;
    while (p->s[i] && p->s[i] != '`') {
        if (p->s[i] == '\\' && p->s[i + 1]) i++;
        i++;
    }
    if (!p->s[i]) p_eof(p);
    return i + 1;
}

static int skip_arith(Parser *p, int i) { // at $((, returns -1 if it is $( (...) )
    int j = i + 3, depth = 0;
    for (;;) {
        char c = p->s[j];
        if (!c) p_eof(p);
        if (c == '\\' && p->s[j + 1]) {
            j += 2;
            continue;
        }
        if (c == '\'') {
            j = skip_sq(p, j);
            continue;
        }
        if (c == '"') {
            j = skip_dq(p, j);
            continue;
        }
        if (c == '$' && p->s[j + 1] == '(') {
            j = p->s[j + 2] == '(' ? skip_arith(p, j) : skip_cmdsub(p, j);
            if (j < 0) return -1;
            continue;
        }
        if (c == '$' && p->s[j + 1] == '{') {
            j = skip_param(p, j, false);
            continue;
        }
        if (c == '(') depth++;
        else if (c == ')') {
            if (depth == 0) {
                if (p->s[j + 1] == ')') return j + 2;
                return -1;
            }
            depth--;
        }
        j++;
    }
}

// Skips one $-construct at i; returns the position after it.
static int skip_dollar(Parser *p, int i, bool in_dq) {
    char n = p->s[i + 1];
    if (n == '(') {
        if (p->s[i + 2] == '(') {
            int e = skip_arith(p, i);
            if (e >= 0) return e;
        }
        return skip_cmdsub(p, i);
    }
    if (n == '{') return skip_param(p, i, in_dq);
    if (n == '\'' && !in_dq) return skip_ansi(p, i);
    if (n == '[') {
        int depth = 0, j = i + 1;
        for (; p->s[j]; j++) {
            if (p->s[j] == '[') depth++;
            else if (p->s[j] == ']' && --depth == 0) return j + 1;
        }
        p_eof(p);
    }
    return i + 1;
}

static int skip_dq(Parser *p, int i) {
    i++;
    for (;;) {
        char c = p->s[i];
        if (!c) p_eof(p);
        if (c == '"') return i + 1;
        if (c == '\\' && p->s[i + 1]) i += 2;
        else if (c == '$') i = skip_dollar(p, i, true);
        else if (c == '`') i = skip_bq(p, i);
        else i++;
    }
}

static int skip_param(Parser *p, int i, bool in_dq) { // at ${
    i += 2;
    int depth = 1;
    for (;;) {
        char c = p->s[i];
        if (!c) p_eof(p);
        if (c == '\\' && p->s[i + 1]) i += 2;
        else if (c == '\'' && !in_dq) i = skip_sq(p, i);
        else if (c == '"') i = skip_dq(p, i);
        else if (c == '$') i = skip_dollar(p, i, in_dq);
        else if (c == '`') i = skip_bq(p, i);
        else if (c == '{') depth++, i++;
        else if (c == '}') {
            if (--depth == 0) return i + 1;
            i++;
        } else i++;
    }
}

static Node *parse_list(Parser *p);

static int skip_cmdsub(Parser *p, int i) { // at $(
    int save = p->i;
    p->i = i + 2;
    Node *n = parse_list(p);
    skip_linebreaks(p);
    if (p->s[p->i] != ')') {
        if (!p->s[p->i]) p_eof(p);
        p_fail(p, "syntax error near unexpected token `%c'", p->s[p->i]);
    }
    int end = p->i + 1;
    node_free(n);
    p->i = save;
    return end;
}

static bool word_is_assign_prefix(const char *s, int n) {
    // name= / name+= / name[...]= at s[0..n)
    int k = name_len(s);
    if (!k || k > n) return false;
    if (s[k] == '[') {
        int depth = 0;
        for (; k < n; k++) {
            if (s[k] == '[') depth++;
            else if (s[k] == ']' && --depth == 0) break;
        }
        if (k >= n) return false;
        k++;
    }
    if (s[k] == '+') k++;
    return s[k] == '=' && k == n - 1;
}

// Reads a word; NULL if the input is at an operator or the end.
static char *read_word(Parser *p) {
    int start = p->i, i = p->i;
    for (;;) {
        char c = p->s[i];
        if (is_meta(c)) {
            if (c == '(' && i > start && word_is_assign_prefix(p->s + start, i - start)) {
                // array literal a=( ... )
                int depth = 0;
                for (;;) {
                    char d = p->s[i];
                    if (!d) p_eof(p);
                    if (d == '\\' && p->s[i + 1]) i += 2;
                    else if (d == '\'') i = skip_sq(p, i);
                    else if (d == '"') i = skip_dq(p, i);
                    else if (d == '$') i = skip_dollar(p, i, false);
                    else if (d == '`') i = skip_bq(p, i);
                    else if (d == '#' && (p->s[i - 1] == ' ' || p->s[i - 1] == '\n' || p->s[i - 1] == '\t')) {
                        while (p->s[i] && p->s[i] != '\n') i++;
                    } else if (d == '(') depth++, i++;
                    else if (d == ')') {
                        i++;
                        if (--depth == 0) break;
                    } else i++;
                }
                continue;
            }
            if (p->in_cond && (c == '(' || c == ')') && i > start) {
                i++; // [[ x == @(a|b) ]] and other parens inside a word
                continue;
            }
            break;
        }
        if (c == '[' && i > start && name_len(p->s + start) == i - start) {
            // name[subscript]= may have blanks in the subscript
            int j = i, depth = 0;
            for (; p->s[j] && p->s[j] != '\n'; j++) {
                if (p->s[j] == '[') depth++;
                else if (p->s[j] == ']' && --depth == 0) break;
                else if (p->s[j] == '\\' && p->s[j + 1]) j++;
                else if (p->s[j] == '\'' || p->s[j] == '"') {
                    j = p->s[j] == '"' ? skip_dq(p, j) - 1 : skip_sq(p, j) - 1;
                } else if (p->s[j] == '$') j = skip_dollar(p, j, false) - 1;
            }
            if (p->s[j] == ']' && (p->s[j + 1] == '=' || (p->s[j + 1] == '+' && p->s[j + 2] == '='))) {
                i = j + 1;
                continue;
            }
        }
        if (c == '\\') {
            if (!p->s[i + 1]) {
                i++;
                break;
            }
            i += 2;
        } else if (c == '\'') i = skip_sq(p, i);
        else if (c == '"') i = skip_dq(p, i);
        else if (c == '`') i = skip_bq(p, i);
        else if (c == '$') i = skip_dollar(p, i, false);
        else i++;
    }
    if (i == start) return 0;
    p->i = i;
    return xstrndup(p->s + start, i - start);
}

// Is the next word exactly w (an unquoted reserved word)?
static bool peek_word(Parser *p, const char *w) {
    skip_ws(p);
    size_t n = strlen(w);
    if (strncmp(p->s + p->i, w, n)) return false;
    char c = p->s[p->i + n];
    if (!strcmp(w, "{") || !strcmp(w, "}") || !strcmp(w, "!")) return is_meta(c) && c != '(';
    return is_meta(c);
}
static bool eat_word(Parser *p, const char *w) {
    if (!peek_word(p, w)) return false;
    p->i += strlen(w);
    return true;
}

static void p_unexpected(Parser *p) __attribute__((noreturn));
static void p_unexpected(Parser *p) {
    skip_ws(p);
    if (!p->s[p->i]) p_eof(p);
    const char *op = peek_op(p);
    if (op) {
        if (!strcmp(op, "\n")) p_fail(p, "syntax error near unexpected token `newline'");
        p_fail(p, "syntax error near unexpected token `%s'", op);
    }
    int i = p->i;
    char *w = read_word(p);
    p->i = i;
    char tmp[64];
    snprintf(tmp, sizeof(tmp), "%s", w ? w : "?");
    free(w);
    p_fail(p, "syntax error near unexpected token `%s'", tmp);
}

static void expect_word(Parser *p, const char *w) {
    skip_linebreaks(p);
    if (!eat_word(p, w)) p_unexpected(p);
}

static const char *stop_words[] = {"then", "else", "elif", "fi", "do", "done", "esac", "}", 0};

static bool at_list_end(Parser *p) {
    skip_ws(p);
    char c = p->s[p->i];
    if (!c || c == ')') return true;
    if (c == ';' && p->s[p->i + 1] == ';') return true;
    if (c == ';' && p->s[p->i + 1] == '&') return true;
    for (int k = 0; stop_words[k]; k++)
        if (peek_word(p, stop_words[k])) return true;
    return false;
}

static void read_heredocs(Parser *p) {
    for (int k = 0; k < p->npending; k++) {
        Redir *r = p->pending[k];
        Str body = {0};
        for (;;) {
            if (!p->s[p->i]) {
                if (p->more_input) p->incomplete = true;
                else {
                    lineno = p_line(p);
                    errmsg("warning: here-document delimited by end-of-file (wanted `%s')", r->word);
                }
                break;
            }
            int e = p->i;
            while (p->s[e] && p->s[e] != '\n') e++;
            int ls = p->i;
            if (r->strip)
                while (ls < e && p->s[ls] == '\t') ls++;
            if ((int)strlen(r->word) == e - ls && !strncmp(p->s + ls, r->word, e - ls)) {
                p->i = p->s[e] ? e + 1 : e;
                p->incomplete = false;
                break;
            }
            sb_putn(&body, p->s + ls, e - ls);
            sb_putc(&body, '\n');
            p->i = p->s[e] ? e + 1 : e;
        }
        r->body = sb_take(&body);
    }
    p->npending = 0;
}

static void consume_newline(Parser *p) {
    p->i++;
    if (p->npending) read_heredocs(p);
}

static bool is_digits(const char *s) {
    if (!*s) return false;
    for (; *s; s++)
        if (!isdigit((unsigned char)*s)) return false;
    return true;
}

static char *heredoc_delim(const char *w, bool *quoted) {
    Str b = {0};
    *quoted = false;
    for (const char *s = w; *s; s++) {
        if (*s == '\'' || *s == '"') {
            *quoted = true;
            continue;
        }
        if (*s == '\\' && s[1]) {
            *quoted = true;
            s++;
        }
        sb_putc(&b, *s);
    }
    return sb_take(&b);
}

// Parses a redirection at the current position, if there is one.
static bool parse_redir(Parser *p, Redir ***tail) {
    skip_ws(p);
    int i = p->i, fd = -1;
    if (isdigit((unsigned char)p->s[i])) {
        int j = i;
        while (isdigit((unsigned char)p->s[j])) j++;
        if (p->s[j] != '<' && p->s[j] != '>') return false;
        fd = atoi(p->s + i);
        p->i = j;
    }
    const char *op = peek_op(p);
    static const struct {
        const char *op;
        int type;
    } tab[] = {{"<<<", R_HERESTR}, {"<<-", R_HEREDOC}, {"<<", R_HEREDOC}, {"<>", R_RDWR},   {"<&", R_DUPIN},
               {"<", R_IN},        {">>", R_APPEND},  {">&", R_DUPOUT}, {">|", R_CLOBBER}, {">", R_OUT},
               {"&>>", R_ALLAPP},  {"&>", R_ALL},     {0, 0}};
    int type = -1;
    if (op)
        for (int k = 0; tab[k].op; k++)
            if (!strcmp(op, tab[k].op)) {
                type = tab[k].type;
                break;
            }
    if (type < 0) {
        p->i = i;
        return false;
    }
    if (fd >= 0 && (type == R_ALL || type == R_ALLAPP)) {
        p->i = i;
        return false;
    }
    p->i += strlen(op);
    skip_ws(p);
    char *w = read_word(p);
    if (!w) p_unexpected(p);
    Redir *r = xcalloc(1, sizeof(Redir));
    r->fd = fd;
    r->type = type;
    if (type == R_HEREDOC) {
        r->strip = !strcmp(op, "<<-");
        r->word = heredoc_delim(w, &r->quoted);
        free(w);
        if (p->npending < 32) p->pending[p->npending++] = r;
    } else {
        r->word = w;
    }
    **tail = r;
    *tail = &r->next;
    return true;
}

static void parse_trailing_redirs(Parser *p, Node *n) {
    Redir **tail = &n->redirs;
    while (*tail) tail = &(*tail)->next;
    while (parse_redir(p, &tail)) {
    }
}

static Node *parse_command(Parser *p);
static Node *parse_and_or(Parser *p);

// A list of and-or commands up to a terminator (a reserved word, `)', `;;'
// or the end), separated by ; & or newlines.
static Node *parse_list(Parser *p) {
    Node *list = new_node(N_LIST, p_line(p));
    for (;;) {
        skip_linebreaks(p);
        if (at_list_end(p)) break;
        Node *n = parse_and_or(p);
        skip_ws(p);
        char c = p->s[p->i];
        if (c == ';' && p->s[p->i + 1] != ';' && p->s[p->i + 1] != '&') {
            p->i++;
            node_add(list, n, false);
        } else if (c == '&' && p->s[p->i + 1] != '&' && p->s[p->i + 1] != '>') {
            p->i++;
            node_add(list, n, true);
        } else if (c == '\n') {
            consume_newline(p);
            node_add(list, n, false);
        } else {
            node_add(list, n, false);
            break;
        }
    }
    return list;
}

// Like parse_list, but the list may not be empty.
static Node *parse_body(Parser *p) {
    Node *n = parse_list(p);
    if (!n->nkids) p_unexpected(p);
    return n;
}

static Node *parse_pipeline(Parser *p) {
    skip_ws(p);
    bool bang = false, timed = false;
    for (;;) {
        if (eat_word(p, "!")) bang = !bang;
        else if (eat_word(p, "time")) {
            timed = true;
            skip_ws(p);
            if (!strncmp(p->s + p->i, "-p", 2) && is_meta(p->s[p->i + 2])) p->i += 2;
        } else break;
    }
    Node *first = parse_command(p);
    skip_ws(p);
    const char *op = peek_op(p);
    if (!op || (strcmp(op, "|") && strcmp(op, "|&"))) {
        if (!bang && !timed) return first;
        Node *pn = new_node(N_PIPE, first->line);
        node_add(pn, first, false);
        pn->errpipe = xcalloc(1, sizeof(bool));
        pn->bang = bang;
        pn->timed = timed;
        return pn;
    }
    Node *pn = new_node(N_PIPE, first->line);
    pn->bang = bang;
    pn->timed = timed;
    node_add(pn, first, false);
    for (;;) {
        skip_ws(p);
        op = peek_op(p);
        if (!op || (strcmp(op, "|") && strcmp(op, "|&"))) break;
        pn->errpipe = xrealloc(pn->errpipe, pn->nkids * sizeof(bool));
        pn->errpipe[pn->nkids - 1] = !strcmp(op, "|&");
        p->i += strlen(op);
        skip_linebreaks(p);
        node_add(pn, parse_command(p), false);
    }
    pn->errpipe = xrealloc(pn->errpipe, pn->nkids * sizeof(bool));
    pn->errpipe[pn->nkids - 1] = false;
    return pn;
}

static Node *parse_and_or(Parser *p) {
    Node *n = parse_pipeline(p);
    for (;;) {
        skip_ws(p);
        int type;
        if (!strncmp(p->s + p->i, "&&", 2)) type = N_AND;
        else if (!strncmp(p->s + p->i, "||", 2)) type = N_OR;
        else return n;
        p->i += 2;
        skip_linebreaks(p);
        Node *x = new_node(type, n->line);
        x->a = n;
        x->b = parse_pipeline(p);
        n = x;
    }
}

// --- [[ ]]

static Cond *cond_or(Parser *p);

static bool cond_at(Parser *p, const char *t) {
    skip_linebreaks(p);
    size_t n = strlen(t);
    return !strncmp(p->s + p->i, t, n);
}

static char *cond_word(Parser *p) {
    skip_linebreaks(p);
    if (cond_at(p, "]]") && is_meta(p->s[p->i + 2])) p_unexpected(p);
    char *w = read_word(p);
    if (!w) p_unexpected(p);
    return w;
}

// The right side of =~: everything up to blank at paren depth 0.
static char *cond_regex(Parser *p) {
    skip_ws(p);
    int start = p->i, i = p->i, depth = 0;
    for (;;) {
        char c = p->s[i];
        if (!c) break;
        if ((c == ' ' || c == '\t' || c == '\n') && depth == 0) break;
        if (c == '\\' && p->s[i + 1]) i += 2;
        else if (c == '\'') i = skip_sq(p, i);
        else if (c == '"') i = skip_dq(p, i);
        else if (c == '$') i = skip_dollar(p, i, false);
        else if (c == '(') depth++, i++;
        else if (c == ')') {
            if (depth == 0) break;
            depth--, i++;
        } else if ((c == '&' || c == '|') && depth == 0 && p->s[i + 1] == c) break;
        else i++;
    }
    if (i == start) p_unexpected(p);
    p->i = i;
    return xstrndup(p->s + start, i - start);
}

static bool is_cond_unary(const char *w) {
    return w[0] == '-' && w[1] && !w[2] && strchr("abcdefghknoprstuvwxzGLNOSR", w[1]);
}
static bool is_cond_binary(const char *w) {
    static const char *b[] = {"=",   "==",  "!=",  "=~",  "<",   ">",   "-eq", "-ne", "-lt",
                              "-le", "-gt", "-ge", "-nt", "-ot", "-ef", 0};
    for (int k = 0; b[k]; k++)
        if (!strcmp(w, b[k])) return true;
    return false;
}

static Cond *cond_new(int type) {
    Cond *c = xcalloc(1, sizeof(Cond));
    c->type = type;
    return c;
}

static Cond *cond_prim(Parser *p) {
    skip_linebreaks(p);
    if (p->s[p->i] == '!' && is_meta(p->s[p->i + 1]) && p->s[p->i + 1] != '(') {
        p->i++;
        Cond *c = cond_new(C_NOT);
        c->l = cond_prim(p);
        return c;
    }
    if (p->s[p->i] == '!' && p->s[p->i + 1] == '(') {
        p->i++;
        Cond *c = cond_new(C_NOT);
        c->l = cond_prim(p);
        return c;
    }
    if (p->s[p->i] == '(') {
        p->i++;
        Cond *c = cond_or(p);
        skip_linebreaks(p);
        if (p->s[p->i] != ')') p_unexpected(p);
        p->i++;
        return c;
    }
    char *w = cond_word(p);
    if (is_cond_unary(w)) {
        skip_ws(p);
        if (!(cond_at(p, "]]") && is_meta(p->s[p->i + 2])) && !cond_at(p, "&&") && !cond_at(p, "||") &&
            !cond_at(p, ")")) {
            Cond *c = cond_new(C_UNARY);
            c->op = w;
            c->a = cond_word(p);
            return c;
        }
    }
    skip_ws(p);
    // binary operator?
    const char *s = p->s + p->i;
    char *op = 0;
    if (*s == '<' || *s == '>') {
        op = xstrndup(s, 1);
        p->i++;
    } else if (!(cond_at(p, "]]") && is_meta(p->s[p->i + 2])) && !cond_at(p, "&&") && !cond_at(p, "||") &&
               *s != ')' && *s) {
        int save = p->i;
        char *o = read_word(p);
        if (o && is_cond_binary(o)) op = o;
        else {
            free(o);
            p->i = save;
            p_unexpected(p);
        }
    }
    if (!op) {
        Cond *c = cond_new(C_WORD);
        c->a = w;
        return c;
    }
    Cond *c = cond_new(C_BINARY);
    c->op = op;
    c->a = w;
    c->b = !strcmp(op, "=~") ? cond_regex(p) : cond_word(p);
    return c;
}

static Cond *cond_and(Parser *p) {
    Cond *l = cond_prim(p);
    while (cond_at(p, "&&")) {
        p->i += 2;
        Cond *c = cond_new(C_AND);
        c->l = l;
        c->r = cond_prim(p);
        l = c;
    }
    return l;
}

static Cond *cond_or(Parser *p) {
    Cond *l = cond_and(p);
    while (cond_at(p, "||")) {
        p->i += 2;
        Cond *c = cond_new(C_OR);
        c->l = l;
        c->r = cond_and(p);
        l = c;
    }
    return l;
}

// --- compound commands

static Node *parse_if(Parser *p, int line) {
    Node *n = new_node(N_IF, line);
    n->a = parse_body(p);
    expect_word(p, "then");
    n->b = parse_body(p);
    skip_linebreaks(p);
    if (eat_word(p, "elif")) {
        n->c = parse_if(p, p_line(p));
        return n; // the nested if consumed the fi
    }
    if (eat_word(p, "else")) n->c = parse_body(p);
    expect_word(p, "fi");
    return n;
}

static Node *parse_do_group(Parser *p) {
    skip_linebreaks(p);
    if (eat_word(p, "{")) {
        Node *b = parse_body(p);
        expect_word(p, "}");
        return b;
    }
    expect_word(p, "do");
    Node *b = parse_body(p);
    expect_word(p, "done");
    return b;
}

static char *read_until_dparen(Parser *p, char stop, int *end) {
    // Reads arithmetic text up to `stop' at paren depth 0 (for (( ; ; )) parts).
    Str b = {0};
    int depth = 0;
    for (;;) {
        char c = p->s[p->i];
        if (!c) p_eof(p);
        if (c == '(') depth++;
        if (c == ')') {
            if (depth == 0) {
                if (stop == ')' && p->s[p->i + 1] == ')') {
                    p->i += 2;
                    *end = 1;
                    break;
                }
                p_unexpected(p);
            }
            depth--;
        }
        if (c == stop && depth == 0 && stop != ')') {
            p->i++;
            break;
        }
        if (c == '\n') p_line(p);
        sb_putc(&b, c);
        p->i++;
    }
    return sb_take(&b);
}

static Node *parse_for(Parser *p, int line) {
    skip_ws(p);
    if (!strncmp(p->s + p->i, "((", 2)) {
        p->i += 2;
        Node *n = new_node(N_AFOR, line);
        int end = 0;
        n->s1 = read_until_dparen(p, ';', &end);
        n->s2 = read_until_dparen(p, ';', &end);
        n->s3 = read_until_dparen(p, ')', &end);
        skip_ws(p);
        if (p->s[p->i] == ';') p->i++;
        n->a = parse_do_group(p);
        return n;
    }
    Node *n = new_node(N_FOR, line);
    char *name = read_word(p);
    if (!name || !is_name(name)) {
        free(name);
        p_fail(p, "syntax error: `%s': not a valid identifier", "for");
    }
    n->name = name;
    skip_linebreaks(p);
    if (eat_word(p, "in")) {
        n->has_in = true;
        for (;;) {
            skip_ws(p);
            char c = p->s[p->i];
            if (c == ';') {
                p->i++;
                break;
            }
            if (c == '\n') {
                consume_newline(p);
                break;
            }
            if (!c) p_eof(p);
            char *w = read_word(p);
            if (!w) p_unexpected(p);
            list_add(&n->words, w);
        }
    } else {
        skip_ws(p);
        if (p->s[p->i] == ';') p->i++;
    }
    n->a = parse_do_group(p);
    return n;
}

static Node *parse_case(Parser *p, int line) {
    Node *n = new_node(N_CASE, line);
    skip_ws(p);
    n->name = read_word(p);
    if (!n->name) p_unexpected(p);
    expect_word(p, "in");
    for (;;) {
        skip_linebreaks(p);
        if (eat_word(p, "esac")) break;
        if (!p->s[p->i]) p_eof(p);
        n->items = xrealloc(n->items, (n->nitems + 1) * sizeof(CaseItem));
        CaseItem *it = &n->items[n->nitems++];
        memset(it, 0, sizeof(*it));
        skip_ws(p);
        if (p->s[p->i] == '(') p->i++;
        for (;;) {
            skip_ws(p);
            char *w = read_word(p);
            if (!w) p_unexpected(p);
            list_add(&it->pats, w);
            skip_ws(p);
            if (p->s[p->i] == '|') {
                p->i++;
                continue;
            }
            if (p->s[p->i] == ')') {
                p->i++;
                break;
            }
            p_unexpected(p);
        }
        it->body = parse_list(p);
        skip_linebreaks(p);
        if (!strncmp(p->s + p->i, ";;&", 3)) p->i += 3, it->term = 2;
        else if (!strncmp(p->s + p->i, ";;", 2)) p->i += 2, it->term = 0;
        else if (!strncmp(p->s + p->i, ";&", 2)) p->i += 2, it->term = 1;
        else if (peek_word(p, "esac")) {
        } else p_unexpected(p);
    }
    return n;
}

static Node *parse_funcdef(Parser *p, char *name, int start, int line) {
    skip_linebreaks(p);
    Node *n = new_node(N_FUNC, line);
    n->name = name;
    Node *body = parse_command(p);
    if (body->type == N_SIMPLE) p_fail(p, "syntax error near unexpected token `%s'", "newline");
    n->a = body;
    n->src = xstrndup(p->s + start, p->i - start);
    return n;
}

static bool is_assignment_word(const char *w) {
    int k = name_len(w);
    if (!k) return false;
    if (w[k] == '[') {
        int depth = 0;
        for (; w[k]; k++) {
            if (w[k] == '[') depth++;
            else if (w[k] == ']' && --depth == 0) break;
        }
        if (!w[k]) return false;
        k++;
    }
    if (w[k] == '+') k++;
    return w[k] == '=';
}

// Replaces an alias at the current position by its value.
static bool try_alias(Parser *p) {
    if (!sh_expand_aliases || !aliases) return false;
    int i = p->i, n = 0;
    while (p->s[i + n] && !is_meta(p->s[i + n]) && !strchr("'\"\\$`=", p->s[i + n])) n++;
    if (!n || !is_meta(p->s[i + n])) return false;
    char name[256] = {0};
    if (n >= (int)sizeof(name)) return false;
    memcpy(name, p->s + i, n);
    name[n] = 0;
    Alias *a = alias_find(name);
    if (!a) return false;
    if (p->alias_guard_pos == i && ++p->alias_count > 16) return false;
    if (p->alias_guard_pos != i) p->alias_count = 0;
    p->alias_guard_pos = i;
    Str b = {0};
    sb_putn(&b, p->s, i);
    sb_puts(&b, a->val);
    sb_puts(&b, p->s + i + n);
    free(p->s);
    p->len = b.n;
    p->s = sb_take(&b);
    if (p->lc_pos > i) p->lc_pos = 0, p->lc_line = p->base_line;
    return true;
}

static Node *parse_simple(Parser *p) {
    Node *n = new_node(N_SIMPLE, p_line(p));
    Redir **tail = &n->redirs;
    int first_pos = -1;
    for (;;) {
        skip_ws(p);
        if (parse_redir(p, &tail)) continue;
        char c = p->s[p->i];
        if (is_meta(c)) {
            if (c == '(' && n->words.n == 1 && !n->assigns.n) {
                // name () compound
                int save = p->i;
                p->i++;
                skip_ws(p);
                if (p->s[p->i] == ')') {
                    p->i++;
                    char *name = n->words.v[0];
                    n->words.v[0] = 0;
                    n->words.n = 0;
                    int start = first_pos >= 0 ? first_pos : save;
                    node_free(n);
                    return parse_funcdef(p, name, start, p_line(p));
                }
                p->i = save;
            }
            break;
        }
        if (!n->words.n && !n->assigns.n && try_alias(p)) continue;
        if (!n->words.n) first_pos = p->i;
        char *w = read_word(p);
        if (!w) break;
        if (!n->words.n && is_assignment_word(w)) list_add(&n->assigns, w);
        else list_add(&n->words, w);
    }
    if (!n->words.n && !n->assigns.n && !n->redirs) p_unexpected(p);
    return n;
}

static Node *parse_command(Parser *p) {
    skip_ws(p);
    int line = p_line(p);
    Node *n = 0;
    char c = p->s[p->i];
    if (!c) p_eof(p);
    if (c == '(' && p->s[p->i + 1] == '(') {
        // (( arithmetic )), unless it turns out to be nested subshells
        int save = p->i;
        p->i += 2;
        int depth = 0, j = p->i;
        bool ok = false;
        for (; p->s[j]; j++) {
            if (p->s[j] == '(') depth++;
            else if (p->s[j] == ')') {
                if (depth == 0) {
                    ok = p->s[j + 1] == ')';
                    break;
                }
                depth--;
            }
        }
        if (!p->s[j]) p_eof(p);
        if (ok) {
            n = new_node(N_ARITH, line);
            n->s1 = xstrndup(p->s + p->i, j - p->i);
            p->i = j + 2;
        } else p->i = save;
    }
    if (!n && c == '(') {
        p->i++;
        n = new_node(N_SUB, line);
        n->a = parse_body(p);
        skip_linebreaks(p);
        if (p->s[p->i] != ')') p_unexpected(p);
        p->i++;
    } else if (!n && eat_word(p, "{")) {
        n = new_node(N_GROUP, line);
        n->a = parse_body(p);
        expect_word(p, "}");
    } else if (!n && eat_word(p, "if")) {
        n = parse_if(p, line);
    } else if (!n && (peek_word(p, "while") || peek_word(p, "until"))) {
        n = new_node(peek_word(p, "while") ? N_WHILE : N_UNTIL, line);
        p->i += 5;
        n->a = parse_body(p);
        expect_word(p, "do");
        n->b = parse_body(p);
        expect_word(p, "done");
    } else if (!n && eat_word(p, "for")) {
        n = parse_for(p, line);
    } else if (!n && eat_word(p, "case")) {
        n = parse_case(p, line);
    } else if (!n && eat_word(p, "[[")) {
        n = new_node(N_COND, line);
        p->in_cond = true;
        n->cond = cond_or(p);
        p->in_cond = false;
        skip_linebreaks(p);
        if (!eat_word(p, "]]")) p_unexpected(p);
    } else if (!n && eat_word(p, "function")) {
        skip_ws(p);
        int start = p->i - 8;
        char *name = read_word(p);
        if (!name) p_unexpected(p);
        skip_ws(p);
        if (p->s[p->i] == '(') {
            p->i++;
            skip_ws(p);
            if (p->s[p->i] != ')') p_unexpected(p);
            p->i++;
        }
        return parse_funcdef(p, name, start, line);
    } else if (!n) {
        for (int k = 0; stop_words[k]; k++)
            if (peek_word(p, stop_words[k])) p_unexpected(p);
        return parse_simple(p);
    }
    parse_trailing_redirs(p, n);
    return n;
}

static void parser_init(Parser *p, const char *src, int line) {
    memset(p, 0, sizeof(*p));
    p->s = xstrdup(src);
    p->len = strlen(src);
    p->base_line = p->lc_line = line;
    p->alias_guard_pos = -1;
}

// Parses one complete command (up to a newline). Returns NULL at the end of
// input; on a syntax error returns NULL and sets *error.
static Node *parse_complete(Parser *p, bool *error) {
    *error = false;
    if (setjmp(p->jb)) {
        *error = true;
        return 0;
    }
    skip_linebreaks(p);
    if (!p->s[p->i]) return 0;
    Node *list = new_node(N_LIST, p_line(p));
    for (;;) {
        Node *n = parse_and_or(p);
        skip_ws(p);
        char c = p->s[p->i];
        if (c == ';' && p->s[p->i + 1] != ';' && p->s[p->i + 1] != '&') {
            p->i++;
            node_add(list, n, false);
        } else if (c == '&' && p->s[p->i + 1] != '&' && p->s[p->i + 1] != '>') {
            p->i++;
            node_add(list, n, true);
        } else {
            node_add(list, n, false);
            if (c == '\n') {
                consume_newline(p);
                if (p->incomplete) p_eof(p);
                break;
            }
            if (!c) {
                if (p->npending) {
                    read_heredocs(p);
                    if (p->incomplete) p_eof(p);
                }
                break;
            }
            p_unexpected(p);
        }
        skip_ws(p);
        if (p->s[p->i] == '\n') {
            consume_newline(p);
            if (p->incomplete) p_eof(p);
            break;
        }
        if (!p->s[p->i]) break;
    }
    return list;
}

// Parses a whole string as one list (for eval-like uses: $( ), traps).
static Node *parse_all(const char *src, int line, char *err, size_t errlen, bool *incomplete) {
    Parser p;
    parser_init(&p, src, line);
    if (incomplete) *incomplete = false;
    if (setjmp(p.jb)) {
        snprintf(err, errlen, "%s", p.err);
        if (incomplete) *incomplete = p.incomplete;
        free(p.s);
        return 0;
    }
    Node *n = parse_list(&p);
    skip_linebreaks(&p);
    if (p.s[p.i]) p_unexpected(&p);
    if (p.npending) read_heredocs(&p);
    free(p.s);
    return n;
}

// --- pattern matching -----------------------------------------------------------
// Glob patterns (* ? [...]) with \ escapes, for case, [[ == ]], ${var#pat},
// and pathname expansion.

static int ceq(int a, int b, bool nocase) {
    if (nocase) return tolower(a) == tolower(b);
    return a == b;
}

static bool class_match(const char *name, int n, int c) {
    struct {
        const char *name;
        int (*fn)(int);
    } classes[] = {{"alnum", isalnum}, {"alpha", isalpha}, {"blank", 0},       {"cntrl", iscntrl},
                   {"digit", isdigit}, {"graph", isgraph}, {"lower", islower}, {"print", isprint},
                   {"punct", ispunct}, {"space", isspace}, {"upper", isupper}, {"xdigit", isxdigit}};
    for (int k = 0; k < 12; k++)
        if ((int)strlen(classes[k].name) == n && !strncmp(classes[k].name, name, n)) {
            if (!classes[k].fn) return c == ' ' || c == '\t';
            return classes[k].fn(c) != 0;
        }
    return false;
}

// Matches c against the bracket expression at *pp (just after `['). Returns
// -1 if the bracket is not closed (then `[' is an ordinary character).
static int bracket_match(const char **pp, int c, bool nocase) {
    const char *p = *pp;
    bool neg = false, ok = false;
    if (*p == '!' || *p == '^') {
        neg = true;
        p++;
    }
    bool first = true;
    for (;;) {
        if (!*p) return -1;
        if (*p == ']' && !first) break;
        first = false;
        if (p[0] == '[' && p[1] == ':') {
            const char *e = strstr(p + 2, ":]");
            if (e) {
                if (class_match(p + 2, e - p - 2, c)) ok = true;
                p = e + 2;
                continue;
            }
        }
        int lo = (unsigned char)*p;
        if (lo == '\\' && p[1]) lo = (unsigned char)*++p;
        p++;
        if (p[0] == '-' && p[1] && p[1] != ']') {
            int hi = (unsigned char)p[1];
            if (hi == '\\' && p[2]) hi = (unsigned char)p[2], p++;
            p += 2;
            if (nocase) {
                int lc = tolower(c), uc = toupper(c);
                if ((lc >= lo && lc <= hi) || (uc >= lo && uc <= hi)) ok = true;
            } else if (c >= lo && c <= hi) ok = true;
        } else if (ceq(lo, c, nocase)) ok = true;
    }
    *pp = p + 1;
    return ok != neg;
}

static bool pmatch_n(const char *p, const char *s, const char *end, bool nocase) {
    while (*p) {
        switch (*p) {
        case '*':
            while (*p == '*') p++;
            if (!*p) return true;
            for (;;) {
                if (pmatch_n(p, s, end, nocase)) return true;
                if (s >= end) return false;
                s++;
            }
        case '?':
            if (s >= end) return false;
            p++;
            s++;
            break;
        case '[': {
            if (s >= end) return false;
            const char *q = p + 1;
            int r = bracket_match(&q, (unsigned char)*s, nocase);
            if (r < 0) {
                if (*s != '[') return false;
                p++;
                s++;
                break;
            }
            if (!r) return false;
            p = q;
            s++;
            break;
        }
        case '\\':
            if (p[1]) p++;
            // fall through
        default:
            if (s >= end || !ceq((unsigned char)*p, (unsigned char)*s, nocase)) return false;
            p++;
            s++;
        }
    }
    return s == end;
}

static bool pmatch(const char *pat, const char *s) { return pmatch_n(pat, s, s + strlen(s), sh_nocasematch); }

static bool has_glob_chars(const char *p) {
    for (; *p; p++) {
        if (*p == '\\' && p[1]) {
            p++;
            continue;
        }
        if (*p == '*' || *p == '?' || *p == '[') return true;
    }
    return false;
}

static char *unescape_pattern(const char *p) {
    Str b = {0};
    for (; *p; p++) {
        if (*p == '\\' && p[1]) p++;
        sb_putc(&b, *p);
    }
    return sb_take(&b);
}

static int str_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

// Pathname expansion. Returns the number of matches added to out.
static int glob_expand(const char *pat, List *out) {
    List cur = {0};
    const char *p = pat;
    if (*p == '/') {
        list_add(&cur, xstrdup("/"));
        while (*p == '/') p++;
    } else list_add(&cur, xstrdup(""));
    while (*p) {
        const char *e = p;
        while (*e && *e != '/') {
            if (*e == '\\' && e[1]) e++;
            e++;
        }
        char *comp = xstrndup(p, e - p);
        bool last = !*e;
        List next = {0};
        if (has_glob_chars(comp)) {
            for (int k = 0; k < cur.n; k++) {
                DIR *d = opendir(cur.v[k][0] ? cur.v[k] : ".");
                if (!d) continue;
                struct dirent *de;
                List names = {0};
                while ((de = readdir(d))) {
                    const char *nm = de->d_name;
                    if (!strcmp(nm, ".") || !strcmp(nm, "..")) {
                        if (comp[0] != '.') continue;
                    } else if (nm[0] == '.' && comp[0] != '.' && !(comp[0] == '\\' && comp[1] == '.') && !sh_dotglob)
                        continue;
                    if (!pmatch_n(comp, nm, nm + strlen(nm), sh_nocaseglob)) continue;
                    list_add(&names, xstrdup(nm));
                }
                closedir(d);
                for (int j = 0; j < names.n; j++) {
                    Str b = {0};
                    sb_puts(&b, cur.v[k]);
                    sb_puts(&b, names.v[j]);
                    if (!last) {
                        struct stat st;
                        if (stat(b.s, &st) || !S_ISDIR(st.st_mode)) {
                            free(b.s);
                            continue;
                        }
                        sb_putc(&b, '/');
                    }
                    list_add(&next, sb_take(&b));
                }
                list_free(&names);
            }
        } else {
            char *lit = unescape_pattern(comp);
            for (int k = 0; k < cur.n; k++) {
                Str b = {0};
                sb_puts(&b, cur.v[k]);
                sb_puts(&b, lit);
                if (!last) sb_putc(&b, '/');
                list_add(&next, sb_take(&b));
            }
            free(lit);
        }
        free(comp);
        list_free(&cur);
        cur = next;
        p = e;
        while (*p == '/') p++;
        if (!*p && *e == '/') {
            // pattern ends with '/': keep the slashes (already added)
        }
    }
    int added = 0;
    if (cur.n) qsort(cur.v, cur.n, sizeof(char *), str_cmp);
    for (int k = 0; k < cur.n; k++) {
        struct stat st;
        if (lstat(cur.v[k], &st) && stat(cur.v[k], &st)) continue;
        list_add(out, xstrdup(cur.v[k]));
        added++;
    }
    list_free(&cur);
    return added;
}

// --- regular expressions (for [[ =~ ]]) ----------------------------------------
// POSIX extended syntax with backtracking: . [] * + ? {m,n} | () ^ $ and
// \ escapes, capturing groups for BASH_REMATCH.

enum { RX_CHAR, RX_ANY, RX_CLASS, RX_GROUP, RX_BOL, RX_EOL, RX_ALT, RX_CAT, RX_REP, RX_EMPTY };
typedef struct Rx {
    int type;
    int c;          // RX_CHAR
    char *cls;      // RX_CLASS: the bracket text after '['
    int group;      // RX_GROUP: capture index
    int min, max;   // RX_REP (max -1: no limit)
    struct Rx *a, *b;
} Rx;

typedef struct {
    const char *p;
    int ngroups;
    bool err;
} RxParse;

static Rx *rx_new(int type) {
    Rx *r = xcalloc(1, sizeof(Rx));
    r->type = type;
    return r;
}
static void rx_free(Rx *r) {
    if (!r) return;
    rx_free(r->a);
    rx_free(r->b);
    free(r->cls);
    free(r);
}

static Rx *rx_alt(RxParse *rp);

static Rx *rx_atom(RxParse *rp) {
    char c = *rp->p;
    if (c == '(') {
        rp->p++;
        Rx *g = rx_new(RX_GROUP);
        g->group = ++rp->ngroups;
        g->a = rx_alt(rp);
        if (*rp->p != ')') rp->err = true;
        else rp->p++;
        return g;
    }
    if (c == '.') {
        rp->p++;
        return rx_new(RX_ANY);
    }
    if (c == '^') {
        rp->p++;
        return rx_new(RX_BOL);
    }
    if (c == '$') {
        rp->p++;
        return rx_new(RX_EOL);
    }
    if (c == '[') {
        const char *q = rp->p + 1;
        if (*q == '^' || *q == '!') q++;
        if (*q == ']') q++;
        while (*q && *q != ']') {
            if (q[0] == '[' && (q[1] == ':' || q[1] == '.' || q[1] == '=')) {
                const char *e = strstr(q + 2, q[1] == ':' ? ":]" : q[1] == '.' ? ".]" : "=]");
                if (e) {
                    q = e + 2;
                    continue;
                }
            }
            q++;
        }
        if (!*q) {
            rp->err = true;
            return rx_new(RX_EMPTY);
        }
        Rx *r = rx_new(RX_CLASS);
        r->cls = xstrndup(rp->p + 1, q - rp->p); // includes the closing ]
        // In POSIX brackets a backslash is literal; the matcher treats it as an
        // escape, so double it.
        Str b = {0};
        for (char *s = r->cls; *s; s++) {
            if (*s == '\\') sb_putc(&b, '\\');
            sb_putc(&b, *s);
        }
        free(r->cls);
        r->cls = sb_take(&b);
        rp->p = q + 1;
        return r;
    }
    if (c == '\\' && rp->p[1]) {
        rp->p += 2;
        Rx *r = rx_new(RX_CHAR);
        char e = rp->p[-1];
        if (e == 'd' || e == 'w' || e == 's' || e == 'D' || e == 'W' || e == 'S') {
            r->type = RX_CLASS;
            const char *cls = e == 'd' ? "[:digit:]]" : e == 'w' ? "[:alnum:]_]" : e == 's' ? "[:space:]]"
                              : e == 'D' ? "^[:digit:]]" : e == 'W' ? "^[:alnum:]_]" : "^[:space:]]";
            r->cls = xstrdup(cls);
            return r;
        }
        r->c = (unsigned char)e;
        return r;
    }
    rp->p++;
    Rx *r = rx_new(RX_CHAR);
    r->c = (unsigned char)c;
    return r;
}

static Rx *rx_piece(RxParse *rp) {
    Rx *a = rx_atom(rp);
    for (;;) {
        char c = *rp->p;
        int min, max;
        if (c == '*') min = 0, max = -1, rp->p++;
        else if (c == '+') min = 1, max = -1, rp->p++;
        else if (c == '?') min = 0, max = 1, rp->p++;
        else if (c == '{' && isdigit((unsigned char)rp->p[1])) {
            char *e;
            min = strtol(rp->p + 1, &e, 10);
            max = min;
            if (*e == ',') {
                e++;
                if (isdigit((unsigned char)*e)) max = strtol(e, &e, 10);
                else max = -1;
            }
            if (*e != '}') return a;
            rp->p = e + 1;
        } else return a;
        Rx *r = rx_new(RX_REP);
        r->min = min;
        r->max = max;
        r->a = a;
        a = r;
    }
}

static Rx *rx_cat(RxParse *rp) {
    Rx *r = 0;
    while (*rp->p && *rp->p != '|' && *rp->p != ')') {
        Rx *x = rx_piece(rp);
        if (!r) r = x;
        else {
            Rx *c = rx_new(RX_CAT);
            c->a = r;
            c->b = x;
            r = c;
        }
    }
    return r ? r : rx_new(RX_EMPTY);
}

static Rx *rx_alt(RxParse *rp) {
    Rx *r = rx_cat(rp);
    while (*rp->p == '|') {
        rp->p++;
        Rx *a = rx_new(RX_ALT);
        a->a = r;
        a->b = rx_cat(rp);
        r = a;
    }
    return r;
}

typedef struct {
    const char *start, *end;
    const char *gs[32], *ge[32];
    int steps;
} RxState;

typedef struct RxCont {
    bool (*fn)(RxState *st, const char *s, struct RxCont *k);
    Rx *node;
    struct RxCont *next;
    int count; // repetitions done (RX_REP)
    const char *last; // position at the previous repetition (to stop empty loops)
} RxCont;

static bool rx_m(RxState *st, Rx *r, const char *s, RxCont *k);

static bool rx_k(RxState *st, const char *s, RxCont *k) {
    if (!k) return true;
    return k->fn(st, s, k);
}

static bool k_seq(RxState *st, const char *s, RxCont *k) { return rx_m(st, k->node, s, k->next); }

static bool k_group_end(RxState *st, const char *s, RxCont *k) {
    int g = k->node->group;
    const char *old = g < 32 ? st->ge[g] : 0;
    if (g < 32) st->ge[g] = s;
    if (rx_k(st, s, k->next)) return true;
    if (g < 32) st->ge[g] = old;
    return false;
}

static bool k_rep(RxState *st, const char *s, RxCont *k);

static bool rx_rep_try(RxState *st, Rx *r, const char *s, RxCont *k, int count, const char *last) {
    // Greedy: one more repetition first, then the rest.
    if ((r->max < 0 || count < r->max) && !(count > r->min && s == last)) {
        RxCont c = {k_rep, r, k, count + 1, s};
        if (rx_m(st, r->a, s, &c)) return true;
    }
    if (count >= r->min) return rx_k(st, s, k);
    return false;
}

static bool k_rep(RxState *st, const char *s, RxCont *k) {
    if (s == k->last && k->count > k->node->min) return false; // empty repetition
    return rx_rep_try(st, k->node, s, k->next, k->count, k->last);
}

static bool rx_m(RxState *st, Rx *r, const char *s, RxCont *k) {
    if (++st->steps > 2000000) return false;
    switch (r->type) {
    case RX_EMPTY: return rx_k(st, s, k);
    case RX_CHAR:
        if (s < st->end && ceq((unsigned char)*s, r->c, sh_nocasematch)) return rx_k(st, s + 1, k);
        return false;
    case RX_ANY:
        if (s < st->end) return rx_k(st, s + 1, k);
        return false;
    case RX_CLASS: {
        if (s >= st->end) return false;
        const char *q = r->cls;
        if (bracket_match(&q, (unsigned char)*s, sh_nocasematch) == 1) return rx_k(st, s + 1, k);
        return false;
    }
    case RX_BOL: return s == st->start && rx_k(st, s, k);
    case RX_EOL: return s == st->end && rx_k(st, s, k);
    case RX_GROUP: {
        int g = r->group;
        const char *old = g < 32 ? st->gs[g] : 0;
        if (g < 32) st->gs[g] = s;
        RxCont c = {k_group_end, r, k, 0, 0};
        if (rx_m(st, r->a, s, &c)) return true;
        if (g < 32) st->gs[g] = old;
        return false;
    }
    case RX_CAT: {
        RxCont c = {k_seq, r->b, k, 0, 0};
        return rx_m(st, r->a, s, &c);
    }
    case RX_ALT: return rx_m(st, r->a, s, k) || rx_m(st, r->b, s, k);
    case RX_REP: return rx_rep_try(st, r, s, k, 0, 0);
    }
    return false;
}

// Matches s against an ERE (unanchored). Returns 1 on a match, 0 if none,
// 2 if the expression is bad. Sets BASH_REMATCH.
static int regex_match(const char *re, const char *s) {
    RxParse rp = {re, 0, false};
    Rx *r = rx_alt(&rp);
    if (rp.err || *rp.p) {
        rx_free(r);
        return 2;
    }
    RxState st;
    memset(&st, 0, sizeof(st));
    st.start = s;
    st.end = s + strlen(s);
    int ok = 0;
    const char *ms = 0;
    for (const char *p = s; p <= st.end; p++) {
        memset(st.gs, 0, sizeof(st.gs));
        memset(st.ge, 0, sizeof(st.ge));
        // group 0: the whole match, recorded through a wrapping group
        Rx g = {RX_GROUP, 0, 0, 0, 0, 0, r, 0};
        if (rx_m(&st, &g, p, 0)) {
            ok = 1;
            ms = p;
            break;
        }
    }
    (void)ms;
    List vals = {0};
    if (ok) {
        int n = rp.ngroups < 31 ? rp.ngroups : 31;
        for (int g = 0; g <= n; g++) {
            if (st.gs[g] && st.ge[g]) list_add(&vals, xstrndup(st.gs[g], st.ge[g] - st.gs[g]));
            else list_add(&vals, xstrdup(""));
        }
    }
    Var *v = var_for_write("BASH_REMATCH");
    v->flags &= ~V_READONLY;
    arr_assign_list("BASH_REMATCH", vals.v, vals.n);
    list_free(&vals);
    rx_free(r);
    return ok;
}

// --- expansion ------------------------------------------------------------------
// A word is expanded into a buffer of characters, each with flags saying where
// it came from. Field splitting and globbing then look at the flags.

enum {
    F_Q = 1,     // quoted: literal, never split or globbed
    F_SPLIT = 2, // result of an unquoted expansion: split on IFS
    F_KEEP = 4,  // marker: the field exists even if empty ("" or '')
    F_BREAK = 8, // marker: field boundary ("$@")
};

enum {
    CX_DQ = 1,      // inside "..."
    CX_HEREDOC = 2, // here-document body: only $ ` \ are special
    CX_ASSIGN = 4,  // assignment value: ~ after : and =
    CX_ARITH = 8,   // inside $(( )): double quotes are dropped
    CX_NOTILDE = 16,
    CX_INBRACE = 32, // operand of ${...} inside "...": quotes nest
};

typedef struct {
    char *s;
    unsigned char *f;
    int n, cap;
} XB;

static void xb_add(XB *x, char c, int fl) {
    if (x->n + 1 >= x->cap) {
        x->cap = x->cap ? x->cap * 2 : 64;
        x->s = xrealloc(x->s, x->cap);
        x->f = xrealloc(x->f, x->cap);
    }
    x->s[x->n] = c;
    x->f[x->n] = fl;
    x->n++;
}
static void xb_adds(XB *x, const char *s, int fl) {
    for (; *s; s++) xb_add(x, *s, fl);
}
static void xb_mark(XB *x, int fl) { xb_add(x, 0, fl); }
static void xb_free(XB *x) {
    free(x->s);
    free(x->f);
    memset(x, 0, sizeof(*x));
}

static int at_expansions; // "$@"-like expansions seen (they decide their own fields)

static bool expand_raw(XB *x, const char *w, int len, int ctx);
static char *expand_str_ctx(const char *w, int len, int ctx);

// Runs scanners from the parser over a word, as a throwaway parser.
static int scan_with(const char *w, int i, int kind) {
    Parser p;
    memset(&p, 0, sizeof(p));
    p.s = (char *)w;
    p.len = strlen(w);
    p.alias_guard_pos = -1;
    if (setjmp(p.jb)) return -1;
    switch (kind) {
    case 0: return skip_dq(&p, i);
    case 1: return skip_param(&p, i, false);
    case 2: return skip_param(&p, i, true);
    case 3: return skip_bq(&p, i);
    case 4: return skip_arith(&p, i);
    case 5: return skip_cmdsub(&p, i);
    case 6: return skip_ansi(&p, i);
    }
    return -1;
}

// --- escapes ($'...', echo -e, printf)

static void put_utf8(Str *b, unsigned long c) {
    if (c < 0x80) sb_putc(b, c);
    else if (c < 0x800) {
        sb_putc(b, 0xc0 | (c >> 6));
        sb_putc(b, 0x80 | (c & 0x3f));
    } else if (c < 0x10000) {
        sb_putc(b, 0xe0 | (c >> 12));
        sb_putc(b, 0x80 | ((c >> 6) & 0x3f));
        sb_putc(b, 0x80 | (c & 0x3f));
    } else {
        sb_putc(b, 0xf0 | (c >> 18));
        sb_putc(b, 0x80 | ((c >> 12) & 0x3f));
        sb_putc(b, 0x80 | ((c >> 6) & 0x3f));
        sb_putc(b, 0x80 | (c & 0x3f));
    }
}

static int hexval(int c) {
    if (isdigit(c)) return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// mode 0: $'...'  (\nnn octal, \cX, \' \")
// mode 1: echo -e / printf %b (\0nnn octal, \c stops output)
// mode 2: printf format (\nnn octal)
static void decode_escapes(const char *s, int len, int mode, Str *out, bool *stop) {
    for (int i = 0; i < len; i++) {
        char c = s[i];
        if (c != '\\' || i + 1 >= len) {
            sb_putc(out, c);
            continue;
        }
        char e = s[++i];
        switch (e) {
        case 'a': sb_putc(out, 7); break;
        case 'b': sb_putc(out, 8); break;
        case 'e':
        case 'E': sb_putc(out, 27); break;
        case 'f': sb_putc(out, 12); break;
        case 'n': sb_putc(out, '\n'); break;
        case 'r': sb_putc(out, '\r'); break;
        case 't': sb_putc(out, '\t'); break;
        case 'v': sb_putc(out, 11); break;
        case '\\': sb_putc(out, '\\'); break;
        case '\'':
            if (mode == 0) sb_putc(out, '\'');
            else sb_putn(out, "\\'", 2);
            break;
        case '"':
            if (mode != 1) sb_putc(out, '"');
            else sb_putn(out, "\\\"", 2);
            break;
        case '?':
            if (mode == 0) sb_putc(out, '?');
            else sb_putn(out, "\\?", 2);
            break;
        case 'c':
            if (mode == 0 && i + 1 < len) {
                sb_putc(out, s[++i] & 0x1f);
                break;
            }
            if (mode == 1) {
                if (stop) *stop = true;
                return;
            }
            sb_putn(out, "\\c", 2);
            break;
        case 'x': {
            int v = 0, k = 0;
            while (k < 2 && i + 1 < len && hexval((unsigned char)s[i + 1]) >= 0) v = v * 16 + hexval((unsigned char)s[++i]), k++;
            if (!k) sb_putn(out, "\\x", 2);
            else sb_putc(out, v);
            break;
        }
        case 'u':
        case 'U': {
            unsigned long v = 0;
            int k = 0, max = e == 'u' ? 4 : 8;
            while (k < max && i + 1 < len && hexval((unsigned char)s[i + 1]) >= 0)
                v = v * 16 + hexval((unsigned char)s[++i]), k++;
            if (!k) {
                sb_putc(out, '\\');
                sb_putc(out, e);
            } else put_utf8(out, v);
            break;
        }
        default:
            if (e >= '0' && e <= '7') {
                int v = 0, k = 0, max = 3;
                if (mode == 1 && e == '0') {
                    max = 3;
                    i++;
                    while (k < max && i < len && s[i] >= '0' && s[i] <= '7') v = v * 8 + (s[i++] - '0'), k++;
                    i--;
                    sb_putc(out, v);
                    break;
                }
                if (mode == 1) {
                    sb_putc(out, '\\');
                    sb_putc(out, e);
                    break;
                }
                i--;
                while (k < max && i + 1 < len && s[i + 1] >= '0' && s[i + 1] <= '7') v = v * 8 + (s[++i] - '0'), k++;
                sb_putc(out, v);
                break;
            }
            sb_putc(out, '\\');
            sb_putc(out, e);
        }
    }
}

// --- command substitution

static int run(Node *n);
static int run_list_body(Node *n);
static void child_reset(void);

static char *read_all_fd(int fd) {
    Str b = {0};
    char buf[4096];
    ssize_t n;
    for (;;) {
        n = read(fd, buf, sizeof(buf));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        sb_putn(&b, buf, n);
    }
    return sb_take(&b);
}

static int wait_status(pid_t pid) {
    int st = 0;
    for (;;) {
        pid_t r = waitpid(pid, &st, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) return 127;
        break;
    }
    if (WIFEXITED(st)) return WEXITSTATUS(st);
    if (WIFSIGNALED(st)) return 128 + WTERMSIG(st);
    return 0;
}

static char *command_subst(const char *text) {
    // $(< file) reads the file without running anything.
    const char *t = text;
    while (*t == ' ' || *t == '\t' || *t == '\n') t++;
    if (*t == '<' && t[1] != '<' && t[1] != '&') {
        char err[256];
        Node *n = parse_all(text, lineno, err, sizeof(err), 0);
        if (n && n->nkids == 1 && n->kids[0]->type == N_SIMPLE && !n->kids[0]->words.n && !n->kids[0]->assigns.n &&
            n->kids[0]->redirs && !n->kids[0]->redirs->next && n->kids[0]->redirs->type == R_IN) {
            char *path = expand_str_ctx(n->kids[0]->redirs->word, strlen(n->kids[0]->redirs->word), 0);
            node_free(n);
            if (!path) return xstrdup("");
            int fd = open(path, O_RDONLY);
            if (fd < 0) {
                errmsg("%s: %s", path, strerror(errno));
                free(path);
                last_status = 1;
                return xstrdup("");
            }
            free(path);
            char *s = read_all_fd(fd);
            close(fd);
            size_t l = strlen(s);
            while (l && s[l - 1] == '\n') s[--l] = 0;
            last_status = 0;
            return s;
        }
        node_free(n);
    }
    char err[256];
    bool inc;
    Node *n = parse_all(text, lineno, err, sizeof(err), &inc);
    if (!n) {
        errmsg("command substitution: %s", err);
        last_status = 2;
        exp_error = true;
        return xstrdup("");
    }
    int fds[2];
    if (pipe(fds) < 0) {
        node_free(n);
        return xstrdup("");
    }
    flush_out();
    pid_t pid = fork();
    if (pid == 0) {
        close(fds[0]);
        if (fds[1] != 1) {
            dup2(fds[1], 1);
            close(fds[1]);
        }
        child_reset();
        int st = run_list_body(n);
        do_exit(st);
    }
    close(fds[1]);
    char *s = pid > 0 ? read_all_fd(fds[0]) : xstrdup("");
    close(fds[0]);
    node_free(n);
    last_status = pid > 0 ? wait_status(pid) : 127;
    size_t l = strlen(s);
    while (l && s[l - 1] == '\n') s[--l] = 0;
    return s;
}

// --- parameters

typedef struct {
    List vals;
    bool is_list; // $@ $* ${a[@]} ${a[*]}
    bool star;    // the * form
    bool set;     // the parameter is set
} PVal;

static void pval_free(PVal *v) { list_free(&v->vals); }

static void error_unbound(const char *name) {
    errmsg("%s: unbound variable", name);
    exp_error = true;
    exp_fatal = true;
}

// Collects the values of a parameter: name is a name, digits or a special
// character; sub is the subscript text (expanded here) or NULL.
static bool param_get(const char *name, const char *sub, PVal *pv) {
    memset(pv, 0, sizeof(*pv));
    char buf[64];
    if (!strcmp(name, "@") || !strcmp(name, "*")) {
        pv->is_list = true;
        pv->star = name[0] == '*';
        for (int k = 0; k < pos_n; k++) list_add(&pv->vals, xstrdup(pos_v[k]));
        pv->set = pos_n > 0;
        return true;
    }
    if (isdigit((unsigned char)name[0])) {
        int k = atoi(name);
        if (k == 0) {
            list_add(&pv->vals, xstrdup(script_name ? script_name : "bash"));
            pv->set = true;
        } else if (k <= pos_n) {
            list_add(&pv->vals, xstrdup(pos_v[k - 1]));
            pv->set = true;
        }
        return true;
    }
    if (!name[1] && strchr("#?-$!", name[0])) {
        switch (name[0]) {
        case '#': snprintf(buf, sizeof(buf), "%d", pos_n); break;
        case '?': snprintf(buf, sizeof(buf), "%d", last_status); break;
        case '$': snprintf(buf, sizeof(buf), "%d", (int)shell_pid); break;
        case '!':
            if (!last_bg) return true;
            snprintf(buf, sizeof(buf), "%d", (int)last_bg);
            break;
        case '-': {
            char *o = buf;
            if (opt_errexit) *o++ = 'e';
            if (opt_noglob) *o++ = 'f';
            if (opt_hashall) *o++ = 'h';
            if (interactive) *o++ = 'i';
            if (opt_noexec) *o++ = 'n';
            if (opt_nounset) *o++ = 'u';
            if (opt_verbose) *o++ = 'v';
            if (opt_xtrace) *o++ = 'x';
            *o++ = 'B';
            *o = 0;
            break;
        }
        }
        list_add(&pv->vals, xstrdup(buf));
        pv->set = true;
        return true;
    }
    if (!sub) {
        const char *v = var_get_buf(name, buf, sizeof(buf));
        if (v) {
            list_add(&pv->vals, xstrdup(v));
            pv->set = true;
        }
        return true;
    }
    Var *var = var_find(name);
    if (!strcmp(sub, "@") || !strcmp(sub, "*")) {
        pv->is_list = true;
        pv->star = sub[0] == '*';
        if (!var) return true;
        if (var->flags & V_ASSOC) {
            for (int k = 0; k < var->an; k++) list_add(&pv->vals, xstrdup(var->vals[k]));
        } else if (var->flags & V_ARRAY) {
            for (long k = 0; k < var->alen; k++)
                if (var->arr[k]) list_add(&pv->vals, xstrdup(var->arr[k]));
        } else if (var->val) list_add(&pv->vals, xstrdup(var->val));
        pv->set = pv->vals.n > 0;
        return true;
    }
    if (var && (var->flags & V_ASSOC)) {
        char *key = expand_str_ctx(sub, strlen(sub), CX_NOTILDE);
        if (!key) return false;
        const char *v = assoc_get(var, key);
        free(key);
        if (v) {
            list_add(&pv->vals, xstrdup(v));
            pv->set = true;
        }
        return true;
    }
    char *e = expand_str_ctx(sub, strlen(sub), CX_DQ | CX_ARITH);
    if (!e) return false;
    bool err = false;
    long long idx = arith_eval(e, &err);
    free(e);
    if (err) {
        exp_error = true;
        return false;
    }
    if (!var) {
        // ${name[i]} on a special variable such as RANDOM: element 0 only
        if (idx == 0) {
            const char *v = var_get_buf(name, buf, sizeof(buf));
            if (v) {
                list_add(&pv->vals, xstrdup(v));
                pv->set = true;
            }
        }
        return true;
    }
    if (idx < 0 && (var->flags & V_ARRAY) && var->alen + idx < 0) {
        errmsg("%s: bad array subscript", name);
        exp_error = true;
        return false;
    }
    const char *v = arr_get(var, idx);
    if (v) {
        list_add(&pv->vals, xstrdup(v));
        pv->set = true;
    }
    return true;
}

static char join_char(void) {
    const char *s = var_get("IFS");
    if (!s) return ' ';
    return s[0];
}

// Adds values to the buffer, quoted or ready for splitting.
static void emit_values(XB *x, PVal *pv, int ctx) {
    int fl = (ctx & (CX_DQ | CX_HEREDOC)) ? F_Q : F_SPLIT;
    if (!pv->is_list) {
        if (pv->vals.n) xb_adds(x, pv->vals.v[0], fl);
        return;
    }
    if (pv->star && (ctx & (CX_DQ | CX_HEREDOC))) {
        char j = join_char();
        for (int k = 0; k < pv->vals.n; k++) {
            if (k && j) xb_add(x, j, fl);
            xb_adds(x, pv->vals.v[k], fl);
        }
        return;
    }
    if (ctx & CX_DQ) at_expansions++;
    for (int k = 0; k < pv->vals.n; k++) {
        if (k) xb_mark(x, F_BREAK);
        if (ctx & CX_DQ) xb_mark(x, F_KEEP);
        xb_adds(x, pv->vals.v[k], fl);
    }
}


static char *quote_for_reuse(const char *s);

// Removes the shortest/longest prefix/suffix matching pat.
static char *trim_pattern(const char *v, const char *pat, bool suffix, bool longest) {
    size_t n = strlen(v);
    if (!suffix) {
        if (longest) {
            for (size_t k = n + 1; k-- > 0;)
                if (pmatch_n(pat, v, v + k, false)) return xstrdup(v + k);
        } else {
            for (size_t k = 0; k <= n; k++)
                if (pmatch_n(pat, v, v + k, false)) return xstrdup(v + k);
        }
    } else {
        if (longest) {
            for (size_t k = 0; k <= n; k++)
                if (pmatch_n(pat, v + k, v + n, false)) return xstrndup(v, k);
        } else {
            for (size_t k = n + 1; k-- > 0;)
                if (pmatch_n(pat, v + k, v + n, false)) return xstrndup(v, k);
        }
    }
    return xstrdup(v);
}

// ${v/pat/rep}: mode 0 first, 1 all, 2 anchored at start, 3 anchored at end.
static char *replace_pattern(const char *v, const char *pat, const char *rep, int mode) {
    Str b = {0};
    size_t n = strlen(v);
    if (mode == 2) {
        for (size_t k = n + 1; k-- > 0;)
            if (pmatch_n(pat, v, v + k, false)) {
                sb_puts(&b, rep);
                sb_puts(&b, v + k);
                return sb_take(&b);
            }
        return xstrdup(v);
    }
    if (mode == 3) {
        for (size_t k = 0; k <= n; k++)
            if (pmatch_n(pat, v + k, v + n, false)) {
                sb_putn(&b, v, k);
                sb_puts(&b, rep);
                return sb_take(&b);
            }
        return xstrdup(v);
    }
    if (!*pat) return xstrdup(v);
    size_t i = 0;
    bool done = false;
    while (i < n) {
        size_t best = 0;
        bool found = false;
        if (!done)
            for (size_t k = n; k > i; k--)
                if (pmatch_n(pat, v + i, v + k, false)) {
                    best = k;
                    found = true;
                    break;
                }
        if (found) {
            sb_puts(&b, rep);
            i = best;
            if (mode == 0) done = true;
        } else {
            sb_putc(&b, v[i++]);
        }
    }
    sb_putn(&b, "", 0);
    return sb_take(&b);
}

static char *case_convert(const char *v, const char *pat, bool upper, bool all) {
    char *s = xstrdup(v);
    for (char *p = s; *p; p++) {
        char one[2] = {*p, 0};
        if (!*pat || pmatch_n(pat, one, one + 1, false)) *p = upper ? toupper((unsigned char)*p) : tolower((unsigned char)*p);
        if (!all) break;
    }
    return s;
}

// Expands the operand of an operator into a string. pattern: escape quoted
// glob characters so that they match literally.
static char *expand_operand(const char *w, int len, int ctx, bool pattern) {
    XB x = {0};
    // a pattern inside "${v#pat}" is still a pattern; other operands keep the quotes
    int sub = (ctx & CX_DQ) && !pattern ? (CX_DQ | CX_NOTILDE | CX_INBRACE) : 0;
    if (!expand_raw(&x, w, len, sub)) {
        xb_free(&x);
        return 0;
    }
    Str b = {0};
    for (int k = 0; k < x.n; k++) {
        if (x.f[k] & (F_KEEP | F_BREAK)) {
            if (x.f[k] & F_BREAK) sb_putc(&b, ' ');
            continue;
        }
        char c = x.s[k];
        if (pattern && (x.f[k] & F_Q) && strchr("*?[]\\", c)) sb_putc(&b, '\\');
        else if (pattern && (x.f[k] & F_SPLIT) && c == '\\') sb_putc(&b, '\\');
        sb_putc(&b, c);
    }
    xb_free(&x);
    return sb_take(&b);
}

// Splits ${...} into parameter, subscript and the rest.
static bool parse_param_ref(const char *c, int len, char *name, size_t nsize, char **sub, int *consumed) {
    int i = 0;
    *sub = 0;
    if (i < len && (strchr("@*#?-$!", c[i]) && c[i])) {
        name[0] = c[i];
        name[1] = 0;
        *consumed = 1;
        return true;
    }
    if (isdigit((unsigned char)c[i])) {
        int k = 0;
        while (i < len && isdigit((unsigned char)c[i]) && k < (int)nsize - 1) name[k++] = c[i++];
        name[k] = 0;
        *consumed = i;
        return true;
    }
    int n = 0;
    while (i < len && is_name_char((unsigned char)c[i]) && (n || is_name_start((unsigned char)c[i]))) {
        if (n < (int)nsize - 1) name[n++] = c[i];
        i++;
    }
    name[n] = 0;
    if (!n) return false;
    if (i < len && c[i] == '[') {
        int depth = 0, j = i;
        for (; j < len; j++) {
            if (c[j] == '[') depth++;
            else if (c[j] == ']' && --depth == 0) break;
        }
        if (j >= len) return false;
        *sub = xstrndup(c + i + 1, j - i - 1);
        i = j + 1;
    }
    *consumed = i;
    return true;
}

static void bad_subst(const char *c, int len) {
    errmsg("${%.*s}: bad substitution", len, c);
    exp_error = true;
    exp_fatal = true;
}

static char *quote_value(const char *s);

// ${...}: c is the text between the braces.
static bool expand_brace(XB *x, const char *c, int len, int ctx) {
    char name[256] = {0};
    char *sub = 0;
    int used = 0;
    // ${#...}: length
    if (len > 1 && c[0] == '#') {
        if (parse_param_ref(c + 1, len - 1, name, sizeof(name), &sub, &used) && used == len - 1) {
            PVal pv;
            if (!param_get(name, sub, &pv)) {
                free(sub);
                return false;
            }
            if (!pv.set && opt_nounset && !pv.is_list) {
                error_unbound(name);
                free(sub);
                pval_free(&pv);
                return false;
            }
            long n;
            if (pv.is_list) n = pv.vals.n;
            else n = pv.vals.n ? (long)strlen(pv.vals.v[0]) : 0;
            // count characters, not bytes, for UTF-8
            if (!pv.is_list && pv.vals.n) {
                n = 0;
                for (const unsigned char *q = (const unsigned char *)pv.vals.v[0]; *q; q++)
                    if ((*q & 0xc0) != 0x80) n++;
            }
            char tmp[32];
            snprintf(tmp, sizeof(tmp), "%ld", n);
            xb_adds(x, tmp, (ctx & CX_DQ) ? F_Q : F_SPLIT);
            free(sub);
            pval_free(&pv);
            return true;
        }
    }
    // ${!...}: indirection, names with a prefix, or array keys
    bool indirect = false;
    if (len > 1 && c[0] == '!') {
        if (parse_param_ref(c + 1, len - 1, name, sizeof(name), &sub, &used)) {
            if (used == len - 2 && !sub && (c[len - 1] == '*' || c[len - 1] == '@') && is_name(name)) {
                // ${!prefix*}
                List names = {0};
                for (Scope *sc = scope; sc; sc = sc->up)
                    for (int b = 0; b < NBUCKET; b++)
                        for (Var *v = sc->b[b]; v; v = v->next) {
                            if (strncmp(v->name, name, strlen(name))) continue;
                            if (!v->val && !(v->flags & (V_ARRAY | V_ASSOC))) continue;
                            bool dup = false;
                            for (int k = 0; k < names.n; k++)
                                if (!strcmp(names.v[k], v->name)) dup = true;
                            if (!dup) list_add(&names, xstrdup(v->name));
                        }
                if (names.n) qsort(names.v, names.n, sizeof(char *), str_cmp);
                PVal pv = {names, true, c[len - 1] == '*', names.n > 0};
                emit_values(x, &pv, ctx);
                pval_free(&pv);
                return true;
            }
            if (used == len - 1 && sub && (!strcmp(sub, "@") || !strcmp(sub, "*"))) {
                // ${!arr[@]}: the keys
                Var *v = var_find(name);
                PVal pv = {{0}, true, sub[0] == '*', false};
                if (v) {
                    char tmp[32];
                    if (v->flags & V_ASSOC)
                        for (int k = 0; k < v->an; k++) list_add(&pv.vals, xstrdup(v->keys[k]));
                    else if (v->flags & V_ARRAY) {
                        for (long k = 0; k < v->alen; k++)
                            if (v->arr[k]) {
                                snprintf(tmp, sizeof(tmp), "%ld", k);
                                list_add(&pv.vals, xstrdup(tmp));
                            }
                    } else if (v->val) list_add(&pv.vals, xstrdup("0"));
                }
                emit_values(x, &pv, ctx);
                pval_free(&pv);
                free(sub);
                return true;
            }
            free(sub);
            sub = 0;
            indirect = true;
            c++;
            len--;
        }
    }
    if (!parse_param_ref(c, len, name, sizeof(name), &sub, &used)) {
        bad_subst(c - indirect, len + indirect);
        return false;
    }
    if (indirect) {
        // The value of the named parameter is the name to use.
        PVal pv;
        if (!param_get(name, sub, &pv)) {
            free(sub);
            return false;
        }
        free(sub);
        sub = 0;
        if (!pv.vals.n) {
            pval_free(&pv);
            if (opt_nounset) {
                error_unbound(name);
                return false;
            }
            return true;
        }
        char *target = xstrdup(pv.vals.v[0]);
        pval_free(&pv);
        int u2;
        if (!parse_param_ref(target, strlen(target), name, sizeof(name), &sub, &u2) || u2 != (int)strlen(target)) {
            errmsg("%s: invalid indirect expansion", target);
            exp_error = true;
            free(target);
            return false;
        }
        free(target);
    }
    PVal pv;
    if (!param_get(name, sub, &pv)) {
        free(sub);
        return false;
    }
    const char *op = c + used;
    int oplen = len - used;
    bool ok = true;
    bool null_val = !pv.set || (!pv.is_list && pv.vals.n && !pv.vals.v[0][0]);
    if (pv.is_list && pv.vals.n == 1 && !pv.vals.v[0][0]) null_val = true;

    if (oplen == 0) {
        if (!pv.set && opt_nounset && !pv.is_list) {
            error_unbound(name);
            ok = false;
        } else emit_values(x, &pv, ctx);
        goto done;
    }
    char o0 = op[0], o1 = oplen > 1 ? op[1] : 0;
    bool colon = o0 == ':' && o1 && strchr("-=?+", o1);
    char kind = colon ? o1 : o0;
    if (colon || strchr("-=?+", o0)) {
        const char *w = op + (colon ? 2 : 1);
        int wl = oplen - (colon ? 2 : 1);
        bool use_word = colon ? null_val : !pv.set;
        if (kind == '+') use_word = !use_word;
        if (kind == '-' || kind == '+') {
            if (use_word) ok = expand_raw(x, w, wl, (ctx & CX_DQ) ? (CX_DQ | CX_INBRACE) : (ctx & CX_HEREDOC));
            else if (kind == '-') emit_values(x, &pv, ctx);
        } else if (kind == '=') {
            if (use_word) {
                char *val = expand_operand(w, wl, ctx, false);
                if (!val) ok = false;
                else {
                    if (isdigit((unsigned char)name[0]) || (!name[1] && strchr("@*#?-$!", name[0]))) {
                        errmsg("$%s: cannot assign in this way", name);
                        exp_error = true;
                        ok = false;
                    } else if (sub) {
                        Var *v = var_for_write(name);
                        if (v->flags & V_ASSOC) assoc_set(v, sub, val);
                        else {
                            bool err = false;
                            arr_set(v, arith_eval(sub, &err), val);
                        }
                    } else var_set(name, val);
                    xb_adds(x, val, (ctx & CX_DQ) ? F_Q : F_SPLIT);
                    free(val);
                }
            } else emit_values(x, &pv, ctx);
        } else { // ?
            if (use_word) {
                char *msg = expand_operand(w, wl, ctx, false);
                if (msg && *msg) errmsg("%s: %s", name, msg);
                else errmsg("%s: parameter null or not set", name);
                free(msg);
                exp_error = true;
                exp_fatal = true;
                ok = false;
            } else emit_values(x, &pv, ctx);
        }
        goto done;
    }
    if (!pv.set && opt_nounset && !pv.is_list) {
        error_unbound(name);
        ok = false;
        goto done;
    }
    if (o0 == '#' || o0 == '%') {
        bool longest = o1 == o0;
        const char *w = op + (longest ? 2 : 1);
        int wl = oplen - (longest ? 2 : 1);
        char *pat = expand_operand(w, wl, ctx, true);
        if (!pat) {
            ok = false;
            goto done;
        }
        for (int k = 0; k < pv.vals.n; k++) {
            char *r = trim_pattern(pv.vals.v[k], pat, o0 == '%', longest);
            free(pv.vals.v[k]);
            pv.vals.v[k] = r;
        }
        free(pat);
        emit_values(x, &pv, ctx);
        goto done;
    }
    if (o0 == '/') {
        int mode = 0, skip = 1;
        if (o1 == '/') mode = 1, skip = 2;
        else if (o1 == '#') mode = 2, skip = 2;
        else if (o1 == '%') mode = 3, skip = 2;
        const char *w = op + skip;
        int wl = oplen - skip;
        // split pattern/replacement at an unquoted /
        int k = 0;
        while (k < wl && w[k] != '/') {
            if (w[k] == '\\' && k + 1 < wl) k++;
            else if (w[k] == '\'' && !(ctx & CX_DQ)) {
                k++;
                while (k < wl && w[k] != '\'') k++;
            } else if (w[k] == '"') {
                int e = scan_with(w, k, 0);
                if (e > 0) k = e - 1;
            } else if (w[k] == '$' && k + 1 < wl && (w[k + 1] == '{' || w[k + 1] == '(')) {
                char tmp = 0;
                (void)tmp;
                int e = w[k + 1] == '{' ? scan_with(w, k, 1) : scan_with(w, k, 5);
                if (e > 0) k = e - 1;
            }
            k++;
        }
        char *pat = expand_operand(w, k, ctx, true);
        char *rep = k < wl ? expand_operand(w + k + 1, wl - k - 1, ctx, false) : xstrdup("");
        if (!pat || !rep) {
            free(pat);
            free(rep);
            ok = false;
            goto done;
        }
        for (int j = 0; j < pv.vals.n; j++) {
            char *r = replace_pattern(pv.vals.v[j], pat, rep, mode);
            free(pv.vals.v[j]);
            pv.vals.v[j] = r;
        }
        free(pat);
        free(rep);
        emit_values(x, &pv, ctx);
        goto done;
    }
    if (o0 == '^' || o0 == ',') {
        bool all = o1 == o0;
        const char *w = op + (all ? 2 : 1);
        int wl = oplen - (all ? 2 : 1);
        char *pat = expand_operand(w, wl, ctx, true);
        if (!pat) {
            ok = false;
            goto done;
        }
        for (int j = 0; j < pv.vals.n; j++) {
            char *r = case_convert(pv.vals.v[j], pat, o0 == '^', all);
            free(pv.vals.v[j]);
            pv.vals.v[j] = r;
        }
        free(pat);
        emit_values(x, &pv, ctx);
        goto done;
    }
    if (o0 == ':') {
        // ${v:offset} ${v:offset:length}
        const char *w = op + 1;
        int wl = oplen - 1, k = 0, depth = 0;
        while (k < wl) {
            if (w[k] == '(') depth++;
            else if (w[k] == ')') depth--;
            else if (w[k] == ':' && depth == 0) break;
            else if (w[k] == '?' && depth == 0) {
                // a ?: inside the offset: find its ':' partner
                int j = k + 1, d2 = 0;
                while (j < wl && !(w[j] == ':' && d2 == 0)) {
                    if (w[j] == '(') d2++;
                    if (w[j] == ')') d2--;
                    j++;
                }
                k = j;
            }
            k++;
        }
        char *offs = expand_str_ctx(w, k, CX_DQ | CX_ARITH);
        char *lens = k < wl ? expand_str_ctx(w + k + 1, wl - k - 1, CX_DQ | CX_ARITH) : 0;
        bool err = false;
        long long off = offs ? arith_eval(offs, &err) : 0;
        bool has_len = lens != 0;
        long long ln = has_len ? arith_eval(lens, &err) : 0;
        free(offs);
        free(lens);
        if (err) {
            exp_error = true;
            ok = false;
            goto done;
        }
        if (pv.is_list) {
            // slice of elements; for $@ the offset counts from $0
            List out = {0};
            long n = pv.vals.n;
            long start = off;
            bool positional = !strcmp(name, "@") || !strcmp(name, "*");
            List src = {0};
            if (positional) {
                list_add(&src, xstrdup(script_name ? script_name : "bash"));
                for (long j = 0; j < n; j++) list_add(&src, xstrdup(pv.vals.v[j]));
            } else {
                for (long j = 0; j < n; j++) list_add(&src, xstrdup(pv.vals.v[j]));
            }
            long sn = src.n;
            if (positional && start == 0 && sn) {
            }
            if (start < 0) start += sn;
            if (start < 0) start = sn;
            long end = has_len ? (ln < 0 ? sn + ln : start + ln) : sn;
            if (end > sn) end = sn;
            for (long j = start; j < end; j++) list_add(&out, xstrdup(src.v[j]));
            list_free(&src);
            if (has_len && ln < 0 && end < start) {
                errmsg("%s: substring expression < 0", lens ? "length" : "");
            }
            list_free(&pv.vals);
            pv.vals = out;
            emit_values(x, &pv, ctx);
            goto done;
        }
        for (int j = 0; j < pv.vals.n; j++) {
            const char *v = pv.vals.v[j];
            long n = strlen(v);
            long start = off < 0 ? n + off : off;
            if (start < 0 || start > n) start = start < 0 ? n + 1 : n;
            if (start > n) {
                free(pv.vals.v[j]);
                pv.vals.v[j] = xstrdup("");
                continue;
            }
            long end = has_len ? (ln < 0 ? n + ln : start + ln) : n;
            if (end > n) end = n;
            if (has_len && ln < 0 && end < start) {
                errmsg("%s: substring expression < 0", name);
                exp_error = true;
                ok = false;
                goto done;
            }
            char *r = xstrndup(v + start, end > start ? end - start : 0);
            free(pv.vals.v[j]);
            pv.vals.v[j] = r;
        }
        emit_values(x, &pv, ctx);
        goto done;
    }
    if (o0 == '@' && oplen == 2) {
        for (int j = 0; j < pv.vals.n; j++) {
            char *r = 0;
            const char *v = pv.vals.v[j];
            switch (o1) {
            case 'Q': {
                Str b = {0};
                sb_putc(&b, '\'');
                for (const char *q = v; *q; q++) {
                    if (*q == '\'') sb_puts(&b, "'\\''");
                    else sb_putc(&b, *q);
                }
                sb_putc(&b, '\'');
                r = sb_take(&b);
                break;
            }
            case 'U': r = case_convert(v, "", true, true); break;
            case 'L': r = case_convert(v, "", false, true); break;
            case 'u': r = case_convert(v, "", true, false); break;
            case 'E': {
                Str b = {0};
                decode_escapes(v, strlen(v), 0, &b, 0);
                r = sb_take(&b);
                break;
            }
            case 'a': {
                Var *var = var_find(name);
                Str b = {0};
                if (var) {
                    if (var->flags & V_ASSOC) sb_putc(&b, 'A');
                    else if (var->flags & V_ARRAY) sb_putc(&b, 'a');
                    if (var->flags & V_INTEGER) sb_putc(&b, 'i');
                    if (var->flags & V_LOWER) sb_putc(&b, 'l');
                    if (var->flags & V_NAMEREF) sb_putc(&b, 'n');
                    if (var->flags & V_READONLY) sb_putc(&b, 'r');
                    if (var->flags & V_UPPER) sb_putc(&b, 'u');
                    if (var->flags & V_EXPORT) sb_putc(&b, 'x');
                }
                r = sb_take(&b);
                break;
            }
            case 'P': r = xstrdup(v); break;
            case 'A': {
                Str b = {0};
                char *q = quote_value(v);
                sb_printf(&b, "%s=%s", name, q);
                free(q);
                r = sb_take(&b);
                break;
            }
            default:
                bad_subst(c, len);
                ok = false;
                goto done;
            }
            free(pv.vals.v[j]);
            pv.vals.v[j] = r;
        }
        emit_values(x, &pv, ctx);
        goto done;
    }
    bad_subst(c, len);
    ok = false;
done:
    free(sub);
    pval_free(&pv);
    return ok;
}

static char *tilde_value(const char *user) {
    if (!*user) {
        const char *h = var_get("HOME");
        return xstrdup(h ? h : "/");
    }
    if (!strcmp(user, "+")) {
        const char *v = var_get("PWD");
        return v ? xstrdup(v) : 0;
    }
    if (!strcmp(user, "-")) {
        const char *v = var_get("OLDPWD");
        return v ? xstrdup(v) : 0;
    }
    // ~user from /etc/passwd
    FILE *f = fopen("/etc/passwd", "r");
    if (!f) return 0;
    char line[512];
    char *res = 0;
    while (fgets(line, sizeof(line), f)) {
        char *fields[7] = {0};
        int nf = 0;
        char *p = line;
        fields[nf++] = p;
        while (*p && nf < 7) {
            if (*p == ':') {
                *p = 0;
                fields[nf++] = p + 1;
            }
            p++;
        }
        if (nf >= 6 && !strcmp(fields[0], user)) {
            res = xstrdup(fields[5]);
            break;
        }
    }
    fclose(f);
    return res;
}

// Expands one $-construct at w[i]; returns the index after it, or -1.
static int expand_dollar(XB *x, const char *w, int i, int len, int ctx) {
    int fl = (ctx & (CX_DQ | CX_HEREDOC)) ? F_Q : F_SPLIT;
    char n = i + 1 < len ? w[i + 1] : 0;
    if (n == '(' && i + 2 < len && w[i + 2] == '(') {
        int e = scan_with(w, i, 4);
        if (e > 0) {
            char *inner = expand_str_ctx(w + i + 3, e - 2 - (i + 3), CX_DQ | CX_ARITH);
            if (!inner) return -1;
            bool err = false;
            long long v = arith_eval(inner, &err);
            free(inner);
            if (err) {
                exp_error = exp_fatal = true;
                return -1;
            }
            char tmp[32];
            snprintf(tmp, sizeof(tmp), "%lld", v);
            xb_adds(x, tmp, fl);
            return e;
        }
    }
    if (n == '[') { // $[expr]: old arithmetic
        int depth = 0, e = i + 1;
        for (; e < len; e++) {
            if (w[e] == '[') depth++;
            else if (w[e] == ']' && --depth == 0) break;
        }
        if (e < len) {
            char *inner = expand_str_ctx(w + i + 2, e - (i + 2), CX_DQ | CX_ARITH);
            if (!inner) return -1;
            bool err = false;
            long long v = arith_eval(inner, &err);
            free(inner);
            if (err) {
                exp_error = exp_fatal = true;
                return -1;
            }
            char tmp[32];
            snprintf(tmp, sizeof(tmp), "%lld", v);
            xb_adds(x, tmp, fl);
            return e + 1;
        }
    }
    if (n == '(') {
        int e = scan_with(w, i, 5);
        if (e < 0) {
            xb_add(x, '$', fl);
            return i + 1;
        }
        char *text = xstrndup(w + i + 2, e - 1 - (i + 2));
        char *out = command_subst(text);
        free(text);
        xb_adds(x, out, fl);
        free(out);
        return e;
    }
    if (n == '{') {
        int e = scan_with(w, i, (ctx & CX_DQ) ? 2 : 1);
        if (e < 0) {
            bad_subst(w + i, len - i);
            return -1;
        }
        if (!expand_brace(x, w + i + 2, e - 1 - (i + 2), ctx)) return -1;
        return e;
    }
    if (n == '\'' && !(ctx & (CX_DQ | CX_HEREDOC))) {
        int e = scan_with(w, i, 6);
        if (e < 0) e = len;
        Str b = {0};
        decode_escapes(w + i + 2, e - 1 - (i + 2), 0, &b, 0);
        for (size_t k = 0; k < b.n; k++) xb_add(x, b.s[k], F_Q);
        xb_mark(x, F_KEEP);
        free(b.s);
        return e;
    }
    if (n == '"' && !(ctx & (CX_DQ | CX_HEREDOC))) return i + 1; // $"..." is "..."
    char name[256] = {0};
    int k = 0;
    if (n && strchr("@*#?-$!0123456789", n)) {
        name[0] = n;
        name[1] = 0;
        k = 1;
    } else if (is_name_start((unsigned char)n)) {
        while (i + 1 + k < len && is_name_char((unsigned char)w[i + 1 + k]) && k < 255) {
            name[k] = w[i + 1 + k];
            k++;
        }
        name[k] = 0;
    } else {
        xb_add(x, '$', fl == F_SPLIT ? 0 : F_Q);
        return i + 1;
    }
    PVal pv;
    param_get(name, 0, &pv);
    if (!pv.set && opt_nounset && strcmp(name, "@") && strcmp(name, "*")) {
        error_unbound(name);
        pval_free(&pv);
        return -1;
    }
    emit_values(x, &pv, ctx);
    pval_free(&pv);
    return i + 1 + k;
}

static bool expand_raw(XB *x, const char *w, int len, int ctx) {
    bool dq = ctx & CX_DQ, hd = ctx & CX_HEREDOC;
    for (int i = 0; i < len;) {
        char c = w[i];
        if (c == '\\') {
            if (i + 1 >= len) {
                xb_add(x, '\\', F_Q);
                i++;
                continue;
            }
            char n = w[i + 1];
            if (n == '\n') {
                i += 2;
                continue;
            }
            if (dq || hd) {
                if (n == '$' || n == '`' || n == '\\' || (n == '"' && dq && !(ctx & CX_ARITH)) || (n == '"' && dq)) {
                    xb_add(x, n, F_Q);
                    i += 2;
                } else {
                    xb_add(x, '\\', F_Q);
                    i++;
                }
                continue;
            }
            xb_add(x, n, F_Q);
            i += 2;
            continue;
        }
        if (c == '\'' && !dq && !hd) {
            int j = i + 1;
            while (j < len && w[j] != '\'') j++;
            for (int k = i + 1; k < j; k++) xb_add(x, w[k], F_Q);
            xb_mark(x, F_KEEP);
            i = j + 1;
            continue;
        }
        if (c == '"' && !hd && (!dq || (ctx & (CX_ARITH | CX_INBRACE)))) {
            if (dq && !(ctx & CX_INBRACE)) { // a quote inside $(( )) is dropped
                i++;
                continue;
            }
            int e = scan_with(w, i, 0);
            if (e < 0 || e > len) e = len + 1;
            int before = at_expansions;
            if (!expand_raw(x, w + i + 1, e - 1 - (i + 1), (ctx & ~CX_INBRACE) | CX_DQ)) return false;
            if (at_expansions == before) xb_mark(x, F_KEEP);
            i = e;
            continue;
        }
        if (c == '`') {
            int e = scan_with(w, i, 3);
            if (e < 0 || e > len) e = len;
            Str t = {0};
            for (int k = i + 1; k < e - 1; k++) {
                if (w[k] == '\\' && k + 1 < e - 1 && (w[k + 1] == '$' || w[k + 1] == '`' || w[k + 1] == '\\' ||
                                                      (dq && w[k + 1] == '"')))
                    k++;
                sb_putc(&t, w[k]);
            }
            char *out = command_subst(t.s ? t.s : "");
            free(t.s);
            xb_adds(x, out, (dq || hd) ? F_Q : F_SPLIT);
            free(out);
            i = e;
            continue;
        }
        if (c == '$') {
            int e = expand_dollar(x, w, i, len, ctx);
            if (e < 0) return false;
            i = e;
            continue;
        }
        if (c == '~' && !dq && !hd && !(ctx & CX_NOTILDE) &&
            (i == 0 || ((ctx & CX_ASSIGN) && (w[i - 1] == ':' || w[i - 1] == '=')))) {
            int j = i + 1;
            while (j < len && w[j] != '/' && !((ctx & CX_ASSIGN) && w[j] == ':') && (isalnum((unsigned char)w[j]) || strchr("_.-+", w[j])))
                j++;
            if (j == len || w[j] == '/' || ((ctx & CX_ASSIGN) && w[j] == ':')) {
                char *user = xstrndup(w + i + 1, j - i - 1);
                char *home = tilde_value(user);
                free(user);
                if (home) {
                    xb_adds(x, home, F_Q);
                    free(home);
                    i = j;
                    continue;
                }
            }
        }
        xb_add(x, c, (dq || hd) ? F_Q : 0);
        i++;
    }
    return true;
}

// Expands without splitting or globbing.
static char *expand_str_ctx(const char *w, int len, int ctx) {
    XB x = {0};
    if (!expand_raw(&x, w, len, ctx)) {
        xb_free(&x);
        return 0;
    }
    Str b = {0};
    bool brk = false;
    for (int k = 0; k < x.n; k++) {
        if (x.f[k] & F_BREAK) {
            brk = true;
            continue;
        }
        if (x.f[k] & F_KEEP) continue;
        if (brk) {
            sb_putc(&b, ' ');
            brk = false;
        }
        sb_putc(&b, x.s[k]);
    }
    xb_free(&x);
    return sb_take(&b);
}
static char *expand_str(const char *w) { return expand_str_ctx(w, strlen(w), 0); }

// Expands a word as a pattern: quoted glob characters are escaped.
static char *expand_pattern(const char *w) { return expand_operand(w, strlen(w), 0, true); }

// Splits on IFS and globs.
static void finish_fields(XB *x, bool split, bool glob, List *out) {
    const char *sep = ifs();
    Str cur = {0}, pat = {0};
    bool have = false, globby = false, just_ended = false;
#define FINISH()                                                                                                       \
    do {                                                                                                               \
        if (globby && glob && !opt_noglob) {                                                                           \
            int got = glob_expand(pat.s ? pat.s : "", out);                                                            \
            if (!got) {                                                                                                \
                if (sh_failglob) {                                                                                     \
                    errmsg("no match: %s", cur.s ? cur.s : "");                                                        \
                    exp_error = true;                                                                                  \
                } else if (!sh_nullglob) list_add(out, xstrdup(cur.s ? cur.s : ""));                                   \
            }                                                                                                          \
        } else list_add(out, xstrdup(cur.s ? cur.s : ""));                                                             \
        cur.n = pat.n = 0;                                                                                             \
        if (cur.s) cur.s[0] = 0;                                                                                       \
        if (pat.s) pat.s[0] = 0;                                                                                       \
        have = globby = false;                                                                                         \
    } while (0)
    for (int k = 0; k < x->n; k++) {
        int f = x->f[k];
        char c = x->s[k];
        if (f & F_BREAK) {
            if (have) FINISH();
            just_ended = false;
            continue;
        }
        if (f & F_KEEP) {
            have = true;
            continue;
        }
        if (split && (f & F_SPLIT) && c && strchr(sep, c)) {
            bool ws = c == ' ' || c == '\t' || c == '\n';
            if (ws) {
                if (have) {
                    FINISH();
                    just_ended = true;
                }
            } else {
                if (have) FINISH();
                else if (!just_ended) {
                    FINISH();
                }
                just_ended = false;
                // skip IFS whitespace after it
                while (k + 1 < x->n && (x->f[k + 1] & F_SPLIT) && strchr(" \t\n", x->s[k + 1]) &&
                       strchr(sep, x->s[k + 1]))
                    k++;
            }
            continue;
        }
        just_ended = false;
        have = true;
        sb_putc(&cur, c);
        if ((f & F_Q) && strchr("*?[]\\", c)) sb_putc(&pat, '\\');
        else if ((f & F_SPLIT) && c == '\\') sb_putc(&pat, '\\');
        else if (!(f & F_Q) && (c == '*' || c == '?' || c == '[')) globby = true;
        sb_putc(&pat, c);
    }
    if (have) FINISH();
#undef FINISH
    free(cur.s);
    free(pat.s);
}

// --- brace expansion

static void brace_expand(const char *w, List *out);

static int brace_close(const char *w, int i) {
    // w[i] == '{'; returns the index of the matching '}' or -1
    int depth = 0;
    for (int k = i; w[k]; k++) {
        char c = w[k];
        if (c == '\\' && w[k + 1]) {
            k++;
            continue;
        }
        if (c == '\'') {
            while (w[k + 1] && w[k + 1] != '\'') k++;
            k++;
            continue;
        }
        if (c == '"') {
            int e = scan_with(w, k, 0);
            if (e < 0) return -1;
            k = e - 1;
            continue;
        }
        if (c == '$' && (w[k + 1] == '{' || w[k + 1] == '(')) {
            int e = w[k + 1] == '{' ? scan_with(w, k, 1) : (w[k + 2] == '(' ? scan_with(w, k, 4) : scan_with(w, k, 5));
            if (e < 0) e = scan_with(w, k, 5);
            if (e < 0) return -1;
            k = e - 1;
            continue;
        }
        if (c == '`') {
            int e = scan_with(w, k, 3);
            if (e < 0) return -1;
            k = e - 1;
            continue;
        }
        if (c == '{') depth++;
        else if (c == '}' && --depth == 0) return k;
    }
    return -1;
}

static bool seq_parse(const char *s, int n, long long *a, long long *b, long long *step, bool *alpha, int *width) {
    char tmp[128];
    if (n >= (int)sizeof(tmp)) return false;
    memcpy(tmp, s, n);
    tmp[n] = 0;
    char *d1 = strstr(tmp, "..");
    if (!d1) return false;
    *d1 = 0;
    char *x = tmp, *y = d1 + 2, *z = 0;
    char *d2 = strstr(y, "..");
    if (d2) {
        *d2 = 0;
        z = d2 + 2;
    }
    *step = 1;
    if (z) {
        char *e;
        *step = strtoll(z, &e, 10);
        if (*e || !*z) return false;
    }
    if (strlen(x) == 1 && strlen(y) == 1 && isalpha((unsigned char)x[0]) && isalpha((unsigned char)y[0])) {
        *alpha = true;
        *a = x[0];
        *b = y[0];
        *width = 0;
        return true;
    }
    char *e;
    *a = strtoll(x, &e, 10);
    if (*e || !*x) return false;
    *b = strtoll(y, &e, 10);
    if (*e || !*y) return false;
    *alpha = false;
    *width = 0;
    const char *xs = x[0] == '-' ? x + 1 : x, *ys = y[0] == '-' ? y + 1 : y;
    if ((xs[0] == '0' && xs[1]) || (ys[0] == '0' && ys[1])) {
        int wx = strlen(x), wy = strlen(y);
        *width = wx > wy ? wx : wy;
    }
    return true;
}

static void brace_expand(const char *w, List *out) {
    for (int i = 0; w[i]; i++) {
        char c = w[i];
        if (c == '\\' && w[i + 1]) {
            i++;
            continue;
        }
        if (c == '\'') {
            while (w[i + 1] && w[i + 1] != '\'') i++;
            i++;
            if (!w[i]) break;
            continue;
        }
        if (c == '"') {
            int e = scan_with(w, i, 0);
            if (e < 0) break;
            i = e - 1;
            continue;
        }
        if (c == '$' && (w[i + 1] == '{' || w[i + 1] == '(')) {
            int e = w[i + 1] == '{' ? scan_with(w, i, 1) : (w[i + 2] == '(' ? scan_with(w, i, 4) : -1);
            if (e < 0) e = scan_with(w, i, 5);
            if (e < 0) break;
            i = e - 1;
            continue;
        }
        if (c == '`') {
            int e = scan_with(w, i, 3);
            if (e < 0) break;
            i = e - 1;
            continue;
        }
        if (c != '{') continue;
        int close = brace_close(w, i);
        if (close < 0) continue;
        // split the inside at top-level commas
        List parts = {0};
        int depth = 0, start = i + 1;
        bool comma = false;
        for (int k = i + 1; k <= close; k++) {
            char d = w[k];
            if (d == '\\' && k + 1 < close) {
                k++;
                continue;
            }
            if (d == '\'' ) {
                while (k + 1 < close && w[k + 1] != '\'') k++;
                k++;
                continue;
            }
            if (d == '"') {
                int e = scan_with(w, k, 0);
                if (e > 0) k = e - 1;
                continue;
            }
            if (d == '$' && (w[k + 1] == '{' || w[k + 1] == '(')) {
                int e = w[k + 1] == '{' ? scan_with(w, k, 1) : scan_with(w, k, 5);
                if (e > 0) k = e - 1;
                continue;
            }
            if (d == '{') depth++;
            else if (d == '}' && depth > 0) depth--;
            else if ((d == ',' && depth == 0) || k == close) {
                if (d == ',') comma = true;
                list_add(&parts, xstrndup(w + start, k - start));
                start = k + 1;
            }
        }
        char *pre = xstrndup(w, i);
        const char *post = w + close + 1;
        if (comma) {
            for (int k = 0; k < parts.n; k++) {
                Str b = {0};
                sb_puts(&b, pre);
                sb_puts(&b, parts.v[k]);
                sb_puts(&b, post);
                brace_expand(b.s, out);
                free(b.s);
            }
            list_free(&parts);
            free(pre);
            return;
        }
        list_free(&parts);
        long long a, b, step;
        bool alpha;
        int width;
        if (seq_parse(w + i + 1, close - i - 1, &a, &b, &step, &alpha, &width)) {
            if (step == 0) step = 1;
            if (step < 0) step = -step;
            if (a > b) step = -step;
            for (long long v = a; step > 0 ? v <= b : v >= b; v += step) {
                Str s = {0};
                sb_puts(&s, pre);
                if (alpha) sb_putc(&s, (char)v);
                else if (width) sb_printf(&s, "%0*lld", width, v);
                else sb_printf(&s, "%lld", v);
                sb_puts(&s, post);
                brace_expand(s.s, out);
                free(s.s);
            }
            free(pre);
            return;
        }
        free(pre);
        // not an expansion: go on after this brace
    }
    list_add(out, xstrdup(w));
}

// Expands words fully: braces, everything else, splitting, globbing.
static bool expand_words(char **words, int n, List *out) {
    for (int k = 0; k < n; k++) {
        List br = {0};
        if (strchr(words[k], '{')) brace_expand(words[k], &br);
        else list_add(&br, xstrdup(words[k]));
        for (int j = 0; j < br.n; j++) {
            XB x = {0};
            if (!expand_raw(&x, br.v[j], strlen(br.v[j]), 0)) {
                xb_free(&x);
                list_free(&br);
                return false;
            }
            finish_fields(&x, true, true, out);
            xb_free(&x);
            if (exp_error) {
                list_free(&br);
                return false;
            }
        }
        list_free(&br);
    }
    return true;
}

// Quotes a value so the shell reads it back as the same word.
static char *quote_value(const char *s) {
    Str b = {0};
    bool plain = *s != 0;
    for (const char *p = s; *p; p++)
        if (!isalnum((unsigned char)*p) && !strchr("_-./,:@%+=", *p)) plain = false;
    if (plain) return xstrdup(s);
    bool ctrl = false;
    for (const char *p = s; *p; p++)
        if ((unsigned char)*p < 32 || *p == 127) ctrl = true;
    if (ctrl) {
        sb_puts(&b, "$'");
        for (const char *p = s; *p; p++) {
            unsigned char c = *p;
            if (c == '\n') sb_puts(&b, "\\n");
            else if (c == '\t') sb_puts(&b, "\\t");
            else if (c == '\r') sb_puts(&b, "\\r");
            else if (c == 27) sb_puts(&b, "\\E");
            else if (c == '\'' || c == '\\') {
                sb_putc(&b, '\\');
                sb_putc(&b, c);
            } else if (c < 32 || c == 127) sb_printf(&b, "\\%03o", c);
            else sb_putc(&b, c);
        }
        sb_putc(&b, '\'');
        return sb_take(&b);
    }
    sb_putc(&b, '\'');
    for (const char *p = s; *p; p++) {
        if (*p == '\'') sb_puts(&b, "'\\''");
        else sb_putc(&b, *p);
    }
    sb_putc(&b, '\'');
    return sb_take(&b);
}

// printf %q style: backslashes instead of quotes.
static char *quote_for_reuse(const char *s) {
    if (!*s) return xstrdup("''");
    for (const char *p = s; *p; p++)
        if ((unsigned char)*p < 32 || *p == 127) return quote_value(s);
    Str b = {0};
    for (const char *p = s; *p; p++) {
        if (!isalnum((unsigned char)*p) && !strchr("_-./,:@%+=", *p) && (unsigned char)*p < 128) sb_putc(&b, '\\');
        sb_putc(&b, *p);
    }
    return sb_take(&b);
}

// --- functions, builtins, traps ---------------------------------------------------

typedef struct Func {
    char *name;
    Node *body;
    char *src;
    struct Func *next;
} Func;
static Func *funcs;

static Func *func_find(const char *name) {
    for (Func *f = funcs; f; f = f->next)
        if (!strcmp(f->name, name)) return f;
    return 0;
}

typedef int (*BuiltinFn)(int argc, char **argv);
typedef struct {
    const char *name;
    BuiltinFn fn;
    bool special;
} Builtin;
static const Builtin *builtin_find(const char *name);

static char *traps[65]; // 0 = EXIT; then signal numbers
static char *trap_err;
static volatile sig_atomic_t pending_sig[65];
static volatile sig_atomic_t any_pending;
static bool in_trap;
static int source_depth;

static void trap_handler(int sig) {
    if (sig > 0 && sig < 65) {
        pending_sig[sig] = 1;
        any_pending = 1;
    }
}

static int run_string(const char *src, int line, bool top);

static void run_trap_text(const char *text) {
    int saved = last_status;
    bool was = in_trap;
    in_trap = true;
    int sctl = ctl, sn = ctl_n;
    ctl = 0;
    run_string(text, lineno, false);
    ctl = sctl;
    ctl_n = sn;
    in_trap = was;
    last_status = saved;
}

static void run_pending_traps(void) {
    if (!any_pending || in_trap) return;
    any_pending = 0;
    for (int s = 1; s < 65; s++)
        if (pending_sig[s]) {
            pending_sig[s] = 0;
            if (traps[s] && *traps[s]) run_trap_text(traps[s]);
        }
}

static bool exiting;
static void hist_save_file(void);

static void do_exit(int status) {
    if (!exiting) {
        exiting = true;
        if (traps[0]) {
            char *t = traps[0];
            traps[0] = 0;
            last_status = status;
            run_trap_text(t);
            free(t);
        }
        if (interactive && !in_subshell) hist_save_file();
    }
    flush_out();
    exit(status & 255);
}

// Called in every forked child that keeps running shell code.
static void child_reset(void) {
    in_subshell = true;
    subshell_level++;
    interactive = false;
    free(traps[0]);
    traps[0] = 0;
    for (int s = 1; s < 65; s++)
        if (traps[s] && *traps[s]) {
            // a trapped signal goes back to its default in a subshell
            free(traps[s]);
            traps[s] = 0;
            signal(s, SIG_DFL);
        }
    signal(SIGINT, SIG_DFL);
    signal(SIGQUIT, SIG_DFL);
    signal(SIGTSTP, SIG_DFL);
}

// --- command lookup

typedef struct Hash {
    char *name, *path;
    int hits;
    struct Hash *next;
} Hash;
static Hash *hashes;

static void hash_clear(void) {
    while (hashes) {
        Hash *n = hashes->next;
        free(hashes->name);
        free(hashes->path);
        free(hashes);
        hashes = n;
    }
}

static bool is_exec_file(const char *p) {
    struct stat st;
    return !stat(p, &st) && S_ISREG(st.st_mode) && !access(p, X_OK);
}

// Finds a program on $PATH. Returns a malloc'd path or NULL.
static char *path_search(const char *name, bool use_hash) {
    if (strchr(name, '/')) return xstrdup(name);
    if (use_hash)
        for (Hash *h = hashes; h; h = h->next)
            if (!strcmp(h->name, name)) {
                if (is_exec_file(h->path)) {
                    h->hits++;
                    return xstrdup(h->path);
                }
                break;
            }
    const char *path = var_get("PATH");
    if (!path) path = "/bin:/usr/bin";
    const char *p = path;
    for (;;) {
        const char *e = strchr(p, ':');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        Str b = {0};
        if (n) sb_putn(&b, p, n);
        else sb_putc(&b, '.');
        sb_putc(&b, '/');
        sb_puts(&b, name);
        if (is_exec_file(b.s)) {
            if (use_hash && opt_hashall) {
                Hash *h = xcalloc(1, sizeof(Hash));
                h->name = xstrdup(name);
                h->path = xstrdup(b.s);
                h->hits = 1;
                h->next = hashes;
                hashes = h;
            }
            return sb_take(&b);
        }
        free(b.s);
        if (!e) break;
        p = e + 1;
    }
    return 0;
}

// --- redirections

typedef struct {
    int fd, saved; // saved -1: fd was closed before
} SavedFd;
typedef struct {
    SavedFd *v;
    int n, cap;
} SaveList;

static void save_fd(SaveList *sl, int fd) {
    if (!sl) return;
    for (int k = 0; k < sl->n; k++)
        if (sl->v[k].fd == fd) return;
    flush_out();
    int s = fcntl(fd, F_DUPFD, 10);
    if (s >= 0) fcntl(s, F_SETFD, FD_CLOEXEC);
    if (sl->n == sl->cap) {
        sl->cap = sl->cap ? sl->cap * 2 : 4;
        sl->v = xrealloc(sl->v, sl->cap * sizeof(SavedFd));
    }
    sl->v[sl->n].fd = fd;
    sl->v[sl->n].saved = s;
    sl->n++;
}

static void restore_fds(SaveList *sl) {
    flush_out();
    for (int k = sl->n - 1; k >= 0; k--) {
        if (sl->v[k].saved >= 0) {
            dup2(sl->v[k].saved, sl->v[k].fd);
            close(sl->v[k].saved);
        } else close(sl->v[k].fd);
    }
    free(sl->v);
    sl->v = 0;
    sl->n = sl->cap = 0;
}

static void move_fd(int from, int to) {
    if (from == to) return;
    dup2(from, to);
    close(from);
}

// Makes a file descriptor that reads text (here-documents, here-strings).
static int text_fd(const char *text, size_t len) {
    int fds[2];
    if (pipe(fds) < 0) return -1;
    if (len <= 4000) {
        write(fds[1], text, len);
        close(fds[1]);
        return fds[0];
    }
    flush_out();
    pid_t pid = fork();
    if (pid == 0) {
        close(fds[0]);
        signal(SIGPIPE, SIG_DFL);
        size_t off = 0;
        while (off < len) {
            ssize_t w = write(fds[1], text + off, len - off);
            if (w <= 0) break;
            off += w;
        }
        _exit(0);
    }
    close(fds[1]);
    return fds[0];
}

static bool apply_redirs(Redir *r, SaveList *sl) {
    for (; r; r = r->next) {
        int fd = r->fd;
        if (fd < 0) fd = (r->type == R_IN || r->type == R_DUPIN || r->type == R_HEREDOC || r->type == R_HERESTR || r->type == R_RDWR) ? 0 : 1;
        if (r->type == R_HEREDOC) {
            char *text = r->quoted ? xstrdup(r->body ? r->body : "") : expand_str_ctx(r->body ? r->body : "", strlen(r->body ? r->body : ""), CX_HEREDOC);
            if (!text) return false;
            int t = text_fd(text, strlen(text));
            free(text);
            if (t < 0) return false;
            save_fd(sl, fd);
            move_fd(t, fd);
            continue;
        }
        char *w;
        if (r->type == R_HERESTR) {
            w = expand_str(r->word);
            if (!w) return false;
            Str b = {0};
            sb_puts(&b, w);
            sb_putc(&b, '\n');
            free(w);
            int t = text_fd(b.s, b.n);
            free(b.s);
            if (t < 0) return false;
            save_fd(sl, fd);
            move_fd(t, fd);
            continue;
        }
        List fl = {0};
        char *one = r->word;
        if (!expand_words(&one, 1, &fl)) {
            list_free(&fl);
            return false;
        }
        if (fl.n != 1) {
            errmsg("%s: ambiguous redirect", r->word);
            list_free(&fl);
            return false;
        }
        w = xstrdup(fl.v[0]);
        list_free(&fl);
        if (r->type == R_DUPIN || r->type == R_DUPOUT) {
            if (!strcmp(w, "-")) {
                save_fd(sl, fd);
                flush_out();
                close(fd);
                free(w);
                continue;
            }
            size_t wl = strlen(w);
            bool move = wl > 1 && w[wl - 1] == '-';
            if (move) w[wl - 1] = 0;
            if (is_digits(w)) {
                int from = atoi(w);
                if (fcntl(from, F_GETFD) < 0) {
                    errmsg("%s: Bad file descriptor", w);
                    free(w);
                    return false;
                }
                save_fd(sl, fd);
                flush_out();
                if (from != fd) dup2(from, fd);
                if (move && from != fd) close(from);
                free(w);
                continue;
            }
            if (move) w[wl - 1] = '-';
            if (r->type == R_DUPIN || r->fd >= 0) {
                errmsg("%s: ambiguous redirect", w);
                free(w);
                return false;
            }
            // >&file is &>file
        }
        int flags;
        switch (r->type) {
        case R_IN: flags = O_RDONLY; break;
        case R_RDWR: flags = O_RDWR | O_CREAT; break;
        case R_APPEND:
        case R_ALLAPP: flags = O_WRONLY | O_CREAT | O_APPEND; break;
        default: flags = O_WRONLY | O_CREAT | O_TRUNC; break;
        }
        if (opt_noclobber && (r->type == R_OUT || r->type == R_ALL || r->type == R_DUPOUT)) {
            struct stat st;
            if (!stat(w, &st) && S_ISREG(st.st_mode)) {
                errmsg("%s: cannot overwrite existing file", w);
                free(w);
                return false;
            }
        }
        int t = open(w, flags, 0644);
        if (t < 0) {
            errmsg("%s: %s", w, strerror(errno));
            free(w);
            return false;
        }
        free(w);
        bool both = r->type == R_ALL || r->type == R_ALLAPP || r->type == R_DUPOUT;
        if (both) {
            save_fd(sl, 1);
            save_fd(sl, 2);
            flush_out();
            dup2(t, 1);
            dup2(t, 2);
            if (t != 1 && t != 2) close(t);
        } else {
            save_fd(sl, fd);
            flush_out();
            move_fd(t, fd);
        }
    }
    return true;
}

// --- assignments

static void xtrace_assign(const char *name, const char *val) {
    if (!opt_xtrace) return;
    char *q = quote_value(val);
    fprintf(stderr, "+ %s=%s\n", name, q);
    free(q);
    fflush(stderr);
}

// Splits the inside of a=( ... ) into raw words.
static void split_array_literal(const char *inner, List *out) {
    Parser p;
    parser_init(&p, inner, lineno);
    if (setjmp(p.jb)) {
        free(p.s);
        return;
    }
    for (;;) {
        skip_linebreaks(&p);
        if (!p.s[p.i]) break;
        char *w = read_word(&p);
        if (!w) {
            p.i++;
            continue;
        }
        list_add(out, w);
    }
    free(p.s);
}

// Performs one assignment word (name=value, name+=value, name[i]=value,
// name=(...)). flags: attributes to add (declare); local: in this scope.
static bool assign_literal; // do_assign: the value is already expanded

static bool do_assign(const char *word, int flags, bool local) {
    int k = name_len(word);
    char name[256] = {0};
    if (k >= (int)sizeof(name)) k = sizeof(name) - 1;
    memcpy(name, word, k);
    name[k] = 0;
    const char *p = word + k;
    char *sub = 0;
    if (*p == '[') {
        int depth = 0;
        const char *q = p;
        for (; *q; q++) {
            if (*q == '[') depth++;
            else if (*q == ']' && --depth == 0) break;
        }
        sub = xstrndup(p + 1, q - p - 1);
        p = q + 1;
    }
    bool append = false;
    if (*p == '+') {
        append = true;
        p++;
    }
    p++; // '='
    Var *v = local ? var_local(name) : var_for_write(name);
    if (!check_readonly(v)) {
        free(sub);
        return false;
    }
    v->flags |= flags & ~V_READONLY;
    size_t vl = strlen(p);
    if (!sub && vl >= 2 && p[0] == '(' && p[vl - 1] == ')') {
        // array literal
        char *inner = xstrndup(p + 1, vl - 2);
        List raw = {0};
        split_array_literal(inner, &raw);
        free(inner);
        bool assoc = v->flags & V_ASSOC;
        if (!append) {
            var_clear_values(v);
        }
        if (!assoc) v->flags |= V_ARRAY;
        long next = 0;
        if (append && !assoc && (v->flags & V_ARRAY)) next = v->alen;
        else if (append && !assoc && v->val) {
            arr_set(v, 0, v->val);
            next = 1;
        }
        for (int j = 0; j < raw.n; j++) {
            const char *w = raw.v[j];
            if (w[0] == '[') {
                // [key]=value
                int depth = 0;
                const char *q = w;
                for (; *q; q++) {
                    if (*q == '[') depth++;
                    else if (*q == ']' && --depth == 0) break;
                }
                if (*q == ']' && (q[1] == '=' || (q[1] == '+' && q[2] == '='))) {
                    char *ks = xstrndup(w + 1, q - w - 1);
                    bool app2 = q[1] == '+';
                    const char *vs = q + (app2 ? 3 : 2);
                    char *key = expand_str_ctx(ks, strlen(ks), CX_NOTILDE);
                    char *val = expand_str_ctx(vs, strlen(vs), CX_ASSIGN);
                    free(ks);
                    if (key && val) {
                        if (assoc) {
                            if (app2 && assoc_get(v, key)) {
                                Str b = {0};
                                sb_puts(&b, assoc_get(v, key));
                                sb_puts(&b, val);
                                assoc_set(v, key, b.s);
                                free(b.s);
                            } else assoc_set(v, key, val);
                        } else {
                            bool err = false;
                            long idx = arith_eval(key, &err);
                            if (app2 && arr_get(v, idx)) {
                                Str b = {0};
                                sb_puts(&b, arr_get(v, idx));
                                sb_puts(&b, val);
                                arr_set(v, idx, b.s);
                                free(b.s);
                            } else arr_set(v, idx, val);
                            next = idx + 1;
                        }
                    }
                    free(key);
                    free(val);
                    continue;
                }
            }
            if (assoc) {
                // bash 5.1+: key value pairs
                char *key = expand_str(w);
                char *val = j + 1 < raw.n ? expand_str(raw.v[j + 1]) : xstrdup("");
                if (key && val) assoc_set(v, key, val);
                free(key);
                free(val);
                j++;
                continue;
            }
            List vals = {0};
            char *one = (char *)w;
            if (!expand_words(&one, 1, &vals)) {
                list_free(&vals);
                list_free(&raw);
                free(sub);
                return false;
            }
            for (int m = 0; m < vals.n; m++) arr_set(v, next++, vals.v[m]);
            list_free(&vals);
        }
        list_free(&raw);
        if (opt_xtrace) {
            fprintf(stderr, "+ %s=(%s)\n", name, p + 1);
            fflush(stderr);
        }
        free(sub);
        if (flags & V_READONLY) v->flags |= V_READONLY;
        return !exp_error;
    }
    char *val = assign_literal ? xstrdup(p) : expand_str_ctx(p, vl, CX_ASSIGN);
    if (!val) {
        free(sub);
        return false;
    }
    bool ok = true;
    if (sub) {
        if (v->flags & V_ASSOC) {
            char *key = expand_str_ctx(sub, strlen(sub), CX_NOTILDE);
            if (append && assoc_get(v, key)) {
                Str b = {0};
                sb_puts(&b, assoc_get(v, key));
                sb_puts(&b, val);
                assoc_set(v, key, b.s);
                free(b.s);
            } else assoc_set(v, key, val);
            free(key);
        } else {
            char *e = expand_str_ctx(sub, strlen(sub), CX_DQ | CX_ARITH);
            bool err = false;
            long long idx = e ? arith_eval(e, &err) : 0;
            free(e);
            if (err) ok = false;
            else if (append && arr_get(v, idx)) {
                Str b = {0};
                if (v->flags & V_INTEGER) {
                    bool e2 = false;
                    sb_printf(&b, "%lld", atoll(arr_get(v, idx)) + arith_eval(val, &e2));
                } else {
                    sb_puts(&b, arr_get(v, idx));
                    sb_puts(&b, val);
                }
                arr_set(v, idx, b.s);
                free(b.s);
            } else arr_set(v, idx, val);
        }
    } else if (local) {
        // var_set would find this local through the scope chain
        ok = var_set_full(name, val, append);
    } else {
        ok = var_set_full(name, val, append);
    }
    xtrace_assign(name, val);
    free(val);
    free(sub);
    if (flags & V_READONLY) v->flags |= V_READONLY;
    return ok && !exp_error;
}

// --- running commands -------------------------------------------------------------

static int run_simple(Node *n, bool in_child);

static void check_errexit(int st) {
    if (opt_errexit && st != 0 && errexit_off == 0 && !in_trap) do_exit(st);
}

static void run_err_trap(int st) {
    if (st != 0 && trap_err && errexit_off == 0 && !in_trap) run_trap_text(trap_err);
}

static long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000;
}

// Jobs started with & (for wait and $!).
static pid_t *jobs;
static int njobs;
static int *job_status;

static void job_add(pid_t pid) {
    jobs = xrealloc(jobs, (njobs + 1) * sizeof(pid_t));
    job_status = xrealloc(job_status, (njobs + 1) * sizeof(int));
    jobs[njobs] = pid;
    job_status[njobs] = -1;
    njobs++;
}

static void reap_jobs(bool report) {
    for (int k = 0; k < njobs; k++) {
        if (job_status[k] >= 0) continue;
        int st;
        pid_t r = waitpid(jobs[k], &st, WNOHANG);
        if (r == jobs[k]) {
            job_status[k] = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
            if (report) fprintf(stderr, "[%d]+  Done                    (pid %d)\n", k + 1, (int)jobs[k]);
        }
    }
    // drop finished jobs from the end
    while (njobs > 0 && job_status[njobs - 1] >= 0 && report) njobs--;
}

static int run_pipeline(Node *n) {
    if (n->nkids == 1) {
        long t0 = n->timed ? now_ms() : 0;
        if (n->bang) errexit_off++;
        int st = run(n->kids[0]);
        if (n->bang) errexit_off--;
        if (n->timed) {
            long ms = now_ms() - t0;
            fprintf(stderr, "\nreal\t%ldm%ld.%03lds\nuser\t0m0.000s\nsys\t0m0.000s\n", ms / 60000, (ms / 1000) % 60, ms % 1000);
        }
        if (n->bang) st = !st;
        return st;
    }
    long t0 = n->timed ? now_ms() : 0;
    pid_t *pids = calloc(n->nkids ? n->nkids : 1, sizeof(pid_t));
    if (!pids) out_of_memory();
    int prev = -1;
    flush_out();
    for (int k = 0; k < n->nkids; k++) {
        int fds[2] = {-1, -1};
        bool last = k == n->nkids - 1;
        if (!last && pipe(fds) < 0) {
            errmsg("pipe: %s", strerror(errno));
            break;
        }
        pid_t pid = fork();
        if (pid == 0) {
            if (prev >= 0) move_fd(prev, 0);
            if (!last) {
                close(fds[0]);
                if (n->errpipe && n->errpipe[k]) dup2(fds[1], 2);
                move_fd(fds[1], 1);
            }
            child_reset();
            Node *kid = n->kids[k];
            int st = kid->type == N_SIMPLE ? run_simple(kid, true) : run(kid);
            do_exit(st);
        }
        pids[k] = pid;
        if (prev >= 0) close(prev);
        if (!last) {
            close(fds[1]);
            prev = fds[0];
        }
    }
    int st = 0, fail = 0;
    List ps = {0};
    for (int k = 0; k < n->nkids; k++) {
        int s = pids[k] > 0 ? wait_status(pids[k]) : 127;
        char tmp[16];
        snprintf(tmp, sizeof(tmp), "%d", s);
        list_add(&ps, xstrdup(tmp));
        if (s) fail = s;
        st = s;
    }
    arr_assign_list("PIPESTATUS", ps.v, ps.n);
    list_free(&ps);
    free(pids);
    if (opt_pipefail && fail) st = fail;
    if (n->timed) {
        long ms = now_ms() - t0;
        fprintf(stderr, "\nreal\t%ldm%ld.%03lds\nuser\t0m0.000s\nsys\t0m0.000s\n", ms / 60000, (ms / 1000) % 60, ms % 1000);
    }
    if (n->bang) st = !st;
    return st;
}

static int run_background(Node *kid) {
    flush_out();
    pid_t pid = fork();
    if (pid == 0) {
        child_reset();
        if (!interactive) {
            int nul = open("/dev/null", O_RDONLY);
            if (nul >= 0) move_fd(nul, 0);
        }
        int st = run(kid);
        do_exit(st);
    }
    if (pid < 0) {
        errmsg("fork: %s", strerror(errno));
        return 1;
    }
    last_bg = pid;
    job_add(pid);
    if (interactive && !in_subshell) fprintf(stderr, "[%d] %d\n", njobs, (int)pid);
    return 0;
}

static int run_list_body(Node *n) {
    int st = 0;
    if (n->type != N_LIST) return run(n);
    for (int k = 0; k < n->nkids; k++) {
        if (n->bg[k]) st = run_background(n->kids[k]);
        else st = run(n->kids[k]);
        last_status = st;
        if (ctl) break;
    }
    return st;
}

// Handles break/continue at the end of a loop body. Returns true to leave the loop.
static bool loop_ctl(void) {
    if (ctl == CTL_BREAK) {
        if (--ctl_n <= 0) ctl = 0;
        return true;
    }
    if (ctl == CTL_CONTINUE) {
        if (--ctl_n <= 0) {
            ctl = 0;
            return false;
        }
        return true;
    }
    return ctl == CTL_RETURN;
}

static int cond_eval(Cond *c);

static int run_case(Node *n) {
    char *word = expand_str(n->name);
    if (!word) return 1;
    int st = 0;
    bool fall = false;
    for (int k = 0; k < n->nitems; k++) {
        CaseItem *it = &n->items[k];
        bool hit = fall;
        for (int j = 0; !hit && j < it->pats.n; j++) {
            char *pat = expand_pattern(it->pats.v[j]);
            if (!pat) {
                free(word);
                return 1;
            }
            if (pmatch(pat, word)) hit = true;
            free(pat);
        }
        if (!hit) continue;
        st = run(it->body);
        if (ctl) break;
        if (it->term == 0) break;
        fall = it->term == 1;
    }
    free(word);
    return st;
}

static int run_arith_text(const char *text) {
    char *e = expand_str_ctx(text, strlen(text), CX_DQ | CX_ARITH);
    if (!e) return 1;
    bool err = false;
    long long v = arith_eval(e, &err);
    if (opt_xtrace) {
        fprintf(stderr, "+ (( %s ))\n", e);
        fflush(stderr);
    }
    free(e);
    if (err) return 1;
    return v ? 0 : 1;
}

static int run(Node *n) {
    if (!n) return 0;
    if (any_pending) run_pending_traps();
    SaveList sl = {0};
    bool redirected = false;
    if (n->redirs && n->type != N_SIMPLE && n->type != N_FUNC) {
        if (!apply_redirs(n->redirs, &sl)) {
            restore_fds(&sl);
            last_status = 1;
            return 1;
        }
        redirected = true;
    }
    int st = 0;
    switch (n->type) {
    case N_SIMPLE: {
        st = run_simple(n, false);
        last_status = st;
        char tmp[16];
        snprintf(tmp, sizeof(tmp), "%d", st);
        char *one = tmp;
        arr_assign_list("PIPESTATUS", &one, 1);
        if (st) run_err_trap(st);
        check_errexit(st);
        break;
    }
    case N_PIPE:
        st = run_pipeline(n);
        last_status = st;
        if (!n->bang) {
            if (st && n->nkids > 1) run_err_trap(st);
            if (n->nkids > 1) check_errexit(st);
        }
        break;
    case N_LIST: st = run_list_body(n); break;
    case N_AND:
    case N_OR:
        errexit_off++;
        st = run(n->a);
        errexit_off--;
        last_status = st;
        if (ctl) break;
        if ((n->type == N_AND) == (st == 0)) st = run(n->b);
        break;
    case N_IF: {
        errexit_off++;
        int c = run(n->a);
        errexit_off--;
        if (ctl) {
            st = c;
            break;
        }
        if (c == 0) st = run(n->b);
        else if (n->c) st = run(n->c);
        else st = 0;
        break;
    }
    case N_WHILE:
    case N_UNTIL:
        loop_depth++;
        for (;;) {
            errexit_off++;
            int c = run(n->a);
            errexit_off--;
            if (ctl) {
                if (loop_ctl()) break;
                continue;
            }
            if ((c == 0) != (n->type == N_WHILE)) break;
            st = run(n->b);
            if (ctl && loop_ctl()) break;
        }
        loop_depth--;
        break;
    case N_FOR: {
        List items = {0};
        if (n->has_in) {
            if (!expand_words(n->words.v, n->words.n, &items)) {
                list_free(&items);
                st = 1;
                break;
            }
        } else
            for (int k = 0; k < pos_n; k++) list_add(&items, xstrdup(pos_v[k]));
        loop_depth++;
        for (int k = 0; k < items.n; k++) {
            if (!var_set(n->name, items.v[k])) {
                st = 1;
                break;
            }
            st = run(n->a);
            if (ctl && loop_ctl()) break;
        }
        loop_depth--;
        list_free(&items);
        break;
    }
    case N_AFOR:
        if (*n->s1 && run_arith_text(n->s1) && exp_error) {
            st = 1;
            break;
        }
        loop_depth++;
        for (;;) {
            const char *c = n->s2;
            while (*c == ' ' || *c == '\t') c++;
            if (*c && run_arith_text(n->s2)) break;
            st = run(n->a);
            if (ctl && loop_ctl()) break;
            if (*n->s3) run_arith_text(n->s3);
        }
        loop_depth--;
        break;
    case N_CASE: st = run_case(n); break;
    case N_GROUP: st = run(n->a); break;
    case N_SUB: {
        flush_out();
        pid_t pid = fork();
        if (pid == 0) {
            child_reset();
            int s = run(n->a);
            do_exit(s);
        }
        st = pid > 0 ? wait_status(pid) : 1;
        last_status = st;
        if (st) run_err_trap(st);
        check_errexit(st);
        break;
    }
    case N_FUNC: {
        Func *f = func_find(n->name);
        if (!f) {
            f = xcalloc(1, sizeof(Func));
            f->name = xstrdup(n->name);
            f->next = funcs;
            funcs = f;
        }
        f->body = n->a;
        f->src = n->src;
        st = 0;
        break;
    }
    case N_ARITH:
        lineno = n->line;
        st = run_arith_text(n->s1);
        last_status = st;
        if (st) run_err_trap(st);
        check_errexit(st);
        break;
    case N_COND:
        lineno = n->line;
        st = cond_eval(n->cond);
        if (exp_error) {
            exp_error = false;
            st = 2;
            if (exp_fatal && !interactive) do_exit(1);
        }
        last_status = st;
        if (st) run_err_trap(st);
        check_errexit(st);
        break;
    }
    if (redirected) restore_fds(&sl);
    last_status = st;
    return st;
}

// --- simple commands

static int call_function(Func *f, List *argv);

static void xtrace_cmd(List *argv) {
    if (!opt_xtrace) return;
    const char *ps4 = var_get("PS4");
    char *p = ps4 ? expand_str(ps4) : xstrdup("+ ");
    Str b = {0};
    if (p && *p) {
        for (int k = 0; k < subshell_level; k++) sb_putc(&b, p[0]);
        sb_puts(&b, p);
    }
    free(p);
    for (int k = 0; k < argv->n; k++) {
        if (k) sb_putc(&b, ' ');
        char *q = quote_value(argv->v[k]);
        sb_puts(&b, q);
        free(q);
    }
    sb_putc(&b, '\n');
    flush_out();
    write(2, b.s, b.n);
    free(b.s);
}

static void exec_script_in_child(const char *path, List *argv);

// Runs an external program in this process (a child). Never returns.
static void exec_program(List *argv) {
    char *path = path_search(argv->v[0], true);
    if (!path) {
        errmsg("%s: command not found", argv->v[0]);
        do_exit(127);
    }
    char **env = build_env();
    flush_out();
    execve(path, argv->v, env);
    int e = errno;
    if (e == ENOEXEC) {
        free_env(env);
        exec_script_in_child(path, argv);
    }
    struct stat st;
    if (!stat(path, &st) && S_ISDIR(st.st_mode)) {
        errmsg("%s: Is a directory", path);
        do_exit(126);
    }
    errmsg("%s: %s", path, strerror(e));
    do_exit(e == ENOENT ? 127 : 126);
}

static const char *special_builtins[] = {"break",  "continue", ":",        ".",      "eval",  "exec",  "exit", "export",
                                         "readonly", "return", "set",    "shift",  "source", "times", "trap", "unset", 0};
static bool is_special(const char *name) {
    for (int k = 0; special_builtins[k]; k++)
        if (!strcmp(special_builtins[k], name)) return true;
    return false;
}

static int run_builtin_with(const Builtin *b, List *argv) {
    int st = b->fn(argv->n, argv->v);
    flush_out();
    return st;
}

// Words of a command. The assignment arguments of declare, local, export,
// readonly and typeset are not split or globbed; array values stay raw
// (marked with \x01) for do_assign to expand.
static bool expand_command_words(Node *n, List *argv) {
    static const char *decl[] = {"declare", "local", "export", "readonly", "typeset", 0};
    bool is_decl = false;
    if (n->words.n > 1)
        for (int k = 0; decl[k]; k++)
            if (!strcmp(n->words.v[0], decl[k])) is_decl = true;
    if (!is_decl) return expand_words(n->words.v, n->words.n, argv);
    list_add(argv, xstrdup(n->words.v[0]));
    for (int k = 1; k < n->words.n; k++) {
        const char *w = n->words.v[k];
        if (!is_assignment_word(w)) {
            if (!expand_words((char **)&n->words.v[k], 1, argv)) return false;
            continue;
        }
        const char *eq = strchr(w, '=');
        const char *val = eq + 1;
        size_t vl = strlen(val);
        if (vl >= 2 && val[0] == '(' && val[vl - 1] == ')') {
            Str b = {0};
            sb_putc(&b, '\x01');
            sb_puts(&b, w);
            list_add(argv, sb_take(&b));
            continue;
        }
        char *e = expand_str_ctx(val, vl, CX_ASSIGN);
        if (!e) return false;
        Str b = {0};
        sb_putn(&b, w, eq + 1 - w);
        sb_puts(&b, e);
        free(e);
        list_add(argv, sb_take(&b));
    }
    return true;
}

// in_child: this is a forked child that may exec directly.
static int run_simple(Node *n, bool in_child) {
    lineno = n->line;
    exp_error = exp_fatal = false;
    List argv = {0};
    if (!expand_command_words(n, &argv) || exp_error) {
        list_free(&argv);
        if (exp_fatal && !interactive) do_exit(1);
        exp_error = exp_fatal = false;
        return 1;
    }
    if (opt_noexec) {
        list_free(&argv);
        return 0;
    }
    if (!argv.n) {
        // assignments and redirections only
        last_status = 0;
        for (int k = 0; k < n->assigns.n; k++) {
            if (!do_assign(n->assigns.v[k], 0, false)) {
                list_free(&argv);
                if (exp_fatal && !interactive) do_exit(1);
                exp_error = exp_fatal = false;
                return 1;
            }
        }
        int st = last_status;
        if (n->redirs) {
            SaveList sl = {0};
            if (!apply_redirs(n->redirs, &sl)) st = 1;
            restore_fds(&sl);
        }
        list_free(&argv);
        return st;
    }
    xtrace_cmd(&argv);
    const char *name = argv.v[0];
    Func *f = func_find(name);
    const Builtin *b = f ? 0 : builtin_find(name);
    int st;
    if (f || b) {
        bool special = b && is_special(name);
        Scope *tmp = 0;
        if (n->assigns.n) {
            if (!special) {
                tmp = xcalloc(1, sizeof(Scope));
                tmp->up = scope;
                scope = tmp;
            }
            for (int k = 0; k < n->assigns.n; k++) {
                const char *w = n->assigns.v[k];
                if (!special) {
                    char nm[256];
                    int l = name_len(w);
                    snprintf(nm, sizeof(nm), "%.*s", l, w);
                    Var *v = var_local(nm);
                    Var *outer = 0;
                    for (Scope *sc = scope->up; sc && !outer; sc = sc->up) outer = scope_find(sc, nm);
                    if (outer && outer->val && strstr(w, "+=")) v->val = xstrdup(outer->val);
                    if (outer) v->flags |= outer->flags & (V_INTEGER | V_LOWER | V_UPPER);
                    v->flags |= V_EXPORT;
                    if (!do_assign(w, 0, true)) break;
                } else if (!do_assign(w, 0, false)) break;
            }
        }
        SaveList sl = {0};
        if (exp_error) st = 1;
        else if (!apply_redirs(n->redirs, &sl)) st = 1;
        else if (f) st = call_function(f, &argv);
        else st = run_builtin_with(b, &argv);
        restore_fds(&sl);
        if (tmp) {
            scope = tmp->up;
            scope_free(tmp);
        }
        list_free(&argv);
        if (exp_error) {
            if (exp_fatal && !interactive) do_exit(1);
            exp_error = exp_fatal = false;
        }
        return st;
    }
    // external program
    flush_out();
    pid_t pid = in_child ? 0 : fork();
    if (pid == 0) {
        if (!in_child) child_reset();
        for (int k = 0; k < n->assigns.n; k++) {
            const char *w = n->assigns.v[k];
            if (!do_assign(w, 0, false)) do_exit(1);
            char nm[256];
            int l = name_len(w);
            snprintf(nm, sizeof(nm), "%.*s", l, w);
            Var *v = var_find(nm);
            if (v) v->flags |= V_EXPORT;
        }
        SaveList sl = {0};
        if (!apply_redirs(n->redirs, &sl)) do_exit(1);
        exec_program(&argv);
    }
    if (pid < 0) {
        errmsg("fork: %s", strerror(errno));
        list_free(&argv);
        return 1;
    }
    if (interactive) signal(SIGINT, SIG_IGN);
    st = wait_status(pid);
    if (interactive) signal(SIGINT, SIG_IGN);
    if (st > 128 && st - 128 == SIGINT && interactive) fputc('\n', stderr);
    list_free(&argv);
    return st;
}

// FUNCNAME, BASH_SOURCE, BASH_LINENO stacks
static List fn_stack;

static void update_funcname(void) {
    List v = {0};
    for (int k = fn_stack.n - 1; k >= 0; k--) list_add(&v, xstrdup(fn_stack.v[k]));
    if (v.n) list_add(&v, xstrdup("main"));
    Var *fv = var_for_write("FUNCNAME");
    fv->flags &= ~V_READONLY;
    if (v.n) arr_assign_list("FUNCNAME", v.v, v.n);
    else var_unset("FUNCNAME");
    list_free(&v);
}

static int call_function(Func *f, List *argv) {
    if (func_depth > 1000) {
        errmsg("%s: maximum function nesting level exceeded (1000)", f->name);
        return 1;
    }
    char **saved_v = pos_v;
    int saved_n = pos_n;
    pos_v = 0;
    pos_n = 0;
    pos_set(argv->v + 1, argv->n - 1);
    Scope *sc = xcalloc(1, sizeof(Scope));
    sc->up = scope;
    scope = sc;
    func_depth++;
    list_add(&fn_stack, xstrdup(f->name));
    update_funcname();
    int saved_loop = loop_depth;
    loop_depth = 0;
    int st = run(f->body);
    loop_depth = saved_loop;
    if (ctl == CTL_RETURN) {
        ctl = 0;
        st = last_status;
    }
    if (ctl == CTL_BREAK || ctl == CTL_CONTINUE) ctl = 0;
    free(fn_stack.v[--fn_stack.n]);
    fn_stack.v[fn_stack.n] = 0;
    update_funcname();
    func_depth--;
    scope = sc->up;
    scope_free(sc);
    for (int k = 0; k < pos_n; k++) free(pos_v[k]);
    free(pos_v);
    pos_v = saved_v;
    pos_n = saved_n;
    last_status = st;
    return st;
}

// --- [[ ]] and test

static bool file_test(char op, const char *path) {
    struct stat st;
    if (op == 'h' || op == 'L') return !lstat(path, &st) && S_ISLNK(st.st_mode);
    if (op == 't') return isatty(atoi(path));
    if (stat(path, &st)) return false;
    switch (op) {
    case 'a':
    case 'e': return true;
    case 'f': return S_ISREG(st.st_mode);
    case 'd': return S_ISDIR(st.st_mode);
    case 'b': return S_ISBLK(st.st_mode);
    case 'c': return S_ISCHR(st.st_mode);
    case 'p': return S_ISFIFO(st.st_mode);
    case 'S': return S_ISSOCK(st.st_mode);
    case 's': return st.st_size > 0;
    case 'r': return !access(path, R_OK);
    case 'w': return !access(path, W_OK);
    case 'x': return !access(path, X_OK);
    case 'u': return (st.st_mode & S_ISUID) != 0;
    case 'g': return (st.st_mode & S_ISGID) != 0;
    case 'k': return (st.st_mode & 01000) != 0;
    case 'O': return st.st_uid == getuid();
    case 'G': return st.st_gid == getgid();
    case 'N': return true;
    }
    return false;
}

// Unary test; returns 0 true, 1 false, 2 error.
static int test_unary(const char *op, const char *a) {
    switch (op[1]) {
    case 'z': return *a ? 1 : 0;
    case 'n': return *a ? 0 : 1;
    case 'o': {
        static const struct {
            const char *n;
            bool *v;
        } o[] = {{"errexit", &opt_errexit}, {"nounset", &opt_nounset}, {"xtrace", &opt_xtrace},
                 {"noglob", &opt_noglob},   {"pipefail", &opt_pipefail}, {"noexec", &opt_noexec},
                 {"allexport", &opt_allexport}, {"noclobber", &opt_noclobber}, {"verbose", &opt_verbose}};
        for (int k = 0; k < 9; k++)
            if (!strcmp(o[k].n, a)) return *o[k].v ? 0 : 1;
        return 1;
    }
    case 'v': {
        char name[256] = {0};
        char *sub = 0;
        int used;
        if (!parse_param_ref(a, strlen(a), name, sizeof(name), &sub, &used)) return 1;
        PVal pv;
        bool ok = param_get(name, sub, &pv);
        free(sub);
        int r = ok && pv.set ? 0 : 1;
        pval_free(&pv);
        return r;
    }
    case 'R': {
        Var *v = var_find_raw(a);
        return v && (v->flags & V_NAMEREF) ? 0 : 1;
    }
    }
    return file_test(op[1], a) ? 0 : 1;
}

static bool parse_int(const char *s, long long *out) {
    while (*s == ' ' || *s == '\t') s++;
    char *e;
    if (!*s) return false;
    *out = strtoll(s, &e, 10);
    while (*e == ' ' || *e == '\t') e++;
    return !*e;
}

static int test_binary(const char *op, const char *a, const char *b, bool arith) {
    if (!strcmp(op, "=") || !strcmp(op, "==")) return strcmp(a, b) ? 1 : 0;
    if (!strcmp(op, "!=")) return strcmp(a, b) ? 0 : 1;
    if (!strcmp(op, "<")) return strcmp(a, b) < 0 ? 0 : 1;
    if (!strcmp(op, ">")) return strcmp(a, b) > 0 ? 0 : 1;
    if (!strcmp(op, "-nt") || !strcmp(op, "-ot") || !strcmp(op, "-ef")) {
        struct stat sa, sb;
        bool ha = !stat(a, &sa), hb = !stat(b, &sb);
        if (!strcmp(op, "-ef")) return ha && hb && sa.st_ino == sb.st_ino && sa.st_dev == sb.st_dev ? 0 : 1;
        if (!strcmp(op, "-nt")) return (ha && (!hb || sa.st_mtime > sb.st_mtime)) ? 0 : 1;
        return (hb && (!ha || sa.st_mtime < sb.st_mtime)) ? 0 : 1;
    }
    long long x, y;
    if (arith) {
        bool err = false;
        x = arith_eval(a, &err);
        y = arith_eval(b, &err);
        if (err) return 2;
    } else {
        if (!parse_int(a, &x)) {
            errmsg("%s: integer expression expected", a);
            return 2;
        }
        if (!parse_int(b, &y)) {
            errmsg("%s: integer expression expected", b);
            return 2;
        }
    }
    if (!strcmp(op, "-eq")) return x == y ? 0 : 1;
    if (!strcmp(op, "-ne")) return x != y ? 0 : 1;
    if (!strcmp(op, "-lt")) return x < y ? 0 : 1;
    if (!strcmp(op, "-le")) return x <= y ? 0 : 1;
    if (!strcmp(op, "-gt")) return x > y ? 0 : 1;
    if (!strcmp(op, "-ge")) return x >= y ? 0 : 1;
    return 2;
}

// Expands the right side of =~: quoted parts match literally.
static char *expand_regex(const char *w) {
    XB x = {0};
    if (!expand_raw(&x, w, strlen(w), 0)) {
        xb_free(&x);
        return 0;
    }
    Str b = {0};
    for (int k = 0; k < x.n; k++) {
        if (x.f[k] & (F_KEEP | F_BREAK)) continue;
        char c = x.s[k];
        if ((x.f[k] & F_Q) && strchr(".[]()*+?{}|^$\\", c)) sb_putc(&b, '\\');
        sb_putc(&b, c);
    }
    xb_free(&x);
    return sb_take(&b);
}


static int cond_eval(Cond *c) {
    switch (c->type) {
    case C_AND: {
        int l = cond_eval(c->l);
        if (l) return l;
        return cond_eval(c->r);
    }
    case C_OR: {
        int l = cond_eval(c->l);
        if (l == 0) return 0;
        return cond_eval(c->r);
    }
    case C_NOT: {
        int l = cond_eval(c->l);
        return l == 2 ? 2 : !l;
    }
    case C_WORD: {
        char *a = expand_str(c->a);
        if (!a) return 2;
        int r = *a ? 0 : 1;
        free(a);
        return r;
    }
    case C_UNARY: {
        char *a = expand_str(c->a);
        if (!a) return 2;
        int r = test_unary(c->op, a);
        free(a);
        return r;
    }
    case C_BINARY: {
        char *a = expand_str(c->a);
        if (!a) return 2;
        int r;
        if (!strcmp(c->op, "==") || !strcmp(c->op, "=") || !strcmp(c->op, "!=")) {
            char *pat = expand_pattern(c->b);
            if (!pat) {
                free(a);
                return 2;
            }
            bool m = pmatch(pat, a);
            free(pat);
            r = (m == (c->op[0] != '!')) ? 0 : 1;
        } else if (!strcmp(c->op, "=~")) {
            char *re = expand_regex(c->b);
            if (!re) {
                free(a);
                return 2;
            }
            int m = regex_match(re, a);
            free(re);
            r = m == 2 ? 2 : !m;
        } else {
            char *b = expand_str(c->b);
            if (!b) {
                free(a);
                return 2;
            }
            r = test_binary(c->op, a, b, true);
            free(b);
        }
        free(a);
        return r;
    }
    }
    return 2;
}

// --- running text -----------------------------------------------------------------

// Parses and runs commands one at a time. top: a script or -c string (a
// syntax error ends a non-interactive shell).
static int run_string(const char *src, int line, bool top) {
    Parser p;
    parser_init(&p, src, line);
    p.alias_guard_pos = -1;
    int st = 0;
    for (;;) {
        bool error;
        Node *n = parse_complete(&p, &error);
        if (error) {
            lineno = p_line(&p);
            errmsg("%s", p.err);
            st = 2;
            last_status = 2;
            if (top && !interactive) do_exit(2);
            break;
        }
        if (!n) break;
        st = run(n);
        last_status = st;
        node_free(n);
        if (ctl) break;
    }
    free(p.s);
    return st;
}

static char *read_file(const char *path, bool *ok) {
    int fd = open(path, O_RDONLY);
    *ok = fd >= 0;
    if (fd < 0) return 0;
    char *s = read_all_fd(fd);
    close(fd);
    return s;
}

static void exec_script_in_child(const char *path, List *argv) {
    bool ok;
    char *text = read_file(path, &ok);
    if (!ok) {
        errmsg("%s: %s", path, strerror(errno));
        do_exit(126);
    }
    // a new shell: forget functions, aliases and non-exported variables
    funcs = 0;
    aliases = 0;
    script_name = xstrdup(argv->v[0]);
    pos_set(argv->v + 1, argv->n - 1);
    interactive = false;
    int st = run_string(text, 1, true);
    do_exit(st);
}

// --- builtins ---------------------------------------------------------------------

#include <poll.h>

static void bi_err(const char *cmd, const char *fmt, ...) {
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    errmsg("%s: %s", cmd, tmp);
}

static int bi_true(int argc, char **argv) {
    (void)argc;
    (void)argv;
    return 0;
}
static int bi_false(int argc, char **argv) {
    (void)argc;
    (void)argv;
    return 1;
}

static int bi_echo(int argc, char **argv) {
    bool nl = true, esc = false;
    int i = 1;
    for (; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] != '-' || !a[1] || strspn(a + 1, "neE") != strlen(a + 1)) break;
        for (const char *p = a + 1; *p; p++) {
            if (*p == 'n') nl = false;
            else if (*p == 'e') esc = true;
            else esc = false;
        }
    }
    Str b = {0};
    bool stop = false;
    for (int k = i; k < argc && !stop; k++) {
        if (k > i) sb_putc(&b, ' ');
        if (esc) decode_escapes(argv[k], strlen(argv[k]), 1, &b, &stop);
        else sb_puts(&b, argv[k]);
    }
    if (nl && !stop) sb_putc(&b, '\n');
    flush_out();
    ssize_t w = b.n ? write(1, b.s, b.n) : 0;
    free(b.s);
    if (w < 0) {
        bi_err("echo", "write error: %s", strerror(errno));
        return 1;
    }
    return 0;
}

// Assigns to name or name[subscript].
static bool assign_ref(const char *ref, const char *val) {
    char name[256] = {0};
    char *sub = 0;
    int used;
    if (!parse_param_ref(ref, strlen(ref), name, sizeof(name), &sub, &used) || used != (int)strlen(ref) ||
        !is_name(name)) {
        errmsg("`%s': not a valid identifier", ref);
        free(sub);
        return false;
    }
    if (!sub) return var_set(name, val);
    Var *v = var_for_write(name);
    if (!check_readonly(v)) {
        free(sub);
        return false;
    }
    if (v->flags & V_ASSOC) {
        char *k = expand_str_ctx(sub, strlen(sub), CX_NOTILDE);
        assoc_set(v, k ? k : "", val);
        free(k);
    } else {
        char *e = expand_str_ctx(sub, strlen(sub), CX_DQ | CX_ARITH);
        bool err = false;
        long long idx = e ? arith_eval(e, &err) : 0;
        free(e);
        if (!err) arr_set(v, idx, val);
    }
    free(sub);
    return !exp_error;
}

// --- printf

static bool printf_num(const char *a, long long *out) {
    if (a[0] == '\'' || a[0] == '"') {
        *out = (unsigned char)a[1];
        return true;
    }
    if (!*a) {
        *out = 0;
        return true;
    }
    char *e;
    errno = 0;
    *out = strtoll(a, &e, 0);
    if (*e || errno) {
        bi_err("printf", "%s: invalid number", a);
        return false;
    }
    return true;
}

static int bi_printf(int argc, char **argv) {
    int i = 1;
    const char *var = 0;
    if (i < argc && !strcmp(argv[i], "-v") && i + 1 < argc) {
        var = argv[i + 1];
        i += 2;
    }
    if (i < argc && !strcmp(argv[i], "--")) i++;
    if (i >= argc) {
        errmsg("printf: usage: printf [-v var] format [arguments]");
        return 2;
    }
    const char *fmt = argv[i++];
    char **args = argv + i;
    int nargs = argc - i, ai = 0, st = 0;
    Str out = {0};
    bool stop = false;
    do {
        int used_before = ai;
        for (const char *p = fmt; *p && !stop; p++) {
            if (*p == '\\') {
                // one escape
                const char *s = p;
                int len = 2;
                if (p[1] >= '0' && p[1] <= '7') {
                    len = 1;
                    while (len < 4 && p[len] >= '0' && p[len] <= '7') len++;
                } else if (p[1] == 'x') {
                    len = 2;
                    while (len < 4 && isxdigit((unsigned char)p[len])) len++;
                } else if (p[1] == 'u' || p[1] == 'U') {
                    int max = p[1] == 'u' ? 6 : 10;
                    len = 2;
                    while (len < max && isxdigit((unsigned char)p[len])) len++;
                } else if (!p[1]) len = 1;
                decode_escapes(s, len, 2, &out, 0);
                p += len - 1;
                continue;
            }
            if (*p != '%') {
                sb_putc(&out, *p);
                continue;
            }
            if (p[1] == '%') {
                sb_putc(&out, '%');
                p++;
                continue;
            }
            // %[flags][width][.prec]conv
            char spec[64];
            int sl = 0;
            spec[sl++] = '%';
            p++;
            while (*p && strchr("-+ #0", *p) && sl < 20) spec[sl++] = *p++;
            if (*p == '*') {
                long long w = 0;
                if (ai < nargs) printf_num(args[ai++], &w);
                sl += snprintf(spec + sl, sizeof(spec) - sl, "%lld", w);
                p++;
            } else
                while (isdigit((unsigned char)*p) && sl < 40) spec[sl++] = *p++;
            if (*p == '.') {
                spec[sl++] = *p++;
                if (*p == '*') {
                    long long w = 0;
                    if (ai < nargs) printf_num(args[ai++], &w);
                    sl += snprintf(spec + sl, sizeof(spec) - sl, "%lld", w);
                    p++;
                } else
                    while (isdigit((unsigned char)*p) && sl < 50) spec[sl++] = *p++;
            }
            while (*p == 'l' || *p == 'h' || *p == 'L' || *p == 'j' || *p == 'z' || *p == 't') p++;
            char conv = *p;
            const char *arg = ai < nargs ? args[ai] : 0;
            if (conv == '(') {
                // %(strftime)T
                const char *e = strchr(p, ')');
                if (!e || e[1] != 'T') {
                    bi_err("printf", "`(': invalid format character");
                    st = 1;
                    break;
                }
                char tf[128];
                snprintf(tf, sizeof(tf), "%.*s", (int)(e - p - 1), p + 1);
                long long t = -1;
                if (arg) {
                    ai++;
                    printf_num(arg, &t);
                }
                time_t tt = t < 0 ? time(0) : (time_t)t;
                struct tm tm;
                localtime_r(&tt, &tm);
                char buf[256];
                strftime(buf, sizeof(buf), tf, &tm);
                spec[sl++] = 's';
                spec[sl] = 0;
                sb_printf(&out, spec, buf);
                p = e + 1;
                continue;
            }
            if (!conv) {
                bi_err("printf", "`%s': missing format character", spec);
                st = 1;
                break;
            }
            if (arg) ai++;
            switch (conv) {
            case 'd':
            case 'i': {
                long long v = 0;
                if (arg && !printf_num(arg, &v)) st = 1;
                spec[sl++] = 'l';
                spec[sl++] = 'l';
                spec[sl++] = 'd';
                spec[sl] = 0;
                sb_printf(&out, spec, v);
                break;
            }
            case 'o':
            case 'u':
            case 'x':
            case 'X': {
                long long v = 0;
                if (arg && !printf_num(arg, &v)) st = 1;
                spec[sl++] = 'l';
                spec[sl++] = 'l';
                spec[sl++] = conv;
                spec[sl] = 0;
                sb_printf(&out, spec, (unsigned long long)v);
                break;
            }
            case 'c':
                spec[sl++] = 'c';
                spec[sl] = 0;
                if (arg && *arg) sb_printf(&out, spec, arg[0]);
                break;
            case 's':
                spec[sl++] = 's';
                spec[sl] = 0;
                sb_printf(&out, spec, arg ? arg : "");
                break;
            case 'b': {
                Str t = {0};
                if (arg) decode_escapes(arg, strlen(arg), 1, &t, &stop);
                spec[sl++] = 's';
                spec[sl] = 0;
                sb_printf(&out, spec, t.s ? t.s : "");
                free(t.s);
                break;
            }
            case 'q': {
                char *q = quote_for_reuse(arg ? arg : "");
                spec[sl++] = 's';
                spec[sl] = 0;
                sb_printf(&out, spec, q);
                free(q);
                break;
            }
            case 'f':
            case 'F':
            case 'e':
            case 'E':
            case 'g':
            case 'G':
            case 'a':
            case 'A': {
                double v = 0;
                if (arg) {
                    char *e;
                    v = strtod(arg, &e);
                    if (*e) {
                        bi_err("printf", "%s: invalid number", arg);
                        st = 1;
                    }
                }
                spec[sl++] = conv;
                spec[sl] = 0;
                sb_printf(&out, spec, v);
                break;
            }
            default:
                bi_err("printf", "`%c': invalid format character", conv);
                st = 1;
                stop = true;
                break;
            }
        }
        if (ai == used_before) break;
    } while (ai < nargs && !stop);
    if (var) {
        if (!assign_ref(var, out.s ? out.s : "")) st = 1;
    } else {
        flush_out();
        if (out.n) write(1, out.s, out.n);
    }
    free(out.s);
    return st;
}

// --- directories

static List dir_stack; // pushd/popd, top first (not counting $PWD)

static void set_pwd_vars(const char *old) {
    char buf[PATH_MAX];
    if (old) var_set("OLDPWD", old);
    if (getcwd(buf, sizeof(buf))) var_set("PWD", buf);
}

static int change_dir(const char *dir, bool print) {
    const char *oldp = var_get("PWD");
    char old[PATH_MAX];
    if (oldp) snprintf(old, sizeof(old), "%s", oldp);
    else if (!getcwd(old, sizeof(old))) old[0] = 0;
    // CDPATH
    const char *cdpath = var_get("CDPATH");
    if (cdpath && *cdpath && dir[0] != '/' && strncmp(dir, "./", 2) && strncmp(dir, "../", 3) && strcmp(dir, ".") &&
        strcmp(dir, "..")) {
        const char *p = cdpath;
        for (;;) {
            const char *e = strchr(p, ':');
            size_t n = e ? (size_t)(e - p) : strlen(p);
            Str b = {0};
            if (n) {
                sb_putn(&b, p, n);
                sb_putc(&b, '/');
            }
            sb_puts(&b, dir);
            struct stat st;
            if (!stat(b.s, &st) && S_ISDIR(st.st_mode) && !chdir(b.s)) {
                set_pwd_vars(old);
                if (n) printf("%s\n", var_get("PWD"));
                free(b.s);
                return 0;
            }
            free(b.s);
            if (!e) break;
            p = e + 1;
        }
    }
    if (chdir(dir) < 0) {
        bi_err("cd", "%s: %s", dir, strerror(errno));
        return 1;
    }
    set_pwd_vars(old);
    if (print) printf("%s\n", var_get("PWD"));
    return 0;
}

static int bi_cd(int argc, char **argv) {
    int i = 1;
    while (i < argc && argv[i][0] == '-' && argv[i][1] && strspn(argv[i] + 1, "LPe@") == strlen(argv[i] + 1)) i++;
    if (i < argc && !strcmp(argv[i], "--")) i++;
    if (argc - i > 1) {
        bi_err("cd", "too many arguments");
        return 1;
    }
    const char *dir;
    bool print = false;
    if (i >= argc) {
        dir = var_get("HOME");
        if (!dir) {
            bi_err("cd", "HOME not set");
            return 1;
        }
    } else if (!strcmp(argv[i], "-")) {
        dir = var_get("OLDPWD");
        if (!dir) {
            bi_err("cd", "OLDPWD not set");
            return 1;
        }
        print = true;
    } else dir = argv[i];
    char *d = xstrdup(dir);
    int r = change_dir(d, print);
    free(d);
    return r;
}

static int bi_pwd(int argc, char **argv) {
    (void)argc;
    (void)argv;
    char buf[PATH_MAX];
    const char *p = var_get("PWD");
    struct stat a, b;
    if (p && p[0] == '/' && !stat(p, &a) && !stat(".", &b) && a.st_ino == b.st_ino) printf("%s\n", p);
    else if (getcwd(buf, sizeof(buf))) printf("%s\n", buf);
    else {
        bi_err("pwd", "%s", strerror(errno));
        return 1;
    }
    return 0;
}

static void print_dirs(void) {
    const char *pwd = var_get("PWD");
    const char *home = var_get("HOME");
    Str b = {0};
    for (int k = -1; k < dir_stack.n; k++) {
        const char *d = k < 0 ? (pwd ? pwd : ".") : dir_stack.v[k];
        if (k >= 0) sb_putc(&b, ' ');
        size_t hl = home ? strlen(home) : 0;
        if (hl > 1 && !strncmp(d, home, hl) && (d[hl] == '/' || !d[hl])) {
            sb_putc(&b, '~');
            sb_puts(&b, d + hl);
        } else sb_puts(&b, d);
    }
    printf("%s\n", b.s);
    free(b.s);
}

static int bi_dirs(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "-c")) {
        list_free(&dir_stack);
        return 0;
    }
    print_dirs();
    return 0;
}

static int bi_pushd(int argc, char **argv) {
    const char *pwd = var_get("PWD");
    char *old = xstrdup(pwd ? pwd : ".");
    if (argc < 2) {
        if (!dir_stack.n) {
            bi_err("pushd", "no other directory");
            free(old);
            return 1;
        }
        char *top = dir_stack.v[0];
        if (change_dir(top, false)) {
            free(old);
            return 1;
        }
        dir_stack.v[0] = old;
        free(top);
        print_dirs();
        return 0;
    }
    if (change_dir(argv[1], false)) {
        free(old);
        return 1;
    }
    list_add(&dir_stack, 0);
    memmove(dir_stack.v + 1, dir_stack.v, (dir_stack.n - 1) * sizeof(char *));
    dir_stack.v[0] = old;
    print_dirs();
    return 0;
}

static int bi_popd(int argc, char **argv) {
    (void)argc;
    (void)argv;
    if (!dir_stack.n) {
        bi_err("popd", "directory stack empty");
        return 1;
    }
    char *top = dir_stack.v[0];
    memmove(dir_stack.v, dir_stack.v + 1, (dir_stack.n - 1) * sizeof(char *));
    dir_stack.n--;
    dir_stack.v[dir_stack.n] = 0;
    int r = change_dir(top, false);
    free(top);
    if (!r) print_dirs();
    return r;
}

// --- flow

static int bi_exit(int argc, char **argv) {
    int st = last_status;
    if (argc > 1) {
        long long v;
        if (!parse_int(argv[1], &v)) {
            bi_err("exit", "%s: numeric argument required", argv[1]);
            st = 2;
        } else st = (int)(v & 255);
    }
    if (interactive && !in_subshell) fprintf(stderr, "exit\n");
    do_exit(st);
}

static int bi_return(int argc, char **argv) {
    if (!func_depth && !source_depth) {
        bi_err("return", "can only `return' from a function or sourced script");
        return 1;
    }
    int st = last_status;
    if (argc > 1) {
        long long v;
        if (!parse_int(argv[1], &v)) {
            bi_err("return", "%s: numeric argument required", argv[1]);
            st = 2;
        } else st = (int)(v & 255);
    }
    ctl = CTL_RETURN;
    last_status = st;
    return st;
}

static int loop_builtin(int argc, char **argv, int kind) {
    long long n = 1;
    if (argc > 1 && (!parse_int(argv[1], &n) || n < 1)) {
        bi_err(argv[0], "%s: loop count out of range", argv[1]);
        n = 1;
    }
    if (!loop_depth) {
        if (!in_subshell || 1) bi_err(argv[0], "only meaningful in a `for', `while', or `until' loop");
        return 0;
    }
    if (n > loop_depth) n = loop_depth;
    ctl = kind;
    ctl_n = (int)n;
    return 0;
}
static int bi_break(int argc, char **argv) { return loop_builtin(argc, argv, CTL_BREAK); }
static int bi_continue(int argc, char **argv) { return loop_builtin(argc, argv, CTL_CONTINUE); }

static int bi_shift(int argc, char **argv) {
    long long n = 1;
    if (argc > 1 && (!parse_int(argv[1], &n) || n < 0)) {
        bi_err("shift", "%s: shift count out of range", argv[1]);
        return 1;
    }
    if (n > pos_n) return 1;
    for (int k = 0; k < n; k++) free(pos_v[k]);
    memmove(pos_v, pos_v + n, (pos_n - n + 1) * sizeof(char *));
    pos_n -= n;
    return 0;
}

// --- variables

static void print_decl(Var *v) {
    Str b = {0};
    sb_puts(&b, "declare -");
    int len0 = b.n;
    if (v->flags & V_ASSOC) sb_putc(&b, 'A');
    else if (v->flags & V_ARRAY) sb_putc(&b, 'a');
    if (v->flags & V_INTEGER) sb_putc(&b, 'i');
    if (v->flags & V_LOWER) sb_putc(&b, 'l');
    if (v->flags & V_NAMEREF) sb_putc(&b, 'n');
    if (v->flags & V_READONLY) sb_putc(&b, 'r');
    if (v->flags & V_UPPER) sb_putc(&b, 'u');
    if (v->flags & V_EXPORT) sb_putc(&b, 'x');
    if ((int)b.n == len0) sb_putc(&b, '-');
    sb_putc(&b, ' ');
    sb_puts(&b, v->name);
    if (v->flags & V_ASSOC) {
        sb_puts(&b, "=(");
        for (int k = 0; k < v->an; k++) {
            char *qk = quote_value(v->keys[k]);
            char *qv = quote_value(v->vals[k]);
            sb_printf(&b, "[%s]=%s ", qk, qv);
            free(qk);
            free(qv);
        }
        sb_putc(&b, ')');
    } else if (v->flags & V_ARRAY) {
        sb_puts(&b, "=(");
        bool first = true;
        for (long k = 0; k < v->alen; k++)
            if (v->arr[k]) {
                Str q = {0};
                sb_putc(&q, '"');
                for (const char *p = v->arr[k]; *p; p++) {
                    if (strchr("\"\\$`", *p)) sb_putc(&q, '\\');
                    sb_putc(&q, *p);
                }
                sb_putc(&q, '"');
                sb_printf(&b, "%s[%ld]=%s", first ? "" : " ", k, q.s);
                free(q.s);
                first = false;
            }
        sb_putc(&b, ')');
    } else if (v->val) {
        Str q = {0};
        sb_putc(&q, '"');
        for (const char *p = v->val; *p; p++) {
            if (strchr("\"\\$`", *p)) sb_putc(&q, '\\');
            sb_putc(&q, *p);
        }
        sb_putc(&q, '"');
        sb_printf(&b, "=%s", q.s);
        free(q.s);
    }
    printf("%s\n", b.s);
    free(b.s);
}

// All visible variables, sorted.
static void all_vars(List *names) {
    for (Scope *sc = scope; sc; sc = sc->up)
        for (int k = 0; k < NBUCKET; k++)
            for (Var *v = sc->b[k]; v; v = v->next) {
                bool dup = false;
                for (int j = 0; j < names->n; j++)
                    if (!strcmp(names->v[j], v->name)) dup = true;
                if (!dup) list_add(names, xstrdup(v->name));
            }
    if (names->n) qsort(names->v, names->n, sizeof(char *), str_cmp);
}

static void print_func(Func *f) {
    if (f->src) printf("%s\n", f->src);
    else printf("%s () { :; }\n", f->name);
}

// declare / typeset / local / export / readonly
static int declare_common(int argc, char **argv, int set_flags, bool force_local, bool is_export, bool is_readonly) {
    int add = set_flags, del = 0;
    bool print = false, funcs_mode = false, fnames = false, global = false;
    int i = 1;
    for (; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--")) {
            i++;
            break;
        }
        if ((a[0] != '-' && a[0] != '+') || !a[1]) break;
        bool on = a[0] == '-';
        for (const char *p = a + 1; *p; p++) {
            int fl = 0;
            switch (*p) {
            case 'a': fl = V_ARRAY; break;
            case 'A': fl = V_ASSOC; break;
            case 'i': fl = V_INTEGER; break;
            case 'l': fl = V_LOWER; break;
            case 'u': fl = V_UPPER; break;
            case 'r': fl = V_READONLY; break;
            case 'x': fl = V_EXPORT; break;
            case 'n': fl = is_export ? 0 : V_NAMEREF; if (is_export && on) del |= V_EXPORT, add &= ~V_EXPORT; break;
            case 'p': print = true; break;
            case 'f': funcs_mode = true; break;
            case 'F': fnames = true; funcs_mode = true; break;
            case 'g': global = true; break;
            case 't': break;
            default:
                bi_err(argv[0], "-%c: invalid option", *p);
                return 2;
            }
            if (on) add |= fl;
            else del |= fl;
        }
    }
    if (funcs_mode) {
        int st = 0;
        if (i >= argc) {
            List names = {0};
            for (Func *f = funcs; f; f = f->next) list_add(&names, xstrdup(f->name));
            if (names.n) qsort(names.v, names.n, sizeof(char *), str_cmp);
            for (int k = 0; k < names.n; k++) {
                if (fnames) printf("declare -f %s\n", names.v[k]);
                else print_func(func_find(names.v[k]));
            }
            list_free(&names);
            return 0;
        }
        for (; i < argc; i++) {
            Func *f = func_find(argv[i]);
            if (!f) {
                st = 1;
                continue;
            }
            if (is_export && add & V_EXPORT) continue;
            if (fnames) printf("%s\n", f->name);
            else print_func(f);
        }
        return st;
    }
    if (i >= argc) {
        // list
        List names = {0};
        all_vars(&names);
        for (int k = 0; k < names.n; k++) {
            Var *v = var_find_raw(names.v[k]);
            if (!v) continue;
            int want = add & ~V_READONLY;
            if (is_readonly) want = V_READONLY;
            if (is_export) want = V_EXPORT;
            if (want && (v->flags & want) != want) continue;
            if (is_export && !print && 0) continue;
            if (!print && !want && !is_export && !is_readonly) {
                // plain `declare': name=value lines
                if (v->flags & (V_ARRAY | V_ASSOC)) print_decl(v);
                else if (v->val) {
                    char *q = quote_value(v->val);
                    printf("%s=%s\n", v->name, q);
                    free(q);
                }
                continue;
            }
            print_decl(v);
        }
        list_free(&names);
        return 0;
    }
    bool local = (force_local || (func_depth > 0 && !global && !is_export && !is_readonly));
    if (force_local && !func_depth) {
        bi_err(argv[0], "can only be used in a function");
        return 1;
    }
    int st = 0;
    for (; i < argc; i++) {
        const char *a = argv[i];
        if (print) {
            Var *v = var_find_raw(a);
            if (!v) {
                bi_err(argv[0], "%s: not found", a);
                st = 1;
            } else print_decl(v);
            continue;
        }
        int nl = name_len(a + (a[0] == '\x01'));
        char name[256] = {0};
        snprintf(name, sizeof(name), "%.*s", nl, a + (a[0] == '\x01'));
        const char *rest = a + (a[0] == '\x01') + nl;
        if (!nl || (*rest && *rest != '=' && *rest != '[' && strncmp(rest, "+=", 2))) {
            bi_err(argv[0], "`%s': not a valid identifier", a);
            st = 1;
            continue;
        }
        Var *v = local ? var_local(name) : (global ? 0 : var_find_raw(name));
        if (!v) v = scope_find(&global_scope, name);
        if (!v) v = scope_add(&global_scope, name);
        if ((v->flags & V_READONLY) && (*rest || (del & V_READONLY))) {
            errmsg("%s: readonly variable", name);
            st = 1;
            continue;
        }
        // local copies the value of a same-named outer variable only with -I;
        // flags first so the value is converted
        if ((add & V_ASSOC) && !(v->flags & V_ASSOC)) {
            if ((v->flags & V_ARRAY) || v->val) {
                if (v->flags & V_ARRAY) {
                    bi_err(argv[0], "%s: cannot convert indexed to associative array", name);
                    st = 1;
                    continue;
                }
                var_clear_values(v);
            }
            v->flags |= V_ASSOC;
        }
        if ((add & V_ARRAY) && !(v->flags & (V_ARRAY | V_ASSOC))) {
            char *old = v->val;
            v->val = 0;
            v->flags |= V_ARRAY;
            if (old) {
                arr_set(v, 0, old);
                free(old);
            }
        }
        v->flags |= add & (V_INTEGER | V_LOWER | V_UPPER | V_EXPORT | V_NAMEREF);
        if (add & V_LOWER) v->flags &= ~V_UPPER;
        if (add & V_UPPER) v->flags &= ~V_LOWER;
        v->flags &= ~(del & ~(V_ARRAY | V_ASSOC));
        if (*rest) {
            bool raw = a[0] == '\x01';
            if (raw) a++;
            assign_literal = !raw;
            if (!do_assign(a, 0, local)) st = 1;
            assign_literal = false;
            // do_assign looks the name up again: make sure it hit this one
        } else if (local && is_name(name) && !v->val && !(v->flags & (V_ARRAY | V_ASSOC)) && 0) {
        }
        if (add & V_READONLY) v->flags |= V_READONLY;
        if (v->flags & V_EXPORT && v->val) {
        }
    }
    return st;
}

static int bi_declare(int argc, char **argv) { return declare_common(argc, argv, 0, false, false, false); }
static int bi_local(int argc, char **argv) { return declare_common(argc, argv, 0, true, false, false); }
static int bi_export(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "-f")) {
        return 0; // exported functions are not passed on
    }
    return declare_common(argc, argv, V_EXPORT, false, true, false);
}
static int bi_readonly(int argc, char **argv) { return declare_common(argc, argv, V_READONLY, false, false, true); }

static int bi_unset(int argc, char **argv) {
    bool fn = false, var_only = false;
    int i = 1, st = 0;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        if (!strcmp(argv[i], "--")) {
            i++;
            break;
        }
        for (const char *p = argv[i] + 1; *p; p++) {
            if (*p == 'f') fn = true;
            else if (*p == 'v') var_only = true;
            else if (*p == 'n') var_only = true;
            else {
                bi_err("unset", "-%c: invalid option", *p);
                return 2;
            }
        }
    }
    for (; i < argc; i++) {
        const char *a = argv[i];
        if (fn) {
            for (Func **pp = &funcs; *pp; pp = &(*pp)->next)
                if (!strcmp((*pp)->name, a)) {
                    *pp = (*pp)->next;
                    break;
                }
            continue;
        }
        char name[256] = {0};
        char *sub = 0;
        int used;
        if (!parse_param_ref(a, strlen(a), name, sizeof(name), &sub, &used) || used != (int)strlen(a) ||
            !is_name(name)) {
            bi_err("unset", "`%s': not a valid identifier", a);
            free(sub);
            st = 1;
            continue;
        }
        if (sub) {
            Var *v = var_find(name);
            if (v) {
                if (v->flags & V_READONLY) {
                    errmsg("%s: cannot unset: readonly variable", name);
                    st = 1;
                } else if (!strcmp(sub, "@") || !strcmp(sub, "*")) var_unset(name);
                else if (v->flags & V_ASSOC) {
                    char *k = expand_str_ctx(sub, strlen(sub), CX_NOTILDE);
                    assoc_unset(v, k ? k : "");
                    free(k);
                } else {
                    char *e = expand_str_ctx(sub, strlen(sub), CX_DQ | CX_ARITH);
                    bool err = false;
                    long long idx = e ? arith_eval(e, &err) : 0;
                    free(e);
                    if (!err) arr_unset(v, idx);
                }
            }
            free(sub);
            continue;
        }
        if (var_find(name) || var_only) {
            if (!var_unset(name)) st = 1;
        } else {
            for (Func **pp = &funcs; *pp; pp = &(*pp)->next)
                if (!strcmp((*pp)->name, name)) {
                    *pp = (*pp)->next;
                    break;
                }
        }
    }
    return st;
}

// --- set / shopt

static const struct {
    const char *name;
    bool *v;
    char letter;
} set_opts[] = {
    {"allexport", &opt_allexport, 'a'}, {"errexit", &opt_errexit, 'e'},     {"hashall", &opt_hashall, 'h'},
    {"monitor", &opt_monitor, 'm'},     {"noclobber", &opt_noclobber, 'C'}, {"noexec", &opt_noexec, 'n'},
    {"noglob", &opt_noglob, 'f'},       {"nounset", &opt_nounset, 'u'},     {"pipefail", &opt_pipefail, 0},
    {"verbose", &opt_verbose, 'v'},     {"xtrace", &opt_xtrace, 'x'},       {0, 0, 0},
};

static bool set_letter(char c, bool on) {
    for (int k = 0; set_opts[k].name; k++)
        if (set_opts[k].letter == c) {
            *set_opts[k].v = on;
            return true;
        }
    return c == 'B' || c == 'H' || c == 'P' || c == 'T' || c == 'E' || c == 'b' || c == 'k' || c == 't';
}

static bool set_long(const char *name, bool on) {
    for (int k = 0; set_opts[k].name; k++)
        if (!strcmp(set_opts[k].name, name)) {
            *set_opts[k].v = on;
            return true;
        }
    static const char *ignored[] = {"braceexpand", "emacs", "vi", "histexpand", "history", "ignoreeof", "interactive-comments",
                                    "posix", "privileged", "physical", "errtrace", "functrace", "keyword", "notify", "onecmd", 0};
    for (int k = 0; ignored[k]; k++)
        if (!strcmp(ignored[k], name)) return true;
    return false;
}

static int bi_set(int argc, char **argv) {
    if (argc == 1) {
        List names = {0};
        all_vars(&names);
        for (int k = 0; k < names.n; k++) {
            Var *v = var_find_raw(names.v[k]);
            if (!v) continue;
            if (v->flags & (V_ARRAY | V_ASSOC)) {
                Str b = {0};
                sb_printf(&b, "%s=(", v->name);
                bool first = true;
                if (v->flags & V_ASSOC)
                    for (int j = 0; j < v->an; j++) {
                        char *q = quote_value(v->vals[j]);
                        sb_printf(&b, "%s[%s]=%s", first ? "" : " ", v->keys[j], q);
                        free(q);
                        first = false;
                    }
                else
                    for (long j = 0; j < v->alen; j++)
                        if (v->arr[j]) {
                            char *q = quote_value(v->arr[j]);
                            sb_printf(&b, "%s[%ld]=%s", first ? "" : " ", j, q);
                            free(q);
                            first = false;
                        }
                printf("%s)\n", b.s);
                free(b.s);
            } else if (v->val) {
                char *q = quote_value(v->val);
                printf("%s=%s\n", v->name, q);
                free(q);
            }
        }
        list_free(&names);
        return 0;
    }
    int i = 1;
    for (; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--")) {
            i++;
            pos_set(argv + i, argc - i);
            return 0;
        }
        if (!strcmp(a, "-")) {
            opt_xtrace = opt_verbose = false;
            i++;
            pos_set(argv + i, argc - i);
            return 0;
        }
        if ((a[0] != '-' && a[0] != '+') || !a[1]) break;
        bool on = a[0] == '-';
        for (const char *p = a + 1; *p; p++) {
            if (*p == 'o') {
                if (i + 1 >= argc) {
                    for (int k = 0; set_opts[k].name; k++) {
                        if (on) printf("%-15s\t%s\n", set_opts[k].name, *set_opts[k].v ? "on" : "off");
                        else printf("set %co %s\n", *set_opts[k].v ? '-' : '+', set_opts[k].name);
                    }
                    continue;
                }
                const char *nm = argv[++i];
                if (!set_long(nm, on)) {
                    bi_err("set", "%s: invalid option name", nm);
                    return 2;
                }
                continue;
            }
            if (!set_letter(*p, on)) {
                bi_err("set", "-%c: invalid option", *p);
                return 2;
            }
        }
    }
    if (i < argc) pos_set(argv + i, argc - i);
    return 0;
}

static const struct {
    const char *name;
    bool *v;
} shopts[] = {
    {"dotglob", &sh_dotglob},     {"expand_aliases", &sh_expand_aliases}, {"extglob", &sh_extglob},
    {"failglob", &sh_failglob},   {"globstar", &sh_globstar},             {"inherit_errexit", &sh_inherit_errexit},
    {"lastpipe", &sh_lastpipe},   {"nocaseglob", &sh_nocaseglob},         {"nocasematch", &sh_nocasematch},
    {"nullglob", &sh_nullglob},   {0, 0},
};

static int bi_shopt(int argc, char **argv) {
    int mode = 0; // 1 set, -1 unset
    bool quiet = false, print = false, o_mode = false;
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; i++)
        for (const char *p = argv[i] + 1; *p; p++) {
            if (*p == 's') mode = 1;
            else if (*p == 'u') mode = -1;
            else if (*p == 'q') quiet = true;
            else if (*p == 'p') print = true;
            else if (*p == 'o') o_mode = true;
        }
    if (o_mode) {
        int st = 0;
        for (; i < argc; i++)
            if (mode) {
                if (!set_long(argv[i], mode > 0)) st = 1;
            }
        return st;
    }
    if (i >= argc) {
        for (int k = 0; shopts[k].name; k++) {
            if (mode && (*shopts[k].v) != (mode > 0)) continue;
            if (print) printf("shopt %s %s\n", *shopts[k].v ? "-s" : "-u", shopts[k].name);
            else printf("%-15s\t%s\n", shopts[k].name, *shopts[k].v ? "on" : "off");
        }
        return 0;
    }
    int st = 0;
    for (; i < argc; i++) {
        int k = 0;
        for (; shopts[k].name; k++)
            if (!strcmp(shopts[k].name, argv[i])) break;
        if (!shopts[k].name) {
            // options exs does not have are accepted and ignored
            if (!mode && !quiet) {
                bi_err("shopt", "%s: invalid shell option name", argv[i]);
                st = 1;
            }
            continue;
        }
        if (mode) *shopts[k].v = mode > 0;
        else {
            if (!*shopts[k].v) st = 1;
            if (!quiet) printf("%-15s\t%s\n", shopts[k].name, *shopts[k].v ? "on" : "off");
        }
    }
    return st;
}

// --- test / [

typedef struct {
    char **v;
    int n, i;
    bool err;
} TArgs;

static int t_or(TArgs *t);

static int t_prim(TArgs *t) {
    if (t->i >= t->n) {
        t->err = true;
        return 1;
    }
    const char *a = t->v[t->i];
    if (!strcmp(a, "!")) {
        t->i++;
        int r = t_prim(t);
        return !r;
    }
    if (!strcmp(a, "(") && t->n - t->i >= 3) {
        t->i++;
        int r = t_or(t);
        if (t->i >= t->n || strcmp(t->v[t->i], ")")) {
            t->err = true;
            return 1;
        }
        t->i++;
        return r;
    }
    if (t->i + 2 < t->n + 0 && t->i + 2 <= t->n - 1 + 1 && t->i + 1 < t->n && is_cond_binary(t->v[t->i + 1]) &&
        strcmp(t->v[t->i + 1], "=~") && t->i + 2 < t->n) {
        int r = test_binary(t->v[t->i + 1], a, t->v[t->i + 2], false);
        if (r == 2) t->err = true;
        t->i += 3;
        return r;
    }
    if (t->i + 1 < t->n && (!strcmp(t->v[t->i + 1], "-a") || !strcmp(t->v[t->i + 1], "-o")) && 0) {
    }
    if (is_cond_unary(a) && t->i + 1 < t->n) {
        t->i += 2;
        return test_unary(a, t->v[t->i - 1]);
    }
    t->i++;
    return *a ? 0 : 1;
}

static int t_and(TArgs *t) {
    int r = t_prim(t);
    while (t->i < t->n && !strcmp(t->v[t->i], "-a")) {
        t->i++;
        int r2 = t_prim(t);
        r = r || r2;
    }
    return r;
}

static int t_or(TArgs *t) {
    int r = t_and(t);
    while (t->i < t->n && !strcmp(t->v[t->i], "-o")) {
        t->i++;
        int r2 = t_and(t);
        r = r && r2;
    }
    return r;
}

static int test_args(char **v, int n) {
    // POSIX rules by argument count first
    if (n == 0) return 1;
    if (n == 1) return v[0][0] ? 0 : 1;
    if (n == 2) {
        if (!strcmp(v[0], "!")) return v[1][0] ? 1 : 0;
        if (is_cond_unary(v[0])) return test_unary(v[0], v[1]);
        errmsg("test: %s: unary operator expected", v[0]);
        return 2;
    }
    if (n == 3) {
        if (is_cond_binary(v[1]) && strcmp(v[1], "=~")) return test_binary(v[1], v[0], v[2], false);
        if (!strcmp(v[1], "-a")) return (v[0][0] && v[2][0]) ? 0 : 1;
        if (!strcmp(v[1], "-o")) return (v[0][0] || v[2][0]) ? 0 : 1;
        if (!strcmp(v[0], "!")) {
            int r = test_args(v + 1, 2);
            return r == 2 ? 2 : !r;
        }
        if (!strcmp(v[0], "(") && !strcmp(v[2], ")")) return v[1][0] ? 0 : 1;
        errmsg("test: %s: binary operator expected", v[1]);
        return 2;
    }
    if (n == 4 && !strcmp(v[0], "!")) {
        int r = test_args(v + 1, 3);
        return r == 2 ? 2 : !r;
    }
    if (n == 4 && !strcmp(v[0], "(") && !strcmp(v[3], ")")) return test_args(v + 1, 2);
    TArgs t = {v, n, 0, false};
    int r = t_or(&t);
    if (t.err || t.i < t.n) {
        errmsg("test: too many arguments");
        return 2;
    }
    return r;
}

static int bi_test(int argc, char **argv) {
    if (!strcmp(argv[0], "[")) {
        if (strcmp(argv[argc - 1], "]")) {
            errmsg("[: missing `]'");
            return 2;
        }
        argc--;
    }
    return test_args(argv + 1, argc - 1);
}

// --- running code

static char *find_source(const char *name) {
    if (strchr(name, '/')) return xstrdup(name);
    char *p = path_search(name, false);
    if (p) return p;
    struct stat st;
    if (!stat(name, &st) && S_ISREG(st.st_mode)) return xstrdup(name);
    // path_search only finds executables; sourcing wants any readable file
    const char *path = var_get("PATH");
    if (path) {
        const char *q = path;
        for (;;) {
            const char *e = strchr(q, ':');
            size_t n = e ? (size_t)(e - q) : strlen(q);
            Str b = {0};
            sb_putn(&b, q, n);
            sb_putc(&b, '/');
            sb_puts(&b, name);
            if (!stat(b.s, &st) && S_ISREG(st.st_mode)) return sb_take(&b);
            free(b.s);
            if (!e) break;
            q = e + 1;
        }
    }
    return xstrdup(name);
}

static int source_file(const char *path, char **args, int nargs, bool quiet_missing) {
    bool ok;
    char *text = read_file(path, &ok);
    if (!ok) {
        if (!quiet_missing) errmsg("%s: %s", path, strerror(errno));
        return 1;
    }
    char **sv = pos_v;
    int sn = pos_n;
    bool setpos = nargs > 0;
    if (setpos) {
        pos_v = 0;
        pos_n = 0;
        pos_set(args, nargs);
    }
    int saved_line = lineno;
    char *saved_name = script_name;
    if (!interactive || source_depth) script_name = xstrdup(path);
    source_depth++;
    int st = run_string(text, 1, false);
    source_depth--;
    if (ctl == CTL_RETURN) {
        ctl = 0;
        st = last_status;
    }
    if (script_name != saved_name) free(script_name);
    script_name = saved_name;
    lineno = saved_line;
    if (setpos) {
        for (int k = 0; k < pos_n; k++) free(pos_v[k]);
        free(pos_v);
        pos_v = sv;
        pos_n = sn;
    }
    free(text);
    return st;
}

static int bi_source(int argc, char **argv) {
    if (argc < 2) {
        bi_err(argv[0], "filename argument required");
        return 2;
    }
    char *path = find_source(argv[1]);
    int st = source_file(path, argv + 2, argc - 2, false);
    free(path);
    return st;
}

static int bi_eval(int argc, char **argv) {
    Str b = {0};
    for (int k = 1; k < argc; k++) {
        if (k > 1) sb_putc(&b, ' ');
        sb_puts(&b, argv[k]);
    }
    if (!b.s) return 0;
    int st = run_string(b.s, lineno, false);
    free(b.s);
    return st;
}

static int bi_exec(int argc, char **argv) {
    int i = 1;
    const char *argv0 = 0;
    bool clear_env = false;
    while (i < argc && argv[i][0] == '-' && argv[i][1]) {
        if (!strcmp(argv[i], "--")) {
            i++;
            break;
        }
        if (!strcmp(argv[i], "-c")) clear_env = true;
        else if (!strcmp(argv[i], "-a") && i + 1 < argc) argv0 = argv[++i];
        else if (strcmp(argv[i], "-l")) break;
        i++;
    }
    if (i >= argc) return 0; // redirections were made permanent by the caller
    List a = {0};
    for (int k = i; k < argc; k++) list_add(&a, xstrdup(argv[k]));
    char *path = path_search(a.v[0], true);
    if (!path) {
        errmsg("%s: not found", a.v[0]);
        if (!interactive) do_exit(127);
        list_free(&a);
        return 127;
    }
    if (argv0) {
        free(a.v[0]);
        a.v[0] = xstrdup(argv0);
    }
    char **env = clear_env ? xcalloc(1, sizeof(char *)) : build_env();
    flush_out();
    if (interactive) hist_save_file();
    execve(path, a.v, env);
    int e = errno;
    free_env(env);
    if (e == ENOEXEC) exec_script_in_child(path, &a);
    errmsg("%s: %s", path, strerror(e));
    if (!interactive) do_exit(126);
    free(path);
    list_free(&a);
    return 126;
}

static int bi_let(int argc, char **argv) {
    if (argc < 2) {
        bi_err("let", "expression expected");
        return 1;
    }
    long long v = 0;
    for (int k = 1; k < argc; k++) {
        bool err = false;
        v = arith_eval(argv[k], &err);
        if (err) return 1;
    }
    return v ? 0 : 1;
}

static const char *keywords[] = {"if", "then", "else", "elif", "fi", "case", "esac", "for", "select", "while", "until",
                                 "do", "done", "in", "function", "time", "{", "}", "!", "[[", "]]", "coproc", 0};

static bool is_keyword(const char *s) {
    for (int k = 0; keywords[k]; k++)
        if (!strcmp(keywords[k], s)) return true;
    return false;
}

// type / command -v / command -V
static int describe(const char *name, char mode, bool all, bool path_only) {
    // mode: 'v' (short), 'V' (verbose), 't' (type word), 'p' (path)
    bool found = false;
    if (!path_only) {
        Alias *al = alias_find(name);
        if (al) {
            found = true;
            if (mode == 't') printf("alias\n");
            else if (mode == 'V') printf("%s is aliased to `%s'\n", name, al->val);
            else if (mode == 'v') printf("alias %s='%s'\n", name, al->val);
            if (!all) return 0;
        }
        if (is_keyword(name)) {
            found = true;
            if (mode == 't') printf("keyword\n");
            else if (mode == 'V') printf("%s is a shell keyword\n", name);
            else if (mode == 'v') printf("%s\n", name);
            if (!all) return 0;
        }
        Func *f = func_find(name);
        if (f) {
            found = true;
            if (mode == 't') printf("function\n");
            else if (mode == 'V') {
                printf("%s is a function\n", name);
                print_func(f);
            } else if (mode == 'v') printf("%s\n", name);
            if (!all) return 0;
        }
        if (builtin_find(name)) {
            found = true;
            if (mode == 't') printf("builtin\n");
            else if (mode == 'V') printf("%s is a shell builtin\n", name);
            else if (mode == 'v') printf("%s\n", name);
            if (!all) return 0;
        }
    }
    char *p = path_search(name, !all);
    if (p && (strchr(name, '/') ? is_exec_file(p) : true)) {
        found = true;
        if (mode == 't') printf("file\n");
        else if (mode == 'V') printf("%s is %s\n", name, p);
        else printf("%s\n", p);
    }
    free(p);
    if (!found && mode == 'V') errmsg("type: %s: not found", name);
    return found ? 0 : 1;
}

static int bi_type(int argc, char **argv) {
    char mode = 'V';
    bool all = false, path_only = false;
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++)
        for (const char *p = argv[i] + 1; *p; p++) {
            if (*p == 't') mode = 't';
            else if (*p == 'p') mode = 'p';
            else if (*p == 'P') mode = 'p', path_only = true;
            else if (*p == 'a') all = true;
            else if (*p == 'f') {
            }
        }
    int st = 0;
    for (; i < argc; i++) {
        if (mode == 'p') {
            if (!path_only && (func_find(argv[i]) || builtin_find(argv[i]) || is_keyword(argv[i]) || alias_find(argv[i])))
                continue;
            char *p = path_search(argv[i], true);
            if (p) printf("%s\n", p);
            else st = 1;
            free(p);
            continue;
        }
        if (describe(argv[i], mode, all, path_only)) st = 1;
    }
    return st;
}

static int bi_command(int argc, char **argv) {
    int i = 1;
    char mode = 0;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        if (!strcmp(argv[i], "--")) {
            i++;
            break;
        }
        for (const char *p = argv[i] + 1; *p; p++)
            if (*p == 'v' || *p == 'V') mode = *p;
    }
    if (i >= argc) return 0;
    if (mode) {
        int st = 0;
        for (; i < argc; i++)
            if (describe(argv[i], mode, false, false)) st = 1;
        return st;
    }
    // run it, skipping functions
    const Builtin *b = builtin_find(argv[i]);
    List a = {0};
    for (int k = i; k < argc; k++) list_add(&a, xstrdup(argv[k]));
    int st;
    if (b) st = run_builtin_with(b, &a);
    else {
        flush_out();
        pid_t pid = fork();
        if (pid == 0) {
            child_reset();
            exec_program(&a);
        }
        st = pid > 0 ? wait_status(pid) : 1;
    }
    list_free(&a);
    return st;
}

static int bi_builtin(int argc, char **argv) {
    if (argc < 2) return 0;
    const Builtin *b = builtin_find(argv[1]);
    if (!b) {
        bi_err("builtin", "%s: not a shell builtin", argv[1]);
        return 1;
    }
    List a = {0};
    for (int k = 1; k < argc; k++) list_add(&a, xstrdup(argv[k]));
    int st = run_builtin_with(b, &a);
    list_free(&a);
    return st;
}

// --- read / mapfile

static int read_byte(int fd, char *c, int timeout_ms) {
    if (timeout_ms >= 0) {
        struct pollfd p = {fd, POLLIN, 0};
        int r = poll(&p, 1, timeout_ms);
        if (r == 0) return -2;
    }
    for (;;) {
        ssize_t n = read(fd, c, 1);
        if (n < 0 && errno == EINTR) {
            if (any_pending) return -1;
            continue;
        }
        return (int)n;
    }
}

static int bi_read(int argc, char **argv) {
    bool raw = false, silent = false;
    const char *prompt = 0, *array = 0;
    int nchars = -1, fd = 0;
    bool exact = false;
    char delim = '\n';
    int timeout_ms = -1;
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        if (!strcmp(argv[i], "--")) {
            i++;
            break;
        }
        for (const char *p = argv[i] + 1; *p; p++) {
            const char *arg = 0;
            if (strchr("padnNtuiI", *p)) {
                if (p[1]) arg = p + 1;
                else if (i + 1 < argc) arg = argv[++i];
                else {
                    bi_err("read", "-%c: option requires an argument", *p);
                    return 2;
                }
            }
            switch (*p) {
            case 'r': raw = true; break;
            case 's': silent = true; break;
            case 'e': break;
            case 'p': prompt = arg; break;
            case 'a': array = arg; break;
            case 'd': delim = arg ? arg[0] : '\n'; break;
            case 'n': nchars = arg ? atoi(arg) : -1; break;
            case 'N':
                nchars = arg ? atoi(arg) : -1;
                exact = true;
                break;
            case 't': timeout_ms = arg ? (int)(strtod(arg, 0) * 1000) : -1; break;
            case 'u': fd = arg ? atoi(arg) : 0; break;
            case 'i': break;
            default:
                bi_err("read", "-%c: invalid option", *p);
                return 2;
            }
            if (arg) break;
        }
    }
    if (prompt && isatty(fd)) {
        fprintf(stderr, "%s", prompt);
        fflush(stderr);
    }
    struct termios old, t;
    bool tty = isatty(fd) && !tcgetattr(fd, &old);
    if (tty && (silent || nchars >= 0)) {
        t = old;
        if (silent) t.c_lflag &= ~ECHO;
        if (nchars >= 0) t.c_lflag &= ~ICANON;
        tcsetattr(fd, TCSANOW, &t);
    }
    Str line = {0};
    // quoted[] marks characters escaped with a backslash (not split)
    Str quoted = {0};
    int st = 0, got = 0;
    for (;;) {
        if (nchars >= 0 && got >= nchars) break;
        char c;
        int r = read_byte(fd, &c, timeout_ms);
        if (r == -2) {
            st = 142;
            break;
        }
        if (r <= 0) {
            st = 1;
            break;
        }
        got++;
        if (!exact && c == delim) break;
        if (!raw && c == '\\') {
            char d;
            int r2 = read_byte(fd, &d, timeout_ms);
            if (r2 <= 0) {
                st = 1;
                break;
            }
            if (d == '\n') continue;
            sb_putc(&line, d);
            sb_putc(&quoted, 1);
            continue;
        }
        if (!line.s) {
            sb_putn(&line, "", 0);
        }
        sb_putc(&line, c);
        sb_putc(&quoted, 0);
    }
    if (tty && (silent || nchars >= 0)) {
        tcsetattr(fd, TCSANOW, &old);
        if (silent && delim == '\n') fputc('\n', stderr);
    }
    const char *s = line.s ? line.s : "";
    const char *q = quoted.s ? quoted.s : "";
    int len = line.n;
    const char *sep = ifs();
    List fields = {0};
    int nnames = argc - i;
    if (array) {
        // split everything
        int k = 0;
        while (k < len) {
            while (k < len && !q[k] && strchr(" \t\n", s[k]) && strchr(sep, s[k])) k++;
            if (k >= len) break;
            Str f = {0};
            while (k < len && !(!q[k] && strchr(sep, s[k]))) sb_putc(&f, s[k++]);
            list_add(&fields, f.s ? sb_take(&f) : xstrdup(""));
            if (k < len) {
                k++; // the separator
                while (k < len && !q[k] && strchr(" \t\n", s[k]) && strchr(sep, s[k])) k++;
            }
        }
        arr_assign_list(array, fields.v, fields.n);
        list_free(&fields);
    } else if (nnames == 0) {
        var_set("REPLY", s);
    } else {
        int k = 0;
        // leading IFS whitespace
        while (k < len && !q[k] && strchr(" \t\n", s[k]) && strchr(sep, s[k])) k++;
        for (int nm = 0; nm < nnames; nm++) {
            const char *name = argv[i + nm];
            if (!is_name(name)) {
                bi_err("read", "`%s': not a valid identifier", name);
                st = 1;
                break;
            }
            if (nm == nnames - 1) {
                // the rest, minus trailing IFS whitespace
                int e = len;
                while (e > k && !q[e - 1] && strchr(" \t\n", s[e - 1]) && strchr(sep, s[e - 1])) e--;
                char *v = xstrndup(s + k, e > k ? e - k : 0);
                var_set(name, v);
                free(v);
                break;
            }
            Str f = {0};
            while (k < len && !(!q[k] && strchr(sep, s[k]))) sb_putc(&f, s[k++]);
            char *v = f.s ? sb_take(&f) : xstrdup("");
            var_set(name, v);
            free(v);
            if (k < len) {
                bool ws = strchr(" \t\n", s[k]) != 0;
                k++;
                while (k < len && !q[k] && strchr(" \t\n", s[k]) && strchr(sep, s[k])) k++;
                if (ws && k < len && !q[k] && strchr(sep, s[k]) && !strchr(" \t\n", s[k])) {
                    k++;
                    while (k < len && !q[k] && strchr(" \t\n", s[k]) && strchr(sep, s[k])) k++;
                }
            }
        }
    }
    free(line.s);
    free(quoted.s);
    if (st == 1 && got > 0 && !line.n && 0) st = 0;
    return st;
}

static int bi_mapfile(int argc, char **argv) {
    bool strip = false;
    char delim = '\n';
    long count = -1, skip = 0, origin = -1;
    int fd = 0, i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        char o = argv[i][1];
        const char *arg = argv[i][2] ? argv[i] + 2 : (strchr("dnsuOCc", o) && i + 1 < argc ? argv[++i] : 0);
        switch (o) {
        case 't': strip = true; break;
        case 'd': delim = arg ? arg[0] : 0; break;
        case 'n': count = arg ? atol(arg) : -1; break;
        case 's': skip = arg ? atol(arg) : 0; break;
        case 'u': fd = arg ? atoi(arg) : 0; break;
        case 'O': origin = arg ? atol(arg) : 0; break;
        default: break;
        }
    }
    const char *name = i < argc ? argv[i] : "MAPFILE";
    Var *v = var_for_write(name);
    if (!check_readonly(v)) return 1;
    if (origin < 0) {
        var_clear_values(v);
        origin = 0;
    }
    v->flags |= V_ARRAY;
    long idx = origin, n = 0;
    Str cur = {0};
    for (;;) {
        char c;
        ssize_t r = read(fd, &c, 1);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        if (c == delim) {
            if (!strip) sb_putc(&cur, c);
            if (skip > 0) skip--;
            else {
                arr_set(v, idx++, cur.s ? cur.s : "");
                n++;
            }
            cur.n = 0;
            if (cur.s) cur.s[0] = 0;
            if (count > 0 && n >= count) break;
            continue;
        }
        sb_putc(&cur, c);
    }
    if (cur.n && !(count > 0 && n >= count)) {
        if (skip > 0) skip--;
        else arr_set(v, idx++, cur.s);
    }
    free(cur.s);
    return 0;
}

static int getopts_pos; // position inside the current option cluster

static int bi_getopts(int argc, char **argv) {
    if (argc < 3) {
        errmsg("getopts: usage: getopts optstring name [arg ...]");
        return 2;
    }
    const char *opts = argv[1], *name = argv[2];
    char **args = argc > 3 ? argv + 3 : pos_v;
    int nargs = argc > 3 ? argc - 3 : pos_n;
    bool silent = opts[0] == ':';
    if (silent) opts++;
    const char *opterr = var_get("OPTERR");
    if (opterr && !strcmp(opterr, "0")) silent = true;
    const char *oi = var_get("OPTIND");
    long optind = oi ? atol(oi) : 1;
    if (optind < 1) optind = 1;
    static long last_optind = -1;
    if (optind != last_optind) getopts_pos = 0;
    if (optind == 1 && getopts_pos == 0) getopts_pos = 0;
    var_unset("OPTARG");
    if (optind > nargs) {
        var_set(name, "?");
        last_optind = optind;
        return 1;
    }
    const char *a = args[optind - 1];
    if (getopts_pos == 0) {
        if (a[0] != '-' || !a[1]) {
            var_set(name, "?");
            last_optind = optind;
            return 1;
        }
        if (!strcmp(a, "--")) {
            var_set_int("OPTIND", optind + 1);
            last_optind = optind + 1;
            var_set(name, "?");
            return 1;
        }
        getopts_pos = 1;
    }
    char c = a[getopts_pos++];
    const char *spec = strchr(opts, c);
    bool end_of_cluster = !a[getopts_pos];
    char cs[2] = {c, 0};
    if (!spec || c == ':') {
        if (silent) {
            var_set(name, "?");
            var_set("OPTARG", cs);
        } else {
            errmsg("illegal option -- %c", c);
            var_set(name, "?");
        }
        if (end_of_cluster) {
            optind++;
            getopts_pos = 0;
        }
    } else if (spec[1] == ':') {
        if (!end_of_cluster) {
            var_set("OPTARG", a + getopts_pos);
            optind++;
        } else if (optind < nargs) {
            var_set("OPTARG", args[optind]);
            optind += 2;
        } else {
            if (silent) {
                var_set(name, ":");
                var_set("OPTARG", cs);
            } else {
                errmsg("option requires an argument -- %c", c);
                var_set(name, "?");
            }
            optind++;
            getopts_pos = 0;
            var_set_int("OPTIND", optind);
            last_optind = optind;
            return 0;
        }
        getopts_pos = 0;
        var_set(name, cs);
    } else {
        var_set(name, cs);
        if (end_of_cluster) {
            optind++;
            getopts_pos = 0;
        }
    }
    var_set_int("OPTIND", optind);
    last_optind = optind;
    return 0;
}

// --- traps, jobs

static const char *sig_names[] = {"EXIT", "HUP",  "INT",  "QUIT", "ILL",    "TRAP", "ABRT", "BUS",  "FPE",
                                  "KILL", "USR1", "SEGV", "USR2", "PIPE",   "ALRM", "TERM", "STKFLT", "CHLD",
                                  "CONT", "STOP", "TSTP", "TTIN", "TTOU",   "URG",  "XCPU", "XFSZ", "VTALRM",
                                  "PROF", "WINCH", "IO",  "PWR",  "SYS",    0};

static int sig_number(const char *s) {
    if (is_digits(s)) return atoi(s);
    if (!strncasecmp(s, "SIG", 3)) s += 3;
    for (int k = 0; sig_names[k]; k++)
        if (!strcasecmp(s, sig_names[k])) return k;
    if (!strcasecmp(s, "ERR")) return 100;
    if (!strcasecmp(s, "DEBUG") || !strcasecmp(s, "RETURN")) return 101;
    return -1;
}

static int bi_trap(int argc, char **argv) {
    int i = 1;
    if (i < argc && !strcmp(argv[i], "-l")) {
        for (int k = 1; sig_names[k]; k++) printf("%2d) SIG%s\n", k, sig_names[k]);
        return 0;
    }
    if (i < argc && !strcmp(argv[i], "-p")) i++;
    if (i < argc && !strcmp(argv[i], "--")) i++;
    if (i >= argc || (argc - i == 1 && !strcmp(argv[1], "-p"))) {
        for (int k = 0; k < 65; k++)
            if (traps[k]) {
                char *q = quote_value(traps[k]);
                printf("trap -- %s %s\n", q, k < 32 ? sig_names[k] : "?");
                free(q);
            }
        if (trap_err) {
            char *q = quote_value(trap_err);
            printf("trap -- %s ERR\n", q);
            free(q);
        }
        return 0;
    }
    const char *action = argv[i++];
    bool reset = !strcmp(action, "-");
    if (i >= argc && sig_number(action) >= 0) {
        // trap SIG: reset
        reset = true;
        i--;
    }
    int st = 0;
    for (; i < argc; i++) {
        int s = sig_number(argv[i]);
        if (s < 0 || (s > 64 && s != 100 && s != 101)) {
            bi_err("trap", "%s: invalid signal specification", argv[i]);
            st = 1;
            continue;
        }
        if (s == 101) continue;
        if (s == 100) {
            free(trap_err);
            trap_err = reset ? 0 : xstrdup(action);
            continue;
        }
        free(traps[s]);
        traps[s] = reset ? 0 : xstrdup(action);
        if (s == 0 || s == SIGKILL || s == SIGSTOP) continue;
        if (reset) signal(s, (s == SIGINT && interactive) ? SIG_IGN : SIG_DFL);
        else if (!*action) signal(s, SIG_IGN);
        else signal(s, trap_handler);
    }
    return st;
}

static int bi_wait(int argc, char **argv) {
    int st = 0;
    int i = 1;
    if (i < argc && !strcmp(argv[i], "-n")) {
        // any one job
        for (int k = 0; k < njobs; k++)
            if (job_status[k] < 0) {
                int s;
                pid_t r = waitpid(-1, &s, 0);
                for (int j = 0; j < njobs; j++)
                    if (jobs[j] == r) job_status[j] = WIFEXITED(s) ? WEXITSTATUS(s) : 128 + WTERMSIG(s);
                return WIFEXITED(s) ? WEXITSTATUS(s) : 128 + WTERMSIG(s);
            }
        return 127;
    }
    if (i >= argc) {
        for (int k = 0; k < njobs; k++)
            if (job_status[k] < 0) job_status[k] = wait_status(jobs[k]);
        njobs = 0;
        return 0;
    }
    for (; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] == '%') a++;
        pid_t pid = atoi(a);
        if (argv[i][0] == '%') pid = (atoi(a) >= 1 && atoi(a) <= njobs) ? jobs[atoi(a) - 1] : 0;
        bool known = false;
        for (int k = 0; k < njobs; k++)
            if (jobs[k] == pid) {
                known = true;
                if (job_status[k] < 0) job_status[k] = wait_status(pid);
                st = job_status[k];
            }
        if (!known) {
            bi_err("wait", "pid %s is not a child of this shell", argv[i]);
            st = 127;
        }
    }
    return st;
}

// --- aliases, hash, misc

static int bi_alias(int argc, char **argv) {
    int i = 1;
    if (i < argc && !strcmp(argv[i], "-p")) i++;
    if (i >= argc) {
        for (Alias *a = aliases; a; a = a->next) {
            char *q = quote_value(a->val);
            printf("alias %s=%s\n", a->name, q);
            free(q);
        }
        return 0;
    }
    int st = 0;
    for (; i < argc; i++) {
        const char *eq = strchr(argv[i], '=');
        if (!eq) {
            Alias *a = alias_find(argv[i]);
            if (!a) {
                bi_err("alias", "%s: not found", argv[i]);
                st = 1;
            } else {
                char *q = quote_value(a->val);
                printf("alias %s=%s\n", a->name, q);
                free(q);
            }
            continue;
        }
        char *name = xstrndup(argv[i], eq - argv[i]);
        Alias *a = alias_find(name);
        if (!a) {
            a = xcalloc(1, sizeof(Alias));
            a->name = name;
            a->next = aliases;
            aliases = a;
        } else {
            free(name);
            free(a->val);
        }
        a->val = xstrdup(eq + 1);
    }
    return st;
}

static int bi_unalias(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "-a")) {
        aliases = 0;
        return 0;
    }
    int st = 0;
    for (int i = 1; i < argc; i++) {
        bool found = false;
        for (Alias **pp = &aliases; *pp; pp = &(*pp)->next)
            if (!strcmp((*pp)->name, argv[i])) {
                *pp = (*pp)->next;
                found = true;
                break;
            }
        if (!found) {
            bi_err("unalias", "%s: not found", argv[i]);
            st = 1;
        }
    }
    return st;
}

static int bi_hash(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "-r")) {
        hash_clear();
        return 0;
    }
    if (argc == 1) {
        if (!hashes) {
            printf("hash: hash table empty\n");
            return 0;
        }
        printf("hits\tcommand\n");
        for (Hash *h = hashes; h; h = h->next) printf("%4d\t%s\n", h->hits, h->path);
        return 0;
    }
    int st = 0;
    for (int i = 1; i < argc; i++) {
        char *p = path_search(argv[i], true);
        if (!p) {
            bi_err("hash", "%s: not found", argv[i]);
            st = 1;
        }
        free(p);
    }
    return st;
}

static int bi_umask(int argc, char **argv) {
    mode_t m = umask(022);
    umask(m);
    if (argc < 2 || !strcmp(argv[1], "-S") || !strcmp(argv[1], "-p")) {
        if (argc > 1 && !strcmp(argv[1], "-S")) {
            const char *who = "ugo";
            Str b = {0};
            for (int k = 0; k < 3; k++) {
                int bits = (~m >> (6 - 3 * k)) & 7;
                sb_printf(&b, "%s%c=%s%s%s", k ? "," : "", who[k], bits & 4 ? "r" : "", bits & 2 ? "w" : "",
                          bits & 1 ? "x" : "");
            }
            printf("%s\n", b.s);
            free(b.s);
        } else printf("%04o\n", (unsigned)m);
        return 0;
    }
    char *e;
    long v = strtol(argv[1], &e, 8);
    if (*e) {
        bi_err("umask", "%s: octal number out of range", argv[1]);
        return 1;
    }
    umask((mode_t)v);
    return 0;
}

static int bi_times(int argc, char **argv) {
    (void)argc;
    (void)argv;
    printf("0m0.000s 0m0.000s\n0m0.000s 0m0.000s\n");
    return 0;
}

static int bi_caller(int argc, char **argv) {
    (void)argc;
    (void)argv;
    if (!func_depth) return 1;
    printf("%d %s\n", lineno, func_depth > 1 ? fn_stack.v[fn_stack.n - 2] : "main");
    return 0;
}

static List history;
static int bi_history(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "-c")) {
        list_free(&history);
        return 0;
    }
    int start = 0;
    if (argc > 1 && is_digits(argv[1])) {
        start = history.n - atoi(argv[1]);
        if (start < 0) start = 0;
    }
    for (int k = start; k < history.n; k++) printf("%5d  %s\n", k + 1, history.v[k]);
    return 0;
}

static int bi_ignore(int argc, char **argv) {
    (void)argc;
    (void)argv;
    return 0; // complete, compopt, bind, enable: accepted so ~/.bashrc files work
}

static int bi_jobs(int argc, char **argv) {
    (void)argc;
    (void)argv;
    reap_jobs(false);
    for (int k = 0; k < njobs; k++)
        printf("[%d]  %s\t\tpid %d\n", k + 1, job_status[k] < 0 ? "Running" : "Done   ", (int)jobs[k]);
    return 0;
}

static int bi_help(int argc, char **argv);

static const Builtin builtins[] = {
    {":", bi_true, true},           {".", bi_source, true},         {"[", bi_test, false},
    {"alias", bi_alias, false},     {"bind", bi_ignore, false},     {"break", bi_break, true},
    {"builtin", bi_builtin, false}, {"caller", bi_caller, false},   {"cd", bi_cd, false},
    {"command", bi_command, false}, {"compgen", bi_ignore, false},  {"complete", bi_ignore, false},
    {"compopt", bi_ignore, false},  {"continue", bi_continue, true}, {"declare", bi_declare, false},
    {"dirs", bi_dirs, false},       {"echo", bi_echo, false},       {"enable", bi_ignore, false},
    {"eval", bi_eval, true},        {"exec", bi_exec, true},        {"exit", bi_exit, true},
    {"export", bi_export, true},    {"false", bi_false, false},     {"getopts", bi_getopts, false},
    {"hash", bi_hash, false},       {"help", bi_help, false},       {"history", bi_history, false},
    {"jobs", bi_jobs, false},       {"let", bi_let, false},         {"local", bi_local, false},
    {"mapfile", bi_mapfile, false}, {"popd", bi_popd, false},       {"printf", bi_printf, false},
    {"pushd", bi_pushd, false},     {"pwd", bi_pwd, false},         {"read", bi_read, false},
    {"readarray", bi_mapfile, false}, {"readonly", bi_readonly, true}, {"return", bi_return, true},
    {"set", bi_set, true},          {"shift", bi_shift, true},      {"shopt", bi_shopt, false},
    {"source", bi_source, true},    {"test", bi_test, false},       {"times", bi_times, true},
    {"trap", bi_trap, true},        {"true", bi_true, false},       {"type", bi_type, false},
    {"typeset", bi_declare, false}, {"umask", bi_umask, false},     {"unalias", bi_unalias, false},
    {"unset", bi_unset, true},      {"wait", bi_wait, false},       {0, 0, false},
};

static const Builtin *builtin_find(const char *name) {
    for (int k = 0; builtins[k].name; k++)
        if (!strcmp(builtins[k].name, name)) return &builtins[k];
    return 0;
}

static int bi_help(int argc, char **argv) {
    (void)argc;
    (void)argv;
    printf("GNU bash-compatible shell for exs, version %s\n", BASH_VERSION_STR);
    printf("These shell commands are defined internally:\n\n");
    int col = 0;
    for (int k = 0; builtins[k].name; k++) {
        printf("%-12s", builtins[k].name);
        if (++col == 6) {
            printf("\n");
            col = 0;
        }
    }
    if (col) printf("\n");
    printf("\nKeywords: if then elif else fi case esac for while until do done function [[ ]] (( )) time\n");
    return 0;
}

// --- interactive use ----------------------------------------------------------------

static char hist_file[PATH_MAX];
static int hist_loaded_n;

static void hist_add_line(const char *line) {
    if (!line[0] || line[0] == ' ') return;
    if (history.n && !strcmp(history.v[history.n - 1], line)) return;
    list_add(&history, xstrdup(line));
    if (history.n > 1000) {
        free(history.v[0]);
        memmove(history.v, history.v + 1, history.n * sizeof(char *));
        history.n--;
    }
}

static void hist_load_file(void) {
    const char *hf = var_get("HISTFILE");
    const char *home = var_get("HOME");
    if (hf) snprintf(hist_file, sizeof(hist_file), "%s", hf);
    else snprintf(hist_file, sizeof(hist_file), "%s/.bash_history", home && strcmp(home, "/") ? home : "");
    bool ok;
    char *text = read_file(hist_file, &ok);
    if (!ok) return;
    char *p = text;
    while (*p) {
        char *e = strchr(p, '\n');
        if (e) *e = 0;
        hist_add_line(p);
        if (!e) break;
        p = e + 1;
    }
    free(text);
    hist_loaded_n = history.n;
}

static void hist_save_file(void) {
    if (!hist_file[0]) return;
    int fd = open(hist_file, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return;
    int start = history.n > 500 ? history.n - 500 : 0;
    for (int k = start; k < history.n; k++) {
        write(fd, history.v[k], strlen(history.v[k]));
        write(fd, "\n", 1);
    }
    close(fd);
}

// $PS1 escapes, then parameter expansion.
static char *expand_prompt(const char *ps) {
    Str b = {0};
    char buf[PATH_MAX];
    for (const char *p = ps; *p; p++) {
        if (*p != '\\' || !p[1]) {
            sb_putc(&b, *p);
            continue;
        }
        p++;
        switch (*p) {
        case 'u': {
            const char *u = var_get("USER");
            if (!u) u = getuid() == 0 ? "root" : "user";
            sb_puts(&b, u);
            break;
        }
        case 'h':
        case 'H': {
            if (gethostname(buf, sizeof(buf))) strcpy(buf, "exs");
            buf[sizeof(buf) - 1] = 0;
            if (*p == 'h') {
                char *dot = strchr(buf, '.');
                if (dot) *dot = 0;
            }
            sb_puts(&b, buf);
            break;
        }
        case 'w':
        case 'W': {
            const char *pwd = var_get("PWD");
            if (!pwd) pwd = getcwd(buf, sizeof(buf)) ? buf : "?";
            const char *home = var_get("HOME");
            size_t hl = home ? strlen(home) : 0;
            if (*p == 'W') {
                if (home && !strcmp(pwd, home)) sb_putc(&b, '~');
                else {
                    const char *s = strrchr(pwd, '/');
                    sb_puts(&b, s && s[1] ? s + 1 : pwd);
                }
            } else if (hl > 1 && !strncmp(pwd, home, hl) && (pwd[hl] == '/' || !pwd[hl])) {
                sb_putc(&b, '~');
                sb_puts(&b, pwd + hl);
            } else sb_puts(&b, pwd);
            break;
        }
        case '$': sb_putc(&b, getuid() == 0 ? '#' : '$'); break;
        case 'n': sb_putc(&b, '\n'); break;
        case 'r': sb_putc(&b, '\r'); break;
        case 'a': sb_putc(&b, 7); break;
        case 'e': sb_putc(&b, 27); break;
        case 's': sb_puts(&b, "bash"); break;
        case 'v': sb_puts(&b, "5.2"); break;
        case 'V': sb_puts(&b, "5.2.0"); break;
        case '!': sb_printf(&b, "%d", history.n + 1); break;
        case '#': sb_printf(&b, "%d", history.n - hist_loaded_n + 1); break;
        case 'j': sb_printf(&b, "%d", njobs); break;
        case 'l': sb_puts(&b, "tty"); break;
        case '[':
        case ']': break; // non-printing markers: visible_width skips escapes anyway
        case '\\': sb_putc(&b, '\\'); break;
        case 'd':
        case 't':
        case 'T':
        case '@':
        case 'A': {
            time_t t = time(0);
            struct tm tm;
            localtime_r(&t, &tm);
            const char *f = *p == 'd' ? "%a %b %d" : *p == 't' ? "%H:%M:%S" : *p == 'T' ? "%I:%M:%S" : *p == '@' ? "%I:%M %p" : "%H:%M";
            strftime(buf, sizeof(buf), f, &tm);
            sb_puts(&b, buf);
            break;
        }
        default:
            if (*p >= '0' && *p <= '7') {
                int v = 0, k = 0;
                while (k < 3 && *p >= '0' && *p <= '7') v = v * 8 + (*p++ - '0'), k++;
                p--;
                sb_putc(&b, v);
            } else {
                sb_putc(&b, '\\');
                sb_putc(&b, *p);
            }
        }
    }
    char *s = sb_take(&b);
    // promptvars: expand $var and $(cmd) in the result
    if (strchr(s, '$') || strchr(s, '`')) {
        bool se = exp_error;
        int st = last_status;
        char *e = expand_str_ctx(s, strlen(s), CX_DQ);
        exp_error = se;
        last_status = st;
        if (e) {
            free(s);
            s = e;
        }
    }
    return s;
}

// --- line editor

static struct {
    Str buf;
    int pos;
    const char *prompt;
    int prompt_w, cols, row;
    int hist_idx;
    char *saved; // the line being typed before browsing history
    bool last_tab;
} ed;

static Str edout;
static void ed_put(const char *s, int n) { sb_putn(&edout, s, n); }
static void ed_puts(const char *s) { sb_puts(&edout, s); }
static void ed_flush(void) {
    if (edout.n) write(1, edout.s, edout.n);
    edout.n = 0;
}

static int visible_width(const char *s) {
    int w = 0;
    // only the last line of a multi-line prompt counts
    const char *nl = strrchr(s, '\n');
    if (nl) s = nl + 1;
    while (*s) {
        if (*s == 0x1B) {
            s++;
            if (*s == '[') s++;
            while (*s && !(*s >= 0x40 && *s <= 0x7E)) s++;
            if (*s) s++;
        } else {
            if (((unsigned char)*s & 0xc0) != 0x80) w++;
            s++;
        }
    }
    return w;
}

static void ed_redraw(void) {
    char tmp[32];
    if (ed.row > 0) {
        snprintf(tmp, sizeof(tmp), "\033[%dA", ed.row);
        ed_puts(tmp);
    }
    ed_puts("\r\033[J");
    const char *pl = strrchr(ed.prompt, '\n');
    ed_puts(pl ? pl + 1 : ed.prompt);
    ed_put(ed.buf.s ? ed.buf.s : "", ed.buf.n);
    int end = ed.prompt_w + (int)ed.buf.n;
    if (end && end % ed.cols == 0) ed_puts(" \r");
    int end_row = end / ed.cols, at = ed.prompt_w + ed.pos;
    int row = at / ed.cols;
    if (end_row > row) {
        snprintf(tmp, sizeof(tmp), "\033[%dA", end_row - row);
        ed_puts(tmp);
    }
    snprintf(tmp, sizeof(tmp), "\033[%dG", at % ed.cols + 1);
    ed_puts(tmp);
    ed.row = row;
    ed_flush();
}

static void ed_set(const char *s) {
    ed.buf.n = 0;
    sb_putn(&ed.buf, s, strlen(s));
    ed.pos = ed.buf.n;
}

static void ed_insert(const char *s, int n) {
    sb_grow(&ed.buf, n);
    if (!ed.buf.s) return;
    ed.buf.s[ed.buf.n] = 0;
    memmove(ed.buf.s + ed.pos + n, ed.buf.s + ed.pos, ed.buf.n - ed.pos + 1);
    memcpy(ed.buf.s + ed.pos, s, n);
    ed.buf.n += n;
    ed.pos += n;
}

static void ed_delete(int at, int n) {
    if (at < 0 || n <= 0 || at + n > (int)ed.buf.n) return;
    memmove(ed.buf.s + at, ed.buf.s + at + n, ed.buf.n - at - n + 1);
    ed.buf.n -= n;
}

enum { K_NONE = 256, K_UP, K_DOWN, K_LEFT, K_RIGHT, K_HOME, K_END, K_DELETE, K_CLEFT, K_CRIGHT };

static int ed_escape(void) {
    char c;
    if (read(0, &c, 1) != 1) return K_NONE;
    if (c == 'b') return K_CLEFT; // Alt-b
    if (c == 'f') return K_CRIGHT;
    if (c != '[' && c != 'O') return K_NONE;
    int param = 0, p2 = 0;
    bool semi = false;
    for (;;) {
        if (read(0, &c, 1) != 1) return K_NONE;
        if (c >= '0' && c <= '9') {
            if (semi) p2 = p2 * 10 + (c - '0');
            else param = param * 10 + (c - '0');
        } else if (c == ';') semi = true;
        else break;
    }
    bool ctrl = p2 == 5 || p2 == 3;
    switch (c) {
    case 'A': return K_UP;
    case 'B': return K_DOWN;
    case 'C': return ctrl ? K_CRIGHT : K_RIGHT;
    case 'D': return ctrl ? K_CLEFT : K_LEFT;
    case 'H': return K_HOME;
    case 'F': return K_END;
    case '~':
        if (param == 1 || param == 7) return K_HOME;
        if (param == 4 || param == 8) return K_END;
        if (param == 3) return K_DELETE;
    }
    return K_NONE;
}

static void add_candidate(List *c, const char *s) {
    for (int k = 0; k < c->n; k++)
        if (!strcmp(c->v[k], s)) return;
    list_add(c, xstrdup(s));
}

static char *escape_for_line(const char *s) {
    Str b = {0};
    for (; *s; s++) {
        if (strchr(" \t\\'\"$`()&;|<>*?[]!#{}", *s)) sb_putc(&b, '\\');
        sb_putc(&b, *s);
    }
    return sb_take(&b);
}

static void ed_complete(void) {
    char *line = ed.buf.s ? ed.buf.s : "";
    int ws = ed.pos;
    while (ws > 0 && !strchr(" \t;|&(<>", line[ws - 1])) {
        if (ws > 1 && line[ws - 2] == '\\') {
            ws -= 2;
            continue;
        }
        ws--;
    }
    // unescape the word
    Str word = {0};
    for (int k = ws; k < ed.pos; k++) {
        if (line[k] == '\\' && k + 1 < ed.pos) k++;
        sb_putc(&word, line[k]);
    }
    const char *w = word.s ? word.s : "";
    int k = ws - 1;
    while (k >= 0 && (line[k] == ' ' || line[k] == '\t')) k--;
    bool is_cmd = k < 0 || strchr(";|&(", line[k]);
    List cands = {0};
    bool files = !is_cmd || strchr(w, '/');
    if (w[0] == '$' && !strchr(w, '/')) {
        List names = {0};
        all_vars(&names);
        for (int j = 0; j < names.n; j++)
            if (!strncmp(names.v[j], w + 1, strlen(w + 1))) {
                Str b = {0};
                sb_printf(&b, "$%s", names.v[j]);
                add_candidate(&cands, b.s);
                free(b.s);
            }
        list_free(&names);
        files = false;
    } else if (!files) {
        size_t wl = strlen(w);
        for (int j = 0; builtins[j].name; j++)
            if (!strncmp(builtins[j].name, w, wl)) add_candidate(&cands, builtins[j].name);
        for (Func *f = funcs; f; f = f->next)
            if (!strncmp(f->name, w, wl)) add_candidate(&cands, f->name);
        for (Alias *a = aliases; a; a = a->next)
            if (!strncmp(a->name, w, wl)) add_candidate(&cands, a->name);
        for (int j = 0; keywords[j]; j++)
            if (!strncmp(keywords[j], w, wl) && isalpha((unsigned char)keywords[j][0])) add_candidate(&cands, keywords[j]);
        const char *path = var_get("PATH");
        if (path) {
            char *pc = xstrdup(path);
            for (char *dir = strtok(pc, ":"); dir; dir = strtok(0, ":")) {
                DIR *d = opendir(dir);
                if (!d) continue;
                struct dirent *de;
                while ((de = readdir(d)))
                    if (de->d_name[0] != '.' && !strncmp(de->d_name, w, wl)) {
                        Str b = {0};
                        sb_printf(&b, "%s/%s", dir, de->d_name);
                        if (is_exec_file(b.s)) add_candidate(&cands, de->d_name);
                        free(b.s);
                    }
                closedir(d);
            }
            free(pc);
        }
        if (!cands.n) files = true;
    }
    if (files) {
        const char *slash = strrchr(w, '/');
        char *dir = slash ? xstrndup(w, slash - w + 1) : xstrdup("");
        const char *base = slash ? slash + 1 : w;
        char *real = dir;
        if (dir[0] == '~') {
            char *user = xstrndup(dir + 1, strcspn(dir + 1, "/"));
            char *home = tilde_value(user);
            if (home) {
                Str b = {0};
                sb_puts(&b, home);
                sb_puts(&b, dir + 1 + strlen(user));
                real = sb_take(&b);
                free(home);
            }
            free(user);
        }
        DIR *d = opendir(real[0] ? real : ".");
        if (d) {
            struct dirent *de;
            while ((de = readdir(d))) {
                if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
                if (de->d_name[0] == '.' && base[0] != '.') continue;
                if (strncmp(de->d_name, base, strlen(base))) continue;
                Str b = {0};
                sb_printf(&b, "%s%s", dir, de->d_name);
                Str full = {0};
                sb_printf(&full, "%s%s", real, de->d_name);
                struct stat st;
                if (!stat(full.s, &st) && S_ISDIR(st.st_mode)) sb_putc(&b, '/');
                else if (is_cmd && !is_exec_file(full.s) && 0) {
                }
                add_candidate(&cands, b.s);
                free(b.s);
                free(full.s);
            }
            closedir(d);
        }
        if (real != dir) free(real);
        free(dir);
    }
    if (!cands.n) {
        write(1, "\a", 1);
        free(word.s);
        return;
    }
    qsort(cands.v, cands.n, sizeof(char *), str_cmp);
    // longest common prefix
    size_t common = strlen(cands.v[0]);
    for (int j = 1; j < cands.n; j++) {
        size_t m = 0;
        while (m < common && cands.v[j][m] == cands.v[0][m]) m++;
        common = m;
    }
    size_t wl = strlen(w);
    if (common > wl || cands.n == 1) {
        char *full = xstrndup(cands.v[0], common);
        char *esc = w[0] == '$' ? xstrdup(full) : escape_for_line(full);
        // keep a leading ~ unescaped
        if (full[0] == '~' && esc[0] == '\\') memmove(esc, esc + 1, strlen(esc));
        ed_delete(ws, ed.pos - ws);
        ed.pos = ws;
        ed_insert(esc, strlen(esc));
        if (cands.n == 1 && full[strlen(full) - 1] != '/') ed_insert(" ", 1);
        free(full);
        free(esc);
        ed.last_tab = false;
    } else if (ed.last_tab) {
        // list them
        ed.pos = ed.buf.n;
        ed_redraw();
        write(1, "\r\n", 2);
        size_t maxw = 0;
        for (int j = 0; j < cands.n; j++) {
            const char *s = cands.v[j];
            const char *sl = strrchr(s, '/');
            if (sl && sl[1]) s = sl + 1;
            if (strlen(s) > maxw) maxw = strlen(s);
        }
        int per = ed.cols / (int)(maxw + 2);
        if (per < 1) per = 1;
        Str b = {0};
        for (int j = 0; j < cands.n; j++) {
            const char *s = cands.v[j];
            const char *sl = strrchr(s, '/');
            if (sl && sl[1]) s = sl + 1;
            sb_printf(&b, "%-*s", (int)maxw + 2, s);
            if ((j + 1) % per == 0 || j == cands.n - 1) sb_puts(&b, "\r\n");
        }
        write(1, b.s, b.n);
        free(b.s);
        ed.row = 0;
        ed.last_tab = false;
    } else {
        write(1, "\a", 1);
        ed.last_tab = true;
        list_free(&cands);
        free(word.s);
        return;
    }
    list_free(&cands);
    free(word.s);
}

// Reads one line with editing. Returns NULL at end of input.
static char *edit_line(const char *prompt) {
    struct winsize wsz;
    ed.cols = ioctl(0, TIOCGWINSZ, &wsz) == 0 && wsz.ws_col ? wsz.ws_col : 80;
    ed.prompt = prompt;
    // print the earlier lines of a multi-line prompt once
    const char *nl = strrchr(prompt, '\n');
    if (nl) write(1, prompt, nl - prompt + 1);
    ed.prompt_w = visible_width(prompt) % ed.cols;
    ed.buf.n = 0;
    if (ed.buf.s) ed.buf.s[0] = 0;
    ed.pos = ed.row = 0;
    ed.hist_idx = history.n;
    free(ed.saved);
    ed.saved = 0;
    ed.last_tab = false;
    ed_redraw();
    for (;;) {
        char c;
        ssize_t r = read(0, &c, 1);
        if (r < 0 && errno == EINTR) continue;
        if (r != 1) return 0;
        int key = (unsigned char)c;
        if (c == 0x1B) {
            key = ed_escape();
            if (key == K_NONE) continue;
        }
        if (key != '\t') ed.last_tab = false;
        switch (key) {
        case '\r':
        case '\n': {
            ed.pos = ed.buf.n;
            ed_redraw();
            write(1, "\r\n", 2);
            return xstrdup(ed.buf.s ? ed.buf.s : "");
        }
        case 3: // ^C
            ed.pos = ed.buf.n;
            ed_redraw();
            write(1, "^C\r\n", 4);
            last_status = 130;
            return xstrdup("\x03");
        case 4: // ^D
            if (!ed.buf.n) {
                write(1, "\r\n", 2);
                return 0;
            }
            ed_delete(ed.pos, 1);
            break;
        case 127:
        case 8:
            if (ed.pos > 0) {
                int n = 1;
                while (ed.pos - n > 0 && ((unsigned char)ed.buf.s[ed.pos - n] & 0xc0) == 0x80) n++;
                ed_delete(ed.pos - n, n);
                ed.pos -= n;
            }
            break;
        case K_DELETE: ed_delete(ed.pos, 1); break;
        case K_LEFT:
        case 2:
            if (ed.pos > 0) ed.pos--;
            while (ed.pos > 0 && ((unsigned char)ed.buf.s[ed.pos] & 0xc0) == 0x80) ed.pos--;
            break;
        case K_RIGHT:
        case 6:
            if (ed.pos < (int)ed.buf.n) ed.pos++;
            while (ed.pos < (int)ed.buf.n && ((unsigned char)ed.buf.s[ed.pos] & 0xc0) == 0x80) ed.pos++;
            break;
        case K_CLEFT:
            while (ed.pos > 0 && ed.buf.s[ed.pos - 1] == ' ') ed.pos--;
            while (ed.pos > 0 && ed.buf.s[ed.pos - 1] != ' ') ed.pos--;
            break;
        case K_CRIGHT:
            while (ed.pos < (int)ed.buf.n && ed.buf.s[ed.pos] == ' ') ed.pos++;
            while (ed.pos < (int)ed.buf.n && ed.buf.s[ed.pos] != ' ') ed.pos++;
            break;
        case K_HOME:
        case 1: ed.pos = 0; break;
        case K_END:
        case 5: ed.pos = ed.buf.n; break;
        case 11: // ^K
            ed_delete(ed.pos, ed.buf.n - ed.pos);
            break;
        case 21: // ^U
            ed_delete(0, ed.pos);
            ed.pos = 0;
            break;
        case 23: { // ^W
            int s = ed.pos;
            while (s > 0 && ed.buf.s[s - 1] == ' ') s--;
            while (s > 0 && ed.buf.s[s - 1] != ' ') s--;
            ed_delete(s, ed.pos - s);
            ed.pos = s;
            break;
        }
        case 12: // ^L
            write(1, "\033[H\033[2J", 7);
            ed.row = 0;
            break;
        case K_UP:
        case 16:
            if (ed.hist_idx > 0) {
                if (ed.hist_idx == history.n) {
                    free(ed.saved);
                    ed.saved = xstrdup(ed.buf.s ? ed.buf.s : "");
                }
                ed.hist_idx--;
                ed_set(history.v[ed.hist_idx]);
            }
            break;
        case K_DOWN:
        case 14:
            if (ed.hist_idx < history.n) {
                ed.hist_idx++;
                ed_set(ed.hist_idx == history.n ? (ed.saved ? ed.saved : "") : history.v[ed.hist_idx]);
            }
            break;
        case '\t': ed_complete(); break;
        default:
            if (key >= 32 && key < 256) {
                char ch = (char)key;
                ed_insert(&ch, 1);
            }
            break;
        }
        ed_redraw();
    }
}

static char *read_plain_line(const char *prompt) {
    if (prompt) {
        fputs(prompt, stderr);
        fflush(stderr);
    }
    Str b = {0};
    for (;;) {
        char c;
        ssize_t r = read(0, &c, 1);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) {
            if (!b.n) {
                free(b.s);
                return 0;
            }
            break;
        }
        if (c == '\n') break;
        sb_putc(&b, c);
    }
    return sb_take(&b);
}

// Does src parse completely? *bad is set for a real syntax error.
static bool input_complete(const char *src, bool *bad) {
    Parser p;
    parser_init(&p, src, 1);
    p.more_input = true;
    *bad = false;
    bool done = true;
    for (;;) {
        bool error;
        Node *n = parse_complete(&p, &error);
        if (error) {
            if (p.incomplete) done = false;
            else *bad = true;
            break;
        }
        if (!n) break;
        node_free(n);
    }
    free(p.s);
    return done;
}

static void interactive_loop(void) {
    struct termios cooked, rawt;
    bool tty = tcgetattr(0, &cooked) == 0;
    rawt = cooked;
    rawt.c_lflag &= ~(ICANON | ECHO | ISIG);
    rawt.c_iflag &= ~ICRNL;
    rawt.c_cc[VMIN] = 1;
    rawt.c_cc[VTIME] = 0;
    Str acc = {0};
    for (;;) {
        reap_jobs(true);
        run_pending_traps();
        flush_out();
        const char *ps = var_get(acc.n ? "PS2" : "PS1");
        char *prompt = expand_prompt(ps ? ps : "");
        char *line;
        if (tty) {
            tcsetattr(0, TCSANOW, &rawt);
            line = edit_line(prompt);
            tcsetattr(0, TCSANOW, &cooked);
        } else line = read_plain_line(prompt);
        free(prompt);
        if (!line) {
            if (acc.n) {
                errmsg("syntax error: unexpected end of file");
                acc.n = 0;
                continue;
            }
            fprintf(stderr, "exit\n");
            do_exit(last_status);
        }
        if (!strcmp(line, "\x03")) {
            free(line);
            acc.n = 0;
            if (acc.s) acc.s[0] = 0;
            continue;
        }
        sb_puts(&acc, line);
        sb_putc(&acc, '\n');
        free(line);
        bool bad;
        if (!input_complete(acc.s, &bad) && !bad) continue;
        // history: one entry, lines joined
        Str h = {0};
        for (size_t k = 0; k < acc.n; k++) {
            char c = acc.s[k];
            if (c == '\n' && k + 1 < acc.n) {
                // join: after a keyword or operator a space is enough
                int e = h.n;
                while (e > 0 && h.s[e - 1] == ' ') e--;
                bool soft = false;
                static const char *soft_end[] = {"then", "do", "else", "{", "|", "&&", "||", "in", "(", ";", 0};
                for (int j = 0; soft_end[j]; j++) {
                    int l = strlen(soft_end[j]);
                    if (e >= l && !strncmp(h.s + e - l, soft_end[j], l) && (e == l || strchr(" \t;", h.s[e - l - 1]) || !isalpha((unsigned char)soft_end[j][0])))
                        soft = true;
                }
                sb_puts(&h, soft ? " " : "; ");
                continue;
            }
            if (c == '\n') continue;
            sb_putc(&h, c);
        }
        if (h.s) hist_add_line(h.s);
        free(h.s);
        run_string(acc.s, 1, false);
        if (ctl) ctl = 0;
        acc.n = 0;
        acc.s[0] = 0;
        hist_save_file();
    }
}

// --- startup ------------------------------------------------------------------------

static void init_vars(void) {
    char buf[PATH_MAX];
    import_environ();
    if (!var_get("PATH")) var_set("PATH", "/bin:/usr/bin");
    if (!var_get("HOME")) var_set("HOME", "/");
    const char *pwd = var_get("PWD");
    struct stat a, b;
    if (!pwd || pwd[0] != '/' || stat(pwd, &a) || stat(".", &b) || a.st_ino != b.st_ino) {
        if (getcwd(buf, sizeof(buf))) var_set("PWD", buf);
    }
    Var *v = var_find("PWD");
    if (v) v->flags |= V_EXPORT;
    var_set("PS2", "> ");
    var_set("PS4", "+ ");
    var_set("OPTIND", "1");
    var_set("BASH", "/bin/bash");
    var_set("BASH_VERSION", BASH_VERSION_STR);
    {
        char *vi[] = {"5", "2", "0", "1", "release", "x86_64-exs"};
        arr_assign_list("BASH_VERSINFO", vi, 6);
        var_find("BASH_VERSINFO")->flags |= V_READONLY;
    }
    if (!gethostname(buf, sizeof(buf))) var_set("HOSTNAME", buf);
    else var_set("HOSTNAME", "exs");
    var_set("HOSTTYPE", "x86_64");
    var_set("MACHTYPE", "x86_64-pc-exs");
    var_set("OSTYPE", "exs");
    var_set_int("PPID", getppid());
    var_set_int("UID", getuid());
    var_set_int("EUID", geteuid());
    var_find("UID")->flags |= V_READONLY;
    var_find("EUID")->flags |= V_READONLY;
    var_find("PPID")->flags |= V_READONLY;
    const char *lvl = var_get("SHLVL");
    var_set_int("SHLVL", (lvl ? atoi(lvl) : 0) + 1);
    var_find("SHLVL")->flags |= V_EXPORT;
    var_set("IFS", " \t\n");
}

static void usage(void) {
    fprintf(stderr, "Usage: bash [-ceuxnfil] [-o option] [--norc] [-c command [name [args]] | script [args] | -s [args]]\n");
}

int main(int argc, char **argv) {
    shell_pid = getpid();
    start_time = time(0);
    rand_state = (unsigned)start_time ^ (unsigned)shell_pid * 2654435761u;
    signal(SIGPIPE, SIG_DFL);
    init_vars();
    bool cmd_mode = false, stdin_mode = false, force_inter = false, norc = false, noprofile = false;
    const char *rcfile = 0;
    if (argv[0][0] == '-') login_shell = true;
    int i = 1;
    for (; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--")) {
            i++;
            break;
        }
        if (!strcmp(a, "-")) {
            i++;
            break;
        }
        if (!strncmp(a, "--", 2)) {
            if (!strcmp(a, "--norc")) norc = true;
            else if (!strcmp(a, "--noprofile")) noprofile = true;
            else if (!strcmp(a, "--login")) login_shell = true;
            else if (!strcmp(a, "--rcfile") || !strcmp(a, "--init-file")) {
                if (i + 1 < argc) rcfile = argv[++i];
            } else if (!strcmp(a, "--version")) {
                printf("GNU bash, version %s (x86_64-pc-exs)\n", BASH_VERSION_STR);
                printf("A from-scratch Bash-compatible shell for exs.\n");
                return 0;
            } else if (!strcmp(a, "--help")) {
                usage();
                return 0;
            } else if (!strcmp(a, "--posix") || !strcmp(a, "--noediting") || !strcmp(a, "--verbose")) {
            } else {
                fprintf(stderr, "bash: %s: invalid option\n", a);
                usage();
                return 2;
            }
            continue;
        }
        if ((a[0] != '-' && a[0] != '+') || !a[1]) break;
        bool on = a[0] == '-';
        for (const char *p = a + 1; *p; p++) {
            if (*p == 'c' && on) cmd_mode = true;
            else if (*p == 's' && on) stdin_mode = true;
            else if (*p == 'i' && on) force_inter = true;
            else if (*p == 'l' && on) login_shell = true;
            else if (*p == 'o') {
                if (i + 1 < argc && !set_long(argv[++i], on)) {
                    fprintf(stderr, "bash: %s: invalid option name\n", argv[i]);
                    return 2;
                }
            } else if (*p == 'O') {
                if (i + 1 < argc) {
                    char *sa[] = {"shopt", on ? "-s" : "-u", argv[++i], 0};
                    bi_shopt(3, sa);
                }
            } else if (!set_letter(*p, on)) {
                fprintf(stderr, "bash: -%c: invalid option\n", *p);
                usage();
                return 2;
            }
        }
    }
    if (cmd_mode) {
        if (i >= argc) {
            fprintf(stderr, "bash: -c: option requires an argument\n");
            return 2;
        }
        const char *cmd = argv[i++];
        script_name = xstrdup(i < argc ? argv[i++] : "bash");
        pos_set(argv + i, argc - i);
        int st = run_string(cmd, 1, true);
        do_exit(ctl ? last_status : st);
    }
    if (i < argc && !stdin_mode) {
        script_name = xstrdup(argv[i]);
        pos_set(argv + i + 1, argc - i - 1);
        bool ok;
        char *path = xstrdup(argv[i]);
        char *text = read_file(path, &ok);
        if (!ok && !strchr(path, '/')) {
            char *p = path_search(path, false);
            if (p) {
                free(path);
                path = p;
                text = read_file(path, &ok);
            }
        }
        if (!ok) {
            fprintf(stderr, "bash: %s: %s\n", argv[i], strerror(errno));
            return 127;
        }
        free(path);
        int st = run_string(text, 1, true);
        do_exit(ctl ? last_status : st);
    }
    pos_set(argv + i, argc - i);
    interactive = force_inter || (isatty(0) && isatty(2));
    if (!interactive) {
        char *text = read_all_fd(0);
        int st = run_string(text, 1, true);
        do_exit(ctl ? last_status : st);
    }
    // interactive
    signal(SIGINT, SIG_IGN);
    signal(SIGQUIT, SIG_IGN);
    signal(SIGTERM, SIG_IGN);
    sh_expand_aliases = true;
    if (!var_get("PS1")) var_set("PS1", "\\[\\e[92m\\]\\u@\\h\\[\\e[0m\\]:\\[\\e[94m\\]\\w\\[\\e[0m\\]$ ");
    hist_load_file();
    if (login_shell && !noprofile) {
        source_file("/etc/profile", 0, 0, true);
        const char *home = var_get("HOME");
        static const char *names[] = {".bash_profile", ".bash_login", ".profile", 0};
        for (int k = 0; names[k]; k++) {
            Str b = {0};
            sb_printf(&b, "%s/%s", home ? home : "", names[k]);
            struct stat st;
            if (!stat(b.s, &st)) {
                source_file(b.s, 0, 0, true);
                free(b.s);
                break;
            }
            free(b.s);
        }
    } else if (!norc) {
        if (rcfile) source_file(rcfile, 0, 0, false);
        else {
            source_file("/etc/bash.bashrc", 0, 0, true);
            const char *home = var_get("HOME");
            Str b = {0};
            sb_printf(&b, "%s/.bashrc", home ? home : "");
            source_file(b.s, 0, 0, true);
            free(b.s);
        }
    }
    interactive_loop();
    return 0;
}
