// Types, coercion between vector types, and conversion of numbers to text.
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <ctype.h>
#include "r.h"

const char *type_name(Obj *o) {
    switch (o->type) {
    case T_NULL: return "NULL";
    case T_LGL: return "logical";
    case T_INT: return "integer";
    case T_DBL: return "double";
    case T_STR: return "character";
    case T_LIST: return "list";
    case T_CHAR: return "char";
    case T_SYM: return "symbol";
    case T_LANG: return "language";
    case T_CLOS: return "closure";
    case T_BUILTIN: return (o->bi.kind & 15) == BI_SPECIAL ? "special" : "builtin";
    case T_ENV: return "environment";
    case T_PROM: return "promise";
    case T_CODE: return "bytecode";
    case T_DOTS: return "...";
    default: return "externalptr";
    }
}

int is_vector_type(Type t) { return t == T_LGL || t == T_INT || t == T_DBL || t == T_STR || t == T_LIST; }
int is_atomic(Obj *o) { return o->type == T_LGL || o->type == T_INT || o->type == T_DBL || o->type == T_STR; }
int is_numeric(Obj *o) { return (o->type == T_INT || o->type == T_DBL || o->type == T_LGL) && !inherits(o, "factor"); }

int64_t r_length(Obj *x) {
    switch (x->type) {
    case T_NULL: return 0;
    case T_LGL: case T_INT: case T_DBL: case T_STR: case T_LIST: case T_DOTS: return x->v.len;
    case T_LANG: return x->v.len;
    case T_ENV: return x->env.n;
    default: return 1;
    }
}

Type higher_type(Type a, Type b) {
    static const int rank[] = {[T_NULL] = 0, [T_LGL] = 1, [T_INT] = 2, [T_DBL] = 3, [T_STR] = 4, [T_LIST] = 5};
    if (a > T_LIST || b > T_LIST) return T_LIST;
    return rank[a] >= rank[b] ? a : b;
}

// --- numbers to text ---
void fmt_dbl(char *buf, double x, int digits) {
    if (r_isna(x)) { strcpy(buf, "NA"); return; }
    if (isnan(x)) { strcpy(buf, "NaN"); return; }
    if (isinf(x)) { strcpy(buf, x > 0 ? "Inf" : "-Inf"); return; }
    int w, d, e;
    format_real(&x, 1, digits, 0, &w, &d, &e);
    encode_real(buf, x, 0, d, e, ".");
}

Obj *dbl_to_char(double x, int digits) {
    char buf[64];
    if (r_isna(x)) return R_NaString;
    fmt_dbl(buf, x, digits);
    return mk_char(buf);
}

static Obj *int_to_char(int x) {
    if (x == NA_INT) return R_NaString;
    char buf[16];
    snprintf(buf, sizeof buf, "%d", x);
    return mk_char(buf);
}

Obj *elt_as_char(Obj *x, int64_t i) {
    switch (x->type) {
    case T_LGL: return LGLS(x)[i] == NA_LGL ? R_NaString : mk_char(LGLS(x)[i] ? "TRUE" : "FALSE");
    case T_INT: return int_to_char(INTS(x)[i]);
    case T_DBL: return dbl_to_char(DBLS(x)[i], 15);
    case T_STR: return OBJS(x)[i];
    case T_LIST: {
        Obj *e = OBJS(x)[i];
        if (e->type == T_STR && LEN(e) == 1) return OBJS(e)[0];
        if (is_atomic(e) && LEN(e) == 1 && !e->attr) return elt_as_char(e, 0);
        if (e->type == T_SYM) return mk_char(e->sym.name);
        char *d = deparse_str(e);
        Obj *r = mk_char(d);
        free(d);
        return r;
    }
    default: return R_NaString;
    }
}

static int str_to_dbl(const char *s, double *out) {
    while (isspace((unsigned char)*s)) s++;
    if (!*s) return 0;
    if (!strcmp(s, "NA")) { *out = R_NaReal; return 1; }
    const char *p = s;
    int neg = 0;
    if (*p == '-' || *p == '+') { neg = *p == '-'; p++; }
    if (!strcmp(p, "Inf") || !strcmp(p, "inf") || !strcmp(p, "Infinity")) { *out = neg ? -INFINITY : INFINITY; return 1; }
    if (!strcmp(p, "NaN")) { *out = NAN; return 1; }
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        double v = 0;
        p += 2;
        if (!*p) return 0;
        for (; *p; p++) {
            int c = tolower((unsigned char)*p), d;
            if (c >= '0' && c <= '9') d = c - '0';
            else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
            else break;
            v = v * 16 + d;
        }
        while (isspace((unsigned char)*p)) p++;
        if (*p) return 0;
        *out = neg ? -v : v;
        return 1;
    }
    char *end;
    double v = strtod(s, &end);
    if (end == s) return 0;
    while (isspace((unsigned char)*end)) end++;
    if (*end) return 0;
    *out = v;
    return 1;
}

static int coercion_warned;

Obj *coerce_vec(Obj *x, Type t) {
    if (x->type == t) return x;
    if (x->type == T_NULL) return alloc_vec(t, 0);
    if (t == T_LIST) {
        if (x->type == T_DOTS || x->type == T_LANG) {
            Obj *r = mk_list(LEN(x));
            protect(r);
            for (int64_t i = 0; i < LEN(x); i++) OBJS(r)[i] = OBJS(x)[i];
            Obj *nm = get_names(x);
            if (nm != R_Nil) setattr(r, S_names, nm);
            unprotect(1);
            return r;
        }
        if (!is_atomic(x)) {
            Obj *r = mk_list(1);
            OBJS(r)[0] = x;
            return r;
        }
        int64_t n = LEN(x);
        Obj *r = mk_list(n);
        protect(r);
        for (int64_t i = 0; i < n; i++) OBJS(r)[i] = vec_elt(x, i);
        Obj *nm = getattr(x, S_names);
        if (nm != R_Nil) setattr(r, S_names, nm);
        unprotect(1);
        return r;
    }
    if (x->type == T_SYM && t == T_STR) return mk_str(x->sym.name);
    if (!is_vector_type(x->type)) {
        if (t == T_STR && (x->type == T_LANG || x->type == T_CLOS)) {
            Obj *d = deparse_lines(x);
            return d;
        }
        rerror(R_Nil, "cannot coerce type '%s' to vector of type '%s'", type_name(x), type_name(alloc_vec(t, 0)));
    }
    int64_t n = LEN(x);
    Obj *r = alloc_vec(t, n);
    protect(r);
    int warn = 0;
    if (inherits(x, "factor") && t == T_STR) {
        Obj *lv = getattr(x, S_levels);
        for (int64_t i = 0; i < n; i++) {
            int k = INTS(x)[i];
            OBJS(r)[i] = k == NA_INT || lv == R_Nil ? R_NaString : OBJS(lv)[k - 1];
        }
        unprotect(1);
        return r;
    }
    for (int64_t i = 0; i < n; i++) {
        switch (t) {
        case T_LGL: {
            int v = NA_LGL;
            switch (x->type) {
            case T_INT: v = INTS(x)[i] == NA_INT ? NA_LGL : INTS(x)[i] != 0; break;
            case T_DBL: v = isnan(DBLS(x)[i]) ? NA_LGL : DBLS(x)[i] != 0; break;
            case T_STR: {
                const char *s = CS(OBJS(x)[i]);
                if (OBJS(x)[i] == R_NaString) v = NA_LGL;
                else if (!strcmp(s, "TRUE") || !strcmp(s, "true") || !strcmp(s, "T") || !strcmp(s, "True")) v = 1;
                else if (!strcmp(s, "FALSE") || !strcmp(s, "false") || !strcmp(s, "F") || !strcmp(s, "False")) v = 0;
                break;
            }
            case T_LIST: { Obj *e = OBJS(x)[i]; v = is_atomic(e) && LEN(e) == 1 ? as_lgl1(e) : NA_LGL; break; }
            default: break;
            }
            LGLS(r)[i] = v;
            break;
        }
        case T_INT: {
            int v = NA_INT;
            switch (x->type) {
            case T_LGL: v = LGLS(x)[i]; break;
            case T_DBL: {
                double d = DBLS(x)[i];
                if (isnan(d)) v = NA_INT;
                else if (d >= 2147483648.0 || d <= -2147483649.0) { v = NA_INT; warn = 2; }
                else v = (int)d;
                break;
            }
            case T_STR: {
                double d;
                if (OBJS(x)[i] == R_NaString) v = NA_INT;
                else if (str_to_dbl(CS(OBJS(x)[i]), &d)) v = isnan(d) || fabs(d) >= 2147483648.0 ? NA_INT : (int)d;
                else { v = NA_INT; warn = 1; }
                break;
            }
            case T_LIST: { Obj *e = OBJS(x)[i]; v = is_atomic(e) && LEN(e) == 1 ? as_int1(e) : NA_INT; break; }
            default: break;
            }
            INTS(r)[i] = v;
            break;
        }
        case T_DBL: {
            double v = R_NaReal;
            switch (x->type) {
            case T_LGL: case T_INT: v = INTS(x)[i] == NA_INT ? R_NaReal : INTS(x)[i]; break;
            case T_STR: {
                double d;
                if (OBJS(x)[i] == R_NaString) v = R_NaReal;
                else if (str_to_dbl(CS(OBJS(x)[i]), &d)) v = d;
                else { v = R_NaReal; warn = 1; }
                break;
            }
            case T_LIST: { Obj *e = OBJS(x)[i]; v = is_atomic(e) && LEN(e) == 1 ? as_dbl1(e) : R_NaReal; break; }
            default: break;
            }
            DBLS(r)[i] = v;
            break;
        }
        case T_STR: OBJS(r)[i] = elt_as_char(x, i); break;
        default: break;
        }
    }
    if (warn == 1 && !coercion_warned) rwarning(R_Nil, "NAs introduced by coercion");
    if (warn == 2) rwarning(R_Nil, "NAs introduced by coercion to integer range");
    unprotect(1);
    return r;
}

Obj *as_char_vec(Obj *x) {
    if (x->type == T_STR) return x;
    if (x->type == T_SYM) return mk_str(x->sym.name);
    if (x->type == T_NULL) return alloc_vec(T_STR, 0);
    if (inherits(x, "factor")) return coerce_vec(x, T_STR);
    return coerce_vec(x, T_STR);
}

int as_int1(Obj *x) {
    if (!is_vector_type(x->type) || LEN(x) < 1) return NA_INT;
    switch (x->type) {
    case T_LGL: case T_INT: return INTS(x)[0];
    case T_DBL: return isnan(DBLS(x)[0]) || fabs(DBLS(x)[0]) >= 2147483648.0 ? NA_INT : (int)DBLS(x)[0];
    case T_STR: { double d; return OBJS(x)[0] != R_NaString && str_to_dbl(CS(OBJS(x)[0]), &d) && !isnan(d) ? (int)d : NA_INT; }
    case T_LIST: return as_int1(OBJS(x)[0]);
    default: return NA_INT;
    }
}

double as_dbl1(Obj *x) {
    if (!is_vector_type(x->type) || LEN(x) < 1) return R_NaReal;
    switch (x->type) {
    case T_LGL: case T_INT: return INTS(x)[0] == NA_INT ? R_NaReal : INTS(x)[0];
    case T_DBL: return DBLS(x)[0];
    case T_STR: { double d; return OBJS(x)[0] != R_NaString && str_to_dbl(CS(OBJS(x)[0]), &d) ? d : R_NaReal; }
    case T_LIST: return as_dbl1(OBJS(x)[0]);
    default: return R_NaReal;
    }
}

int as_lgl1(Obj *x) {
    if (!is_vector_type(x->type) || LEN(x) < 1) return NA_LGL;
    switch (x->type) {
    case T_LGL: return LGLS(x)[0];
    case T_INT: return INTS(x)[0] == NA_INT ? NA_LGL : INTS(x)[0] != 0;
    case T_DBL: return isnan(DBLS(x)[0]) ? NA_LGL : DBLS(x)[0] != 0;
    case T_STR: {
        const char *s = CS(OBJS(x)[0]);
        if (!strcmp(s, "TRUE") || !strcmp(s, "true") || !strcmp(s, "T") || !strcmp(s, "True")) return 1;
        if (!strcmp(s, "FALSE") || !strcmp(s, "false") || !strcmp(s, "F") || !strcmp(s, "False")) return 0;
        return NA_LGL;
    }
    case T_LIST: return as_lgl1(OBJS(x)[0]);
    default: return NA_LGL;
    }
}

const char *as_cstr1(Obj *x) {
    if (x->type == T_SYM) return x->sym.name;
    if (x->type == T_STR && LEN(x) > 0) return CS(OBJS(x)[0]);
    if (is_vector_type(x->type) && LEN(x) > 0) return CS(elt_as_char(x, 0));
    rerror(R_Nil, "invalid argument: a character string is required");
}

int truthy(Obj *x, Obj *call) {
    if (!is_vector_type(x->type) || x->type == T_LIST) {
        if (x->type == T_NULL) rerror(call, "argument is of length zero");
        rerror(call, "argument is not interpretable as logical");
    }
    if (LEN(x) == 0) rerror(call, "argument is of length zero");
    if (LEN(x) > 1) rerror(call, "the condition has length > 1");
    int v = as_lgl1(x);
    if (v == NA_LGL) {
        if (x->type == T_STR && OBJS(x)[0] != R_NaString) rerror(call, "argument is not interpretable as logical");
        rerror(call, "missing value where TRUE/FALSE needed");
    }
    return v;
}

Obj *vec_elt(Obj *x, int64_t i) {
    switch (x->type) {
    case T_LGL: return mk_lgl(LGLS(x)[i]);
    case T_INT: return mk_int(INTS(x)[i]);
    case T_DBL: return mk_dbl(DBLS(x)[i]);
    case T_STR: return mk_strobj(OBJS(x)[i]);
    case T_LIST: case T_DOTS: case T_LANG: return OBJS(x)[i];
    default: return R_Nil;
    }
}

Obj *list_get(Obj *list, const char *name) {
    if (list->type != T_LIST) return NULL;
    Obj *nm = getattr(list, S_names);
    if (nm == R_Nil) return NULL;
    for (int64_t i = 0; i < LEN(list); i++)
        if (!strcmp(CS(OBJS(nm)[i]), name)) return OBJS(list)[i];
    return NULL;
}

Obj *mk_named_list(int n, const char **names, Obj **vals) {
    Obj *l = mk_list(n);
    protect(l);
    Obj *nm = alloc_vec(T_STR, n);
    setattr(l, S_names, nm);
    for (int i = 0; i < n; i++) {
        OBJS(l)[i] = vals[i];
        OBJS(nm)[i] = mk_char(names[i]);
    }
    unprotect(1);
    return l;
}

// --- unlist and c: the result type, then the elements and their names ---
typedef struct {
    Obj *out, *names;
    int64_t k;
    int want_names;
} Flat;

static void max_type(Obj *x, Type *t, int64_t *n, int *any_names, int recursive) {
    if (x->type == T_NULL) return;
    if (x->type == T_LIST && recursive) {
        if (getattr(x, S_names) != R_Nil) *any_names = 1;
        for (int64_t i = 0; i < LEN(x); i++) max_type(OBJS(x)[i], t, n, any_names, recursive);
        return;
    }
    if (is_vector_type(x->type)) {
        Type xt = x->type;
        if (inherits(x, "factor")) xt = T_STR;
        *t = higher_type(*t, xt);
        *n += LEN(x);
        if (getattr(x, S_names) != R_Nil) *any_names = 1;
    } else {
        *t = T_LIST;
        *n += 1;
    }
}

static Obj *make_name(const char *base, const char *tag, int64_t seq, int64_t count) {
    char buf[1024];
    if (base[0] && tag[0]) snprintf(buf, sizeof buf, "%s.%s", base, tag);
    else if (base[0]) {
        if (count == 1) snprintf(buf, sizeof buf, "%s", base);
        else snprintf(buf, sizeof buf, "%s%lld", base, (long long)seq);
    } else snprintf(buf, sizeof buf, "%s", tag);
    return mk_char(buf);
}

static int64_t leaf_count(Obj *x, int recursive) {
    if (x->type == T_NULL) return 0;
    if (x->type == T_LIST && recursive) {
        int64_t n = 0;
        for (int64_t i = 0; i < LEN(x); i++) n += leaf_count(OBJS(x)[i], recursive);
        return n;
    }
    if (is_vector_type(x->type)) return LEN(x);
    return 1;
}

static void flatten(Flat *f, Obj *x, const char *base, int recursive, int64_t *seq, int64_t count) {
    if (x->type == T_NULL) return;
    Type t = f->out->type;
    Obj *nm = getattr(x, S_names);
    if (x->type == T_LIST && recursive) {
        int64_t cnt = leaf_count(x, recursive);
        for (int64_t i = 0; i < LEN(x); i++) {
            const char *tag = nm != R_Nil ? CS(OBJS(nm)[i]) : "";
            Obj *e = OBJS(x)[i];
            if (!f->want_names) { flatten(f, e, "", recursive, seq, cnt); continue; }
            char nb[1024];
            if (base[0] && tag[0]) snprintf(nb, sizeof nb, "%s.%s", base, tag);
            else if (tag[0]) snprintf(nb, sizeof nb, "%s", tag);
            else snprintf(nb, sizeof nb, "%s", base);
            if (tag[0]) {
                int64_t s2 = 1;
                flatten(f, e, nb, recursive, &s2, leaf_count(e, recursive));
            } else flatten(f, e, nb, recursive, seq, base[0] ? count : cnt);
        }
        return;
    }
    int64_t n = is_vector_type(x->type) ? LEN(x) : 1;
    int isfac = inherits(x, "factor");
    for (int64_t i = 0; i < n; i++) {
        int64_t k = f->k++;
        switch (t) {
        case T_LGL: LGLS(f->out)[k] = LGLS(x)[i]; break;
        case T_INT: INTS(f->out)[k] = x->type == T_LGL || x->type == T_INT ? INTS(x)[i] : as_int1(vec_elt(x, i)); break;
        case T_DBL:
            if (x->type == T_DBL) DBLS(f->out)[k] = DBLS(x)[i];
            else DBLS(f->out)[k] = INTS(x)[i] == NA_INT ? R_NaReal : INTS(x)[i];
            break;
        case T_STR:
            if (isfac) {
                Obj *lv = getattr(x, S_levels);
                int v = INTS(x)[i];
                OBJS(f->out)[k] = v == NA_INT ? R_NaString : OBJS(lv)[v - 1];
            } else OBJS(f->out)[k] = elt_as_char(x, i);
            break;
        case T_LIST: OBJS(f->out)[k] = is_vector_type(x->type) ? vec_elt(x, i) : x; OBJS(f->out)[k]->named = 2; break;
        default: break;
        }
        if (f->want_names) {
            const char *tag = nm != R_Nil && is_vector_type(x->type) ? CS(OBJS(nm)[i]) : "";
            OBJS(f->names)[k] = make_name(base, tag, (*seq)++, count);
        }
    }
}

static Obj *combine(int argc, Obj **argv, Obj **names, int recursive, int use_names) {
    Type t = T_NULL;
    int64_t n = 0;
    int any_names = 0;
    for (int i = 0; i < argc; i++) {
        if (names && names[i] && names[i]->sym.name[0]) any_names = 1;
        max_type(argv[i], &t, &n, &any_names, recursive);
    }
    if (t == T_NULL) return R_Nil;
    Flat f = {0};
    f.out = alloc_vec(t, n);
    protect(f.out);
    f.want_names = use_names && any_names;
    if (f.want_names) {
        f.names = alloc_vec(T_STR, n);
        protect(f.names);
    }
    for (int i = 0; i < argc; i++) {
        const char *tag = names && names[i] ? names[i]->sym.name : "";
        int64_t seq = 1;
        flatten(&f, argv[i], tag, recursive, &seq, leaf_count(argv[i], recursive));
    }
    if (f.want_names) {
        setattr(f.out, S_names, f.names);
        unprotect(1);
    }
    unprotect(1);
    return f.out;
}

Obj *do_c(int argc, Obj **argv, Obj **names, Obj *call) {
    int recursive = 0, use_names = 1;
    int n = 0;
    Obj *av[argc ? argc : 1], *nv[argc ? argc : 1];
    for (int i = 0; i < argc; i++) {
        if (names && names[i] && !strcmp(names[i]->sym.name, "recursive")) { recursive = as_lgl1(argv[i]) == 1; continue; }
        if (names && names[i] && !strcmp(names[i]->sym.name, "use.names")) { use_names = as_lgl1(argv[i]) == 1; continue; }
        av[n] = argv[i];
        nv[n] = names ? names[i] : NULL;
        n++;
    }
    return combine(n, av, nv, recursive, use_names);
}

Obj *unlist_obj(Obj *x, int use_names) {
    if (x->type != T_LIST) return x;
    Obj *nm = getattr(x, S_names);
    int n = (int)LEN(x);
    Obj **names = NULL;
    if (nm != R_Nil) {
        names = xmalloc(sizeof(Obj *) * (size_t)(n ? n : 1));
        for (int i = 0; i < n; i++) names[i] = CS(OBJS(nm)[i])[0] ? mk_sym(CS(OBJS(nm)[i])) : NULL;
    }
    Obj *r = combine(n, OBJS(x), names, 1, use_names);
    free(names);
    return r;
}

int r_identical(Obj *a, Obj *b) {
    if (a == b) return 1;
    if (a->type != b->type) return 0;
    // attributes (order-insensitive)
    int na = a->attr ? (int)LEN(a->attr) : 0, nb = b->attr ? (int)LEN(b->attr) : 0;
    if (na != nb) return 0;
    for (int i = 0; i < na; i += 2) {
        Obj *v = getattr(b, OBJS(a->attr)[i]);
        if (v == R_Nil || !r_identical(OBJS(a->attr)[i + 1], v)) return 0;
    }
    switch (a->type) {
    case T_NULL: return 1;
    case T_LGL: case T_INT:
        return LEN(a) == LEN(b) && memcmp(a->v.data, b->v.data, 4 * (size_t)LEN(a)) == 0;
    case T_DBL:
        if (LEN(a) != LEN(b)) return 0;
        for (int64_t i = 0; i < LEN(a); i++) {
            double x = DBLS(a)[i], y = DBLS(b)[i];
            if (isnan(x) || isnan(y)) { if (!(isnan(x) && isnan(y) && r_isna(x) == r_isna(y))) return 0; }
            else if (x != y) return 0;
        }
        return 1;
    case T_STR:
        if (LEN(a) != LEN(b)) return 0;
        for (int64_t i = 0; i < LEN(a); i++) {
            Obj *x = OBJS(a)[i], *y = OBJS(b)[i];
            if ((x == R_NaString) != (y == R_NaString)) return 0;
            if (strcmp(CS(x), CS(y))) return 0;
        }
        return 1;
    case T_LIST: case T_LANG:
        if (LEN(a) != LEN(b)) return 0;
        for (int64_t i = 0; i < LEN(a); i++) if (!r_identical(OBJS(a)[i], OBJS(b)[i])) return 0;
        if (a->type == T_LANG) {
            for (int64_t i = 0; i < LEN(a); i++) {
                Obj *x = a->v.tags ? a->v.tags[i] : NULL, *y = b->v.tags ? b->v.tags[i] : NULL;
                if (x != y) return 0;
            }
        }
        return 1;
    case T_CHAR: return strcmp(CS(a), CS(b)) == 0;
    case T_CLOS:
        return r_identical(a->clo.formals, b->clo.formals) && r_identical(a->clo.body, b->clo.body) && a->clo.env == b->clo.env;
    default: return 0;
    }
}

int utf8_decode(const char *s, int *cp) {
    const unsigned char *u = (const unsigned char *)s;
    if (u[0] < 0x80) { *cp = u[0]; return 1; }
    if ((u[0] & 0xE0) == 0xC0 && (u[1] & 0xC0) == 0x80) { *cp = ((u[0] & 0x1F) << 6) | (u[1] & 0x3F); return 2; }
    if ((u[0] & 0xF0) == 0xE0 && (u[1] & 0xC0) == 0x80 && (u[2] & 0xC0) == 0x80) {
        *cp = ((u[0] & 0x0F) << 12) | ((u[1] & 0x3F) << 6) | (u[2] & 0x3F);
        return 3;
    }
    if ((u[0] & 0xF8) == 0xF0 && (u[1] & 0xC0) == 0x80 && (u[2] & 0xC0) == 0x80 && (u[3] & 0xC0) == 0x80) {
        *cp = ((u[0] & 0x07) << 18) | ((u[1] & 0x3F) << 12) | ((u[2] & 0x3F) << 6) | (u[3] & 0x3F);
        return 4;
    }
    *cp = u[0];
    return 1;
}

int utf8_encode(int cp, char *o) {
    if (cp < 0x80) { o[0] = (char)cp; return 1; }
    if (cp < 0x800) { o[0] = (char)(0xC0 | (cp >> 6)); o[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
    if (cp < 0x10000) {
        o[0] = (char)(0xE0 | (cp >> 12)); o[1] = (char)(0x80 | ((cp >> 6) & 0x3F)); o[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    o[0] = (char)(0xF0 | (cp >> 18)); o[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    o[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); o[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

int utf8_len(const char *s, int64_t n) {
    int c = 0;
    for (int64_t i = 0; i < n;) {
        int cp;
        i += utf8_decode(s + i, &cp);
        c++;
    }
    return c;
}
