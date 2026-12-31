// lisp_io.h: streams, the reader, the printer and FORMAT.


static V V_STANDARD_OUTPUT, V_STANDARD_INPUT, V_ERROR_OUTPUT, V_TERMINAL_IO, V_TRACE_OUTPUT;
static V V_PRINT_ESCAPE, V_PRINT_READABLY, V_PRINT_BASE, V_PRINT_CIRCLE, V_READ_EVAL, V_FEATURES, V_PACKAGE;
static V V_PRINT_PRETTY, V_PRINT_LENGTH, V_PRINT_LEVEL;

static V make_stream(int kind, int dir) {
    V s = alloc(T_STREAM);
    Stream *st = xmalloc(sizeof *st);
    memset(st, 0, sizeof *st);
    st->kind = kind;
    st->dir = dir;
    st->str = NIL;
    st->name = NIL;
    st->unread = 0;
    st->open = 1;
    st->line = 1;
    s->u.stream = st;
    return s;
}

static V make_string_input(V str, size_t start, size_t end) {
    V s = make_stream(ST_STRING_IN, 1);
    s->u.stream->str = str;
    s->u.stream->pos = start;
    s->u.stream->end = end;
    return s;
}

static V get_stream(V d, int dir) {
    if (d == NIL) d = sym_value(dir == 1 ? V_STANDARD_INPUT : V_STANDARD_OUTPUT);
    else if (d == T) d = dir == 1 ? S_STDIN : S_STDOUT;
    if (!IS_PTR(d) || d->type != T_STREAM) type_error(d, "STREAM");
    if (d->u.stream->kind == ST_BROADCAST && dir == 1) d = S_STDIN;
    return d;
}

static int s_getc(V stream) {
    Stream *s = stream->u.stream;
    int c;
    if (s->unread > 0) return s->ubuf[--s->unread];
    if (!s->open) lerror("stream ~S is closed", stream);
    switch (s->kind) {
    case ST_STRING_IN:
        if (s->pos >= s->end) return -1;
        c = (unsigned char)s->str->u.str.s[s->pos++];
        break;
    case ST_CONSOLE_IN:
        fflush(stdout);
        c = getc(stdin);
        if (c == EOF) { clearerr(stdin); return -1; }
        break;
    case ST_FILE:
        if (!(s->dir & 1)) lerror("~S is not an input stream", stream);
        c = getc(s->f);
        if (c == EOF) return -1;
        break;
    default: lerror("~S is not an input stream", stream);
    }
    if (c == '\n') s->line++;
    return c;
}
static void s_ungetc(V stream, int c) {
    if (c >= 0 && stream->u.stream->unread < 4) stream->u.stream->ubuf[stream->u.stream->unread++] = c;
}
static int s_peek(V stream) {
    int c = s_getc(stream);
    s_ungetc(stream, c);
    return c;
}

static void s_write(V stream, const char *p, size_t n) {
    Stream *s = stream->u.stream;
    if (!s->open) lerror("stream ~S is closed", stream);
    for (size_t i = 0; i < n; i++) {
        if (p[i] == '\n') s->col = 0;
        else s->col++;
    }
    switch (s->kind) {
    case ST_STRING_OUT: str_append(s->str, p, n); break;
    case ST_CONSOLE_OUT:
        if (s->fd == 2) fflush(stdout);
        fwrite(p, 1, n, s->fd == 2 ? stderr : stdout);
        break;
    case ST_FILE:
        if (!(s->dir & 2)) lerror("~S is not an output stream", stream);
        fwrite(p, 1, n, s->f);
        break;
    case ST_BROADCAST: fwrite(p, 1, n, stdout); break;
    default: lerror("~S is not an output stream", stream);
    }
}
static void s_puts(V stream, const char *s, size_t n) { s_write(stream, s, n); }
static void s_putc(V stream, int c) {
    char ch = (char)c;
    s_write(stream, &ch, 1);
}
static void s_putstr(V stream, const char *s) { s_write(stream, s, strlen(s)); }
static void s_fresh_line(V stream) {
    if (stream->u.stream->col != 0) s_putc(stream, '\n');
}

// ---------- reader ----------
static Obj close_paren_o, dot_o, eof_o;
#define CLOSE_PAREN (&close_paren_o)
#define DOT_TOKEN (&dot_o)
#define EOF_MARK (&eof_o)

static V read_obj(V s);

static _Noreturn void reader_error(V s, const char *msg) {
    (void)s;
    V c = make_condition("READER-ERROR", list(4, intern_kw("FORMAT-CONTROL"), mkstr(msg), intern_kw("FORMAT-ARGUMENTS"), NIL));
    signal_error(c);
}
static _Noreturn void reader_eof(V s) {
    signal_error(make_condition("END-OF-FILE", list(2, intern_kw("STREAM"), s)));
}

static bool is_terminator(int c) {
    return c < 0 || isspace(c) || c == '(' || c == ')' || c == '"' || c == ';' || c == '\'' || c == '`' || c == ',';
}

static int skip_ws(V s) {
    for (;;) {
        int c = s_getc(s);
        if (c < 0) return c;
        if (isspace(c)) continue;
        if (c == ';') {
            while (c >= 0 && c != '\n') c = s_getc(s);
            continue;
        }
        if (c == '#') {
            int d = s_peek(s);
            if (d == '|') {
                s_getc(s);
                int depth = 1, prev = 0;
                while (depth > 0) {
                    c = s_getc(s);
                    if (c < 0) reader_eof(s);
                    if (prev == '|' && c == '#') { depth--; c = 0; }
                    else if (prev == '#' && c == '|') { depth++; c = 0; }
                    prev = c;
                }
                continue;
            }
        }
        return c;
    }
}

// Reads a token: returns its text (upcased unless escaped) and whether any
// part was escaped.
static V read_token(V s, int first, bool *escaped, int *colon_pos) {
    V buf = make_buffer();
    *escaped = false;
    *colon_pos = -1;
    int c = first;
    for (;;) {
        if (c == '\\') {
            c = s_getc(s);
            if (c < 0) reader_eof(s);
            str_push(buf, c);
            *escaped = true;
        } else if (c == '|') {
            *escaped = true;
            for (;;) {
                c = s_getc(s);
                if (c < 0) reader_eof(s);
                if (c == '|') break;
                if (c == '\\') c = s_getc(s);
                str_push(buf, c);
            }
        } else {
            if (c == ':' && *colon_pos < 0) *colon_pos = (int)buf->u.str.len;
            str_push(buf, toupper(c));
        }
        c = s_getc(s);
        if (is_terminator(c)) {
            s_ungetc(s, c);
            break;
        }
    }
    return buf;
}

static V parse_number(const char *t, size_t n, int base) {
    if (!n) return NULL;
    V r = parse_int(t, n, base);
    if (r) return r;
    // trailing decimal point: 10. is decimal 10
    if (n > 1 && t[n - 1] == '.' && (r = parse_int(t, n - 1, 10))) return r;
    // ratio
    const char *slash = memchr(t, '/', n);
    if (slash) {
        V a = parse_int(t, slash - t, base), b = parse_int(slash + 1, n - (slash - t) - 1, base);
        if (a && b && slash + 1 < t + n && isdigit((unsigned char)slash[1])) {
            if (int_zerop(b)) reader_error(NIL, "division by zero in a ratio");
            return make_ratio(a, b);
        }
        return NULL;
    }
    if (base != 10) return NULL;
    // float: [sign] digits [. digits] [exp [sign] digits]
    size_t i = 0;
    bool digits = false, dot = false, exp = false;
    if (t[i] == '+' || t[i] == '-') i++;
    while (i < n && isdigit((unsigned char)t[i])) i++, digits = true;
    if (i < n && t[i] == '.') {
        dot = true;
        i++;
        while (i < n && isdigit((unsigned char)t[i])) i++, digits = true;
    }
    if (!digits) return NULL;
    char tmp[128];
    if (n >= sizeof tmp) return NULL;
    memcpy(tmp, t, n);
    tmp[n] = 0;
    if (i < n && strchr("EDFSL", t[i])) {
        tmp[i] = 'e';
        size_t j = i + 1;
        if (j < n && (t[j] == '+' || t[j] == '-')) j++;
        if (j == n) return NULL;
        while (j < n && isdigit((unsigned char)t[j])) j++;
        if (j != n) return NULL;
        exp = true;
        i = n;
    }
    if (i != n || (!dot && !exp)) return NULL;
    if (dot && !exp && t[n - 1] == '.') return NULL;
    return make_float(strtod(tmp, NULL));
}

static V token_to_object(V s, V tok, bool escaped, int colon) {
    const char *t = tok->u.str.s;
    size_t n = tok->u.str.len;
    if (!escaped) {
        V num = parse_number(t, n, (int)FIX(sym_value(intern("*READ-BASE*"))));
        if (num) return num;
        if (n == 1 && t[0] == '.') return DOT_TOKEN;
    }
    if (colon == 0) return intern_n(t + 1, n - 1, true);
    if (colon > 0) {
        // package:symbol or package::symbol: packages are not separate in
        // this implementation, so the prefix is dropped
        size_t k = colon + 1;
        if (k < n && t[k] == ':') k++;
        return intern_n(t + k, n - k, false);
    }
    return intern_n(t, n, false);
}

static bool feature_true(V f) {
    if (SYMBOLP(f)) {
        V kw = intern_n(sym_name(f), SYM(f)->name->u.str.len, true);
        for (V l = sym_value(V_FEATURES); l != NIL; l = CDR(l))
            if (CAR(l) == kw) return true;
        return false;
    }
    if (CONSP(f)) {
        const char *op = sym_name(CAR(f));
        if (!strcmp(op, "NOT")) return !feature_true(CADR(f));
        bool and = !strcmp(op, "AND");
        for (V l = CDR(f); l != NIL; l = CDR(l)) {
            bool v = feature_true(CAR(l));
            if (and && !v) return false;
            if (!and && v) return true;
        }
        return and;
    }
    return false;
}

static V read_list(V s, int close) {
    V head = NIL, tail = NIL;
    for (;;) {
        int c = skip_ws(s);
        if (c < 0) reader_eof(s);
        if (c == close) return head;
        s_ungetc(s, c);
        V x = read_obj(s);
        if (x == CLOSE_PAREN) return head;
        if (x == DOT_TOKEN) {
            if (head == NIL) reader_error(s, "nothing before . in a list");
            V last = read_obj(s);
            CDR(tail) = last;
            c = skip_ws(s);
            if (c != close) reader_error(s, "more than one object after . in a list");
            return head;
        }
        V cell = cons(x, NIL);
        if (head == NIL) head = cell;
        else CDR(tail) = cell;
        tail = cell;
    }
}

static const struct { const char *name; int code; } char_names[] = {
    {"SPACE", ' '}, {"NEWLINE", '\n'}, {"TAB", '\t'}, {"RETURN", '\r'}, {"LINEFEED", '\n'},
    {"PAGE", 12}, {"BACKSPACE", 8}, {"RUBOUT", 127}, {"NUL", 0}, {"NULL", 0}, {"ESCAPE", 27},
    {"ESC", 27}, {"BELL", 7}, {"DEL", 127}, {"ALTMODE", 27},
};

static V read_dispatch(V s) {
    int c = s_getc(s);
    int arg = -1;
    while (c >= 0 && isdigit(c)) {
        arg = (arg < 0 ? 0 : arg * 10) + (c - '0');
        c = s_getc(s);
    }
    switch (c) {
    case '\'': return list(2, FUNCTION, read_obj(s));
    case '(': {
        V l = read_list(s, ')');
        int64_t n = length(l);
        V v = make_vector(arg > n ? arg : n, NIL);
        int i = 0;
        for (; l != NIL; l = CDR(l)) v->u.vec.items[i++] = CAR(l);
        for (; i < arg; i++) v->u.vec.items[i] = v->u.vec.items[n - 1];
        return v;
    }
    case '\\': {
        int first = s_getc(s);
        if (first < 0) reader_eof(s);
        int d = s_peek(s);
        if (is_terminator(d)) return MKCHR(first);
        bool esc;
        int colon;
        V tok = read_token(s, first, &esc, &colon);
        for (size_t i = 0; i < sizeof char_names / sizeof *char_names; i++)
            if (!strcasecmp(tok->u.str.s, char_names[i].name)) return MKCHR(char_names[i].code);
        if (toupper(tok->u.str.s[0]) == 'U' && tok->u.str.len > 1) {
            long code = strtol(tok->u.str.s + 1, NULL, 16);
            return MKCHR(code);
        }
        reader_error(s, "unknown character name");
    }
    case ':': {
        bool esc;
        int colon;
        int first = s_getc(s);
        V tok = read_token(s, first, &esc, &colon);
        return make_symbol(tok);
    }
    case 'x': case 'X': case 'b': case 'B': case 'o': case 'O': case 'r': case 'R': {
        int base = (c == 'x' || c == 'X') ? 16 : (c == 'b' || c == 'B') ? 2 : (c == 'o' || c == 'O') ? 8 : arg;
        bool esc;
        int colon;
        V tok = read_token(s, s_getc(s), &esc, &colon);
        V n = parse_number(tok->u.str.s, tok->u.str.len, base);
        if (!n) reader_error(s, "bad number after #x/#b/#o/#r");
        return n;
    }
    case '+': case '-': {
        V feature;
        size_t sd = sdepth;
        bind_special(V_PACKAGE, sym_value(V_PACKAGE));
        feature = read_obj(s);
        unbind_to(sd);
        // features are read as keywords
        if (SYMBOLP(feature) && !(SYM(feature)->flags & SYM_KEYWORD))
            feature = intern_n(sym_name(feature), SYM(feature)->name->u.str.len, true);
        V x = read_obj(s);
        if (feature_true(feature) == (c == '+')) return x;
        return read_obj(s);
    }
    case '.': {
        V x = read_obj(s);
        if (sym_value(V_READ_EVAL) == NIL) reader_error(s, "#. is disabled by *read-eval*");
        return eval(x, NIL, NIL);
    }
    case 'c': case 'C': {
        V l = read_obj(s);
        return car(l); // complex numbers are not supported: keep the real part
    }
    case 'p': case 'P': return read_obj(s);
    case 'A': case 'a': {
        // #nA(contents): an n-dimensional array
        V contents = read_obj(s);
        int rank = arg < 0 ? 1 : arg;
        V dims = NIL, d = contents;
        for (int i = 0; i < rank; i++) {
            dims = cons(MKFIX(length(d)), dims);
            d = CONSP(d) ? CAR(d) : NIL;
        }
        dims = nreverse_list(dims);
        return eval(list(4, intern("MAKE-ARRAY"), list(2, QUOTE, dims), intern_kw("INITIAL-CONTENTS"), list(2, QUOTE, contents)), NIL, NIL);
    }
    case '*': {
        V v = make_vector(0, NIL);
        (void)v;
        bool esc;
        int colon;
        int d = s_peek(s);
        V bits = is_terminator(d) ? make_string("", 0) : read_token(s, s_getc(s), &esc, &colon);
        V bv = make_vector(bits->u.str.len, MKFIX(0));
        for (size_t i = 0; i < bits->u.str.len; i++) bv->u.vec.items[i] = MKFIX(bits->u.str.s[i] == '1');
        return bv;
    }
    case 'S': case 's': {
        V l = read_obj(s);
        V args = list(1, list(2, QUOTE, CAR(l)));
        V a = args;
        (void)a;
        // #S(name key value ...) calls the structure's constructor
        V ctor = intern_n("MAKE-", 5, false);
        (void)ctor;
        V name = SYM(CAR(l))->name;
        V cname = make_string("MAKE-", 5);
        str_append(cname, name->u.str.s, name->u.str.len);
        V form = cons(intern(cname->u.str.s), NIL);
        V tail = form;
        for (V p = CDR(l); p != NIL; p = CDR(p)) {
            V x = CAR(p);
            if (SYMBOLP(x) && !(SYM(x)->flags & SYM_KEYWORD)) x = intern_kw(sym_name(x));
            CDR(tail) = cons(list(2, QUOTE, x), NIL);
            tail = CDR(tail);
        }
        return eval(form, NIL, NIL);
    }
    }
    {
        char msg[64];
        snprintf(msg, sizeof msg, "unknown # dispatch character: #%c on line %d", c > 0 ? c : 63, s->u.stream->line);
        reader_error(s, msg);
    }
}

static V read_obj(V s) {
    int c = skip_ws(s);
    if (c < 0) return EOF_MARK;
    switch (c) {
    case '(': return read_list(s, ')');
    case ')': return CLOSE_PAREN;
    case '\'': {
        V x = read_obj(s);
        if (x == EOF_MARK) reader_eof(s);
        return list(2, QUOTE, x);
    }
    case '`': return list(2, QUASIQUOTE, read_obj(s));
    case ',': {
        int d = s_getc(s);
        if (d == '@' || d == '.') return list(2, UNQUOTE_SPLICING, read_obj(s));
        s_ungetc(s, d);
        return list(2, UNQUOTE, read_obj(s));
    }
    case '"': {
        V buf = make_string("", 0);
        for (;;) {
            int d = s_getc(s);
            if (d < 0) reader_eof(s);
            if (d == '"') break;
            if (d == '\\') d = s_getc(s);
            str_push(buf, d);
        }
        return buf;
    }
    case '#': return read_dispatch(s);
    default: {
        bool esc;
        int colon;
        V tok = read_token(s, c, &esc, &colon);
        return token_to_object(s, tok, esc, colon);
    }
    }
}

// Reads one object; EOF_MARK at end of input.
static V lisp_read(V s) {
    for (;;) {
        V x = read_obj(s);
        if (x == CLOSE_PAREN) continue; // a stray ) at top level is ignored
        if (x == DOT_TOKEN) reader_error(s, "dot context error");
        return x;
    }
}

static V read_from_cstring(const char *str) {
    V s = make_string_input(mkstr(str), 0, strlen(str));
    return lisp_read(s);
}

// ---------- printer ----------
static void prin_obj(V x, V s, bool esc, int depth);

static bool symbol_needs_bars(const char *n, size_t len) {
    if (len == 0) return true;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = n[i];
        if (islower(c) || isspace(c) || strchr("()\"';`,|\\", c)) return true;
    }
    if (parse_number(n, len, 10)) return true;
    if (len == 1 && n[0] == '.') return true;
    return false;
}

static void prin_symbol(V x, V s, bool esc) {
    Symbol *y = SYM(x);
    const char *n = y->name->u.str.s;
    size_t len = y->name->u.str.len;
    if (esc) {
        if (y->flags & SYM_KEYWORD) s_putc(s, ':');
        else if (!y->interned && x != NIL) s_puts(s, "#:", 2);
        if (symbol_needs_bars(n, len)) {
            s_putc(s, '|');
            for (size_t i = 0; i < len; i++) {
                if (n[i] == '|' || n[i] == '\\') s_putc(s, '\\');
                s_putc(s, n[i]);
            }
            s_putc(s, '|');
            return;
        }
    }
    s_puts(s, n, len);
}

static const char *char_name(int c) {
    switch (c) {
    case ' ': return "Space";
    case '\n': return "Newline";
    case '\t': return "Tab";
    case '\r': return "Return";
    case 12: return "Page";
    case 8: return "Backspace";
    case 127: return "Rubout";
    case 0: return "Nul";
    case 27: return "Escape";
    case 7: return "Bell";
    }
    return NULL;
}

static void prin_unreadable(V s, const char *what, V name) {
    s_puts(s, "#<", 2);
    s_putstr(s, what);
    if (name && name != NIL) {
        s_putc(s, ' ');
        prin_obj(name, s, true, 0);
    }
    s_putc(s, '>');
}

static void print_object_dispatch(V x, V s);

static void prin_obj(V x, V s, bool esc, int depth) {
    char buf[64];
    switch (type_of(x)) {
    case T_FIXNUM: case T_BIGNUM: case T_RATIO: case T_FLOAT: {
        int base = (int)FIX(sym_value(V_PRINT_BASE));
        V str = num_to_string(x, type_of(x) == T_FLOAT ? 10 : base);
        s_puts(s, str->u.str.s, str->u.str.len);
        return;
    }
    case T_CHAR: {
        int c = CHR(x);
        if (!esc) { s_putc(s, c); return; }
        s_puts(s, "#\\", 2);
        const char *n = char_name(c);
        if (n) s_putstr(s, n);
        else s_putc(s, c);
        return;
    }
    case T_SYMBOL: prin_symbol(x, s, esc); return;
    case T_STRING:
        if (!esc) { s_puts(s, x->u.str.s, x->u.str.len); return; }
        s_putc(s, '"');
        for (size_t i = 0; i < x->u.str.len; i++) {
            char c = x->u.str.s[i];
            if (c == '"' || c == '\\') s_putc(s, '\\');
            s_putc(s, c);
        }
        s_putc(s, '"');
        return;
    case T_CONS: {
        V lenv = sym_value(V_PRINT_LENGTH), levv = sym_value(V_PRINT_LEVEL);
        if (IS_FIX(levv) && depth >= FIX(levv)) { s_putc(s, '#'); return; }
        if (depth > 1000) { s_puts(s, "...", 3); return; }
        if (CAR(x) == QUOTE && CONSP(CDR(x)) && CDR(CDR(x)) == NIL) {
            s_putc(s, '\'');
            prin_obj(CADR(x), s, esc, depth);
            return;
        }
        if (CAR(x) == FUNCTION && CONSP(CDR(x)) && CDR(CDR(x)) == NIL) {
            s_puts(s, "#'", 2);
            prin_obj(CADR(x), s, esc, depth);
            return;
        }
        if (CAR(x) == QUASIQUOTE && CONSP(CDR(x)) && CDR(CDR(x)) == NIL) {
            s_putc(s, '`');
            prin_obj(CADR(x), s, esc, depth);
            return;
        }
        if ((CAR(x) == UNQUOTE || CAR(x) == UNQUOTE_SPLICING) && CONSP(CDR(x)) && CDR(CDR(x)) == NIL) {
            s_puts(s, CAR(x) == UNQUOTE ? "," : ",@", CAR(x) == UNQUOTE ? 1 : 2);
            prin_obj(CADR(x), s, esc, depth);
            return;
        }
        s_putc(s, '(');
        int64_t count = 0;
        for (;;) {
            if (IS_FIX(lenv) && count >= FIX(lenv)) { s_puts(s, "...", 3); break; }
            prin_obj(CAR(x), s, esc, depth + 1);
            count++;
            x = CDR(x);
            if (x == NIL) break;
            if (!CONSP(x)) {
                s_puts(s, " . ", 3);
                prin_obj(x, s, esc, depth + 1);
                break;
            }
            s_putc(s, ' ');
            if (count > 100000) { s_puts(s, "...", 3); break; }
        }
        s_putc(s, ')');
        return;
    }
    case T_VECTOR: {
        V levv = sym_value(V_PRINT_LEVEL), lenv = sym_value(V_PRINT_LENGTH);
        if (IS_FIX(levv) && depth >= FIX(levv)) { s_putc(s, '#'); return; }
        s_puts(s, "#(", 2);
        for (size_t i = 0; i < x->u.vec.len; i++) {
            if (IS_FIX(lenv) && (int64_t)i >= FIX(lenv)) { s_puts(s, "...", 3); break; }
            if (i) s_putc(s, ' ');
            prin_obj(x->u.vec.items[i], s, esc, depth + 1);
        }
        s_putc(s, ')');
        return;
    }
    case T_ARRAY: {
        // #2A((1 2) (3 4))
        V dims = x->u.arr.dims;
        int rank = (int)length(dims);
        snprintf(buf, sizeof buf, "#%dA", rank);
        s_putstr(s, buf);
        int64_t d[8], idx[8] = {0};
        int k = 0;
        for (V l = dims; l != NIL; l = CDR(l)) d[k++] = FIX(CAR(l));
        V *items = x->u.arr.data->u.vec.items;
        int64_t total = x->u.arr.data->u.vec.len, pos = 0;
        for (int i = 0; i < rank; i++) s_putc(s, '(');
        if (total == 0) { for (int i = 0; i < rank; i++) s_putc(s, ')'); return; }
        for (;;) {
            prin_obj(items[pos++], s, esc, depth + 1);
            int j = rank - 1;
            idx[j]++;
            int closed = 0;
            while (j >= 0 && idx[j] == d[j]) {
                idx[j] = 0;
                s_putc(s, ')');
                closed++;
                j--;
                if (j >= 0) idx[j]++;
            }
            if (j < 0) return;
            s_putc(s, ' ');
            for (int i = 0; i < closed; i++) s_putc(s, '(');
        }
    }
    case T_HASH:
        snprintf(buf, sizeof buf, "#<HASH-TABLE :TEST %s :COUNT %zu>", sym_name(x->u.hash->test), x->u.hash->count);
        s_putstr(s, buf);
        return;
    case T_CLOSURE: prin_unreadable(s, "FUNCTION", x->u.fn.name == NIL ? intern("LAMBDA") : x->u.fn.name); return;
    case T_BUILTIN: prin_unreadable(s, "FUNCTION", x->u.bi.name); return;
    case T_GENERIC: prin_unreadable(s, "STANDARD-GENERIC-FUNCTION", x->u.gf->name); return;
    case T_MACRO: prin_unreadable(s, "MACRO-FUNCTION", NIL); return;
    case T_CLASS: {
        const char *k = x->u.cls->kind == CK_BUILTIN ? "BUILT-IN-CLASS" : x->u.cls->kind == CK_STRUCT ? "STRUCTURE-CLASS" : "STANDARD-CLASS";
        prin_unreadable(s, k, x->u.cls->name);
        return;
    }
    case T_STREAM:
        prin_unreadable(s, x->u.stream->kind == ST_FILE ? "FILE-STREAM" : x->u.stream->kind <= ST_STRING_OUT ? "STRING-STREAM" : "TERMINAL-STREAM", x->u.stream->name);
        return;
    case T_INSTANCE: print_object_dispatch(x, s); return;
    case T_TAG: s_putstr(s, "#<TAG>"); return;
    default:
        snprintf(buf, sizeof buf, "#<object %p>", (void *)x);
        s_putstr(s, buf);
    }
}

static void prin(V x, V s, bool esc) {
    size_t sd = sdepth;
    bind_special(V_PRINT_ESCAPE, BOOL(esc));
    prin_obj(x, s, esc, 0);
    unbind_to(sd);
}

static V print_to_string(V x, bool esc) {
    V st = make_stream(ST_STRING_OUT, 2);
    st->u.stream->str = make_buffer();
    prin(x, st, esc);
    return st->u.stream->str;
}

// ---------- FORMAT ----------
typedef struct {
    V *args;
    int n, i;
    V all;       // for ~:^ in ~:{
    bool up;     // ~^ seen: stop
    bool up_outer;
} FArgs;

static V fnext(FArgs *a) {
    if (a->i >= a->n) lerror("FORMAT: not enough arguments");
    return a->args[a->i++];
}

static void pad_out(V s, const char *str, size_t len, int mincol, int padchar, bool left) {
    int pad = mincol - (int)len;
    if (!left) for (int i = 0; i < pad; i++) s_putc(s, padchar);
    s_puts(s, str, len);
    if (left) for (int i = 0; i < pad; i++) s_putc(s, padchar);
}

static const char *ones[] = {"zero", "one", "two", "three", "four", "five", "six", "seven", "eight", "nine", "ten",
                             "eleven", "twelve", "thirteen", "fourteen", "fifteen", "sixteen", "seventeen", "eighteen", "nineteen"};
static const char *tens[] = {"", "", "twenty", "thirty", "forty", "fifty", "sixty", "seventy", "eighty", "ninety"};
static const char *ordones[] = {"zeroth", "first", "second", "third", "fourth", "fifth", "sixth", "seventh", "eighth", "ninth", "tenth",
                                "eleventh", "twelfth", "thirteenth", "fourteenth", "fifteenth", "sixteenth", "seventeenth", "eighteenth", "nineteenth"};

static void english_below_1000(V out, int64_t n) {
    if (n >= 100) {
        s_putstr(out, ones[n / 100]);
        s_putstr(out, " hundred");
        n %= 100;
        if (n) s_putc(out, ' ');
        else return;
    }
    if (n >= 20) {
        s_putstr(out, tens[n / 10]);
        if (n % 10) { s_putc(out, '-'); s_putstr(out, ones[n % 10]); }
    } else s_putstr(out, ones[n]);
}

static void english(V out, int64_t n, bool ordinal) {
    static const char *scales[] = {"", " thousand", " million", " billion", " trillion", " quadrillion", " quintillion"};
    if (n < 0) { s_putstr(out, "negative "); n = -n; }
    if (n == 0) { s_putstr(out, ordinal ? "zeroth" : "zero"); return; }
    V tmp = make_stream(ST_STRING_OUT, 2);
    tmp->u.stream->str = make_buffer();
    int64_t groups[7];
    int k = 0;
    while (n) { groups[k++] = n % 1000; n /= 1000; }
    bool first = true;
    for (int i = k - 1; i >= 0; i--) {
        if (!groups[i]) continue;
        if (!first) s_putc(tmp, ' ');
        english_below_1000(tmp, groups[i]);
        s_putstr(tmp, scales[i]);
        first = false;
    }
    V str = tmp->u.stream->str;
    if (ordinal) {
        // replace the last word with its ordinal form
        char *t = str->u.str.s;
        size_t len = str->u.str.len;
        size_t w = len;
        while (w > 0 && t[w - 1] != ' ' && t[w - 1] != '-') w--;
        const char *last = t + w;
        int found = -1;
        for (int i = 0; i < 20; i++) if (!strcmp(last, ones[i])) found = i;
        if (found >= 0) {
            s_puts(out, t, w);
            s_putstr(out, ordones[found]);
        } else if (len > 0 && t[len - 1] == 'y') {
            s_puts(out, t, len - 1);
            s_putstr(out, "ieth");
        } else {
            s_puts(out, t, len);
            s_putstr(out, "th");
        }
        return;
    }
    s_puts(out, str->u.str.s, str->u.str.len);
}

static void roman(V out, int64_t n, bool old) {
    static const int vals[] = {1000, 900, 500, 400, 100, 90, 50, 40, 10, 9, 5, 4, 1};
    static const char *syms[] = {"M", "CM", "D", "CD", "C", "XC", "L", "XL", "X", "IX", "V", "IV", "I"};
    static const int ovals[] = {1000, 500, 100, 50, 10, 5, 1};
    static const char *osyms[] = {"M", "D", "C", "L", "X", "V", "I"};
    if (old) {
        for (int i = 0; i < 7; i++) while (n >= ovals[i]) { s_putstr(out, osyms[i]); n -= ovals[i]; }
        return;
    }
    for (int i = 0; i < 13; i++) while (n >= vals[i]) { s_putstr(out, syms[i]); n -= vals[i]; }
}

// Finds the directive that closes the one at p (~] ~} ~) ~>), honoring nesting.
// Also records the ~; separators at this level.
static const char *find_close(const char *p, const char *end, char close, const char **seps, int *nseps, bool *colon_sep) {
    int depth = 0;
    int dummy;
    if (!nseps) nseps = &dummy;
    *nseps = 0;
    while (p < end) {
        if (*p != '~') { p++; continue; }
        const char *start = p++;
        // skip parameters and modifiers
        while (p < end) {
            if (*p == '\'') { p += 2; continue; }
            if (strchr("0123456789,+-#vV:@", *p)) { p++; continue; }
            break;
        }
        if (p >= end) break;
        char d = *p++;
        if (d == '[' || d == '{' || d == '(' || d == '<') depth++;
        else if (d == ']' || d == '}' || d == ')' || d == '>') {
            if (depth == 0) {
                if (d == close) return start;
            } else depth--;
        } else if (d == ';' && depth == 0 && seps) {
            if (*nseps < 64) seps[(*nseps)++] = start;
            if (colon_sep && p - 2 >= start && memchr(start, ':', p - start)) *colon_sep = true;
        }
    }
    lerror("FORMAT: unterminated directive");
}

static const char *skip_directive(const char *p, const char *end) {
    // p points at '~'; returns the position after the directive character
    p++;
    while (p < end) {
        if (*p == '\'') { p += 2; continue; }
        if (strchr("0123456789,+-#vV:@", *p)) { p++; continue; }
        break;
    }
    return p + 1;
}

static void format_run(V out, const char *p, const char *end, FArgs *a);

static void format_case(V out, V str, bool colon, bool at) {
    char *t = str->u.str.s;
    size_t n = str->u.str.len;
    if (!colon && !at) for (size_t i = 0; i < n; i++) t[i] = tolower((unsigned char)t[i]);
    else if (colon && at) for (size_t i = 0; i < n; i++) t[i] = toupper((unsigned char)t[i]);
    else if (colon) {
        bool start = true;
        for (size_t i = 0; i < n; i++) {
            if (isalnum((unsigned char)t[i])) { t[i] = start ? toupper((unsigned char)t[i]) : tolower((unsigned char)t[i]); start = false; }
            else start = true;
        }
    } else {
        bool done = false;
        for (size_t i = 0; i < n; i++) {
            if (!done && isalpha((unsigned char)t[i])) { t[i] = toupper((unsigned char)t[i]); done = true; }
            else t[i] = tolower((unsigned char)t[i]);
        }
    }
    s_puts(out, t, n);
}

static void format_float(V out, V x, int params[], bool has[], bool at, char d) {
    if (!numberp(x)) { prin(x, out, false); return; }
    double v = to_double(x);
    char buf[512];
    int w = has[0] ? params[0] : -1;
    if (d == 'F') {
        if (has[1]) snprintf(buf, sizeof buf, "%.*f", params[1], v);
        else {
            V s = num_to_string(make_float(v), 10);
            if (strchr(s->u.str.s, 'e')) snprintf(buf, sizeof buf, "%f", v);
            else snprintf(buf, sizeof buf, "%s", s->u.str.s);
        }
    } else if (d == 'E') {
        if (has[1]) snprintf(buf, sizeof buf, "%.*e", params[1], v);
        else {
            int prec = 1;
            for (; prec < 17; prec++) {
                snprintf(buf, sizeof buf, "%.*e", prec, v);
                if (strtod(buf, NULL) == v) break;
            }
        }
        // 1.5e+02 -> 1.5e+2
        char *e = strchr(buf, 'e');
        if (e) {
            char sign = e[1];
            int ex = atoi(e + 1);
            snprintf(e, sizeof buf - (e - buf), "e%c%d", sign == '-' ? '-' : '+', ex < 0 ? -ex : ex);
        }
    } else if (d == '$') {
        int digits = has[0] ? params[0] : 2;
        int mindig = has[1] ? params[1] : 1;
        w = has[2] ? params[2] : -1;
        snprintf(buf, sizeof buf, "%0*.*f", mindig + digits + (digits ? 1 : 0) + (v < 0), digits, v);
    } else {
        V s = num_to_string(make_float(v), 10);
        snprintf(buf, sizeof buf, "%s", s->u.str.s);
    }
    if (at && v >= 0) {
        memmove(buf + 1, buf, strlen(buf) + 1);
        buf[0] = '+';
    }
    int len = (int)strlen(buf);
    for (int i = 0; i < w - len; i++) s_putc(out, ' ');
    s_puts(out, buf, len);
}

static void format_run(V out, const char *p, const char *end, FArgs *a) {
    while (p < end) {
        if (a->up) return;
        if (*p != '~') {
            const char *q = p;
            while (q < end && *q != '~') q++;
            s_puts(out, p, q - p);
            p = q;
            continue;
        }
        const char *dstart = p;
        p++;
        int params[8];
        bool has[8] = {false};
        int np = 0;
        for (;;) {
            if (p >= end) lerror("FORMAT: directive at end of string");
            if (*p == '\'') { params[np] = (unsigned char)p[1]; has[np] = true; p += 2; }
            else if (*p == 'v' || *p == 'V') {
                V v = fnext(a);
                if (v != NIL) { params[np] = IS_CHR(v) ? CHR(v) : (int)fixval(v); has[np] = true; }
                p++;
            } else if (*p == '#') { params[np] = a->n - a->i; has[np] = true; p++; }
            else if (isdigit((unsigned char)*p) || ((*p == '-' || *p == '+') && p + 1 < end && isdigit((unsigned char)p[1]))) {
                params[np] = (int)strtol(p, (char **)&p, 10);
                has[np] = true;
            }
            if (p < end && *p == ',') { np++; p++; if (np >= 7) break; continue; }
            break;
        }
        bool colon = false, at = false;
        while (p < end && (*p == ':' || *p == '@')) {
            if (*p == ':') colon = true;
            else at = true;
            p++;
        }
        if (p >= end) lerror("FORMAT: directive at end of string");
        char d = toupper((unsigned char)*p++);
        int mincol = has[0] ? params[0] : 0;
        int padchar = has[3] ? params[3] : ' ';
        switch (d) {
        case 'A': case 'S': {
            V x = fnext(a);
            V str;
            if (colon && x == NIL) str = mkstr("()");
            else str = print_to_string(x, d == 'S');
            if (has[1] || has[2]) padchar = has[3] ? params[3] : ' ';
            pad_out(out, str->u.str.s, str->u.str.len, mincol, padchar, !at);
            break;
        }
        case 'D': case 'B': case 'O': case 'X': case 'R': {
            int base = d == 'D' ? 10 : d == 'B' ? 2 : d == 'O' ? 8 : d == 'X' ? 16 : 10;
            int off = 0;
            if (d == 'R') {
                if (!has[0]) {
                    V x = fnext(a);
                    if (!integerp(x)) { prin(x, out, false); break; }
                    if (at) roman(out, fixval(x), colon);
                    else english(out, fixval(x), colon);
                    break;
                }
                base = params[0];
                off = 1;
            }
            mincol = has[off] ? params[off] : 0;
            padchar = has[off + 1] ? params[off + 1] : ' ';
            int commachar = has[off + 2] ? params[off + 2] : ',';
            int interval = has[off + 3] ? params[off + 3] : 3;
            V x = fnext(a);
            if (!integerp(x)) {
                V str = print_to_string(x, false);
                pad_out(out, str->u.str.s, str->u.str.len, mincol, padchar, false);
                break;
            }
            V str = int_to_string(x, base);
            V res = make_buffer();
            const char *t = str->u.str.s;
            bool neg = *t == '-';
            if (neg) t++;
            if (neg) str_push(res, '-');
            else if (at) str_push(res, '+');
            size_t len = strlen(t);
            for (size_t i = 0; i < len; i++) {
                if (colon && i > 0 && (len - i) % interval == 0) str_push(res, commachar);
                str_push(res, base > 10 ? toupper((unsigned char)t[i]) : t[i]);
            }
            pad_out(out, res->u.str.s, res->u.str.len, mincol, padchar, false);
            break;
        }
        case 'C': {
            V x = fnext(a);
            if (!IS_CHR(x)) type_error(x, "CHARACTER");
            if (at) prin(x, out, true);
            else if (colon) {
                const char *n = char_name(CHR(x));
                if (n) s_putstr(out, n);
                else s_putc(out, CHR(x));
            } else s_putc(out, CHR(x));
            break;
        }
        case 'F': case 'E': case 'G': case '$': format_float(out, fnext(a), params, has, at, d == 'G' ? 'F' : d); break;
        case '%': for (int i = 0; i < (has[0] ? params[0] : 1); i++) s_putc(out, '\n'); break;
        case '&': {
            int n = has[0] ? params[0] : 1;
            if (n > 0) s_fresh_line(out);
            for (int i = 1; i < n; i++) s_putc(out, '\n');
            break;
        }
        case '|': for (int i = 0; i < (has[0] ? params[0] : 1); i++) s_putc(out, '\f'); break;
        case '~': for (int i = 0; i < (has[0] ? params[0] : 1); i++) s_putc(out, '~'); break;
        case '\n':
            // ~newline: skip the newline and following whitespace
            if (at) s_putc(out, '\n');
            if (!colon) while (p < end && (*p == ' ' || *p == '\t')) p++;
            break;
        case 'T': {
            int colnum = has[0] ? params[0] : 1, colinc = has[1] ? params[1] : 1;
            int col = out->u.stream->col;
            if (at) {
                for (int i = 0; i < colnum; i++) s_putc(out, ' ');
                col += colnum;
                if (colinc > 1) while (col % colinc) { s_putc(out, ' '); col++; }
            } else if (col < colnum) {
                for (int i = col; i < colnum; i++) s_putc(out, ' ');
            } else if (colinc > 0) {
                int k = colinc - (col - colnum) % colinc;
                if (k != colinc || col == colnum) for (int i = 0; i < (k == colinc ? 0 : k); i++) s_putc(out, ' ');
            }
            break;
        }
        case '*': {
            int n = has[0] ? params[0] : 1;
            if (at) a->i = has[0] ? params[0] : 0;
            else if (colon) a->i -= n;
            else a->i += n;
            if (a->i < 0 || a->i > a->n) lerror("FORMAT: ~* moved outside the arguments");
            break;
        }
        case 'P': {
            if (colon) a->i--;
            V x = fnext(a);
            bool one = x == MKFIX(1);
            if (at) s_putstr(out, one ? "y" : "ies");
            else if (!one) s_putc(out, 's');
            break;
        }
        case '?': {
            V ctl = fnext(a);
            if (at) {
                format_run(out, ctl->u.str.s, ctl->u.str.s + ctl->u.str.len, a);
            } else {
                V args = fnext(a);
                int n = (int)length(args);
                V argv[n ? n : 1];
                for (int i = 0; i < n; i++) { argv[i] = CAR(args); args = CDR(args); }
                FArgs sub = {argv, n, 0, NIL, false, false};
                format_run(out, ctl->u.str.s, ctl->u.str.s + ctl->u.str.len, &sub);
            }
            break;
        }
        case '(': {
            const char *close = find_close(p, end, ')', NULL, NULL, NULL);
            V tmp = make_stream(ST_STRING_OUT, 2);
            tmp->u.stream->str = make_buffer();
            tmp->u.stream->col = out->u.stream->col;
            format_run(tmp, p, close, a);
            format_case(out, tmp->u.stream->str, colon, at);
            p = skip_directive(close, end);
            break;
        }
        case '[': {
            const char *seps[64];
            int nseps;
            bool colon_sep = false;
            const char *close = find_close(p, end, ']', seps, &nseps, &colon_sep);
            // clause k runs from (k == 0 ? p : after seps[k-1]) to (k < nseps ? seps[k] : close)
            int chosen = -1;
            if (at) {
                V x = fnext(a);
                if (x != NIL) {
                    a->i--;
                    format_run(out, p, nseps ? seps[0] : close, a);
                }
                p = skip_directive(close, end);
                break;
            }
            if (colon) {
                V x = fnext(a);
                chosen = x == NIL ? 0 : 1;
            } else {
                int k = has[0] ? params[0] : (int)fixval(fnext(a));
                chosen = k;
                if (k < 0 || k > nseps) chosen = colon_sep ? nseps : -1;
                else if (k == nseps && colon_sep) chosen = nseps;
            }
            if (chosen >= 0 && chosen <= nseps) {
                const char *from = chosen == 0 ? p : skip_directive(seps[chosen - 1], end);
                const char *to = chosen < nseps ? seps[chosen] : close;
                format_run(out, from, to, a);
            }
            p = skip_directive(close, end);
            break;
        }
        case '{': {
            const char *close = find_close(p, end, '}', NULL, NULL, NULL);
            const char *after = skip_directive(close, end);
            bool once = close[1] == ':' || (after - close > 2 && memchr(close, ':', after - close));
            const char *body = p, *bend = close;
            V fmt = NULL;
            if (body == bend) {
                fmt = fnext(a);
                body = fmt->u.str.s;
                bend = body + fmt->u.str.len;
            }
            int max = has[0] ? params[0] : 1 << 30;
            if (at) {
                // the remaining arguments
                if (colon) {
                    int iter = 0;
                    while (a->i < a->n && iter < max) {
                        V sub = fnext(a);
                        int n = (int)length(sub);
                        V argv[n ? n : 1];
                        for (int i = 0; i < n; i++) { argv[i] = CAR(sub); sub = CDR(sub); }
                        FArgs fa = {argv, n, 0, NIL, false, false};
                        format_run(out, body, bend, &fa);
                        iter++;
                        if (fa.up_outer) break;
                    }
                } else {
                    int iter = 0;
                    while ((a->i < a->n || (once && iter == 0)) && iter < max) {
                        a->up = false;
                        format_run(out, body, bend, a);
                        iter++;
                        if (a->up) { a->up = false; break; }
                    }
                }
            } else {
                V lst = fnext(a);
                int n = (int)length(lst);
                if (colon) {
                    int iter = 0;
                    for (V l = lst; l != NIL && iter < max; l = CDR(l), iter++) {
                        V sub = CAR(l);
                        int m = (int)length(sub);
                        V argv[m ? m : 1];
                        for (int i = 0; i < m; i++) { argv[i] = CAR(sub); sub = CDR(sub); }
                        FArgs fa = {argv, m, 0, NIL, false, false};
                        fa.all = CDR(l);
                        format_run(out, body, bend, &fa);
                        if (fa.up_outer) break;
                    }
                } else {
                    V argv[n ? n : 1];
                    for (int i = 0; i < n; i++) { argv[i] = CAR(lst); lst = CDR(lst); }
                    FArgs fa = {argv, n, 0, NIL, false, false};
                    int iter = 0;
                    while ((fa.i < fa.n || (once && iter == 0)) && iter < max) {
                        format_run(out, body, bend, &fa);
                        iter++;
                        if (fa.up) break;
                    }
                }
            }
            p = after;
            break;
        }
        case '^': {
            bool stop;
            if (has[0]) stop = params[0] == 0;
            else if (colon) stop = a->all == NIL;
            else stop = a->i >= a->n;
            if (stop) {
                a->up = true;
                if (colon) a->up_outer = true;
                return;
            }
            break;
        }
        case '<': {
            // justification: only the simple ~mincol<...~> padding form
            const char *seps[64];
            int nseps;
            const char *close = find_close(p, end, '>', seps, &nseps, NULL);
            V tmp = make_stream(ST_STRING_OUT, 2);
            tmp->u.stream->str = make_buffer();
            format_run(tmp, p, close, a);
            V str = tmp->u.stream->str;
            pad_out(out, str->u.str.s, str->u.str.len, mincol, ' ', colon == false && at);
            p = skip_directive(close, end);
            break;
        }
        case 'W': prin(fnext(a), out, true); break;
        case 'I': case '_': break; // pretty-printer directives: no-ops
        default: {
            (void)dstart;
            V c = make_buffer();
            str_push(c, d);
            lerror("FORMAT: unknown directive ~~~A", c);
        }
        }
    }
}

static V lformat(V dest, V control, int n, V *args) {
    V out;
    bool to_string = dest == NIL;
    if (to_string) {
        out = make_stream(ST_STRING_OUT, 2);
        out->u.stream->str = make_buffer();
    } else if (STRINGP(dest)) {
        out = make_stream(ST_STRING_OUT, 2);
        out->u.stream->str = dest;
    } else out = get_stream(dest, 2);
    FArgs a = {args, n, 0, NIL, false, false};
    if (STRINGP(control)) format_run(out, control->u.str.s, control->u.str.s + control->u.str.len, &a);
    else {
        // a function: (funcall control stream args...)
        V argv[n + 1];
        argv[0] = out;
        for (int i = 0; i < n; i++) argv[i + 1] = args[i];
        apply(control, n + 1, argv);
    }
    if (to_string) {
        V s = out->u.stream->str;
        s->flags = 0;
        return s;
    }
    return NIL;
}
