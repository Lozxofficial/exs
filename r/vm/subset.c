// Indexing: x[i], x[i, j], x[[i]], x$name and their assignment forms.
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "r.h"

Obj *maybe_dup(Obj *x) {
    if (x->type == T_ENV || x == R_Nil) return x;
    if (in_assign && x->named < 2 && !(x->flags & F_PERM)) return x;
    if (x->named == 0 && !(x->flags & F_PERM)) return x;
    return shallow_dup(x);
}

static int is_index_type(Obj *i) {
    return i->type == T_INT || i->type == T_DBL || i->type == T_LGL || i->type == T_STR || i->type == T_NULL;
}

// Positions (0-based, -1 for NA / no match) selected by idx in a vector of
// length n with names nm. For assignment (allow_grow), positions past the end
// and unknown names are allowed; *newnames collects names for new elements.
int64_t resolve_index(Obj *x, Obj *idx, int64_t n, int64_t **out, Obj *call, int allow_grow, Obj **newnames) {
    int64_t *p;
    if (idx == R_Missing) {
        p = xmalloc(sizeof(int64_t) * (size_t)(n ? n : 1));
        for (int64_t i = 0; i < n; i++) p[i] = i;
        *out = p;
        return n;
    }
    if (inherits(idx, "factor")) {
        Obj *c = coerce_vec(idx, T_STR);
        protect(c);
        idx = c;
        unprotect(1);
    }
    if (!is_index_type(idx)) rerror(call, "invalid subscript type '%s'", type_name(idx));
    int64_t ni = LEN(idx);
    if (idx->type == T_LGL) {
        int64_t len = ni > n ? ni : n;
        if (ni == 0) { *out = xmalloc(8); return 0; }
        p = xmalloc(sizeof(int64_t) * (size_t)(len ? len : 1));
        int64_t k = 0;
        for (int64_t i = 0; i < len; i++) {
            int b = LGLS(idx)[i % ni];
            if (b == NA_LGL) p[k++] = -1;
            else if (b) p[k++] = i;
        }
        *out = p;
        return k;
    }
    if (idx->type == T_STR) {
        Obj *nm = x ? get_names(x) : R_Nil;
        p = xmalloc(sizeof(int64_t) * (size_t)(ni ? ni : 1));
        int64_t extra = 0;
        for (int64_t i = 0; i < ni; i++) {
            Obj *s = OBJS(idx)[i];
            p[i] = -1;
            if (s != R_NaString && nm != R_Nil)
                for (int64_t k = 0; k < LEN(nm); k++)
                    if (OBJS(nm)[k] != R_NaString && !strcmp(CS(OBJS(nm)[k]), CS(s))) { p[i] = k; break; }
            if (p[i] < 0 && allow_grow && s != R_NaString) {
                // the same new name twice refers to the same new element
                int64_t found = -1;
                for (int64_t j = 0; j < i; j++)
                    if (p[j] >= n && !strcmp(CS(OBJS(idx)[j]), CS(s))) found = p[j];
                if (found >= 0) p[i] = found;
                else {
                    p[i] = n + extra++;
                    if (newnames) {
                        if (*newnames == R_Nil) { *newnames = alloc_vec(T_STR, 0); protect(*newnames); unprotect(1); }
                        int64_t m = LEN(*newnames);
                        vec_reserve(*newnames, m + 1);
                        (*newnames)->v.len = m + 1;
                        OBJS(*newnames)[m] = s;
                    }
                }
            }
        }
        *out = p;
        return ni;
    }
    // numeric
    int anyneg = 0, anypos = 0;
    for (int64_t i = 0; i < ni; i++) {
        double d = idx->type == T_DBL ? DBLS(idx)[i] : (INTS(idx)[i] == NA_INT ? NAN : INTS(idx)[i]);
        if (isnan(d)) continue;
        if (d < 0) anyneg = 1;
        else if (d >= 1) anypos = 1;
    }
    if (anyneg) {
        if (anypos) rerror(call, "can't mix positive and negative subscripts");
        for (int64_t i = 0; i < ni; i++) {
            double d = idx->type == T_DBL ? DBLS(idx)[i] : (INTS(idx)[i] == NA_INT ? NAN : INTS(idx)[i]);
            if (isnan(d)) rerror(call, "can't mix NAs and negative subscripts");
        }
        char *keep = xmalloc((size_t)(n ? n : 1));
        memset(keep, 1, (size_t)n);
        for (int64_t i = 0; i < ni; i++) {
            double d = idx->type == T_DBL ? DBLS(idx)[i] : INTS(idx)[i];
            int64_t k = (int64_t)(-d) - 1;
            if (k >= 0 && k < n) keep[k] = 0;
        }
        p = xmalloc(sizeof(int64_t) * (size_t)(n ? n : 1));
        int64_t m = 0;
        for (int64_t i = 0; i < n; i++) if (keep[i]) p[m++] = i;
        free(keep);
        *out = p;
        return m;
    }
    p = xmalloc(sizeof(int64_t) * (size_t)(ni ? ni : 1));
    int64_t m = 0;
    for (int64_t i = 0; i < ni; i++) {
        double d = idx->type == T_DBL ? DBLS(idx)[i] : (INTS(idx)[i] == NA_INT ? NAN : INTS(idx)[i]);
        if (isnan(d)) { p[m++] = -1; continue; }
        int64_t k = (int64_t)d;
        if (k == 0) continue;
        if (k > n && !allow_grow) { p[m++] = -1; continue; }
        p[m++] = k - 1;
    }
    *out = p;
    return m;
}

static void copy_elt(Obj *r, int64_t i, Obj *x, int64_t k) {
    // k < 0: NA
    switch (r->type) {
    case T_LGL: case T_INT: INTS(r)[i] = k < 0 ? NA_INT : INTS(x)[k]; break;
    case T_DBL: DBLS(r)[i] = k < 0 ? R_NaReal : DBLS(x)[k]; break;
    case T_STR: OBJS(r)[i] = k < 0 ? R_NaString : OBJS(x)[k]; break;
    case T_LIST: OBJS(r)[i] = k < 0 ? R_Nil : OBJS(x)[k]; if (k >= 0) OBJS(x)[k]->named = 2; break;
    default: break;
    }
}

static Obj *vector_subset(Obj *x, Obj *idx, Obj *call) {
    int64_t n = LEN(x);
    int64_t *p;
    int64_t m = resolve_index(x, idx, n, &p, call, 0, NULL);
    Type t = x->type == T_DOTS || x->type == T_LANG ? T_LIST : x->type;
    Obj *r = alloc_vec(t, m);
    protect(r);
    for (int64_t i = 0; i < m; i++) copy_elt(r, i, x, p[i] >= n ? -1 : p[i]);
    Obj *nm = get_names(x);
    if (nm != R_Nil) {
        Obj *rn = alloc_vec(T_STR, m);
        for (int64_t i = 0; i < m; i++) {
            int64_t k = p[i];
            OBJS(rn)[i] = k < 0 || k >= n ? (t == T_LIST && idx->type != T_STR ? R_NaString : R_NaString) : OBJS(nm)[k];
            if ((k < 0 || k >= n) && t == T_LIST) OBJS(rn)[i] = idx->type == T_STR ? R_NaString : R_NaString;
        }
        // R uses "<NA>" names for NA list elements; plain NA for atomics
        Obj *xd = getattr(x, S_dim);
        Obj *xdn = xd != R_Nil && LEN(xd) == 1 ? getattr(x, S_dimnames) : R_Nil;
        if (xdn != R_Nil && t != T_LIST) {
            // a one-dimensional array stays one
            protect(rn);
            Obj *d = mk_int((int)m);
            protect(d);
            setattr(r, S_dim, d);
            Obj *ndn = mk_list(1);
            protect(ndn);
            OBJS(ndn)[0] = rn;
            Obj *dnn = getattr(xdn, S_names);
            if (dnn != R_Nil) setattr(ndn, S_names, dnn);
            setattr(r, S_dimnames, ndn);
            unprotect(3);
        } else setattr(r, S_names, rn);
    }
    free(p);
    if (inherits(x, "factor")) {
        setattr(r, S_levels, getattr(x, S_levels));
        setattr(r, S_class, getattr(x, S_class));
    }
    unprotect(1);
    return r;
}

static Obj *matrix_subset(Obj *x, Obj *ri, Obj *ci, int drop, Obj *call) {
    Obj *dim = getattr(x, S_dim);
    int nr = INTS(dim)[0], nc = INTS(dim)[1];
    Obj *dn = getattr(x, S_dimnames);
    Obj *rnames = dn != R_Nil ? OBJS(dn)[0] : R_Nil, *cnames = dn != R_Nil ? OBJS(dn)[1] : R_Nil;
    int64_t *rp, *cp;
    // character indices match dimnames
    Obj *rx = R_Nil, *cx = R_Nil;
    if (ri->type == T_STR) { rx = mk_list(0); protect(rx); setattr(rx, S_names, rnames); vec_setlen(rx, nr); unprotect(1); }
    protect(rx);
    if (ci->type == T_STR) { cx = mk_list(0); protect(cx); setattr(cx, S_names, cnames); vec_setlen(cx, nc); unprotect(1); }
    protect(cx);
    int64_t mr = resolve_index(rx, ri, nr, &rp, call, 0, NULL);
    int64_t mc = resolve_index(cx, ci, nc, &cp, call, 0, NULL);
    for (int64_t i = 0; i < mr; i++) if (rp[i] < 0 || rp[i] >= nr) rerror(call, "subscript out of bounds");
    for (int64_t j = 0; j < mc; j++) if (cp[j] < 0 || cp[j] >= nc) rerror(call, "subscript out of bounds");
    Obj *r = alloc_vec(x->type, mr * mc);
    protect(r);
    for (int64_t j = 0; j < mc; j++)
        for (int64_t i = 0; i < mr; i++) copy_elt(r, j * mr + i, x, cp[j] * nr + rp[i]);
    Obj *nrn = R_Nil, *ncn = R_Nil;
    if (rnames != R_Nil) {
        nrn = alloc_vec(T_STR, mr);
        protect(nrn);
        for (int64_t i = 0; i < mr; i++) OBJS(nrn)[i] = OBJS(rnames)[rp[i]];
    } else protect(nrn);
    if (cnames != R_Nil) {
        ncn = alloc_vec(T_STR, mc);
        protect(ncn);
        for (int64_t j = 0; j < mc; j++) OBJS(ncn)[j] = OBJS(cnames)[cp[j]];
    } else protect(ncn);
    if (drop && (mr == 1 || mc == 1)) {
        if (mr == 1 && mc != 1 && ncn != R_Nil) setattr(r, S_names, ncn);
        else if (mc == 1 && mr != 1 && nrn != R_Nil) setattr(r, S_names, nrn);
    } else {
        Obj *d = alloc_vec(T_INT, 2);
        INTS(d)[0] = (int)mr;
        INTS(d)[1] = (int)mc;
        setattr(r, S_dim, d);
        if (nrn != R_Nil || ncn != R_Nil) {
            Obj *ndn = mk_list(2);
            OBJS(ndn)[0] = nrn;
            OBJS(ndn)[1] = ncn;
            Obj *dnn = getattr(dn, S_names);
            if (dnn != R_Nil) setattr(ndn, S_names, dnn);
            setattr(r, S_dimnames, ndn);
        }
    }
    free(rp);
    free(cp);
    unprotect(5);
    return r;
}

Obj *subset(Obj *x, int nidx, Obj **idx, int drop, Obj *call) {
    if (x == R_Nil) return R_Nil;
    if (x->type == T_ENV) rerror(call, "object of type 'environment' is not subsettable");
    if (x->type == T_CLOS || x->type == T_BUILTIN) rerror(call, "object of type 'closure' is not subsettable");
    if (x->type == T_LANG) {
        Obj *l = coerce_vec(x, T_LIST);
        protect(l);
        Obj *r = subset(l, nidx, idx, drop, call);
        protect(r);
        Obj *nm = getattr(r, S_names);
        Obj *c = mk_lang(LEN(r) ? OBJS(r)[0] : R_Nil, (int)LEN(r) - 1);
        for (int64_t i = 0; i < LEN(r); i++) {
            OBJS(c)[i] = OBJS(r)[i];
            if (nm != R_Nil && CS(OBJS(nm)[i])[0]) c->v.tags[i] = mk_sym(CS(OBJS(nm)[i]));
        }
        unprotect(2);
        return c;
    }
    Obj *dim = getattr(x, S_dim);
    if (nidx == 0) return x;
    if (nidx == 1) {
        Obj *i = idx[0];
        // a matrix index with one row per element
        Obj *idim = getattr(i, S_dim);
        if (dim != R_Nil && idim != R_Nil && LEN(idim) == 2 && INTS(idim)[1] == LEN(dim) && (i->type == T_INT || i->type == T_DBL)) {
            int nr = INTS(idim)[0];
            Obj *lin = alloc_vec(T_DBL, nr);
            protect(lin);
            for (int k = 0; k < nr; k++) {
                double r = as_dbl1(vec_elt(i, k)), c = as_dbl1(vec_elt(i, k + nr));
                DBLS(lin)[k] = (c - 1) * INTS(dim)[0] + r;
            }
            Obj *res = vector_subset(x, lin, call);
            unprotect(1);
            return res;
        }
        Obj *r = vector_subset(x, i, call);
        return r;
    }
    if (dim == R_Nil || LEN(dim) != nidx) rerror(call, "incorrect number of dimensions");
    if (nidx == 2) return matrix_subset(x, idx[0], idx[1], drop, call);
    // arrays of more dimensions
    int nd = nidx;
    int64_t *cnt = xmalloc(sizeof(int64_t) * (size_t)nd);
    int64_t **pos = xmalloc(sizeof(int64_t *) * (size_t)nd);
    int64_t total = 1;
    for (int d = 0; d < nd; d++) {
        cnt[d] = resolve_index(NULL, idx[d], INTS(dim)[d], &pos[d], call, 0, NULL);
        total *= cnt[d];
    }
    Obj *r = alloc_vec(x->type, total);
    protect(r);
    int64_t *ctr = calloc((size_t)nd, sizeof(int64_t));
    for (int64_t k = 0; k < total; k++) {
        int64_t off = 0, mul = 1;
        for (int d = 0; d < nd; d++) { off += pos[d][ctr[d]] * mul; mul *= INTS(dim)[d]; }
        copy_elt(r, k, x, off);
        for (int d = 0; d < nd; d++) { if (++ctr[d] < cnt[d]) break; ctr[d] = 0; }
    }
    int keep = 0;
    for (int d = 0; d < nd; d++) if (!drop || cnt[d] != 1) keep++;
    if (keep > 1) {
        Obj *nd2 = alloc_vec(T_INT, keep);
        int k = 0;
        for (int d = 0; d < nd; d++) if (!drop || cnt[d] != 1) INTS(nd2)[k++] = (int)cnt[d];
        setattr(r, S_dim, nd2);
    }
    for (int d = 0; d < nd; d++) free(pos[d]);
    free(pos); free(cnt); free(ctr);
    unprotect(1);
    return r;
}

static int64_t name_index(Obj *x, const char *name, int exact) {
    Obj *nm = get_names(x);
    if (nm == R_Nil) return -1;
    for (int64_t k = 0; k < LEN(nm); k++) if (!strcmp(CS(OBJS(nm)[k]), name)) return k;
    if (!exact) {
        int64_t found = -1;
        size_t n = strlen(name);
        for (int64_t k = 0; k < LEN(nm); k++)
            if (!strncmp(CS(OBJS(nm)[k]), name, n)) { if (found >= 0) return -1; found = k; }
        return found;
    }
    return -1;
}

static int64_t single_index(Obj *x, Obj *i, Obj *call, int exact, int for_assign) {
    int64_t n = r_length(x);
    if (LEN(i) != 1) {
        if (LEN(i) == 0) rerror(call, "subscript of length 0");
        rerror(call, "attempt to select more than one element in vectorIndex");
    }
    if (i->type == T_STR) {
        if (OBJS(i)[0] == R_NaString) return -1;
        return name_index(x, CS(OBJS(i)[0]), exact);
    }
    if (inherits(i, "factor")) {
        Obj *s = coerce_vec(i, T_STR);
        return name_index(x, CS(OBJS(s)[0]), exact);
    }
    double d = as_dbl1(i);
    if (isnan(d)) return -2;
    int64_t k = (int64_t)d;
    if (k < 0) {
        if (n == 2 && (k == -1 || k == -2)) return k == -1 ? 1 : 0;
        rerror(call, "invalid negative subscript in get1index <real>");
    }
    if (k == 0) rerror(call, "attempt to select less than one element in get1index <real>");
    if (k > n && !for_assign) rerror(call, "subscript out of bounds");
    return k - 1;
}

Obj *subset2(Obj *x, int nidx, Obj **idx, int exact, Obj *call) {
    if (x == R_Nil) return R_Nil;
    if (x->type == T_ENV) {
        if (nidx != 1 || idx[0]->type != T_STR) rerror(call, "wrong args for environment subassignment");
        Obj *v = env_get(x, mk_sym(CS(OBJS(idx[0])[0])));
        if (!v) return R_Nil;
        return force(v);
    }
    if (x->type == T_CLOS || x->type == T_BUILTIN) rerror(call, "object of type 'closure' is not subsettable");
    if (nidx == 2) {
        Obj *dim = getattr(x, S_dim);
        if (dim == R_Nil || LEN(dim) != 2) rerror(call, "incorrect number of subscripts");
        Obj *r = matrix_subset(x, idx[0], idx[1], 1, call);
        if (LEN(r) != 1) rerror(call, "subscript out of bounds");
        if (r->type == T_LIST) return OBJS(r)[0];
        r->attr = NULL;
        return r;
    }
    if (nidx != 1) rerror(call, "incorrect number of subscripts");
    Obj *i = idx[0];
    if (i == R_Missing) rerror(call, "subscript out of bounds");
    // recursive indexing of lists
    if (LEN(i) > 1 && (x->type == T_LIST || x->type == T_LANG)) {
        Obj *cur = x;
        for (int64_t k = 0; k < LEN(i); k++) {
            Obj *one = vec_elt(i, k);
            protect(one);
            cur = subset2(cur, 1, &one, exact, call);
            unprotect(1);
        }
        return cur;
    }
    int64_t k = single_index(x, i, call, exact, 0);
    if (k == -2) {
        if (x->type == T_LIST) return R_Nil;
        Obj *r = alloc_vec(x->type, 1);
        copy_elt(r, 0, x, -1);
        return r;
    }
    if (k < 0) {
        if (x->type == T_LIST || x->type == T_LANG) {
            if (i->type == T_STR) return R_Nil;
        }
        rerror(call, "subscript out of bounds");
    }
    if (k >= r_length(x)) rerror(call, "subscript out of bounds");
    if (x->type == T_LIST || x->type == T_LANG || x->type == T_DOTS) {
        Obj *e = OBJS(x)[k];
        e->named = 2;
        return e;
    }
    if (!is_atomic(x)) rerror(call, "object of type '%s' is not subsettable", type_name(x));
    Obj *r = alloc_vec(x->type, 1);
    copy_elt(r, 0, x, k);
    return r;
}

Obj *dollar_get(Obj *x, const char *name, Obj *call) {
    if (x->type == T_ENV) {
        Obj *v = env_get(x, mk_sym(name));
        if (!v) return R_Nil;
        return force(v);
    }
    if (x == R_Nil) return R_Nil;
    if (x->type != T_LIST && x->type != T_LANG && x->type != T_DOTS) rerror(call, "$ operator is invalid for atomic vectors");
    int64_t k = name_index(x, name, 0);
    if (k < 0) return R_Nil;
    Obj *e = OBJS(x)[k];
    e->named = 2;
    return e;
}

// --- assignment ---
static Obj *grow_names(Obj *x, int64_t newlen) {
    Obj *nm = getattr(x, S_names);
    if (nm == R_Nil) return R_Nil;
    Obj *n2 = alloc_vec(T_STR, newlen);
    for (int64_t i = 0; i < newlen; i++) OBJS(n2)[i] = i < LEN(nm) ? OBJS(nm)[i] : R_BlankString;
    return n2;
}

static Obj *promote(Obj *x, Type t) {
    if (x->type == t) return x;
    Obj *r = coerce_vec(x, t);
    protect(r);
    copy_attrs(r, x);
    unprotect(1);
    return r;
}

static void set_elt(Obj *x, int64_t k, Obj *v, int64_t j) {
    switch (x->type) {
    case T_LGL: case T_INT: INTS(x)[k] = INTS(v)[j]; break;
    case T_DBL: DBLS(x)[k] = DBLS(v)[j]; break;
    case T_STR: OBJS(x)[k] = OBJS(v)[j]; break;
    case T_LIST: {
        Obj *e = v->type == T_LIST ? OBJS(v)[j] : vec_elt(v, j);
        e->named = 2;
        OBJS(x)[k] = e;
        break;
    }
    default: break;
    }
}

static Obj *list_delete(Obj *x, int64_t *p, int64_t m) {
    int64_t n = LEN(x);
    char *del = calloc((size_t)(n ? n : 1), 1);
    for (int64_t i = 0; i < m; i++) if (p[i] >= 0 && p[i] < n) del[p[i]] = 1;
    Obj *nm = getattr(x, S_names);
    int64_t cnt = 0;
    for (int64_t i = 0; i < n; i++) if (!del[i]) cnt++;
    Obj *r = mk_list(cnt);
    protect(r);
    Obj *rn = nm != R_Nil ? alloc_vec(T_STR, cnt) : R_Nil;
    protect(rn);
    int64_t k = 0;
    for (int64_t i = 0; i < n; i++) {
        if (del[i]) continue;
        OBJS(r)[k] = OBJS(x)[i];
        if (rn != R_Nil) OBJS(rn)[k] = OBJS(nm)[i];
        k++;
    }
    copy_most_attrs(r, x);
    if (rn != R_Nil) setattr(r, S_names, rn);
    free(del);
    unprotect(2);
    return r;
}

static Obj *vector_assign(Obj *x, Obj *idx, Obj *val, Obj *call) {
    if (x == R_Nil) {
        if (val == R_Nil) return R_Nil;
        x = alloc_vec(val->type == T_LIST ? T_LIST : is_atomic(val) ? val->type : T_LIST, 0);
    }
    protect(x);
    if (x->type == T_LIST && val == R_Nil) {
        int64_t *p;
        int64_t m = resolve_index(x, idx, LEN(x), &p, call, 1, NULL);
        Obj *r = list_delete(x, p, m);
        free(p);
        unprotect(1);
        return r;
    }
    if (!is_vector_type(x->type)) rerror(call, "object of type '%s' is not subsettable", type_name(x));
    if (!is_vector_type(val->type) && val->type != T_NULL) {
        if (x->type != T_LIST) { x = promote(x, T_LIST); protect(x); unprotect(1); }
    }
    int isfac = inherits(x, "factor");
    if (isfac) {
        // assign by level label
        Obj *lv = getattr(x, S_levels);
        Obj *codes = alloc_vec(T_INT, LEN(val));
        protect(codes);
        Obj *sv = inherits(val, "factor") ? coerce_vec(val, T_STR) : val->type == T_STR ? val : NULL;
        for (int64_t i = 0; i < LEN(val); i++) {
            if (sv) {
                int code = NA_INT;
                Obj *s = OBJS(sv)[i];
                for (int64_t k = 0; k < LEN(lv) && s != R_NaString; k++) if (!strcmp(CS(OBJS(lv)[k]), CS(s))) code = (int)k + 1;
                if (code == NA_INT && s != R_NaString) rwarning(call, "invalid factor level, NA generated");
                INTS(codes)[i] = code;
            } else {
                int v = as_int1(vec_elt(val, i));
                if (v != NA_INT && (v < 1 || v > LEN(lv))) { rwarning(call, "invalid factor level, NA generated"); v = NA_INT; }
                INTS(codes)[i] = v;
            }
        }
        val = codes;
        unprotect(1);
    }
    protect(val);
    Type t = isfac ? T_INT : higher_type(x->type, val->type == T_NULL ? T_LGL : val->type);
    if (t != x->type) { x = promote(x, t); }
    else x = maybe_dup(x);
    protect(x);
    if (val->type != t && val->type != T_NULL) { val = coerce_vec(val, t == T_LIST ? T_LIST : t); }
    protect(val);
    int64_t n = LEN(x);
    int64_t *p;
    Obj *newnames = R_Nil;
    int64_t m = resolve_index(x, idx, n, &p, call, 1, &newnames);
    protect(newnames);
    int64_t nv = LEN(val);
    if (m > 0 && nv == 0) rerror(call, "replacement has length zero");
    if (nv > 0 && m % nv) rwarning(call, "number of items to replace is not a multiple of replacement length");
    int64_t maxk = n - 1;
    for (int64_t i = 0; i < m; i++) if (p[i] > maxk) maxk = p[i];
    if (maxk >= n) {
        Obj *nn = grow_names(x, maxk + 1);
        protect(nn);
        if (nn == R_Nil && newnames != R_Nil) {
            nn = alloc_vec(T_STR, maxk + 1);
            unprotect(1);
            protect(nn);
        }
        vec_setlen(x, maxk + 1);
        if (nn != R_Nil) {
            for (int64_t i = 0; i < LEN(newnames); i++) OBJS(nn)[n + i] = OBJS(newnames)[i];
            setattr(x, S_names, nn);
        }
        unprotect(1);
    }
    for (int64_t i = 0; i < m; i++) {
        if (p[i] < 0) continue;
        set_elt(x, p[i], val, i % nv);
    }
    free(p);
    unprotect(4);
    return x;
}

static Obj *matrix_assign(Obj *x, Obj *ri, Obj *ci, Obj *val, Obj *call) {
    Obj *dim = getattr(x, S_dim);
    int nr = INTS(dim)[0], nc = INTS(dim)[1];
    Obj *dn = getattr(x, S_dimnames);
    Obj *rx = R_Nil, *cx = R_Nil;
    if (ri->type == T_STR) { rx = mk_list(0); protect(rx); setattr(rx, S_names, dn != R_Nil ? OBJS(dn)[0] : R_Nil); vec_setlen(rx, nr); unprotect(1); }
    protect(rx);
    if (ci->type == T_STR) { cx = mk_list(0); protect(cx); setattr(cx, S_names, dn != R_Nil ? OBJS(dn)[1] : R_Nil); vec_setlen(cx, nc); unprotect(1); }
    protect(cx);
    int64_t *rp, *cp;
    int64_t mr = resolve_index(rx, ri, nr, &rp, call, 0, NULL);
    int64_t mc = resolve_index(cx, ci, nc, &cp, call, 0, NULL);
    Type t = higher_type(x->type, val->type);
    x = t != x->type ? promote(x, t) : maybe_dup(x);
    protect(x);
    if (val->type != t) val = coerce_vec(val, t);
    protect(val);
    int64_t nv = LEN(val);
    if (nv == 0 && mr * mc > 0) rerror(call, "replacement has length zero");
    if (nv && (mr * mc) % nv) rerror(call, "number of items to replace is not a multiple of replacement length");
    int64_t k = 0;
    for (int64_t j = 0; j < mc; j++)
        for (int64_t i = 0; i < mr; i++) {
            if (rp[i] < 0 || rp[i] >= nr || cp[j] < 0 || cp[j] >= nc) rerror(call, "subscript out of bounds");
            set_elt(x, cp[j] * nr + rp[i], val, k++ % nv);
        }
    free(rp);
    free(cp);
    unprotect(4);
    return x;
}

Obj *subassign(Obj *x, int nidx, Obj **idx, Obj *val, Obj *call) {
    if (x->type == T_ENV) rerror(call, "object of type 'environment' is not subsettable");
    if (x->type == T_CLOS) rerror(call, "object of type 'closure' is not subsettable");
    if (nidx == 0) {
        // x[] <- value: fill keeping attributes
        Obj *all = R_Missing;
        return vector_assign(x, all, val, call);
    }
    if (nidx == 1) {
        Obj *i = idx[0];
        Obj *dim = getattr(x, S_dim);
        Obj *idim = getattr(i, S_dim);
        if (dim != R_Nil && idim != R_Nil && LEN(idim) == 2 && INTS(idim)[1] == 2 && (i->type == T_INT || i->type == T_DBL)) {
            int nr = INTS(idim)[0];
            Obj *lin = alloc_vec(T_DBL, nr);
            protect(lin);
            for (int k = 0; k < nr; k++) {
                double r = as_dbl1(vec_elt(i, k)), c = as_dbl1(vec_elt(i, k + nr));
                DBLS(lin)[k] = (c - 1) * INTS(dim)[0] + r;
            }
            Obj *res = vector_assign(x, lin, val, call);
            unprotect(1);
            return res;
        }
        return vector_assign(x, i, val, call);
    }
    Obj *dim = getattr(x, S_dim);
    if (dim == R_Nil || LEN(dim) != nidx) rerror(call, "incorrect number of subscripts on matrix");
    if (nidx == 2) return matrix_assign(x, idx[0], idx[1], val, call);
    // arrays
    int nd = nidx;
    int64_t *cnt = xmalloc(sizeof(int64_t) * (size_t)nd);
    int64_t **pos = xmalloc(sizeof(int64_t *) * (size_t)nd);
    int64_t total = 1;
    for (int d = 0; d < nd; d++) {
        cnt[d] = resolve_index(NULL, idx[d], INTS(dim)[d], &pos[d], call, 0, NULL);
        total *= cnt[d];
    }
    Type t = higher_type(x->type, val->type);
    x = t != x->type ? promote(x, t) : maybe_dup(x);
    protect(x);
    if (val->type != t) val = coerce_vec(val, t);
    protect(val);
    int64_t *ctr = calloc((size_t)nd, sizeof(int64_t));
    int64_t nv = LEN(val);
    for (int64_t k = 0; k < total; k++) {
        int64_t off = 0, mul = 1;
        for (int d = 0; d < nd; d++) { off += pos[d][ctr[d]] * mul; mul *= INTS(dim)[d]; }
        set_elt(x, off, val, k % nv);
        for (int d = 0; d < nd; d++) { if (++ctr[d] < cnt[d]) break; ctr[d] = 0; }
    }
    for (int d = 0; d < nd; d++) free(pos[d]);
    free(pos); free(cnt); free(ctr);
    unprotect(2);
    return x;
}

Obj *subassign2(Obj *x, int nidx, Obj **idx, Obj *val, Obj *call) {
    if (x->type == T_ENV) {
        if (nidx != 1 || idx[0]->type != T_STR) rerror(call, "wrong args for environment subassignment");
        val->named = 2;
        env_set(x, mk_sym(CS(OBJS(idx[0])[0])), val);
        return x;
    }
    if (nidx == 2) {
        if (x->type == T_LIST) {
            Obj *wrap = mk_list(1);
            protect(wrap);
            OBJS(wrap)[0] = val;
            Obj *r = matrix_assign(x, idx[0], idx[1], wrap, call);
            unprotect(1);
            return r;
        }
        if (LEN(val) != 1) rerror(call, "more elements supplied than there are to replace");
        return matrix_assign(x, idx[0], idx[1], val, call);
    }
    if (nidx != 1) rerror(call, "[[ ]] improper number of subscripts");
    Obj *i = idx[0];
    if (x == R_Nil) {
        if (val == R_Nil) return R_Nil;
        if (is_atomic(val) && LEN(val) == 1) x = alloc_vec(val->type, 0);
        else x = mk_list(0);
    }
    protect(x);
    // recursive: x[[c(a, b)]] <- v
    if (LEN(i) > 1 && x->type == T_LIST) {
        Obj *first = vec_elt(i, 0);
        protect(first);
        Obj *rest = subset(i, 1, (Obj *[]){mk_dbl(-1)}, 1, call);
        protect(rest);
        Obj *inner = subset2(x, 1, &first, 1, call);
        protect(inner);
        Obj *ninner = subassign2(shallow_dup(inner), 1, &rest, val, call);
        protect(ninner);
        Obj *r = subassign2(x, 1, &first, ninner, call);
        unprotect(5);
        return r;
    }
    if (x->type == T_LIST || x->type == T_LANG) {
        if (val == R_Nil) {
            int64_t k = single_index(x, i, call, 1, 1);
            if (k < 0 || k >= LEN(x)) { unprotect(1); return x; }
            Obj *r = list_delete(x, &k, 1);
            unprotect(1);
            return r;
        }
        x = maybe_dup(x);
        protect(x);
        int64_t k = single_index(x, i, call, 1, 1);
        if (k == -2) rerror(call, "subscript out of bounds");
        if (k < 0) {
            // a new name
            int64_t n = LEN(x);
            Obj *nn = grow_names(x, n + 1);
            protect(nn);
            if (nn == R_Nil) { nn = alloc_vec(T_STR, n + 1); unprotect(1); protect(nn); }
            vec_setlen(x, n + 1);
            OBJS(nn)[n] = OBJS(i)[0];
            setattr(x, S_names, nn);
            unprotect(1);
            k = n;
        } else if (k >= LEN(x)) {
            Obj *nn = grow_names(x, k + 1);
            protect(nn);
            vec_setlen(x, k + 1);
            if (nn != R_Nil) setattr(x, S_names, nn);
            unprotect(1);
        }
        val->named = 2;
        OBJS(x)[k] = val;
        unprotect(2);
        return x;
    }
    if (!is_atomic(x)) rerror(call, "object of type '%s' is not subsettable", type_name(x));
    if (!is_atomic(val) || LEN(val) != 1) {
        if (val == R_Nil) rerror(call, "replacement has length zero");
        if (LEN(val) > 1 || !is_atomic(val)) {
            if (is_atomic(val)) rerror(call, "more elements supplied than there are to replace");
            Obj *l = promote(x, T_LIST);
            protect(l);
            Obj *r = subassign2(l, 1, idx, val, call);
            unprotect(2);
            return r;
        }
    }
    Obj *r = vector_assign(x, i, val, call);
    unprotect(1);
    return r;
}

Obj *dollar_set(Obj *x, const char *name, Obj *val, Obj *call) {
    Obj *i = mk_str(name);
    protect(i);
    if (x->type == T_ENV) {
        val->named = 2;
        env_set(x, mk_sym(name), val);
        unprotect(1);
        return x;
    }
    if (x == R_Nil) {
        if (val == R_Nil) { unprotect(1); return R_Nil; }
        x = mk_list(0);
    } else if (is_atomic(x)) {
        if (LEN(x) == 0) x = mk_list(0);
        else {
            rwarning(call, "Coercing LHS to a list");
            x = promote(x, T_LIST);
        }
    } else if (x->type != T_LIST) rerror(call, "invalid type for $ assignment");
    protect(x);
    Obj *r = subassign2(x, 1, &i, val, call);
    unprotect(2);
    return r;
}
