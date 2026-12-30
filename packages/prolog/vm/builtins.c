// Builtin predicates written in C: type tests, comparison, arithmetic,
// term construction, atoms and strings, the database, sorting, findall.
#include "pl.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

int flag_double_quotes = 3;
int flag_unknown_error = 1;
bool flag_occurs_check = false;

void reg_bi(const char *name, int arity, BiFn fn, bool inline_ok) {
    Pred *p = pred_of(functor_of(intern_z(name), (uint32_t)arity));
    p->kind = P_BUILTIN;
    p->fn = fn;
    p->inline_ok = inline_ok;
}
#define BI(name) static bool name(term *a)

// --- argument helpers ---
sint need_int(term t) {
    t = deref(t);
    sint i;
    if (TAG(t) == TAG_REF) inst_error();
    if (!is_int(t)) type_error("integer", t);
    if (!get_int(t, &i)) repr_error("int64");
    return i;
}
static sint need_nonneg(term t) {
    sint i = need_int(t);
    if (i < 0) dom_error("not_less_than_zero", deref(t));
    return i;
}
static uint32_t need_atom(term t) {
    t = deref(t);
    if (TAG(t) == TAG_REF) inst_error();
    if (TAG(t) != TAG_ATM) type_error("atom", t);
    return (uint32_t)VAL(t);
}
static term need_callable(term t) {
    t = deref(t);
    if (TAG(t) == TAG_REF) inst_error();
    if (!is_callable(t)) type_error("callable", t);
    return t;
}
// text of an atomic term (atom, string, number) or code/char list
static void need_text(term t, Buf *b, const char *type) {
    t = deref(t);
    if (TAG(t) == TAG_REF) inst_error();
    if (TAG(t) == TAG_STR && VAL(H[VAL(t)]) != f_dot) type_error(type, t);
    if (!text_of(t, b)) {
        if (TAG(t) == TAG_STR) {
            // a partial list is an instantiation error
            term l = t;
            while (TAG(l) == TAG_STR && VAL(H[VAL(l)]) == f_dot) {
                if (TAG(deref(H[VAL(l) + 1])) == TAG_REF) inst_error();
                l = deref(H[VAL(l) + 2]);
            }
            if (TAG(l) == TAG_REF) inst_error();
        }
        type_error(type, t);
    }
}
static term atom_of(const char *s, size_t n) { return MK(TAG_ATM, intern(s, n)); }

// --- type tests ---
BI(bi_var) { return TAG(deref(a[0])) == TAG_REF; }
BI(bi_nonvar) { return TAG(deref(a[0])) != TAG_REF; }
BI(bi_atom) { return TAG(deref(a[0])) == TAG_ATM; }
BI(bi_number) { return is_number(deref(a[0])); }
BI(bi_integer) { return is_int(deref(a[0])); }
BI(bi_float) { return is_float(deref(a[0])); }
BI(bi_atomic) { return is_atomic(deref(a[0])); }
BI(bi_compound) { return TAG(deref(a[0])) == TAG_STR; }
BI(bi_callable) { return is_callable(deref(a[0])); }
BI(bi_string) { return is_string(deref(a[0])); }
BI(bi_is_list) {
    term t = deref(a[0]);
    while (TAG(t) == TAG_STR && VAL(H[VAL(t)]) == f_dot) t = deref(H[VAL(t) + 2]);
    return t == a_nil;
}
static bool ground(term t) {
    for (;;) {
        t = deref(t);
        if (TAG(t) == TAG_REF) return false;
        if (TAG(t) != TAG_STR) return true;
        size_t i = VAL(t), n = functors[VAL(H[i])].arity;
        for (size_t k = 1; k < n; k++)
            if (!ground(H[i + k])) return false;
        t = H[i + n];
    }
}
BI(bi_ground) { return ground(a[0]); }
BI(bi_is_stream) {
    term t = deref(a[0]);
    return TAG(t) == TAG_STR && VAL(H[VAL(t)]) == f_stream;
}

// --- unification and comparison ---
BI(bi_unify) { return unify(a[0], a[1]); }
BI(bi_not_unify) {
    // try, then undo: bindings made here are all trailed
    extern size_t TRtop;
    size_t hb = HB, tr = TRtop, h = Htop;
    HB = (size_t)-1;
    bool ok = unify(a[0], a[1]);
    HB = hb;
    extern void undo_trail_to(size_t);
    undo_trail_to(tr);
    Htop = h;
    return !ok;
}
BI(bi_occurs_unify) {
    bool saved = flag_occurs_check;
    flag_occurs_check = true;
    bool ok = unify(a[0], a[1]);
    flag_occurs_check = saved;
    return ok;
}
BI(bi_eq) { return compare_terms(a[0], a[1]) == 0; }
BI(bi_neq) { return compare_terms(a[0], a[1]) != 0; }
BI(bi_lt) { return compare_terms(a[0], a[1]) < 0; }
BI(bi_gt) { return compare_terms(a[0], a[1]) > 0; }
BI(bi_le) { return compare_terms(a[0], a[1]) <= 0; }
BI(bi_ge) { return compare_terms(a[0], a[1]) >= 0; }
BI(bi_compare) {
    term o = deref(a[0]);
    if (TAG(o) != TAG_REF) {
        if (TAG(o) != TAG_ATM) type_error("atom", o);
        const char *n = ANAME(o);
        if (strcmp(n, "<") && strcmp(n, ">") && strcmp(n, "=")) dom_error("order", o);
    }
    int c = compare_terms(a[1], a[2]);
    return unify(a[0], ATOM(c < 0 ? "<" : c > 0 ? ">" : "="));
}

// --- arithmetic ---
BI(bi_is) { return unify(a[0], eval_to_term(a[1])); }
BI(bi_ar_eq) { return arith_compare(a[0], a[1]) == 0; }
BI(bi_ar_ne) { return arith_compare(a[0], a[1]) != 0; }
BI(bi_ar_lt) { return arith_compare(a[0], a[1]) < 0; }
BI(bi_ar_gt) { return arith_compare(a[0], a[1]) > 0; }
BI(bi_ar_le) { return arith_compare(a[0], a[1]) <= 0; }
BI(bi_ar_ge) { return arith_compare(a[0], a[1]) >= 0; }
BI(bi_succ) {
    term x = deref(a[0]), y = deref(a[1]);
    if (TAG(x) != TAG_REF) {
        sint i = need_nonneg(x);
        return unify(y, make_int(i + 1));
    }
    if (TAG(y) == TAG_REF) inst_error();
    sint j = need_nonneg(y);
    if (j == 0) return false;
    return unify(x, make_int(j - 1));
}
BI(bi_plus) {
    term x = deref(a[0]), y = deref(a[1]), z = deref(a[2]);
    term args[2];
    if (TAG(z) == TAG_REF) {
        args[0] = x;
        args[1] = y;
        return unify(z, eval_to_term(make_struct(f_plus2, args)));
    }
    if (TAG(y) == TAG_REF) {
        args[0] = z;
        args[1] = x;
        return unify(y, eval_to_term(make_struct(f_minus2, args)));
    }
    args[0] = z;
    args[1] = y;
    return unify(x, eval_to_term(make_struct(f_minus2, args)));
}

// --- terms ---
BI(bi_functor) {
    term t = deref(a[0]);
    if (TAG(t) != TAG_REF) {
        if (TAG(t) == TAG_STR) {
            Functor *f = &functors[VAL(H[VAL(t)])];
            return unify(a[1], MK(TAG_ATM, f->atom)) && unify(a[2], MKINT(f->arity));
        }
        return unify(a[1], t) && unify(a[2], MKINT(0));
    }
    term name = deref(a[1]);
    sint n = need_int(a[2]);
    if (TAG(name) == TAG_REF) inst_error();
    if (n < 0) dom_error("not_less_than_zero", deref(a[2]));
    if (n == 0) {
        if (!is_atomic(name)) type_error("atomic", name);
        return unify(t, name);
    }
    if (TAG(name) == TAG_STR) type_error("atomic", name);
    if (TAG(name) != TAG_ATM) type_error("atom", name);
    if (n > 1000000) resource_error("memory");
    return unify(t, make_struct(functor_of((uint32_t)VAL(name), (uint32_t)n), NULL));
}
BI(bi_arg) {
    sint n = need_int(a[0]);
    term t = deref(a[1]);
    if (TAG(t) == TAG_REF) inst_error();
    if (TAG(t) != TAG_STR) type_error("compound", t);
    if (n < 1 || (size_t)n > arity_of(t)) return false;
    return unify(a[2], H[VAL(t) + n]);
}
BI(bi_univ) {
    term t = deref(a[0]);
    if (TAG(t) == TAG_STR) {
        size_t i = VAL(t), n = arity_of(t);
        term items[n + 1];
        items[0] = MK(TAG_ATM, functors[VAL(H[i])].atom);
        for (size_t k = 1; k <= n; k++) items[k] = H[i + k];
        return unify(a[1], make_list(items, n + 1, a_nil));
    }
    if (TAG(t) != TAG_REF) return unify(a[1], make_list(&t, 1, a_nil));
    term l = deref(a[1]);
    if (TAG(l) == TAG_REF) inst_error();
    if (TAG(l) != TAG_STR || VAL(H[VAL(l)]) != f_dot) {
        if (l == a_nil) dom_error("non_empty_list", l);
        type_error("list", l);
    }
    term head = deref(H[VAL(l) + 1]);
    size_t n = 0;
    term rest = deref(H[VAL(l) + 2]);
    for (term r = rest; TAG(r) == TAG_STR && VAL(H[VAL(r)]) == f_dot; r = deref(H[VAL(r) + 2])) n++;
    if (n == 0) {
        if (TAG(head) == TAG_REF) inst_error();
        if (TAG(head) == TAG_STR) type_error("atomic", head);
        return unify(t, head);
    }
    if (TAG(head) == TAG_REF) inst_error();
    if (TAG(head) != TAG_ATM) type_error("atom", head);
    term args[n];
    size_t k = 0;
    for (term r = rest; k < n; r = deref(H[VAL(r) + 2])) args[k++] = H[VAL(r) + 1];
    return unify(t, make_struct(functor_of((uint32_t)VAL(head), (uint32_t)n), args));
}
BI(bi_copy_term) {
    Block *b = block_of(a[0]);
    term c = block_to_heap(b);
    free(b);
    return unify(a[1], c);
}
void bind_always(size_t idx, term val);
BI(bi_setarg) {
    sint n = need_int(a[0]);
    term t = deref(a[1]);
    if (TAG(t) != TAG_STR) type_error("compound", t);
    if (n < 1 || (size_t)n > arity_of(t)) return false;
    bind_always(VAL(t) + n, a[2]);
    return true;
}
BI(bi_nb_setarg) {
    sint n = need_int(a[0]);
    term t = deref(a[1]);
    if (TAG(t) != TAG_STR) type_error("compound", t);
    if (n < 1 || (size_t)n > arity_of(t)) return false;
    Block *b = block_of(a[2]);
    H[VAL(t) + n] = block_to_heap(b);
    free(b);
    return true;
}
static void collect_vars(term t, term **v, size_t *n, size_t *cap) {
    for (;;) {
        t = deref(t);
        if (TAG(t) == TAG_REF) {
            for (size_t i = 0; i < *n; i++)
                if ((*v)[i] == t) return;
            if (*n == *cap) {
                *cap = *cap ? *cap * 2 : 16;
                *v = realloc(*v, *cap * sizeof(term));
            }
            (*v)[(*n)++] = t;
            return;
        }
        if (TAG(t) != TAG_STR) return;
        size_t i = VAL(t), ar = functors[VAL(H[i])].arity;
        for (size_t k = 1; k < ar; k++) collect_vars(H[i + k], v, n, cap);
        t = H[i + ar];
    }
}
BI(bi_term_variables) {
    term *v = NULL;
    size_t n = 0, cap = 0;
    collect_vars(a[0], &v, &n, &cap);
    term l = make_list(v, n, a_nil);
    free(v);
    return unify(a[1], l);
}
BI(bi_numbervars) {
    sint start = need_int(a[1]);
    term *v = NULL;
    size_t n = 0, cap = 0;
    collect_vars(a[0], &v, &n, &cap);
    for (size_t i = 0; i < n; i++) {
        term k = make_int(start + (sint)i);
        bind(VAL(v[i]), make_struct(f_var, &k));
    }
    free(v);
    return unify(a[2], make_int(start + (sint)n));
}

// --- atoms and strings ---
BI(bi_atom_codes) {
    term t = deref(a[0]);
    if (TAG(t) != TAG_REF) {
        Buf b = {0};
        need_text(t, &b, "atom");
        term l = list_from_codes(b.s ? b.s : "", b.len, false);
        free(b.s);
        return unify(a[1], l);
    }
    Buf b = {0};
    need_text(a[1], &b, "list");
    term r = atom_of(b.s ? b.s : "", b.len);
    free(b.s);
    return unify(t, r);
}
BI(bi_atom_chars) {
    term t = deref(a[0]);
    if (TAG(t) != TAG_REF) {
        Buf b = {0};
        need_text(t, &b, "atom");
        term l = list_from_codes(b.s ? b.s : "", b.len, true);
        free(b.s);
        return unify(a[1], l);
    }
    Buf b = {0};
    need_text(a[1], &b, "list");
    term r = atom_of(b.s ? b.s : "", b.len);
    free(b.s);
    return unify(t, r);
}
static size_t utf8_len(const char *s, size_t n) {
    size_t c = 0;
    for (size_t i = 0; i < n; i++)
        if (((uint8_t)s[i] & 0xc0) != 0x80) c++;
    return c;
}
BI(bi_char_code) {
    term c = deref(a[0]);
    if (TAG(c) == TAG_ATM) {
        Atom *at = &atoms[VAL(c)];
        if (utf8_len(at->name, at->len) != 1) type_error("character", c);
        term l = list_from_codes(at->name, at->len, false);
        return unify(a[1], H[VAL(l) + 1]);
    }
    if (TAG(c) != TAG_REF) type_error("character", c);
    sint code = need_int(a[1]);
    if (code < 0 || code > 0x10ffff) repr_error("character_code");
    Buf b = {0};
    extern void utf8_add(Buf *, int);
    utf8_add(&b, (int)code);
    term r = atom_of(b.s, b.len);
    free(b.s);
    return unify(c, r);
}
BI(bi_atom_length) {
    term t = deref(a[0]);
    if (TAG(t) == TAG_REF) inst_error();
    if (TAG(t) == TAG_STR) type_error("atom", t);
    term l = deref(a[1]);
    if (TAG(l) != TAG_REF) {
        if (!is_int(l)) type_error("integer", l);
        if (need_int(l) < 0) dom_error("not_less_than_zero", l);
    }
    Buf b = {0};
    need_text(t, &b, "atom");
    size_t n = utf8_len(b.s ? b.s : "", b.len);
    free(b.s);
    return unify(l, make_int((sint)n));
}
// parses a number from text; false if it isn't one
static bool parse_number(const char *s, size_t n, term *out) {
    while (n && isspace((uint8_t)*s)) s++, n--;
    if (!n) return false;
    bool neg = false;
    const char *p = s;
    size_t m = n;
    if (*p == '-' || *p == '+') {
        neg = *p == '-';
        p++;
        m--;
    }
    if (!m || !isdigit((uint8_t)*p)) {
        if (m >= 3 && (!strncmp(p, "inf", 3) || !strncmp(p, "nan", 3))) {
        }
        return false;
    }
    ReadInfo ri;
    term t;
    // the reader does the work, inside a nested solve-free call: catch syntax errors
    extern bool try_parse(const char *s, size_t n, term *out);
    if (!try_parse(p, m, &t)) return false;
    t = deref(t);
    if (!is_number(t)) return false;
    (void)ri;
    if (neg) {
        term args[1] = {t};
        t = eval_to_term(make_struct(f_minus1, args));
    }
    *out = t;
    return true;
}
BI(bi_number_codes) {
    term t = deref(a[0]);
    term l = deref(a[1]);
    if (TAG(t) != TAG_REF && TAG(l) == TAG_REF) {
        if (!is_number(t)) type_error("number", t);
        Buf b = {0};
        write_term(&b, t, 0, 0);
        term r = list_from_codes(b.s, b.len, false);
        free(b.s);
        return unify(l, r);
    }
    Buf b = {0};
    need_text(l, &b, "list");
    term n;
    if (!parse_number(b.s ? b.s : "", b.len, &n)) {
        free(b.s);
        syntax_error("illegal_number");
    }
    free(b.s);
    return unify(t, n);
}
BI(bi_number_chars) {
    term t = deref(a[0]);
    term l = deref(a[1]);
    if (TAG(t) != TAG_REF && TAG(l) == TAG_REF) {
        if (!is_number(t)) type_error("number", t);
        Buf b = {0};
        write_term(&b, t, 0, 0);
        term r = list_from_codes(b.s, b.len, true);
        free(b.s);
        return unify(l, r);
    }
    Buf b = {0};
    need_text(l, &b, "list");
    term n;
    if (!parse_number(b.s ? b.s : "", b.len, &n)) {
        free(b.s);
        syntax_error("illegal_number");
    }
    free(b.s);
    return unify(t, n);
}
BI(bi_atom_number) {
    term t = deref(a[0]);
    if (TAG(t) == TAG_REF) {
        term n = deref(a[1]);
        if (TAG(n) == TAG_REF) inst_error();
        if (!is_number(n)) type_error("number", n);
        Buf b = {0};
        write_term(&b, n, 0, 0);
        term r = atom_of(b.s, b.len);
        free(b.s);
        return unify(t, r);
    }
    Buf b = {0};
    need_text(t, &b, "atom");
    term n;
    bool ok = parse_number(b.s ? b.s : "", b.len, &n);
    free(b.s);
    return ok && unify(a[1], n);
}
BI(bi_number_string) {
    term s = deref(a[1]);
    if (TAG(s) == TAG_REF) {
        term n = deref(a[0]);
        if (!is_number(n)) type_error("number", n);
        Buf b = {0};
        write_term(&b, n, 0, 0);
        term r = make_string(b.s, b.len);
        free(b.s);
        return unify(s, r);
    }
    Buf b = {0};
    need_text(s, &b, "string");
    term n;
    bool ok = parse_number(b.s ? b.s : "", b.len, &n);
    free(b.s);
    if (!ok) syntax_error("illegal_number");
    return unify(a[0], n);
}
// convert between kinds of text: mode 0 atom, 1 string, 2 codes, 3 chars
static term text_as(const char *s, size_t n, int mode) {
    switch (mode) {
    case 0: return atom_of(s, n);
    case 1: return make_string(s, n);
    case 2: return list_from_codes(s, n, false);
    default: return list_from_codes(s, n, true);
    }
}
static bool text_conv(term *a, int from_mode, int to_mode) {
    // a[0] in from_mode representation, a[1] in to_mode
    term x = deref(a[0]);
    Buf b = {0};
    if (TAG(x) != TAG_REF) {
        need_text(x, &b, from_mode == 0 ? "atom" : "string");
        term r = text_as(b.s ? b.s : "", b.len, to_mode);
        free(b.s);
        return unify(a[1], r);
    }
    term y = deref(a[1]);
    if (TAG(y) == TAG_REF) inst_error();
    need_text(y, &b, "string");
    term r = text_as(b.s ? b.s : "", b.len, from_mode);
    free(b.s);
    return unify(x, r);
}
BI(bi_atom_string) { return text_conv(a, 0, 1); }
BI(bi_string_chars) { return text_conv(a, 1, 3); }
BI(bi_string_codes) { return text_conv(a, 1, 2); }
BI(bi_string_to_atom) { return text_conv(a, 1, 0); }
BI(bi_string_code) {
    sint i = need_int(a[0]);
    Buf b = {0};
    need_text(a[1], &b, "string");
    term l = list_from_codes(b.s ? b.s : "", b.len, false);
    free(b.s);
    for (sint k = 1; TAG(l) == TAG_STR; k++, l = deref(H[VAL(l) + 2]))
        if (k == i) return unify(a[2], H[VAL(l) + 1]);
    return false;
}
BI(bi_number_vars_dummy) { return true; }
BI(bi_text_to_string) {
    Buf b = {0};
    term t = deref(a[0]);
    if (TAG(t) == TAG_REF) inst_error();
    if (!text_of(t, &b)) write_term(&b, t, 0, 1200);
    term r = make_string(b.s ? b.s : "", b.len);
    free(b.s);
    return unify(a[1], r);
}
BI(bi_string_length) {
    Buf b = {0};
    need_text(a[0], &b, "string");
    size_t n = utf8_len(b.s ? b.s : "", b.len);
    free(b.s);
    return unify(a[1], make_int((sint)n));
}
static bool concat(term *a, int mode) {
    term x = deref(a[0]), y = deref(a[1]);
    if (TAG(x) == TAG_REF || TAG(y) == TAG_REF) {
        // the split mode is in the library ('$concat_split')
        inst_error();
    }
    Buf b = {0};
    need_text(x, &b, mode ? "string" : "atomic");
    need_text(y, &b, mode ? "string" : "atomic");
    term r = text_as(b.s ? b.s : "", b.len, mode);
    free(b.s);
    return unify(a[2], r);
}
BI(bi_atom_concat) { return concat(a, 0); }
BI(bi_string_concat) { return concat(a, 1); }
// '$sub_text'(+Text, +B, +L, -Sub, +Mode): characters B..B+L of Text
static size_t char_off(const char *s, size_t n, size_t chars) {
    size_t i = 0;
    while (i < n && chars) {
        i++;
        while (i < n && ((uint8_t)s[i] & 0xc0) == 0x80) i++;
        chars--;
    }
    return i;
}
BI(bi_sub_text) {
    Buf b = {0};
    need_text(a[0], &b, "atomic");
    sint B = need_int(a[1]), L = need_int(a[2]);
    int mode = (int)need_int(a[4]);
    size_t s = char_off(b.s ? b.s : "", b.len, (size_t)B);
    size_t e = s + char_off(b.s ? b.s + s : "", b.len - s, (size_t)L);
    term r = text_as(b.s ? b.s + s : "", e - s, mode);
    free(b.s);
    return unify(a[3], r);
}
// '$text_length'(Text, Len)
BI(bi_text_length) {
    Buf b = {0};
    need_text(a[0], &b, "atomic");
    size_t n = utf8_len(b.s ? b.s : "", b.len);
    free(b.s);
    return unify(a[1], make_int((sint)n));
}
static bool change_case(term *a, bool upper, int mode) {
    Buf b = {0};
    need_text(a[0], &b, "atomic");
    for (size_t i = 0; i < b.len; i++) b.s[i] = (char)(upper ? toupper((uint8_t)b.s[i]) : tolower((uint8_t)b.s[i]));
    term r = text_as(b.s ? b.s : "", b.len, mode);
    free(b.s);
    return unify(a[1], r);
}
BI(bi_upcase_atom) { return change_case(a, true, 0); }
BI(bi_downcase_atom) { return change_case(a, false, 0); }
BI(bi_string_upper) { return change_case(a, true, 1); }
BI(bi_string_lower) { return change_case(a, false, 1); }
BI(bi_term_to_atom) {
    term t = deref(a[0]);
    if (TAG(t) == TAG_REF) {
        Buf b = {0};
        need_text(a[1], &b, "atom");
        term r = parse_atom_text(b.s ? b.s : "", b.len, NULL);
        free(b.s);
        return unify(t, r);
    }
    Buf b = {0};
    write_term(&b, t, W_QUOTED | W_NUMBERVARS, 1200);
    term r = atom_of(b.s ? b.s : "", b.len);
    free(b.s);
    return unify(a[1], r);
}
BI(bi_term_string) {
    term t = deref(a[0]);
    if (TAG(t) == TAG_REF) {
        Buf b = {0};
        need_text(a[1], &b, "string");
        term r = parse_atom_text(b.s ? b.s : "", b.len, NULL);
        free(b.s);
        return unify(t, r);
    }
    Buf b = {0};
    write_term(&b, t, W_QUOTED | W_NUMBERVARS, 1200);
    term r = make_string(b.s ? b.s : "", b.len);
    free(b.s);
    return unify(a[1], r);
}
BI(bi_atom_to_term) {
    Buf b = {0};
    need_text(a[0], &b, "atom");
    ReadInfo ri;
    term r = parse_atom_text(b.s ? b.s : "", b.len, &ri);
    free(b.s);
    return unify(a[1], r) && unify(a[2], ri.varnames);
}
// atomic_list_concat(+List, +Sep, -Atom)
static bool alc(term list, term sep, term out, bool has_sep) {
    Buf s = {0}, b = {0};
    if (has_sep) need_text(sep, &s, "atomic");
    term l = deref(list);
    bool first = true;
    while (TAG(l) == TAG_STR && VAL(H[VAL(l)]) == f_dot) {
        if (!first && s.len) buf_add(&b, s.s, s.len);
        first = false;
        term x = deref(H[VAL(l) + 1]);
        if (TAG(x) == TAG_REF) {
            free(s.s);
            free(b.s);
            inst_error();
        }
        if (!is_atomic(x)) type_error("atomic", x);
        text_of(x, &b);
        l = deref(H[VAL(l) + 2]);
    }
    if (TAG(l) == TAG_REF) inst_error();
    term r = atom_of(b.s ? b.s : "", b.len);
    free(s.s);
    free(b.s);
    return unify(out, r);
}
static bool list_ground(term l) {
    l = deref(l);
    while (TAG(l) == TAG_STR && VAL(H[VAL(l)]) == f_dot) {
        if (TAG(deref(H[VAL(l) + 1])) == TAG_REF) return false;
        l = deref(H[VAL(l) + 2]);
    }
    return l == a_nil;
}
BI(bi_alc2) { return alc(a[0], 0, a[1], false); }
BI(bi_alc3) {
    if (list_ground(a[0])) return alc(a[0], a[1], a[2], true);
    // split mode
    Buf s = {0}, t = {0};
    need_text(a[1], &s, "atomic");
    if (!s.len) dom_error("non_empty_atom", deref(a[1]));
    need_text(a[2], &t, "atomic");
    term items[1024], *it = items;
    size_t n = 0, cap = 1024;
    const char *p = t.s ? t.s : "", *end = p + t.len;
    for (;;) {
        const char *q = NULL;
        for (const char *x = p; x + s.len <= end; x++)
            if (!memcmp(x, s.s, s.len)) {
                q = x;
                break;
            }
        if (n == cap) {
            cap *= 2;
            term *nit = malloc(cap * sizeof(term));
            memcpy(nit, it, n * sizeof(term));
            if (it != items) free(it);
            it = nit;
        }
        if (!q) {
            it[n++] = atom_of(p, (size_t)(end - p));
            break;
        }
        it[n++] = atom_of(p, (size_t)(q - p));
        p = q + s.len;
    }
    term l = make_list(it, n, a_nil);
    if (it != items) free(it);
    free(s.s);
    free(t.s);
    return unify(a[0], l);
}
// split_string(+String, +SepChars, +PadChars, -SubStrings)
BI(bi_split_string) {
    Buf s = {0}, sep = {0}, pad = {0};
    need_text(a[0], &s, "string");
    need_text(a[1], &sep, "string");
    need_text(a[2], &pad, "string");
    const char *str = s.s ? s.s : "";
    term items[256], *it = items;
    size_t n = 0, cap = 256;
    size_t start = 0;
    for (size_t i = 0; i <= s.len; i++) {
        if (i == s.len || (sep.len && memchr(sep.s, str[i], sep.len))) {
            size_t b = start, e = i;
            while (b < e && pad.len && memchr(pad.s, str[b], pad.len)) b++;
            while (e > b && pad.len && memchr(pad.s, str[e - 1], pad.len)) e--;
            if (n == cap) {
                cap *= 2;
                term *nit = malloc(cap * sizeof(term));
                memcpy(nit, it, n * sizeof(term));
                if (it != items) free(it);
                it = nit;
            }
            it[n++] = make_string(str + b, e - b);
            start = i + 1;
        }
    }
    term l = make_list(it, n, a_nil);
    if (it != items) free(it);
    free(s.s);
    free(sep.s);
    free(pad.s);
    return unify(a[3], l);
}
static bool ctype_test(int c, term type) {
    type = deref(type);
    const char *n = TAG(type) == TAG_ATM ? ANAME(type) : TAG(type) == TAG_STR ? atoms[functors[VAL(H[VAL(type)])].atom].name : "";
    if (TAG(type) == TAG_ATM) {
        if (!strcmp(n, "alpha")) return isalnum(c) || c == '_';
        if (!strcmp(n, "alnum")) return isalnum(c);
        if (!strcmp(n, "digit")) return isdigit(c);
        if (!strcmp(n, "space") || !strcmp(n, "white")) return isspace(c);
        if (!strcmp(n, "upper")) return isupper(c);
        if (!strcmp(n, "lower")) return islower(c);
        if (!strcmp(n, "punct")) return ispunct(c);
        if (!strcmp(n, "csym")) return isalnum(c) || c == '_';
        if (!strcmp(n, "csymf")) return isalpha(c) || c == '_';
        if (!strcmp(n, "graph")) return isgraph(c);
        if (!strcmp(n, "print")) return isprint(c);
        if (!strcmp(n, "cntrl")) return iscntrl(c);
        if (!strcmp(n, "ascii")) return c < 128;
        if (!strcmp(n, "end_of_line")) return c == '\n' || c == '\r';
        if (!strcmp(n, "newline")) return c == '\n';
        if (!strcmp(n, "period")) return c == '.' || c == '!' || c == '?';
        if (!strcmp(n, "quote")) return c == '\'' || c == '"' || c == '`';
        if (!strcmp(n, "paren")) return c == '(' || c == ')';
        return false;
    }
    if (TAG(type) != TAG_STR || arity_of(type) != 1) return false;
    term x = H[VAL(type) + 1];
    if (!strcmp(n, "digit")) return isdigit(c) && unify(x, MKINT(c - '0'));
    // as in SWI: to_lower(U): U is Char's uppercase; to_upper(L): Char's lowercase
    if (!strcmp(n, "to_lower")) return unify(x, MKINT(toupper(c)));
    if (!strcmp(n, "to_upper")) return unify(x, MKINT(tolower(c)));
    if (!strcmp(n, "upper")) return isupper(c) && unify(x, MKINT(tolower(c)));
    if (!strcmp(n, "lower")) return islower(c) && unify(x, MKINT(toupper(c)));
    if (!strcmp(n, "code")) return unify(x, MKINT(c));
    return false;
}
static int char_of(term t, bool *is_atom) {
    t = deref(t);
    if (TAG(t) == TAG_REF) inst_error();
    if (TAG(t) == TAG_INT) {
        *is_atom = false;
        return (int)INTVAL(t);
    }
    if (TAG(t) == TAG_ATM) {
        *is_atom = true;
        Atom *at = &atoms[VAL(t)];
        term l = list_from_codes(at->name, at->len, false);
        return (int)INTVAL(H[VAL(l) + 1]);
    }
    type_error("character", t);
}
BI(bi_char_type) {
    bool isa;
    int c = char_of(a[0], &isa);
    term ty = deref(a[1]);
    // to_lower/to_upper give chars for char_type
    if (isa && TAG(ty) == TAG_STR && arity_of(ty) == 1) {
        const char *n = atoms[functors[VAL(H[VAL(ty)])].atom].name;
        if (!strcmp(n, "to_lower") || !strcmp(n, "to_upper") || !strcmp(n, "upper") || !strcmp(n, "lower")) {
            int r = !strcmp(n, "to_upper") || !strcmp(n, "upper") ? tolower(c) : toupper(c);
            if (!strcmp(n, "upper") && !isupper(c)) return false;
            if (!strcmp(n, "lower") && !islower(c)) return false;
            char ch = (char)r;
            return unify(H[VAL(ty) + 1], atom_of(&ch, 1));
        }
    }
    return ctype_test(c, ty);
}
BI(bi_code_type) {
    bool isa;
    int c = char_of(a[0], &isa);
    return ctype_test(c, a[1]);
}

// --- sorting ---
static int cmp_key_mode; // 0 whole term, else argument number
static int sort_order;   // compare: 1 ascending, -1 descending
static term key_of(term t) {
    if (!cmp_key_mode) return t;
    t = deref(t);
    if (TAG(t) != TAG_STR) type_error("compound", t);
    if (arity_of(t) < (size_t)cmp_key_mode) type_error("compound", t);
    return H[VAL(t) + cmp_key_mode];
}
static int cmp_items(const void *x, const void *y) {
    term a = *(const term *)x, b = *(const term *)y;
    int c = compare_terms(key_of(a), key_of(b)) * sort_order;
    if (c) return c;
    // stable: order of the indexes kept in the second half
    return 0;
}
static term *list_items(term l, size_t *n) {
    size_t cap = 64, k = 0;
    term *v = malloc(cap * sizeof(term));
    l = deref(l);
    while (TAG(l) == TAG_STR && VAL(H[VAL(l)]) == f_dot) {
        if (k == cap) {
            cap *= 2;
            v = realloc(v, cap * sizeof(term));
        }
        v[k++] = H[VAL(l) + 1];
        l = deref(H[VAL(l) + 2]);
    }
    if (TAG(l) == TAG_REF) {
        free(v);
        inst_error();
    }
    if (l != a_nil) {
        free(v);
        type_error("list", l);
    }
    *n = k;
    return v;
}
// merge sort (stable)
static void msort_items(term *v, term *tmp, size_t n) {
    if (n < 2) return;
    size_t m = n / 2;
    msort_items(v, tmp, m);
    msort_items(v + m, tmp, n - m);
    size_t i = 0, j = m, k = 0;
    while (i < m && j < n) {
        if (cmp_items(&v[j], &v[i]) < 0) tmp[k++] = v[j++];
        else tmp[k++] = v[i++];
    }
    while (i < m) tmp[k++] = v[i++];
    while (j < n) tmp[k++] = v[j++];
    memcpy(v, tmp, n * sizeof(term));
}
static bool do_sort(term list, term out, int key, int order, bool dedup) {
    size_t n;
    term *v = list_items(list, &n);
    term *tmp = malloc((n ? n : 1) * sizeof(term));
    cmp_key_mode = key;
    sort_order = order;
    msort_items(v, tmp, n);
    size_t k = 0;
    for (size_t i = 0; i < n; i++)
        if (!dedup || !k || compare_terms(key_of(v[k - 1]), key_of(v[i])) != 0) v[k++] = v[i];
    term l = make_list(v, k, a_nil);
    free(v);
    free(tmp);
    return unify(out, l);
}
BI(bi_sort) { return do_sort(a[0], a[1], 0, 1, true); }
BI(bi_msort) { return do_sort(a[0], a[1], 0, 1, false); }
BI(bi_keysort) {
    size_t n;
    term *v = list_items(a[0], &n);
    for (size_t i = 0; i < n; i++) {
        term p = deref(v[i]);
        if (TAG(p) == TAG_REF) inst_error();
        if (TAG(p) != TAG_STR || VAL(H[VAL(p)]) != f_minus2) type_error("pair", p);
    }
    free(v);
    return do_sort(a[0], a[1], 1, 1, false);
}
BI(bi_sort4) {
    sint key = need_nonneg(a[0]);
    const char *o = ANAME(MK(TAG_ATM, need_atom(a[1])));
    int order = (!strcmp(o, "@<") || !strcmp(o, "@=<")) ? 1 : -1;
    bool dedup = !strcmp(o, "@<") || !strcmp(o, "@>");
    if (strcmp(o, "@<") && strcmp(o, "@=<") && strcmp(o, "@>") && strcmp(o, "@>=")) dom_error("order", deref(a[1]));
    return do_sort(a[2], a[3], (int)key, order, dedup);
}

// --- lists (the speed-critical ones) ---
BI(bi_memberchk) {
    term l = deref(a[1]);
    extern size_t TRtop;
    while (TAG(l) == TAG_STR && VAL(H[VAL(l)]) == f_dot) {
        size_t hb = HB, tr = TRtop, h = Htop;
        HB = (size_t)-1;
        bool ok = unify(a[0], H[VAL(l) + 1]);
        HB = hb;
        if (ok) {
            // redo the bindings properly trailed
            extern void undo_trail_to(size_t);
            undo_trail_to(tr);
            Htop = h;
            return unify(a[0], H[VAL(l) + 1]);
        }
        extern void undo_trail_to(size_t);
        undo_trail_to(tr);
        Htop = h;
        l = deref(H[VAL(l) + 2]);
    }
    if (TAG(l) == TAG_REF) {
        // memberchk(X, L) with an open list adds X
        term c[2] = {a[0], new_var()};
        return unify(l, make_struct(f_dot, c));
    }
    return false;
}
// '$skip_list'(L, Len, Tail)
BI(bi_skip_list) {
    term l = deref(a[0]);
    sint n = 0;
    while (TAG(l) == TAG_STR && VAL(H[VAL(l)]) == f_dot) {
        n++;
        l = deref(H[VAL(l) + 2]);
    }
    return unify(a[1], make_int(n)) && unify(a[2], l);
}
// '$make_list'(N, L): a list of N fresh variables
BI(bi_make_list) {
    sint n = need_int(a[0]);
    if (n < 0) return false;
    if (n > 100000000) resource_error("memory");
    return unify(a[1], make_list(NULL, (size_t)n, a_nil));
}
BI(bi_reverse) {
    size_t n;
    term *v = list_items(a[0], &n);
    for (size_t i = 0; i < n / 2; i++) {
        term t = v[i];
        v[i] = v[n - 1 - i];
        v[n - 1 - i] = t;
    }
    term l = make_list(v, n, a_nil);
    free(v);
    return unify(a[1], l);
}
BI(bi_sum_list) {
    size_t n;
    term *v = list_items(a[0], &n);
    term s = MKINT(0);
    for (size_t i = 0; i < n; i++) {
        term args[2] = {s, v[i]};
        s = eval_to_term(make_struct(f_plus2, args));
    }
    free(v);
    return unify(a[1], s);
}

// --- findall ---
static bool findall_into(term tmpl, term goal, term *out, term tail) {
    Block **res = NULL;
    size_t n = 0, cap = 0;
    need_callable(goal);
    int rc = solve_start(goal);
    while (rc == 1) {
        if (n == cap) {
            cap = cap ? cap * 2 : 16;
            res = realloc(res, cap * sizeof(Block *));
        }
        res[n++] = block_of(tmpl);
        rc = solve_next();
    }
    solve_end();
    if (rc < 0) {
        for (size_t i = 0; i < n; i++) free(res[i]);
        free(res);
        throw_term(block_to_heap(pl_ball));
    }
    term *items = malloc((n ? n : 1) * sizeof(term));
    for (size_t i = 0; i < n; i++) {
        items[i] = block_to_heap(res[i]);
        free(res[i]);
    }
    free(res);
    *out = make_list(items, n, tail);
    free(items);
    return true;
}
BI(bi_findall) {
    term l;
    findall_into(a[0], a[1], &l, a_nil);
    return unify(a[2], l);
}
BI(bi_findall4) {
    term l;
    findall_into(a[0], a[1], &l, a[3]);
    return unify(a[2], l);
}
BI(bi_forall) {
    // \+ (C, \+ A)
    term na = make_struct(f_not, &a[1]);
    term c[2] = {a[0], na};
    term g = make_struct(f_comma, c);
    return !solve_once(g);
}
BI(bi_throw) {
    term b = deref(a[0]);
    if (TAG(b) == TAG_REF) inst_error();
    throw_term(b);
}

// --- the database ---
static term strip_module(term t) {
    t = deref(t);
    while (TAG(t) == TAG_STR && VAL(H[VAL(t)]) == f_colon) t = deref(H[VAL(t) + 2]);
    return t;
}
static Pred *modifiable(term head) {
    head = deref(head);
    if (TAG(head) == TAG_REF) inst_error();
    if (!is_callable(head)) type_error("callable", head);
    Pred *p = pred_of(term_functor(head));
    if (p->kind == P_BUILTIN || p->kind == P_CONTROL) {
        term pi[2] = {MK(TAG_ATM, functors[p->fun].atom), MKINT(functors[p->fun].arity)};
        perm_error("modify", "static_procedure", make_struct(f_slash, pi));
    }
    return p;
}
static bool do_assert(term cl, bool front) {
    cl = strip_module(cl);
    term head = cl;
    if (TAG(cl) == TAG_STR && VAL(H[VAL(cl)]) == f_neck2) head = strip_module(H[VAL(cl) + 1]);
    Pred *p = modifiable(head);
    if (p->kind == P_UNDEF || p->nclauses == 0) p->dynamic = 1;
    if (p->lib) {
        pred_wipe(p);
        p->lib = 0;
    }
    Clause *c = compile_clause(cl);
    add_clause(c, front);
    return true;
}
BI(bi_assertz) { return do_assert(a[0], false); }
BI(bi_asserta) { return do_assert(a[0], true); }
// '$clauses'(Head, Body, List): List of Ref-(Head:-Body) copies of the visible clauses
BI(bi_clauses) {
    term head = strip_module(a[0]);
    if (TAG(head) == TAG_REF) inst_error();
    if (!is_callable(head)) type_error("callable", head);
    Pred *p = functors[term_functor(head)].pred;
    if (!p || p->kind != P_USER) {
        if (p && (p->kind == P_BUILTIN || p->kind == P_CONTROL)) {
            term pi[2] = {MK(TAG_ATM, functors[p->fun].atom), MKINT(functors[p->fun].arity)};
            perm_error("access", "private_procedure", make_struct(f_slash, pi));
        }
        return unify(a[2], a_nil);
    }
    term key = arity_of(head) ? clause_key(H[VAL(head) + 1]) : 0;
    size_t n = 0, cap = 16;
    term *items = malloc(cap * sizeof(term));
    uint64_t gen = db_gen;
    for (Clause *c = p->first; c; c = c->next) {
        if (c->born > gen || (c->died && c->died <= gen)) continue;
        if (key && c->key && key != c->key) continue;
        term cl = block_to_heap(c->src);
        cl = deref(cl);
        term h = cl, b = a_true;
        if (TAG(cl) == TAG_STR && VAL(H[VAL(cl)]) == f_neck2) {
            h = H[VAL(cl) + 1];
            b = H[VAL(cl) + 2];
        }
        term hb[2] = {h, b};
        term pair[2] = {make_int((sint)(uintptr_t)c), make_struct(f_neck2, hb)};
        if (n == cap) {
            cap *= 2;
            items = realloc(items, cap * sizeof(term));
        }
        items[n++] = make_struct(f_minus2, pair);
    }
    term l = make_list(items, n, a_nil);
    free(items);
    return unify(a[2], l);
}
BI(bi_erase) {
    sint r = need_int(a[0]);
    erase_clause((Clause *)(uintptr_t)r);
    return true;
}
BI(bi_retract_check) { // '$modifiable'(Head)
    term h = strip_module(a[0]);
    Pred *p = modifiable(h);
    if (p->lib) return true;
    return true;
}
static void pi_each(term spec, void (*fn)(Pred *)) {
    spec = strip_module(spec);
    if (TAG(spec) == TAG_REF) inst_error();
    if (TAG(spec) == TAG_STR && (VAL(H[VAL(spec)]) == f_comma)) {
        pi_each(H[VAL(spec) + 1], fn);
        pi_each(H[VAL(spec) + 2], fn);
        return;
    }
    if (TAG(spec) == TAG_STR && VAL(H[VAL(spec)]) == f_dot) {
        for (term l = spec; TAG(l) == TAG_STR && VAL(H[VAL(l)]) == f_dot; l = deref(H[VAL(l) + 2]))
            pi_each(H[VAL(l) + 1], fn);
        return;
    }
    if (spec == a_nil) return;
    if (TAG(spec) != TAG_STR || (VAL(H[VAL(spec)]) != f_slash && functors[VAL(H[VAL(spec)])].atom != intern_z("//")))
        type_error("predicate_indicator", spec);
    bool dcg = VAL(H[VAL(spec)]) != f_slash;
    uint32_t name = need_atom(H[VAL(spec) + 1]);
    sint ar = need_int(H[VAL(spec) + 2]);
    if (ar < 0) dom_error("not_less_than_zero", deref(H[VAL(spec) + 2]));
    Pred *p = pred_of(functor_of(name, (uint32_t)(ar + (dcg ? 2 : 0))));
    fn(p);
}
static void make_dynamic(Pred *p) {
    if (p->kind == P_BUILTIN || p->kind == P_CONTROL) {
        term pi[2] = {MK(TAG_ATM, functors[p->fun].atom), MKINT(functors[p->fun].arity)};
        perm_error("modify", "static_procedure", make_struct(f_slash, pi));
    }
    if (p->lib) {
        pred_wipe(p);
        p->lib = 0;
    }
    p->dynamic = 1;
    if (p->kind == P_UNDEF) p->kind = P_USER;
}
static void make_discontiguous(Pred *p) { p->discontiguous = 1; }
static void do_abolish(Pred *p) {
    if (p->kind == P_BUILTIN || p->kind == P_CONTROL) {
        term pi[2] = {MK(TAG_ATM, functors[p->fun].atom), MKINT(functors[p->fun].arity)};
        perm_error("modify", "static_procedure", make_struct(f_slash, pi));
    }
    pred_wipe(p);
    p->dynamic = 0;
    if (p->kind == P_USER) p->kind = P_UNDEF;
}
BI(bi_dynamic) {
    pi_each(a[0], make_dynamic);
    return true;
}
BI(bi_discontiguous) {
    pi_each(a[0], make_discontiguous);
    return true;
}
BI(bi_abolish) {
    pi_each(a[0], do_abolish);
    return true;
}
// '$current_preds'(L): Name/Arity of user predicates with clauses (or dynamic)
BI(bi_current_preds) {
    size_t n = 0, cap = 64;
    term *items = malloc(cap * sizeof(term));
    for (size_t f = 0; f < nfunctors; f++) {
        Pred *p = functors[f].pred;
        if (!p || p->kind != P_USER || p->lib) continue;
        if (!p->nclauses && !p->dynamic) continue;
        if (atoms[functors[f].atom].name[0] == '$') continue;
        term pi[2] = {MK(TAG_ATM, functors[f].atom), MKINT(functors[f].arity)};
        if (n == cap) {
            cap *= 2;
            items = realloc(items, cap * sizeof(term));
        }
        items[n++] = make_struct(f_slash, pi);
    }
    term l = make_list(items, n, a_nil);
    free(items);
    return unify(a[0], l);
}
// '$pred_props'(Head, Props)
BI(bi_pred_props) {
    term h = strip_module(a[0]);
    if (!is_callable(h)) return false;
    Pred *p = functors[term_functor(h)].pred;
    if (!p || p->kind == P_UNDEF) return false;
    term items[8];
    size_t n = 0;
    if (p->kind == P_BUILTIN || p->kind == P_CONTROL || p->lib) {
        items[n++] = ATOM("built_in");
        items[n++] = ATOM("static");
        items[n++] = ATOM("system");
    } else
        items[n++] = ATOM(p->dynamic ? "dynamic" : "static");
    items[n++] = ATOM("defined");
    items[n++] = ATOM("visible");
    if (p->kind == P_USER) {
        term c = make_int((sint)p->nclauses);
        items[n++] = make_struct(functor_of(intern_z("number_of_clauses"), 1), &c);
    }
    return unify(a[1], make_list(items, n, a_nil));
}

// --- global variables ---
typedef struct {
    uint32_t key;
    Block *val;
} GVar;
static GVar *gvars;
static size_t ngvars;
BI(bi_nb_setval) {
    uint32_t k = need_atom(a[0]);
    Block *b = block_of(a[1]);
    for (size_t i = 0; i < ngvars; i++)
        if (gvars[i].key == k) {
            free(gvars[i].val);
            gvars[i].val = b;
            return true;
        }
    gvars = realloc(gvars, (ngvars + 1) * sizeof(GVar));
    gvars[ngvars].key = k;
    gvars[ngvars++].val = b;
    return true;
}
BI(bi_nb_getval) {
    uint32_t k = need_atom(a[0]);
    for (size_t i = 0; i < ngvars; i++)
        if (gvars[i].key == k) return unify(a[1], block_to_heap(gvars[i].val));
    exist_error("variable", deref(a[0]));
}
BI(bi_nb_current) {
    term k = deref(a[0]);
    if (TAG(k) != TAG_ATM) return false;
    for (size_t i = 0; i < ngvars; i++)
        if (gvars[i].key == VAL(k)) return unify(a[1], block_to_heap(gvars[i].val));
    return false;
}

// --- flags and operators ---
BI(bi_set_flag) {
    uint32_t f = need_atom(a[0]);
    term v = deref(a[1]);
    if (TAG(v) == TAG_REF) inst_error();
    const char *n = atoms[f].name;
    const char *vs = TAG(v) == TAG_ATM ? ANAME(v) : "";
    if (!strcmp(n, "double_quotes")) {
        if (!strcmp(vs, "codes")) flag_double_quotes = 0;
        else if (!strcmp(vs, "chars")) flag_double_quotes = 1;
        else if (!strcmp(vs, "atom")) flag_double_quotes = 2;
        else if (!strcmp(vs, "string")) flag_double_quotes = 3;
        else dom_error("flag_value", v);
    } else if (!strcmp(n, "unknown")) {
        if (!strcmp(vs, "error")) flag_unknown_error = 1;
        else if (!strcmp(vs, "fail") || !strcmp(vs, "warning")) flag_unknown_error = 0;
        else dom_error("flag_value", v);
    } else if (!strcmp(n, "occurs_check")) {
        flag_occurs_check = !strcmp(vs, "true") || !strcmp(vs, "error");
    } else if (!strcmp(n, "verbose") || !strcmp(n, "gc") || !strcmp(n, "answer_write_options") ||
               !strcmp(n, "toplevel_print_anon") || !strcmp(n, "last_call_optimisation") ||
               !strcmp(n, "optimise") || !strcmp(n, "generate_debug_info")) {
    } else
        dom_error("prolog_flag", deref(a[0]));
    return true;
}
// '$flags'(L): Name-Value pairs
BI(bi_flags) {
    static const char *dq[] = {"codes", "chars", "atom", "string"};
    term items[16];
    size_t n = 0;
#define FL(name, val)                                                                                                 \
    do {                                                                                                              \
        term p[2] = {ATOM(name), val};                                                                                \
        items[n++] = make_struct(f_minus2, p);                                                                        \
    } while (0)
    FL("bounded", ATOM("false"));
    FL("max_integer", make_int(INT64_MAX));
    FL("min_integer", make_int(INT64_MIN));
    FL("max_tagged_integer", make_int(SMALL_MAX));
    FL("min_tagged_integer", make_int(SMALL_MIN));
    FL("integer_rounding_function", ATOM("toward_zero"));
    FL("double_quotes", ATOM(dq[flag_double_quotes]));
    FL("unknown", ATOM(flag_unknown_error ? "error" : "fail"));
    FL("occurs_check", ATOM(flag_occurs_check ? "true" : "false"));
    FL("max_arity", ATOM("unbounded"));
    FL("debug", ATOM("false"));
    FL("version", MKINT(10000));
    FL("dialect", ATOM("exs"));
    {
        term *av = malloc((size_t)(pl_argc + 1) * sizeof(term));
        for (int i = 0; i < pl_argc; i++) av[i] = ATOM(pl_argv[i]);
        FL("argv", make_list(av, (size_t)pl_argc, a_nil));
        free(av);
    }
#undef FL
    return unify(a[0], make_list(items, n, a_nil));
}
BI(bi_op) {
    sint p = need_int(a[0]);
    uint32_t t = need_atom(a[1]);
    if (p < 0 || p > 1200) dom_error("operator_priority", deref(a[0]));
    static const char *types[] = {"", "xfx", "xfy", "yfx", "fy", "fx", "xf", "yf"};
    int type = 0;
    for (int i = 1; i < 8; i++)
        if (!strcmp(atoms[t].name, types[i])) type = i;
    if (!type) dom_error("operator_specifier", deref(a[1]));
    term names = deref(a[2]);
    if (TAG(names) == TAG_ATM && names != a_nil) {
        if (names == a_comma) perm_error("modify", "operator", names);
        op_add((int)p, type, (uint32_t)VAL(names));
        return true;
    }
    while (TAG(names) == TAG_STR && VAL(H[VAL(names)]) == f_dot) {
        op_add((int)p, type, need_atom(H[VAL(names) + 1]));
        names = deref(H[VAL(names) + 2]);
    }
    return true;
}
// '$ops'(L): op(P, Type, Name) for every operator
BI(bi_ops) {
    static const char *types[] = {"", "xfx", "xfy", "yfx", "fy", "fx", "xf", "yf"};
    size_t cap = nops * 3 + 1, n = 0;
    term *items = malloc(cap * sizeof(term));
    uint32_t fop = functor_of(intern_z("op"), 3);
    for (size_t i = 0; i < nops; i++) {
        Op *o = &ops[i];
        int ps[3] = {o->pre, o->in, o->post}, ts[3] = {o->pre_type, o->in_type, o->post_type};
        for (int k = 0; k < 3; k++)
            if (ps[k] > 0) {
                term t[3] = {MKINT(ps[k]), ATOM(types[ts[k]]), MK(TAG_ATM, o->atom)};
                items[n++] = make_struct(fop, t);
            }
    }
    term l = make_list(items, n, a_nil);
    free(items);
    return unify(a[0], l);
}

// --- system ---
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
double pl_cputime(void);
uint64_t pl_random(void);
void pl_seed(uint64_t s);
BI(bi_halt0) {
    halt_now(0);
    return true;
}
BI(bi_halt1) {
    halt_now((int)need_int(a[0]));
    return true;
}
BI(bi_statistics) {
    const char *k = atoms[need_atom(a[0])].name;
    double t = pl_cputime();
    term v;
    if (!strcmp(k, "runtime") || !strcmp(k, "cputime") || !strcmp(k, "process_cputime") || !strcmp(k, "walltime") ||
        !strcmp(k, "real_time")) {
        static double last;
        sint ms = (sint)(t * 1000);
        if (!strcmp(k, "cputime")) v = make_float(t);
        else {
            term p[2] = {make_int(ms), make_int(ms - (sint)(last * 1000))};
            last = t;
            v = make_list(p, 2, a_nil);
        }
    } else if (!strcmp(k, "inferences"))
        v = make_int((sint)inferences);
    else if (!strcmp(k, "memory") || !strcmp(k, "global_stack") || !strcmp(k, "heapused")) {
        term p[2] = {make_int((sint)(Htop * 8)), make_int((sint)((Hcap - Htop) * 8))};
        v = make_list(p, 2, a_nil);
    } else
        dom_error("statistics_key", deref(a[0]));
    return unify(a[1], v);
}
BI(bi_get_time) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return unify(a[0], make_float(ts.tv_sec + ts.tv_nsec / 1e9));
}
BI(bi_sleep) {
    term t = deref(a[0]);
    double s = is_float(t) ? get_float(t) : (double)need_int(t);
    if (s > 0) usleep((useconds_t)(s * 1e6));
    return true;
}
BI(bi_shell2) {
    Buf b = {0};
    need_text(a[0], &b, "atom");
    streams_flush_all();
    int rc = system(b.s ? b.s : "");
    free(b.s);
    if (rc > 255) rc >>= 8;
    return unify(a[1], make_int(rc));
}
BI(bi_getenv) {
    Buf b = {0};
    need_text(a[0], &b, "atom");
    const char *v = getenv(b.s ? b.s : "");
    free(b.s);
    return v && unify(a[1], ATOM(v));
}
BI(bi_setenv) {
    Buf k = {0}, v = {0};
    need_text(a[0], &k, "atom");
    need_text(a[1], &v, "atom");
    setenv(k.s, v.s ? v.s : "", 1);
    free(k.s);
    free(v.s);
    return true;
}
BI(bi_exists_file) {
    Buf b = {0};
    need_text(a[0], &b, "atom");
    struct stat st;
    bool ok = stat(b.s ? b.s : "", &st) == 0 && !S_ISDIR(st.st_mode);
    free(b.s);
    return ok;
}
BI(bi_exists_dir) {
    Buf b = {0};
    need_text(a[0], &b, "atom");
    struct stat st;
    bool ok = stat(b.s ? b.s : "", &st) == 0 && S_ISDIR(st.st_mode);
    free(b.s);
    return ok;
}
BI(bi_delete_file) {
    Buf b = {0};
    need_text(a[0], &b, "atom");
    int rc = unlink(b.s ? b.s : "");
    free(b.s);
    if (rc) exist_error("file", deref(a[0]));
    return true;
}
BI(bi_random_between) {
    sint lo = need_int(a[0]), hi = need_int(a[1]);
    if (hi < lo) return false;
    uint64_t span = (uint64_t)(hi - lo) + 1;
    return unify(a[2], make_int(lo + (sint)(span ? pl_random() % span : pl_random())));
}
BI(bi_random1) { return unify(a[0], make_float((double)(pl_random() >> 11) / 9007199254740992.0)); }
BI(bi_set_seed) {
    term t = deref(a[0]);
    if (TAG(t) == TAG_STR && arity_of(t) == 1) pl_seed((uint64_t)need_int(H[VAL(t) + 1]));
    return true;
}
BI(bi_true) { return true; }
BI(bi_tab_dummy) { return true; }

void io_init(void);

void builtins_init(void) {
    reg_bi("var", 1, bi_var, true);
    reg_bi("nonvar", 1, bi_nonvar, true);
    reg_bi("atom", 1, bi_atom, true);
    reg_bi("number", 1, bi_number, true);
    reg_bi("integer", 1, bi_integer, true);
    reg_bi("float", 1, bi_float, true);
    reg_bi("atomic", 1, bi_atomic, true);
    reg_bi("compound", 1, bi_compound, true);
    reg_bi("callable", 1, bi_callable, true);
    reg_bi("is_list", 1, bi_is_list, true);
    reg_bi("string", 1, bi_string, true);
    reg_bi("ground", 1, bi_ground, true);
    reg_bi("is_stream", 1, bi_is_stream, true);
    reg_bi("=", 2, bi_unify, true);
    reg_bi("\\=", 2, bi_not_unify, true);
    reg_bi("unify_with_occurs_check", 2, bi_occurs_unify, true);
    reg_bi("==", 2, bi_eq, true);
    reg_bi("\\==", 2, bi_neq, true);
    reg_bi("@<", 2, bi_lt, true);
    reg_bi("@>", 2, bi_gt, true);
    reg_bi("@=<", 2, bi_le, true);
    reg_bi("@>=", 2, bi_ge, true);
    reg_bi("compare", 3, bi_compare, true);
    reg_bi("is", 2, bi_is, true);
    reg_bi("=:=", 2, bi_ar_eq, true);
    reg_bi("=\\=", 2, bi_ar_ne, true);
    reg_bi("<", 2, bi_ar_lt, true);
    reg_bi(">", 2, bi_ar_gt, true);
    reg_bi("=<", 2, bi_ar_le, true);
    reg_bi(">=", 2, bi_ar_ge, true);
    reg_bi("succ", 2, bi_succ, true);
    reg_bi("plus", 3, bi_plus, true);
    reg_bi("functor", 3, bi_functor, true);
    reg_bi("$arg", 3, bi_arg, true);
    reg_bi("=..", 2, bi_univ, true);
    reg_bi("copy_term", 2, bi_copy_term, true);
    reg_bi("setarg", 3, bi_setarg, true);
    reg_bi("nb_setarg", 3, bi_nb_setarg, true);
    reg_bi("term_variables", 2, bi_term_variables, true);
    reg_bi("numbervars", 3, bi_numbervars, true);
    reg_bi("atom_codes", 2, bi_atom_codes, true);
    reg_bi("atom_chars", 2, bi_atom_chars, true);
    reg_bi("char_code", 2, bi_char_code, true);
    reg_bi("atom_length", 2, bi_atom_length, true);
    reg_bi("number_codes", 2, bi_number_codes, true);
    reg_bi("number_chars", 2, bi_number_chars, true);
    reg_bi("atom_number", 2, bi_atom_number, true);
    reg_bi("number_string", 2, bi_number_string, true);
    reg_bi("atom_string", 2, bi_atom_string, true);
    reg_bi("string_chars", 2, bi_string_chars, true);
    reg_bi("string_codes", 2, bi_string_codes, true);
    reg_bi("string_to_atom", 2, bi_string_to_atom, true);
    reg_bi("string_code", 3, bi_string_code, true);
    reg_bi("string_length", 2, bi_string_length, true);
    reg_bi("text_to_string", 2, bi_text_to_string, true);
    reg_bi("$atom_concat", 3, bi_atom_concat, true);
    reg_bi("$string_concat", 3, bi_string_concat, true);
    reg_bi("$sub_text", 5, bi_sub_text, true);
    reg_bi("$text_length", 2, bi_text_length, true);
    reg_bi("upcase_atom", 2, bi_upcase_atom, true);
    reg_bi("downcase_atom", 2, bi_downcase_atom, true);
    reg_bi("string_upper", 2, bi_string_upper, true);
    reg_bi("string_lower", 2, bi_string_lower, true);
    reg_bi("term_to_atom", 2, bi_term_to_atom, true);
    reg_bi("term_string", 2, bi_term_string, true);
    reg_bi("atom_to_term", 3, bi_atom_to_term, true);
    reg_bi("atomic_list_concat", 2, bi_alc2, true);
    reg_bi("atomic_list_concat", 3, bi_alc3, true);
    reg_bi("split_string", 4, bi_split_string, true);
    reg_bi("char_type", 2, bi_char_type, true);
    reg_bi("code_type", 2, bi_code_type, true);
    reg_bi("sort", 2, bi_sort, true);
    reg_bi("msort", 2, bi_msort, true);
    reg_bi("keysort", 2, bi_keysort, true);
    reg_bi("sort", 4, bi_sort4, true);
    reg_bi("memberchk", 2, bi_memberchk, true);
    reg_bi("$skip_list", 3, bi_skip_list, true);
    reg_bi("$make_list", 2, bi_make_list, true);
    reg_bi("reverse", 2, bi_reverse, true);
    reg_bi("sum_list", 2, bi_sum_list, true);
    reg_bi("sumlist", 2, bi_sum_list, true);
    reg_bi("findall", 3, bi_findall, true);
    reg_bi("findall", 4, bi_findall4, true);
    reg_bi("forall", 2, bi_forall, true);
    reg_bi("throw", 1, bi_throw, true);
    reg_bi("assert", 1, bi_assertz, true);
    reg_bi("assertz", 1, bi_assertz, true);
    reg_bi("asserta", 1, bi_asserta, true);
    reg_bi("$clauses", 3, bi_clauses, true);
    reg_bi("$erase", 1, bi_erase, true);
    reg_bi("$modifiable", 1, bi_retract_check, true);
    reg_bi("dynamic", 1, bi_dynamic, true);
    reg_bi("discontiguous", 1, bi_discontiguous, true);
    reg_bi("abolish", 1, bi_abolish, true);
    reg_bi("$current_preds", 1, bi_current_preds, true);
    reg_bi("$pred_props", 2, bi_pred_props, true);
    reg_bi("nb_setval", 2, bi_nb_setval, true);
    reg_bi("b_setval", 2, bi_nb_setval, true);
    reg_bi("nb_getval", 2, bi_nb_getval, true);
    reg_bi("b_getval", 2, bi_nb_getval, true);
    reg_bi("nb_current", 2, bi_nb_current, true);
    reg_bi("set_prolog_flag", 2, bi_set_flag, true);
    reg_bi("$flags", 1, bi_flags, true);
    reg_bi("op", 3, bi_op, true);
    reg_bi("$ops", 1, bi_ops, true);
    reg_bi("halt", 0, bi_halt0, false);
    reg_bi("halt", 1, bi_halt1, false);
    reg_bi("statistics", 2, bi_statistics, true);
    reg_bi("get_time", 1, bi_get_time, true);
    reg_bi("sleep", 1, bi_sleep, true);
    reg_bi("shell", 2, bi_shell2, true);
    reg_bi("getenv", 2, bi_getenv, true);
    reg_bi("setenv", 2, bi_setenv, true);
    reg_bi("exists_file", 1, bi_exists_file, true);
    reg_bi("exists_directory", 1, bi_exists_dir, true);
    reg_bi("delete_file", 1, bi_delete_file, true);
    reg_bi("random_between", 3, bi_random_between, true);
    reg_bi("random", 1, bi_random1, true);
    reg_bi("set_random", 1, bi_set_seed, true);
    reg_bi("garbage_collect", 0, bi_true, true);
    reg_bi("style_check", 1, bi_tab_dummy, true);
    reg_bi("use_module", 1, bi_true, true);
    reg_bi("use_module", 2, bi_true, true);
    reg_bi("module", 2, bi_true, true);
    reg_bi("set_stream", 2, bi_true, true);
    reg_bi("license", 1, bi_true, true);
    (void)bi_number_vars_dummy;
    io_init();
}
