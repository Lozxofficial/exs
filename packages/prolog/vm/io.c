// Input and output builtins, format/2, consulting files, messages.
#include "pl.h"
#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define BI(name) static bool name(term *a)
sint need_int(term t);
void utf8_add(Buf *b, int c);
Stream *stream_open_fd(int fd, bool input);
void streams_flush_all(void);
void pred_wipe(Pred *p);
void disassemble(Clause *cl, Stream *s);


// --- writing ---
static bool out_term(Stream *s, term t, int flags) {
    write_out(s, t, flags);
    return true;
}
BI(bi_write) { return out_term(cur_out, a[0], W_NUMBERVARS); }
BI(bi_write2) { return out_term(stream_get(a[0], false), a[1], W_NUMBERVARS); }
BI(bi_print) { return out_term(cur_out, a[0], W_QUOTED | W_NUMBERVARS); }
BI(bi_print2) { return out_term(stream_get(a[0], false), a[1], W_QUOTED | W_NUMBERVARS); }
BI(bi_writeq) { return out_term(cur_out, a[0], W_QUOTED | W_NUMBERVARS); }
BI(bi_writeq2) { return out_term(stream_get(a[0], false), a[1], W_QUOTED | W_NUMBERVARS); }
// write_canonical names shared variables A, B, ... and the others _
static bool canonical(Stream *s, term t) {
    term *vars = NULL;
    size_t n = 0, cap = 0;
    void collect_vars_pub(term t, term **v, size_t *n, size_t *cap);
    collect_vars_pub(t, &vars, &n, &cap);
    size_t tr = TRtop, hb = HB;
    HB = (size_t)-1;
    sint next = 0;
    for (size_t i = 0; i < n; i++) {
        // count occurrences
        size_t count = 0;
        size_t stack_n = 1;
        term *st = malloc(sizeof(term) * 64);
        size_t stcap = 64;
        st[0] = t;
        while (stack_n) {
            term x = deref(st[--stack_n]);
            if (x == vars[i]) count++;
            else if (TAG(x) == TAG_STR) {
                size_t ar = arity_of(x);
                if (stack_n + ar > stcap) {
                    stcap = (stack_n + ar) * 2;
                    st = realloc(st, stcap * sizeof(term));
                }
                for (size_t k = 1; k <= ar; k++) st[stack_n++] = H[VAL(x) + k];
            }
        }
        free(st);
        term k = count > 1 ? MKINT(next++) : ATOM("_");
        bind(VAL(vars[i]), make_struct(functor_of(intern_z("$VAR$canonical"), 1), &k));
    }
    HB = hb;
    free(vars);
    write_out(s, t, W_QUOTED | W_IGNORE_OPS | W_CANON);
    undo_trail_to(tr);
    return true;
}
BI(bi_write_canonical) { return canonical(cur_out, a[0]); }
BI(bi_write_canonical2) { return canonical(stream_get(a[0], false), a[1]); }
BI(bi_writeln) {
    out_term(cur_out, a[0], W_NUMBERVARS);
    s_putc(cur_out, '\n');
    return true;
}
BI(bi_writeln2) {
    Stream *s = stream_get(a[0], false);
    out_term(s, a[1], W_NUMBERVARS);
    s_putc(s, '\n');
    return true;
}
static int wt_flags(term opts) {
    int f = 0;
    for (opts = deref(opts); TAG(opts) == TAG_STR && VAL(H[VAL(opts)]) == f_dot; opts = deref(H[VAL(opts) + 2])) {
        term o = deref(H[VAL(opts) + 1]);
        if (TAG(o) != TAG_STR || arity_of(o) != 1) continue;
        const char *n = atoms[functors[VAL(H[VAL(o)])].atom].name;
        bool on = deref(H[VAL(o) + 1]) == a_true;
        int bit = !strcmp(n, "quoted") ? W_QUOTED : !strcmp(n, "ignore_ops") ? W_IGNORE_OPS
                : !strcmp(n, "numbervars") ? W_NUMBERVARS : 0;
        if (on) f |= bit;
    }
    return f;
}
BI(bi_write_term) { return out_term(cur_out, a[0], wt_flags(a[1])); }
BI(bi_write_term3) { return out_term(stream_get(a[0], false), a[1], wt_flags(a[2])); }
BI(bi_nl) {
    s_putc(cur_out, '\n');
    return true;
}
BI(bi_nl1) {
    s_putc(stream_get(a[0], false), '\n');
    return true;
}
static void tab(Stream *s, term n) {
    sint k = INTVAL(eval_to_term(n));
    for (sint i = 0; i < k; i++) s_putc(s, ' ');
}
BI(bi_tab) {
    tab(cur_out, a[0]);
    return true;
}
BI(bi_tab2) {
    tab(stream_get(a[0], false), a[1]);
    return true;
}
static void put_char_(Stream *s, term c) {
    c = deref(c);
    if (TAG(c) == TAG_REF) inst_error();
    if (TAG(c) != TAG_ATM) type_error("character", c);
    s_write(s, ANAME(c), atoms[VAL(c)].len);
}
BI(bi_put_char) {
    put_char_(cur_out, a[0]);
    return true;
}
BI(bi_put_char2) {
    put_char_(stream_get(a[0], false), a[1]);
    return true;
}
static void put_code_(Stream *s, term c) {
    sint k = need_int(c);
    Buf b = {0};
    utf8_add(&b, (int)k);
    s_write(s, b.s, b.len);
    free(b.s);
}
BI(bi_put_code) {
    put_code_(cur_out, a[0]);
    return true;
}
BI(bi_put_code2) {
    put_code_(stream_get(a[0], false), a[1]);
    return true;
}
BI(bi_flush) {
    s_flush(cur_out);
    return true;
}
BI(bi_flush1) {
    s_flush(stream_get(a[0], false));
    return true;
}

// --- reading characters ---
static int get_utf8(Stream *s) {
    int c = s_getc(s);
    if (c < 0x80) return c;
    int n = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0, v = c & (0x3f >> n);
    while (n--) {
        int d = s_getc(s);
        if (d < 0) break;
        v = (v << 6) | (d & 0x3f);
    }
    return v;
}
static term char_term(int c, bool as_char) {
    if (c < 0) return as_char ? a_end_of_file : MKINT(-1);
    if (!as_char) return MKINT(c);
    Buf b = {0};
    utf8_add(&b, c);
    term t = MK(TAG_ATM, intern(b.s, b.len));
    free(b.s);
    return t;
}
static bool get_(Stream *s, term out, bool as_char, bool peek) {
    int c;
    if (peek) {
        c = s_peekc(s);
        if (c >= 0x80) { // decode without consuming: read and push back bytes
            int b[4], n = 0;
            b[n++] = s_getc(s);
            int more = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : 1;
            while (more-- && s_peekc(s) >= 0) b[n++] = s_getc(s);
            int v = b[0] & (0x3f >> (n - 1));
            for (int k = 1; k < n; k++) v = (v << 6) | (b[k] & 0x3f);
            while (n) s_ungetc(s, b[--n]);
            c = v;
        }
    } else
        c = get_utf8(s);
    return unify(out, char_term(c, as_char));
}
BI(bi_get_char) { return get_(cur_in, a[0], true, false); }
BI(bi_get_char2) { return get_(stream_get(a[0], true), a[1], true, false); }
BI(bi_peek_char) { return get_(cur_in, a[0], true, true); }
BI(bi_peek_char2) { return get_(stream_get(a[0], true), a[1], true, true); }
BI(bi_get_code) { return get_(cur_in, a[0], false, false); }
BI(bi_get_code2) { return get_(stream_get(a[0], true), a[1], false, false); }
BI(bi_peek_code) { return get_(cur_in, a[0], false, true); }
BI(bi_peek_code2) { return get_(stream_get(a[0], true), a[1], false, true); }
BI(bi_at_eos) { return s_peekc(cur_in) < 0; }
BI(bi_at_eos1) { return s_peekc(stream_get(a[0], true)) < 0; }
// read_line_to_string(+S, -Str), read_line_to_codes(+S, -Codes)
static bool read_line(Stream *s, term out, int mode) {
    Buf b = {0};
    int c = s_getc(s);
    if (c < 0) return unify(out, mode ? MKINT(-1) : a_end_of_file);
    while (c >= 0 && c != '\n') {
        buf_addc(&b, c);
        c = s_getc(s);
    }
    if (b.len && b.s[b.len - 1] == '\r') b.len--;
    term r = mode ? list_from_codes(b.s ? b.s : "", b.len, false) : make_string(b.s ? b.s : "", b.len);
    free(b.s);
    return unify(out, r);
}
BI(bi_read_line_string) { return read_line(stream_get(a[0], true), a[1], 0); }
BI(bi_read_line_codes) { return read_line(stream_get(a[0], true), a[1], 1); }

// --- reading terms ---
static bool read_opts(Stream *s, term t, term opts) {
    ReadInfo ri;
    term r = read_term(s, &ri);
    for (opts = deref(opts); TAG(opts) == TAG_STR && VAL(H[VAL(opts)]) == f_dot; opts = deref(H[VAL(opts) + 2])) {
        term o = deref(H[VAL(opts) + 1]);
        if (TAG(o) != TAG_STR || arity_of(o) != 1) continue;
        const char *n = atoms[functors[VAL(H[VAL(o)])].atom].name;
        if (!strcmp(n, "variable_names") && !unify(H[VAL(o) + 1], ri.varnames)) return false;
        if (!strcmp(n, "variables") && !unify(H[VAL(o) + 1], ri.variables)) return false;
        if (!strcmp(n, "singletons") && !unify(H[VAL(o) + 1], ri.singletons)) return false;
    }
    return unify(t, r);
}
BI(bi_read) { return read_opts(cur_in, a[0], a_nil); }
BI(bi_read2) { return read_opts(stream_get(a[0], true), a[1], a_nil); }
BI(bi_read_term) { return read_opts(cur_in, a[0], a[1]); }
BI(bi_read_term3) { return read_opts(stream_get(a[0], true), a[1], a[2]); }
BI(bi_read_term_from_atom) {
    Buf b = {0};
    if (!text_of(a[0], &b)) type_error("atom", deref(a[0]));
    term r = parse_atom_text(b.s ? b.s : "", b.len, NULL);
    free(b.s);
    return unify(a[1], r);
}

// parses text as a term; false on a syntax error (no exception)
bool try_parse(const char *s, size_t n, term *out) {
    Buf b = {0};
    buf_add(&b, s, n);
    term str = make_string(b.s, b.len);
    free(b.s);
    term v = new_var();
    term args[2] = {str, v};
    term g = make_struct(functor_of(intern_z("$try_parse"), 2), args);
    int rc = solve_start(g);
    solve_end();
    if (rc != 1) return false;
    *out = deref(v);
    return true;
}
BI(bi_parse_text) { // '$parse_text'(+String, -Term) throws on syntax errors
    size_t n;
    term s = deref(a[0]);
    const char *p = string_data(s, &n);
    return unify(a[1], parse_atom_text(p, n, NULL));
}

// --- streams ---
BI(bi_open4) {
    Buf path = {0};
    if (!text_of(a[0], &path)) {
        if (TAG(deref(a[0])) == TAG_REF) inst_error();
        dom_error("source_sink", deref(a[0]));
    }
    const char *mode = atoms[need_atom(a[1])].name;
    int fd;
    bool input = false;
    if (!strcmp(mode, "read")) {
        fd = open(path.s, O_RDONLY);
        input = true;
    } else if (!strcmp(mode, "write"))
        fd = open(path.s, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    else if (!strcmp(mode, "append"))
        fd = open(path.s, O_WRONLY | O_CREAT | O_APPEND, 0644);
    else
        dom_error("io_mode", deref(a[1]));
    if (fd < 0) {
        free(path.s);
        if (input) exist_error("source_sink", deref(a[0]));
        perm_error("open", "source_sink", deref(a[0]));
    }
    Stream *s = stream_open_fd(fd, input);
    s->path = path.s;
    term opts = deref(a[3]);
    for (; TAG(opts) == TAG_STR && VAL(H[VAL(opts)]) == f_dot; opts = deref(H[VAL(opts) + 2])) {
        term o = deref(H[VAL(opts) + 1]);
        if (TAG(o) == TAG_STR && arity_of(o) == 1 && !strcmp(atoms[functors[VAL(H[VAL(o)])].atom].name, "alias"))
            s->alias = need_atom(H[VAL(o) + 1]);
    }
    return unify(a[2], stream_term(s));
}
BI(bi_open3) {
    term b[4] = {a[0], a[1], a[2], a_nil};
    return bi_open4(b);
}
BI(bi_close) {
    stream_close(stream_get(a[0], false) ? stream_get(a[0], false) : NULL);
    return true;
}
static Stream *any_stream(term t) {
    t = deref(t);
    if (TAG(t) == TAG_ATM && !strcmp(ANAME(t), "user_input")) return s_user_in;
    Stream *s;
    // either direction
    if (TAG(t) == TAG_STR && VAL(H[VAL(t)]) == f_stream) {
        extern Stream *stream_by_id(size_t);
        s = stream_by_id((size_t)INTVAL(deref(H[VAL(t) + 1])));
        if (!s) exist_error("stream", t);
        return s;
    }
    if (TAG(t) == TAG_ATM) {
        const char *n = ANAME(t);
        if (!strcmp(n, "user_output")) return s_user_out;
        if (!strcmp(n, "user_error")) return s_user_err;
        extern size_t stream_count(void);
        extern Stream *stream_by_id(size_t);
        for (size_t i = 0; i < stream_count(); i++) {
            s = stream_by_id(i);
            if (s && s->alias == VAL(t)) return s;
        }
    }
    if (TAG(t) == TAG_REF) inst_error();
    exist_error("stream", t);
}
BI(bi_close1) {
    stream_close(any_stream(a[0]));
    return true;
}
BI(bi_close2) {
    stream_close(any_stream(a[0]));
    return true;
}
BI(bi_current_input) { return unify(a[0], stream_term(cur_in)); }
BI(bi_current_output) { return unify(a[0], stream_term(cur_out)); }
BI(bi_set_input) {
    cur_in = stream_get(a[0], true);
    return true;
}
BI(bi_set_output) {
    cur_out = stream_get(a[0], false);
    return true;
}
// '$mem_out'(-S), '$mem_text'(+S, +Kind, -Text) closes S
BI(bi_mem_out) { return unify(a[0], stream_term(mem_out())); }
BI(bi_mem_text) {
    Stream *s = any_stream(a[0]);
    const char *k = atoms[need_atom(a[1])].name;
    const char *p = s->mem.s ? s->mem.s : "";
    size_t n = s->mem.len;
    term r = !strcmp(k, "atom") ? MK(TAG_ATM, intern(p, n)) : !strcmp(k, "string") ? make_string(p, n)
           : !strcmp(k, "codes") ? list_from_codes(p, n, false) : list_from_codes(p, n, true);
    stream_close(s);
    return unify(a[2], r);
}
BI(bi_stream_property_alias) { // '$stream_file'(S, File)
    Stream *s = any_stream(a[0]);
    return s->path && unify(a[1], ATOM(s->path));
}

// --- format/2 ---
static term fmt_next(term *args) {
    term l = deref(*args);
    if (TAG(l) != TAG_STR || VAL(H[VAL(l)]) != f_dot) {
        term e[2] = {ATOM("format"), ATOM("not enough arguments")};
        throw_term(make_struct(f_error, e));
    }
    *args = H[VAL(l) + 2];
    return deref(H[VAL(l) + 1]);
}
static _Noreturn void fmt_error(const char *msg) {
    term f[2] = {ATOM(msg), a_nil};
    term e[2] = {make_struct(functor_of(intern_z("format"), 2), f), new_var()};
    throw_term(make_struct(f_error, e));
}
static void insert_commas(Buf *out, const char *digits, size_t n, int group, char sep) {
    size_t start = 0;
    if (n && digits[0] == '-') {
        buf_addc(out, '-');
        start = 1;
    }
    size_t len = n - start;
    for (size_t i = 0; i < len; i++) {
        buf_addc(out, digits[start + i]);
        size_t left = len - 1 - i;
        if (left && left % group == 0) buf_addc(out, sep);
    }
}
void format_big(Buf *b, term t);
static void do_format(Stream *s, term fmtt, term args) {
    Buf f = {0};
    term ft = deref(fmtt);
    if (!text_of(ft, &f)) type_error("text", ft);
    args = deref(args);
    if (args != a_nil && (TAG(args) != TAG_STR || VAL(H[VAL(args)]) != f_dot)) args = make_list(&args, 1, a_nil);
    Buf out = {0};
    // column handling: text since the last column stop, with fill points
    size_t seg = 0;
    struct {
        size_t pos;
        char c;
    } fills[16];
    int nfills = 0;
    int start_col = s->col;
    const char *p = f.s ? f.s : "";
    size_t n = f.len;
    for (size_t i = 0; i < n; i++) {
        char c = p[i];
        if (c != '~') {
            buf_addc(&out, c);
            if (c == '\n') {
                seg = out.len;
                start_col = 0;
                nfills = 0;
            }
            continue;
        }
        if (++i >= n) fmt_error("truncated format");
        int num = -1;
        char fillc = ' ';
        if (p[i] == '*') {
            num = (int)need_int(fmt_next(&args));
            i++;
        } else if (p[i] == '`') {
            fillc = p[i + 1];
            i += 2;
            num = (uint8_t)fillc;
        } else if (isdigit((uint8_t)p[i])) {
            num = 0;
            while (i < n && isdigit((uint8_t)p[i])) num = num * 10 + (p[i++] - '0');
        }
        if (i >= n) fmt_error("truncated format");
        char d = p[i];
        switch (d) {
        case 'w':
        case 'p':
        case 'q':
        case 'a': {
            term t = fmt_next(&args);
            if (d == 'a' && TAG(t) == TAG_REF) inst_error();
            write_term(&out, t, d == 'q' || d == 'p' ? W_QUOTED | W_NUMBERVARS : W_NUMBERVARS, 1200);
            break;
        }
        case 'd':
        case 'D': {
            term t = fmt_next(&args);
            if (TAG(t) == TAG_REF) inst_error();
            if (!is_int(t)) {
                if (is_number(t)) t = eval_to_term(t);
                if (!is_int(t)) fmt_error("~d expects an integer argument");
            }
            Buf dg = {0};
            if (TAG(t) == TAG_INT) format_int(&dg, INTVAL(t));
            else format_big(&dg, t);
            if (num > 0) { // insert a decimal point num digits from the right
                bool neg = dg.s[0] == '-';
                size_t len = dg.len - neg;
                Buf x = {0};
                if (neg) buf_addc(&x, '-');
                if (len <= (size_t)num) {
                    buf_adds(&x, "0.");
                    for (size_t k = len; k < (size_t)num; k++) buf_addc(&x, '0');
                    buf_add(&x, dg.s + neg, len);
                } else {
                    size_t ip = len - (size_t)num;
                    if (d == 'D') insert_commas(&x, dg.s + neg, ip, 3, ',');
                    else buf_add(&x, dg.s + neg, ip);
                    buf_addc(&x, '.');
                    buf_add(&x, dg.s + neg + ip, (size_t)num);
                }
                buf_add(&out, x.s, x.len);
                free(x.s);
            } else if (d == 'D')
                insert_commas(&out, dg.s, dg.len, 3, ',');
            else
                buf_add(&out, dg.s, dg.len);
            free(dg.s);
            break;
        }
        case 'f':
        case 'e':
        case 'g': {
            term t = fmt_next(&args);
            if (TAG(t) == TAG_REF) inst_error();
            t = eval_to_term(t);
            double v;
            if (is_float(t)) v = get_float(t);
            else {
                sint k;
                v = get_int(t, &k) ? (double)k : 0;
                if (!get_int(t, &k)) {
                    // a big integer with ~Nf: print it exactly
                    format_big(&out, t);
                    if (d == 'f' && num != 0) {
                        buf_addc(&out, '.');
                        for (int z = 0; z < (num < 0 ? 6 : num); z++) buf_addc(&out, '0');
                    }
                    break;
                }
            }
            char spec[16], tmp[512];
            snprintf(spec, sizeof spec, "%%.%d%c", num < 0 ? 6 : num, d);
            snprintf(tmp, sizeof tmp, spec, v);
            buf_adds(&out, tmp);
            break;
        }
        case 'n':
            for (int k = 0; k < (num < 0 ? 1 : num); k++) buf_addc(&out, '\n');
            seg = out.len;
            start_col = 0;
            nfills = 0;
            break;
        case 'c': {
            sint code = need_int(fmt_next(&args));
            for (int k = 0; k < (num < 0 ? 1 : num); k++) utf8_add(&out, (int)code);
            break;
        }
        case 'r':
        case 'R': {
            term t = fmt_next(&args);
            sint v = need_int(t);
            if (num < 2 || num > 36) fmt_error("~r requires a radix 2..36");
            char tmp[80];
            int k = 0;
            bool neg = v < 0;
            uint64_t m = neg ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
            do {
                int dd = (int)(m % (uint64_t)num);
                tmp[k++] = (char)(dd < 10 ? '0' + dd : (d == 'r' ? 'a' : 'A') + dd - 10);
                m /= (uint64_t)num;
            } while (m);
            if (neg) buf_addc(&out, '-');
            while (k) buf_addc(&out, tmp[--k]);
            break;
        }
        case 's': {
            term t = fmt_next(&args);
            Buf x = {0};
            if (!text_of(t, &x)) fmt_error("~s expects a string");
            buf_add(&out, x.s ? x.s : "", x.len);
            free(x.s);
            break;
        }
        case '~': buf_addc(&out, '~'); break;
        case 'i': fmt_next(&args); break;
        case 't':
            if (nfills < 16) {
                fills[nfills].pos = out.len;
                fills[nfills].c = num >= 0 ? (char)num : ' ';
                nfills++;
            }
            break;
        case '|':
        case '+': {
            // the column the segment should end at
            size_t seglen = 0;
            for (size_t k = seg; k < out.len; k++)
                if (((uint8_t)out.s[k] & 0xc0) != 0x80) seglen++;
            int col_now = start_col + (int)seglen;
            int target;
            if (d == '+') target = start_col + (num < 0 ? 8 : num);
            else target = num < 0 ? col_now : num;
            if (target > col_now) {
                int pad = target - col_now;
                if (!nfills) { // pad on the right (left-aligned text)
                    fills[0].pos = d == '+' ? seg : out.len;
                    fills[0].c = ' ';
                    nfills = 1;
                    if (d == '+') fills[0].pos = seg; // ~+ without ~t right-aligns
                }
                // spread the padding over the fill points, the rest to the last one
                Buf x = {0};
                size_t prev = seg;
                buf_add(&x, out.s + 0, seg);
                for (int k = 0; k < nfills; k++) {
                    buf_add(&x, out.s + prev, fills[k].pos - prev);
                    int share = pad / nfills + (k == nfills - 1 ? pad % nfills : 0);
                    for (int z = 0; z < share; z++) buf_addc(&x, fills[k].c);
                    prev = fills[k].pos;
                }
                buf_add(&x, out.s + prev, out.len - prev);
                free(out.s);
                out = x;
                col_now = target;
            }
            start_col = col_now;
            seg = out.len;
            nfills = 0;
            break;
        }
        default: {
            free(out.s);
            free(f.s);
            char m[64];
            snprintf(m, sizeof m, "unknown directive ~%c", d);
            fmt_error(m);
        }
        }
    }
    free(f.s);
    if (deref(args) != a_nil) {
        free(out.s);
        fmt_error("too many arguments");
    }
    if (out.len) s_write(s, out.s, out.len);
    free(out.s);
}
BI(bi_format1) {
    do_format(cur_out, a[0], a_nil);
    return true;
}
BI(bi_format2) {
    do_format(cur_out, a[0], a[1]);
    return true;
}
BI(bi_format3) {
    term sink = deref(a[0]);
    if (TAG(sink) == TAG_STR && arity_of(sink) == 1) {
        const char *k = atoms[functors[VAL(H[VAL(sink)])].atom].name;
        if (!strcmp(k, "atom") || !strcmp(k, "string") || !strcmp(k, "codes") || !strcmp(k, "chars")) {
            Stream *s = mem_out();
            do_format(s, a[1], a[2]);
            term r = !strcmp(k, "atom") ? MK(TAG_ATM, intern(s->mem.s ? s->mem.s : "", s->mem.len))
                   : !strcmp(k, "string") ? make_string(s->mem.s ? s->mem.s : "", s->mem.len)
                                          : list_from_codes(s->mem.s ? s->mem.s : "", s->mem.len, k[1] == 'h');
            stream_close(s);
            return unify(H[VAL(sink) + 1], r);
        }
    }
    do_format(stream_get(sink, false), a[1], a[2]);
    return true;
}

// --- messages ---
static void msg_term(Buf *b, term t) { write_term(b, t, W_QUOTED | W_NUMBERVARS, 1200); }

static const char *kind_article(term t) {
    t = deref(t);
    if (TAG(t) == TAG_REF) return "an unbound variable";
    if (is_int(t)) return "an integer";
    if (is_float(t)) return "a float";
    if (is_string(t)) return "a string";
    if (TAG(t) == TAG_ATM) return t == a_nil ? "an empty_list" : "an atom";
    if (TAG(t) == TAG_STR) return VAL(H[VAL(t)]) == f_dot ? "a list" : "a compound";
    return "a term";
}

void message_of(Buf *b, term ball) {
    ball = deref(ball);
    if (TAG(ball) == TAG_STR && VAL(H[VAL(ball)]) == f_error) {
        term e = deref(H[VAL(ball) + 1]), ctx = deref(H[VAL(ball) + 2]);
        // where: context(Name/Arity, _)
        if (TAG(ctx) == TAG_STR && arity_of(ctx) == 2 && !strcmp(atoms[functors[VAL(H[VAL(ctx)])].atom].name, "context")) {
            term pi = deref(H[VAL(ctx) + 1]);
            if (TAG(pi) == TAG_STR && VAL(H[VAL(pi)]) == f_slash) {
                write_term(b, H[VAL(pi) + 1], W_QUOTED, 0);
                buf_adds(b, "/");
                write_term(b, H[VAL(pi) + 2], 0, 0);
                buf_adds(b, ": ");
            } else if (TAG(pi) != TAG_REF) {
                msg_term(b, pi);
                buf_adds(b, ": ");
            }
        }
        const char *n = TAG(e) == TAG_ATM ? ANAME(e) : TAG(e) == TAG_STR ? atoms[functors[VAL(H[VAL(e)])].atom].name : "";
        size_t ar = arity_of(e);
        if (!strcmp(n, "instantiation_error")) buf_adds(b, "Arguments are not sufficiently instantiated");
        else if (!strcmp(n, "existence_error") && ar == 2 && deref(H[VAL(e) + 1]) == ATOM("procedure")) {
            buf_adds(b, "Unknown procedure: ");
            msg_term(b, H[VAL(e) + 2]);
        } else if (!strcmp(n, "existence_error") && ar == 2) {
            buf_adds(b, "");
            msg_term(b, H[VAL(e) + 1]);
            buf_adds(b, " `");
            msg_term(b, H[VAL(e) + 2]);
            buf_adds(b, "' does not exist");
        } else if (!strcmp(n, "type_error") && ar == 2 && deref(H[VAL(e) + 1]) == ATOM("evaluable")) {
            buf_adds(b, "Arithmetic: evaluable `");
            msg_term(b, H[VAL(e) + 2]);
            buf_adds(b, "' does not exist");
        } else if (!strcmp(n, "type_error") && ar == 2) {
            buf_adds(b, "Type error: `");
            msg_term(b, H[VAL(e) + 1]);
            buf_adds(b, "' expected, found `");
            msg_term(b, H[VAL(e) + 2]);
            buf_printf(b, "' (%s)", kind_article(H[VAL(e) + 2]));
        } else if (!strcmp(n, "domain_error") && ar == 2) {
            buf_adds(b, "Domain error: `");
            msg_term(b, H[VAL(e) + 1]);
            buf_adds(b, "' expected, found `");
            msg_term(b, H[VAL(e) + 2]);
            buf_adds(b, "'");
        } else if (!strcmp(n, "evaluation_error") && ar == 1) {
            buf_adds(b, "Arithmetic: evaluation error: ");
            msg_term(b, H[VAL(e) + 1]);
        } else if (!strcmp(n, "permission_error") && ar == 3) {
            buf_adds(b, "No permission to ");
            msg_term(b, H[VAL(e) + 1]);
            buf_adds(b, " ");
            msg_term(b, H[VAL(e) + 2]);
            buf_adds(b, " `");
            msg_term(b, H[VAL(e) + 3]);
            buf_adds(b, "'");
        } else if (!strcmp(n, "representation_error") && ar == 1) {
            buf_adds(b, "Cannot represent due to `");
            msg_term(b, H[VAL(e) + 1]);
            buf_adds(b, "'");
        } else if (!strcmp(n, "resource_error") && ar == 1) {
            buf_adds(b, "Not enough resources: ");
            msg_term(b, H[VAL(e) + 1]);
        } else if (!strcmp(n, "syntax_error") && ar == 1) {
            buf_adds(b, "Syntax error: ");
            term m = deref(H[VAL(e) + 1]);
            if (TAG(m) == TAG_ATM) buf_adds(b, ANAME(m));
            else msg_term(b, m);
            if (TAG(ctx) == TAG_STR && arity_of(ctx) == 1) {
                buf_adds(b, " (line ");
                msg_term(b, H[VAL(ctx) + 1]);
                buf_adds(b, ")");
            }
        } else if (!strcmp(n, "format") && ar == 2) {
            buf_adds(b, "Format error: ");
            term m = deref(H[VAL(e) + 1]);
            if (TAG(m) == TAG_ATM) buf_adds(b, ANAME(m));
            else msg_term(b, m);
        } else {
            buf_adds(b, "Unknown error term: ");
            msg_term(b, e);
        }
        return;
    }
    buf_adds(b, "Unhandled exception: Unknown message: ");
    msg_term(b, ball);
}

void print_exception(Stream *s, term ball) {
    Buf b = {0};
    message_of(&b, ball);
    s_flush(s_user_out);
    if (s_user_out->col) s_putc(s_user_out, '\n'), s_flush(s_user_out);
    s_puts(s, "ERROR: ");
    s_write(s, b.s, b.len);
    s_putc(s, '\n');
    s_flush(s);
    free(b.s);
}
BI(bi_print_message) {
    term kind = deref(a[0]);
    Buf b = {0};
    if (kind == ATOM("silent") || kind == ATOM("informational")) return true;
    term m = deref(a[1]);
    if (TAG(m) == TAG_STR && !strcmp(atoms[functors[VAL(H[VAL(m)])].atom].name, "format") && arity_of(m) == 2) {
        Stream *ms = mem_out();
        do_format(ms, H[VAL(m) + 1], H[VAL(m) + 2]);
        buf_add(&b, ms->mem.s ? ms->mem.s : "", ms->mem.len);
        stream_close(ms);
    } else
        message_of(&b, m);
    s_flush(s_user_out);
    s_puts(s_user_err, kind == ATOM("error") ? "ERROR: " : kind == ATOM("warning") ? "Warning: " : "");
    s_write(s_user_err, b.s, b.len);
    s_putc(s_user_err, '\n');
    s_flush(s_user_err);
    free(b.s);
    return true;
}
BI(bi_message_text) { // '$message_text'(+Ball, -Atom)
    Buf b = {0};
    message_of(&b, a[0]);
    term r = MK(TAG_ATM, intern(b.s ? b.s : "", b.len));
    free(b.s);
    return unify(a[1], r);
}

// --- listing ---
static void portray(Stream *s, term cl) {
    // name the variables A, B, ... and write in clause layout
    term v = new_var();
    term args[3] = {cl, MKINT(0), v};
    (void)args;
    term *vars = NULL;
    size_t n = 0, cap = 0;
    extern void collect_vars_pub(term t, term **v, size_t *n, size_t *cap);
    collect_vars_pub(cl, &vars, &n, &cap);
    for (size_t i = 0; i < n; i++) {
        term k = MKINT((sint)i);
        bind(VAL(vars[i]), make_struct(f_var, &k));
    }
    free(vars);
    cl = deref(cl);
    Buf b = {0};
    int fl = W_QUOTED | W_NUMBERVARS | W_SPACING;
    if (TAG(cl) == TAG_STR && VAL(H[VAL(cl)]) == f_neck2 && deref(H[VAL(cl) + 2]) != a_true) {
        write_term(&b, H[VAL(cl) + 1], fl, 1199);
        buf_adds(&b, " :-");
        term body = deref(H[VAL(cl) + 2]);
        // one goal per line
        for (;;) {
            buf_adds(&b, "\n    ");
            if (TAG(body) == TAG_STR && VAL(H[VAL(body)]) == f_comma) {
                write_term(&b, H[VAL(body) + 1], fl, 999);
                buf_addc(&b, ',');
                body = deref(H[VAL(body) + 2]);
                continue;
            }
            write_term(&b, body, fl, 999);
            break;
        }
    } else {
        if (TAG(cl) == TAG_STR && VAL(H[VAL(cl)]) == f_neck2) cl = H[VAL(cl) + 1];
        write_term(&b, cl, fl, 1199);
    }
    buf_adds(&b, ".\n");
    s_write(s, b.s, b.len);
    free(b.s);
}
BI(bi_portray_clause) {
    portray(cur_out, a[0]);
    return true;
}
static void list_pred(Pred *p, bool vm) {
    Functor *f = &functors[p->fun];
    if (p->dynamic) {
        Buf b = {0};
        buf_adds(&b, ":- dynamic ");
        write_term(&b, MK(TAG_ATM, f->atom), W_QUOTED, 999);
        buf_printf(&b, "/%u.\n\n", f->arity);
        s_write(cur_out, b.s, b.len);
        free(b.s);
    }
    for (Clause *c = p->first; c; c = c->next) {
        if (c->died) continue;
        size_t h = Htop;
        portray(cur_out, block_to_heap(c->src));
        if (vm) disassemble(c, cur_out);
        Htop = h;
    }
    s_putc(cur_out, '\n');
}
static bool listing(term spec, bool vm) {
    spec = deref(spec);
    uint32_t name;
    int ar = -1;
    if (TAG(spec) == TAG_STR && VAL(H[VAL(spec)]) == f_slash) {
        name = need_atom(H[VAL(spec) + 1]);
        ar = (int)need_int(H[VAL(spec) + 2]);
    } else
        name = need_atom(spec);
    for (size_t f = 0; f < nfunctors; f++) {
        Pred *p = functors[f].pred;
        if (!p || functors[f].atom != name || (ar >= 0 && functors[f].arity != (uint32_t)ar)) continue;
        if (p->kind != P_USER) continue;
        list_pred(p, vm);
    }
    return true;
}
BI(bi_listing1) { return listing(a[0], false); }
BI(bi_vm_listing) { return listing(a[0], true); }
BI(bi_listing0) {
    for (size_t f = 0; f < nfunctors; f++) {
        Pred *p = functors[f].pred;
        if (!p || p->kind != P_USER || p->lib || atoms[functors[f].atom].name[0] == '$') continue;
        if (!p->nclauses && !p->dynamic) continue;
        list_pred(p, false);
    }
    return true;
}

// --- consulting ---
static uint32_t load_counter;
static uint32_t cur_load;
static bool loading_lib;
static const char *cur_file = "user";
static Block **init_blocks;
static size_t ninit;
Block *main_goal; // initialization(G, main)

static void warn_at(const char *file, int line, const char *msg, term t) {
    Buf b = {0};
    buf_printf(&b, "Warning: %s:%d:\nWarning:    %s", file, line, msg);
    if (t) write_term(&b, t, W_QUOTED, 1200);
    buf_addc(&b, '\n');
    s_flush(s_user_out);
    s_write(s_user_err, b.s, b.len);
    s_flush(s_user_err);
    free(b.s);
}
static void error_at(const char *file, int line, term ball) {
    Buf b = {0};
    message_of(&b, ball);
    s_flush(s_user_out);
    Buf o = {0};
    buf_printf(&o, "ERROR: %s:%d:\nERROR:    %s\n", file, line, b.s);
    s_write(s_user_err, o.s, o.len);
    s_flush(s_user_err);
    free(b.s);
    free(o.s);
}

static bool add_program_clause(term cl, const char *file, int line) {
    cl = deref(cl);
    term head = cl;
    if (TAG(cl) == TAG_STR && VAL(H[VAL(cl)]) == f_neck2) head = deref(H[VAL(cl) + 1]);
    while (TAG(head) == TAG_STR && VAL(H[VAL(head)]) == f_colon) head = deref(H[VAL(head) + 2]);
    if (TAG(head) == TAG_REF) inst_error();
    if (!is_callable(head)) type_error("callable", head);
    Pred *p = pred_of(term_functor(head));
    if (p->kind == P_BUILTIN || p->kind == P_CONTROL) {
        term pi[2] = {MK(TAG_ATM, functors[p->fun].atom), MKINT(functors[p->fun].arity)};
        perm_error("modify", "static_procedure", make_struct(f_slash, pi));
    }
    if (p->load_id != cur_load) {
        // first clause from this load: replace the old definition
        if (!p->dynamic || p->lib) pred_wipe(p);
        if (p->lib && !loading_lib) p->dynamic = 0;
        p->lib = loading_lib;
        p->load_id = cur_load;
        p->file = file;
    }
    (void)line;
    Clause *c = compile_clause(cl);
    add_clause(c, false);
    return true;
}

// handles one term read from a file: directive or clause
static void load_term(term t, ReadInfo *ri, const char *file) {
    t = deref(t);
    if (TAG(t) == TAG_STR && VAL(H[VAL(t)]) == f_neck1) {
        term d = deref(H[VAL(t) + 1]);
        // initialization(G) runs after the file is loaded; initialization(G, main) is the program's main
        if (TAG(d) == TAG_STR && !strcmp(atoms[functors[VAL(H[VAL(d)])].atom].name, "initialization")) {
            if (arity_of(d) == 2 && deref(H[VAL(d) + 2]) == ATOM("main")) {
                free(main_goal);
                main_goal = block_of(H[VAL(d) + 1]);
                return;
            }
            init_blocks = realloc(init_blocks, (ninit + 1) * sizeof(Block *));
            init_blocks[ninit++] = block_of(H[VAL(d) + 1]);
            return;
        }
        int rc = solve_start(d);
        solve_end();
        if (rc < 0) error_at(file, ri->line, block_to_heap(pl_ball));
        else if (rc == 0) warn_at(file, ri->line, "Goal (directive) failed: user:", d);
        return;
    }
    if (TAG(t) == TAG_STR && VAL(H[VAL(t)]) == functor_of(intern_z("?-"), 1)) {
        term d = H[VAL(t) + 1];
        int rc = solve_start(d);
        solve_end();
        if (rc < 0) error_at(file, ri->line, block_to_heap(pl_ball));
        return;
    }
    if (!loading_lib && deref(ri->singletons) != a_nil) {
        // report the names: [X,Y]
        term names = a_nil;
        term items[64];
        size_t n = 0;
        for (term l = deref(ri->singletons); TAG(l) == TAG_STR && n < 64; l = deref(H[VAL(l) + 2])) {
            term eq = deref(H[VAL(l) + 1]);
            items[n++] = H[VAL(eq) + 1 - 0];
        }
        names = make_list(items, n, a_nil);
        (void)names;
        Buf b = {0};
        buf_adds(&b, "[");
        size_t k = 0;
        for (term l = deref(ri->singletons); TAG(l) == TAG_STR; l = deref(H[VAL(l) + 2]), k++) {
            term eq = deref(H[VAL(l) + 1]);
            if (k) buf_addc(&b, ',');
            buf_adds(&b, ANAME(deref(H[VAL(eq) + 1])));
        }
        buf_adds(&b, "]");
        Buf m = {0};
        buf_printf(&m, "Singleton variables: %s", b.s);
        warn_at(file, ri->line, m.s, 0);
        free(b.s);
        free(m.s);
    }
    // term_expansion/2 and DCG rules
    Pred *te = functors[functor_of(intern_z("term_expansion"), 2)].pred;
    if ((te && te->kind == P_USER && te->nclauses) || (TAG(t) == TAG_STR && VAL(H[VAL(t)]) == f_dcg)) {
        term out = new_var();
        term args[2] = {t, out};
        term g = make_struct(functor_of(intern_z("$expand_term"), 2), args);
        int rc = solve_start(g);
        solve_end();
        if (rc < 0) {
            error_at(file, ri->line, block_to_heap(pl_ball));
            return;
        }
        if (rc == 1) {
            term x = deref(out);
            if (TAG(x) == TAG_STR && VAL(H[VAL(x)]) == f_dot) {
                for (; TAG(x) == TAG_STR && VAL(H[VAL(x)]) == f_dot; x = deref(H[VAL(x) + 2])) {
                    term c = deref(H[VAL(x) + 1]);
                    if (TAG(c) == TAG_STR && VAL(H[VAL(c)]) == f_neck1) load_term(c, ri, file);
                    else add_program_clause(c, file, ri->line);
                }
                return;
            }
            if (x == a_nil) return;
            t = x;
            if (TAG(t) == TAG_STR && VAL(H[VAL(t)]) == f_neck1) {
                load_term(t, ri, file);
                return;
            }
        }
    }
    add_program_clause(t, file, ri->line);
}

// one term at a time, each inside its own catch so errors don't stop the load
BI(bi_load_term) { // '$load_term'(+StreamTerm, -Done)
    Stream *s = any_stream(a[0]);
    ReadInfo ri;
    term t = read_term(s, &ri);
    if (t == a_end_of_file) return unify(a[1], a_true);
    load_term(t, &ri, cur_file);
    return unify(a[1], a_fail);
}

bool consult_stream(Stream *s, const char *name) {
    uint32_t saved_load = cur_load;
    const char *saved_file = cur_file;
    Block **saved_init = init_blocks;
    size_t saved_ninit = ninit;
    init_blocks = NULL;
    ninit = 0;
    cur_load = ++load_counter;
    cur_file = name;
    for (;;) {
        size_t h = Htop;
        term done = new_var();
        term args[2] = {stream_term(s), done};
        term g = make_struct(functor_of(intern_z("$load_term"), 2), args);
        int rc = solve_start(g);
        solve_end();
        if (rc < 0) {
            term ball = block_to_heap(pl_ball);
            error_at(name, s->line, ball);
            continue;
        }
        if (rc == 1 && deref(done) == a_true) break;
        Htop = h;
    }
    // initialization/1 goals: run now, or kept for a compiled program
    extern bool compile_mode;
    extern Block **saved_inits;
    extern size_t nsaved_inits;
    if (compile_mode) {
        saved_inits = realloc(saved_inits, (nsaved_inits + ninit + 1) * sizeof(Block *));
        for (size_t i = 0; i < ninit; i++) saved_inits[nsaved_inits++] = init_blocks[i];
        ninit = 0;
    }
    for (size_t i = 0; i < ninit; i++) {
        term g = block_to_heap(init_blocks[i]);
        int rc = solve_start(g);
        solve_end();
        if (rc < 0) error_at(name, 0, block_to_heap(pl_ball));
        else if (rc == 0) warn_at(name, 0, "Goal (initialization) failed: user:", g);
        free(init_blocks[i]);
    }
    free(init_blocks);
    init_blocks = saved_init;
    ninit = saved_ninit;
    cur_load = saved_load;
    cur_file = saved_file;
    return true;
}

bool consult_text(const char *text, const char *name, bool lib) {
    Stream *s = mem_in(text, strlen(text));
    bool saved = loading_lib;
    loading_lib = lib;
    consult_stream(s, name);
    loading_lib = saved;
    stream_close(s);
    return true;
}

bool consult_file(const char *path, bool must_exist) {
    char buf[4096];
    int fd = open(path, O_RDONLY);
    if (fd < 0 && !strchr(path + (strrchr(path, '/') ? strrchr(path, '/') - path : 0), '.')) {
        snprintf(buf, sizeof buf, "%s.pl", path);
        fd = open(buf, O_RDONLY);
        if (fd >= 0) path = buf;
        else {
            snprintf(buf, sizeof buf, "%s.pro", path);
            fd = open(buf, O_RDONLY);
            if (fd >= 0) path = buf;
        }
    }
    if (fd < 0) {
        if (must_exist) exist_error("source_sink", ATOM(path));
        return false;
    }
    Stream *s = stream_open_fd(fd, true);
    s->path = strdup(path);
    // skip a #! line
    if (s_peekc(s) == '#') {
        int c;
        while ((c = s_getc(s)) >= 0 && c != '\n')
            ;
    }
    char *name;
    if (path[0] == '/') name = strdup(path);
    else {
        char cwd[4096];
        Buf nb = {0};
        if (getcwd(cwd, sizeof cwd)) buf_printf(&nb, "%s/", cwd);
        buf_adds(&nb, path[0] == '.' && path[1] == '/' ? path + 2 : path);
        name = nb.s;
    }
    consult_stream(s, name);
    stream_close(s);
    return true;
}
BI(bi_consult) {
    term t = deref(a[0]);
    if (TAG(t) == TAG_STR && VAL(H[VAL(t)]) == f_dot) {
        for (; TAG(t) == TAG_STR && VAL(H[VAL(t)]) == f_dot; t = deref(H[VAL(t) + 2])) {
            term x = H[VAL(t) + 1];
            if (!bi_consult(&x)) return false;
        }
        return true;
    }
    if (t == a_nil) return true;
    Buf b = {0};
    if (TAG(t) == TAG_STR && arity_of(t) == 1) { // library(lists) etc.: everything is built in
        free(b.s);
        return true;
    }
    if (!text_of(t, &b)) {
        if (TAG(t) == TAG_REF) inst_error();
        type_error("atom", t);
    }
    consult_file(b.s, true);
    free(b.s);
    return true;
}

void collect_vars_pub(term t, term **v, size_t *n, size_t *cap) {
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
        for (size_t k = 1; k < ar; k++) collect_vars_pub(H[i + k], v, n, cap);
        t = H[i + ar];
    }
}

void io_init(void) {
    reg_bi("write", 1, bi_write, true);
    reg_bi("write", 2, bi_write2, true);
    reg_bi("print", 1, bi_print, true);
    reg_bi("print", 2, bi_print2, true);
    reg_bi("writeq", 1, bi_writeq, true);
    reg_bi("writeq", 2, bi_writeq2, true);
    reg_bi("write_canonical", 1, bi_write_canonical, true);
    reg_bi("write_canonical", 2, bi_write_canonical2, true);
    reg_bi("writeln", 1, bi_writeln, true);
    reg_bi("writeln", 2, bi_writeln2, true);
    reg_bi("write_term", 2, bi_write_term, true);
    reg_bi("write_term", 3, bi_write_term3, true);
    reg_bi("nl", 0, bi_nl, true);
    reg_bi("nl", 1, bi_nl1, true);
    reg_bi("tab", 1, bi_tab, true);
    reg_bi("tab", 2, bi_tab2, true);
    reg_bi("put_char", 1, bi_put_char, true);
    reg_bi("put_char", 2, bi_put_char2, true);
    reg_bi("put_code", 1, bi_put_code, true);
    reg_bi("put_code", 2, bi_put_code2, true);
    reg_bi("flush_output", 0, bi_flush, true);
    reg_bi("flush_output", 1, bi_flush1, true);
    reg_bi("get_char", 1, bi_get_char, true);
    reg_bi("get_char", 2, bi_get_char2, true);
    reg_bi("peek_char", 1, bi_peek_char, true);
    reg_bi("peek_char", 2, bi_peek_char2, true);
    reg_bi("get_code", 1, bi_get_code, true);
    reg_bi("get_code", 2, bi_get_code2, true);
    reg_bi("peek_code", 1, bi_peek_code, true);
    reg_bi("peek_code", 2, bi_peek_code2, true);
    reg_bi("at_end_of_stream", 0, bi_at_eos, true);
    reg_bi("at_end_of_stream", 1, bi_at_eos1, true);
    reg_bi("read_line_to_string", 2, bi_read_line_string, true);
    reg_bi("read_line_to_codes", 2, bi_read_line_codes, true);
    reg_bi("read", 1, bi_read, true);
    reg_bi("read", 2, bi_read2, true);
    reg_bi("read_term", 2, bi_read_term, true);
    reg_bi("read_term", 3, bi_read_term3, true);
    reg_bi("read_term_from_atom", 3, bi_read_term_from_atom, true);
    reg_bi("$parse_text", 2, bi_parse_text, true);
    reg_bi("open", 3, bi_open3, true);
    reg_bi("open", 4, bi_open4, true);
    reg_bi("close", 1, bi_close1, true);
    reg_bi("close", 2, bi_close2, true);
    (void)bi_close;
    reg_bi("current_input", 1, bi_current_input, true);
    reg_bi("current_output", 1, bi_current_output, true);
    reg_bi("set_input", 1, bi_set_input, true);
    reg_bi("set_output", 1, bi_set_output, true);
    reg_bi("$mem_out", 1, bi_mem_out, true);
    reg_bi("$mem_text", 3, bi_mem_text, true);
    reg_bi("$stream_file", 2, bi_stream_property_alias, true);
    reg_bi("format", 1, bi_format1, true);
    reg_bi("format", 2, bi_format2, true);
    reg_bi("format", 3, bi_format3, true);
    reg_bi("print_message", 2, bi_print_message, true);
    reg_bi("$message_text", 2, bi_message_text, true);
    reg_bi("portray_clause", 1, bi_portray_clause, true);
    reg_bi("listing", 1, bi_listing1, false);
    reg_bi("listing", 0, bi_listing0, false);
    reg_bi("vm_listing", 1, bi_vm_listing, false);
    reg_bi("$load_term", 2, bi_load_term, false);
    reg_bi("consult", 1, bi_consult, false);
    reg_bi("ensure_loaded", 1, bi_consult, false);
}
