// The tokenizer. Perl's tokens depend on what the parser expects: `/` starts a
// pattern where a term is expected and divides after one, and so do % & * < ?
// So the parser asks for each token saying whether it expects a term.

enum {
    T_EOF, T_NUM, T_STR, T_ISTR, T_IDENT, T_SVAR, T_AVAR, T_HVAR, T_FVAR, T_ARYLEN, T_CAST,
    T_OP, T_MATCH, T_SUBST, T_TRANS, T_QW, T_READLINE, T_QR, T_BACKTICK, T_GLOBVAR,
};

typedef struct Tok {
    int t;
    int line;
    size_t start; // where it began, to lex again in the other mode
    bool term;    // the mode it was read in
    char op[5];
    char *s;      // name, string, pattern
    size_t slen;
    char *s2;     // replacement (s///), target list (tr///)
    size_t s2len;
    char flags[16];
    double n;
    int64_t i;
    bool isint;
    char nextc;     // the first character after the token and any blanks
    bool fatcomma;  // an identifier followed by =>
    bool space_before;
    char delim;     // the opening delimiter of a quote
} Tok;

typedef struct Lexer {
    const char *src;
    size_t len, pos;
    int line;
    const char *file;
    size_t heredoc_end; // where the line after pending here-documents starts
    int heredoc_lines;
    size_t data_pos;    // after __END__ / __DATA__, or 0
    bool has_data;
    int prev_t;         // the type of the previous token
    char prev_op[5];
} Lexer;

static void lex_error(Lexer *L, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char msg[512];
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    die_fmt("%s at %s line %d.\n", msg, L->file, L->line);
}

static bool is_word_start(char c) { return isalpha((unsigned char)c) || c == '_'; }
static bool is_word(char c) { return isalnum((unsigned char)c) || c == '_'; }

static void lex_newline(Lexer *L) {
    // at a newline: skip past the bodies of here-documents started on this line
    L->line++;
    if (L->heredoc_end) {
        L->pos = L->heredoc_end;
        L->line += L->heredoc_lines;
        L->heredoc_end = 0;
        L->heredoc_lines = 0;
    }
}

static bool at_line_start(Lexer *L, size_t p) { return p == 0 || L->src[p - 1] == '\n'; }

static void skip_space(Lexer *L) {
    for (;;) {
        if (L->pos >= L->len) return;
        char c = L->src[L->pos];
        if (c == '\n') {
            L->pos++;
            lex_newline(L);
            // POD: from a line starting with =word to a line starting with =cut
            if (L->pos < L->len && L->src[L->pos] == '=' && L->pos + 1 < L->len && isalpha((unsigned char)L->src[L->pos + 1])) {
                for (;;) {
                    const char *nl = memchr(L->src + L->pos, '\n', L->len - L->pos);
                    bool cut = !strncmp(L->src + L->pos, "=cut", 4) && (L->pos + 4 >= L->len || !is_word(L->src[L->pos + 4]));
                    if (!nl) {
                        L->pos = L->len;
                        break;
                    }
                    L->pos = nl - L->src + 1;
                    L->line++;
                    if (cut) break;
                }
            }
        } else if (c == ' ' || c == '\t' || c == '\r' || c == '\f') {
            L->pos++;
        } else if (c == '#') {
            while (L->pos < L->len && L->src[L->pos] != '\n') L->pos++;
        } else if (c == '=' && at_line_start(L, L->pos) && L->pos + 1 < L->len && isalpha((unsigned char)L->src[L->pos + 1])) {
            L->pos--; // let the newline branch see it: only happens at the start of the file
            if (L->pos == (size_t)-1) {
                L->pos = 0;
                // POD at the very start
                for (;;) {
                    const char *nl = memchr(L->src + L->pos, '\n', L->len - L->pos);
                    bool cut = !strncmp(L->src + L->pos, "=cut", 4);
                    if (!nl) {
                        L->pos = L->len;
                        break;
                    }
                    L->pos = nl - L->src + 1;
                    L->line++;
                    if (cut) break;
                }
            } else {
                L->pos++;
                return;
            }
        } else
            return;
    }
}

static char peekc(Lexer *L, size_t off) { return L->pos + off < L->len ? L->src[L->pos + off] : 0; }

// the next character that is not a blank, from position p
static char next_nonblank(Lexer *L, size_t p, size_t *at) {
    while (p < L->len && (L->src[p] == ' ' || L->src[p] == '\t' || L->src[p] == '\n' || L->src[p] == '\r')) p++;
    if (at) *at = p;
    return p < L->len ? L->src[p] : 0;
}

static char closing_delim(char c) {
    switch (c) {
    case '(': return ')';
    case '[': return ']';
    case '{': return '}';
    case '<': return '>';
    }
    return c;
}

// reads a delimited string starting after the opening delimiter `open`;
// the result keeps backslashes as they are
static char *read_delim(Lexer *L, char open, size_t *outlen) {
    char close = closing_delim(open);
    int depth = 1;
    Buf b = {0};
    int startline = L->line;
    for (;;) {
        if (L->pos >= L->len) {
            L->line = startline;
            lex_error(L, "Can't find string terminator \"%c\" anywhere before EOF", close);
        }
        char c = L->src[L->pos++];
        if (c == '\n') L->line++;
        if (c == '\\' && L->pos < L->len) {
            char d = L->src[L->pos++];
            if (d == '\n') L->line++;
            buf_addc(&b, '\\');
            buf_addc(&b, d);
            continue;
        }
        if (open != close && c == open) depth++;
        else if (c == close) {
            if (--depth == 0) break;
        }
        buf_addc(&b, c);
    }
    *outlen = b.len;
    if (!b.p) b.p = xstrdup("");
    return b.p;
}

static void read_flags(Lexer *L, Tok *t) {
    int n = 0;
    while (L->pos < L->len && isalpha((unsigned char)L->src[L->pos]) && n < 15) t->flags[n++] = L->src[L->pos++];
    t->flags[n] = 0;
}

// the opening delimiter of a quote-like operator, after optional blanks
static char quote_open(Lexer *L) {
    skip_space(L);
    if (L->pos >= L->len) lex_error(L, "Missing delimiter");
    return L->src[L->pos++];
}

// a here-document: <<"END", <<'END', <<END, <<~END
static void read_heredoc(Lexer *L, Tok *t) {
    bool indent = false;
    if (peekc(L, 0) == '~') {
        indent = true;
        L->pos++;
    }
    bool interp = true;
    char term[256];
    size_t tl = 0;
    char q = peekc(L, 0);
    if (q == '"' || q == '\'') {
        interp = q == '"';
        L->pos++;
        while (L->pos < L->len && L->src[L->pos] != q && tl < 255) term[tl++] = L->src[L->pos++];
        L->pos++;
    } else {
        while (L->pos < L->len && is_word(L->src[L->pos]) && tl < 255) term[tl++] = L->src[L->pos++];
    }
    term[tl] = 0;
    // the body starts on the next line, or after an earlier here-document's
    size_t p = L->heredoc_end;
    if (!p) {
        const char *nl = memchr(L->src + L->pos, '\n', L->len - L->pos);
        p = nl ? (size_t)(nl - L->src) + 1 : L->len;
    }
    Buf body = {0};
    int lines = 0;
    size_t ind = 0; // indentation to remove (<<~)
    size_t body_start = p;
    bool found = false;
    while (p < L->len) {
        const char *nl = memchr(L->src + p, '\n', L->len - p);
        size_t e = nl ? (size_t)(nl - L->src) : L->len;
        size_t s = p;
        if (indent)
            while (s < e && (L->src[s] == ' ' || L->src[s] == '\t')) s++;
        size_t le = e;
        if (le > s && L->src[le - 1] == '\r') le--;
        lines++;
        if (le - s == tl && !memcmp(L->src + s, term, tl)) {
            ind = s - p;
            found = true;
            p = nl ? e + 1 : e;
            break;
        }
        p = nl ? e + 1 : e;
    }
    if (!found) lex_error(L, "Can't find string terminator \"%s\" anywhere before EOF", term);
    // collect the lines before the terminator
    size_t q2 = body_start;
    for (int i = 0; i < lines - 1; i++) {
        const char *nl = memchr(L->src + q2, '\n', L->len - q2);
        size_t e = nl ? (size_t)(nl - L->src) : L->len;
        size_t s = q2;
        if (indent) {
            size_t k = 0;
            while (s < e && k < ind && (L->src[s] == ' ' || L->src[s] == '\t')) s++, k++;
        }
        buf_add(&body, L->src + s, e - s);
        buf_addc(&body, '\n');
        q2 = e + 1;
    }
    L->heredoc_end = p;
    L->heredoc_lines += lines;
    t->t = interp ? T_ISTR : T_STR;
    if (!body.p) body.p = xstrdup("");
    t->s = body.p;
    t->slen = body.len;
    t->delim = interp ? '"' : '\'';
    if (!interp) { // single-quoted here-documents keep backslashes as they are
        t->delim = 'H';
    }
}

static const char *ops3[] = {"<=>", "**=", "||=", "&&=", "//=", "...", "<<=", ">>=", NULL};
static const char *ops2[] = {"=>", "->", "++", "--", "**", "=~", "!~", "==", "!=", "<=", ">=", "&&", "||", "//", "..",
                             "::", "+=", "-=", "*=", "/=", ".=", "%=", "x=", "&=", "|=", "^=", "<<", ">>", NULL};

// identifiers after which a term (not an operator) comes: `split /,/`
static bool word_wants_term(const char *w, size_t n) {
    static const char *words[] = {
        "split", "grep", "map", "join", "return", "and", "or", "not", "if", "unless", "while", "until", "push",
        "unshift", "print", "say", "printf", "die", "warn", "x", "lt", "gt", "le", "ge", "eq", "ne", "cmp", "when",
        "xor", "sort", "reverse", "defined", "ref", "scalar", "lc", "uc", "length", "foreach", "for", "elsif",
        "else", "do", "eval", "local", "my", "our", "exists", "delete", "wantarray", "sprintf", "croak", "confess",
        "chomp", "chop", "keys", "values", "each", "open", "close", "shift", "pop", NULL};
    for (int i = 0; words[i]; i++)
        if (strlen(words[i]) == n && !memcmp(words[i], w, n)) return true;
    return false;
}

static void tok_free(Tok *t) {
    free(t->s);
    free(t->s2);
    t->s = t->s2 = NULL;
}

// reads a variable name after a sigil: identifiers with ::, ${name}, or
// punctuation. Returns false if what follows is not a name.
static bool read_varname(Lexer *L, Buf *b, char sigil) {
    char c = peekc(L, 0);
    if (c == ':' && peekc(L, 1) == ':' && is_word_start(peekc(L, 2))) {
        buf_adds(b, "main::");
        L->pos += 2;
        c = peekc(L, 0);
    }
    if (is_word_start(c)) {
        while (L->pos < L->len) {
            c = L->src[L->pos];
            if (is_word(c))
                buf_addc(b, c), L->pos++;
            else if (c == ':' && peekc(L, 1) == ':' && (is_word_start(peekc(L, 2)) || sigil == 0)) {
                buf_add(b, "::", 2);
                L->pos += 2;
            } else if (c == '\'' && is_word_start(peekc(L, 1)) && sigil != 0 && b->len) {
                buf_add(b, "::", 2); // the old package separator
                L->pos++;
            } else
                break;
        }
        return true;
    }
    if (isdigit((unsigned char)c)) {
        while (isdigit((unsigned char)peekc(L, 0))) buf_addc(b, L->src[L->pos++]);
        return true;
    }
    if (c == '^' && isupper((unsigned char)peekc(L, 1))) {
        buf_addc(b, '^');
        buf_addc(b, peekc(L, 1));
        L->pos += 2;
        return true;
    }
    if (sigil == '$' || sigil == '@' || sigil == '%') {
        if (c && strchr(sigil == '$' ? "&`'+!@/\\,;.0_<>[]|\"-" : (sigil == '@' ? "_-+" : "+-!"), c)) {
            if (sigil == '$' && c == '[' ) return false;
            buf_addc(b, c);
            L->pos++;
            return true;
        }
    }
    return false;
}

static void lex(Lexer *L, Tok *t, bool term) {
    memset(t, 0, sizeof *t);
    size_t before = L->pos;
    skip_space(L);
    t->space_before = L->pos != before;
    t->start = L->pos;
    t->term = term;
    t->line = L->line;
    if (L->pos >= L->len) {
        t->t = T_EOF;
        return;
    }
    const char *s = L->src;
    char c = s[L->pos];

    // numbers
    if (isdigit((unsigned char)c) || (c == '.' && isdigit((unsigned char)peekc(L, 1)) && term)) {
        size_t p = L->pos;
        t->t = T_NUM;
        if (c == '0' && (peekc(L, 1) == 'x' || peekc(L, 1) == 'X' || peekc(L, 1) == 'b' || peekc(L, 1) == 'B')) {
            int base = (peekc(L, 1) | 32) == 'x' ? 16 : 2;
            p += 2;
            uint64_t v = 0;
            while (p < L->len && (isxdigit((unsigned char)s[p]) || s[p] == '_')) {
                if (s[p] != '_') {
                    int d = isdigit((unsigned char)s[p]) ? s[p] - '0' : (tolower((unsigned char)s[p]) - 'a' + 10);
                    if (d >= base) break;
                    v = v * base + d;
                }
                p++;
            }
            t->i = (int64_t)v;
            t->isint = true;
            t->n = (double)v;
            L->pos = p;
        } else if (c == '0' && isdigit((unsigned char)peekc(L, 1))) {
            uint64_t v = 0;
            p++;
            while (p < L->len && ((s[p] >= '0' && s[p] <= '7') || s[p] == '_')) {
                if (s[p] != '_') v = v * 8 + (s[p] - '0');
                p++;
            }
            t->i = (int64_t)v;
            t->isint = true;
            t->n = (double)v;
            L->pos = p;
        } else {
            Buf b = {0};
            bool isfloat = false;
            while (p < L->len && (isdigit((unsigned char)s[p]) || s[p] == '_')) {
                if (s[p] != '_') buf_addc(&b, s[p]);
                p++;
            }
            if (p < L->len && s[p] == '.' && !(p + 1 < L->len && s[p + 1] == '.') &&
                !(p + 1 < L->len && is_word_start(s[p + 1]) && s[p + 1] != 'e' && s[p + 1] != 'E')) {
                isfloat = true;
                buf_addc(&b, '.');
                p++;
                while (p < L->len && (isdigit((unsigned char)s[p]) || s[p] == '_')) {
                    if (s[p] != '_') buf_addc(&b, s[p]);
                    p++;
                }
            }
            if (p < L->len && (s[p] == 'e' || s[p] == 'E') &&
                (isdigit((unsigned char)(p + 1 < L->len ? s[p + 1] : 0)) ||
                 ((p + 2 < L->len) && (s[p + 1] == '-' || s[p + 1] == '+') && isdigit((unsigned char)s[p + 2])))) {
                isfloat = true;
                buf_addc(&b, 'e');
                p++;
                if (s[p] == '-' || s[p] == '+') buf_addc(&b, s[p++]);
                while (p < L->len && isdigit((unsigned char)s[p])) buf_addc(&b, s[p++]);
            }
            L->pos = p;
            char *txt = buf_cstr(&b);
            if (txt[0] == '.') { // .5
                Buf b2 = {0};
                buf_addc(&b2, '0');
                buf_adds(&b2, txt);
                free(b.p);
                b = b2;
                txt = b.p;
            }
            t->n = strtod(txt, NULL);
            if (!isfloat && b.len < 19) {
                t->isint = true;
                t->i = strtoll(txt, NULL, 10);
            }
            free(b.p);
        }
        t->nextc = next_nonblank(L, L->pos, NULL);
        return;
    }

    // identifiers and quote-like operators
    if (is_word_start(c)) {
        Buf b = {0};
        read_varname(L, &b, 0);
        char *w = buf_cstr(&b);
        size_t wl = b.len;
        size_t at;
        char nc = next_nonblank(L, L->pos, &at);
        bool fat = nc == '=' && at + 1 < L->len && s[at + 1] == '>';
        bool after_arrow = L->prev_t == T_OP && !strcmp(L->prev_op, "->");
        bool in_brace_key = L->prev_t == T_OP && !strcmp(L->prev_op, "{") && nc == '}';
        bool quote_ok = !fat && !after_arrow && !in_brace_key && nc != ',' && nc != ';' && nc != ')' &&
                        !(nc == '=' && s[L->pos] != '=') && !(nc == '=' && at + 1 < L->len && s[at + 1] == '=');
        if (quote_ok && wl <= 2 && (!strcmp(w, "q") || !strcmp(w, "qq") || !strcmp(w, "qw") || !strcmp(w, "m") ||
                                    !strcmp(w, "s") || !strcmp(w, "tr") || !strcmp(w, "y") || !strcmp(w, "qr") ||
                                    !strcmp(w, "qx"))) {
            // `s` etc. only start a quote when followed by a delimiter
            size_t save = L->pos;
            int saveline = L->line;
            char d = next_nonblank(L, L->pos, NULL);
            if (d == '#' && L->pos < L->len && s[L->pos] == '#') d = '#';
            else if (d == '#') d = 0; // a comment after a blank: not a delimiter
            if (d && !is_word(d) && !isspace((unsigned char)d) && !(d == '=' && fat)) {
                char open;
                if (s[L->pos] == '#')
                    open = s[L->pos++];
                else
                    open = quote_open(L);
                t->delim = open;
                if (!strcmp(w, "q") || !strcmp(w, "qq") || !strcmp(w, "qx")) {
                    t->t = w[1] == 'q' ? T_ISTR : (w[1] == 'x' ? T_BACKTICK : T_STR);
                    t->s = read_delim(L, open, &t->slen);
                    if (t->t == T_STR) t->delim = open;
                } else if (!strcmp(w, "qw")) {
                    t->t = T_QW;
                    t->s = read_delim(L, open, &t->slen);
                } else if (!strcmp(w, "m") || !strcmp(w, "qr")) {
                    t->t = w[0] == 'm' ? T_MATCH : T_QR;
                    t->s = read_delim(L, open, &t->slen);
                    read_flags(L, t);
                } else { // s, tr, y
                    t->t = w[0] == 's' ? T_SUBST : T_TRANS;
                    t->s = read_delim(L, open, &t->slen);
                    char open2 = open;
                    if (closing_delim(open) != open) open2 = quote_open(L);
                    t->s2 = read_delim(L, open2, &t->s2len);
                    read_flags(L, t);
                }
                free(w);
                t->nextc = next_nonblank(L, L->pos, NULL);
                return;
            }
            L->pos = save;
            L->line = saveline;
        }
        if (!strcmp(w, "__END__") || !strcmp(w, "__DATA__")) {
            const char *nl = memchr(s + L->pos, '\n', L->len - L->pos);
            L->data_pos = nl ? (size_t)(nl - s) + 1 : L->len;
            L->has_data = true;
            L->pos = L->len;
            free(w);
            t->t = T_EOF;
            return;
        }
        t->t = T_IDENT;
        t->s = w;
        t->slen = wl;
        t->fatcomma = fat;
        t->nextc = nc;
        return;
    }

    // quotes
    if (c == '"' || c == '\'' || c == '`') {
        L->pos++;
        t->t = c == '"' ? T_ISTR : c == '`' ? T_BACKTICK : T_STR;
        t->delim = c;
        t->s = read_delim(L, c, &t->slen);
        t->nextc = next_nonblank(L, L->pos, NULL);
        return;
    }

    // variables
    if (c == '$' || c == '@' || (c == '%' && term) || (c == '&' && term && peekc(L, 1) != '&') || (c == '*' && term && (is_word_start(peekc(L, 1)) || peekc(L, 1) == '{'))) {
        L->pos++;
        if (c == '$' && peekc(L, 0) == '#') {
            // $#array, $#{expr}, $#$ref
            char d = peekc(L, 1);
            if (d == '{' || d == '$') {
                L->pos++;
                t->t = T_CAST;
                strcpy(t->op, "$#");
                return;
            }
            if (is_word_start(d) || d == '_' || d == ':') {
                L->pos++;
                Buf b = {0};
                read_varname(L, &b, '@');
                t->t = T_ARYLEN;
                t->s = buf_cstr(&b);
                t->slen = b.len;
                t->nextc = next_nonblank(L, L->pos, NULL);
                return;
            }
        }
        char d = peekc(L, 0);
        if (d == '{' ) {
            // ${name} is a plain variable; ${ expr } a dereference
            size_t p = L->pos + 1;
            while (p < L->len && (s[p] == ' ' || s[p] == '\t')) p++;
            size_t q = p;
            if (q < L->len && s[q] == '^') q++;
            while (q < L->len && (is_word(s[q]) || (s[q] == ':' && q + 1 < L->len && s[q + 1] == ':'))) q += s[q] == ':' ? 2 : 1;
            size_t r = q;
            while (r < L->len && (s[r] == ' ' || s[r] == '\t')) r++;
            if (q > p && r < L->len && s[r] == '}' && (is_word_start(s[p]) || s[p] == '^')) {
                t->t = c == '$' ? T_SVAR : c == '@' ? T_AVAR : c == '%' ? T_HVAR : c == '&' ? T_FVAR : T_GLOBVAR;
                t->s = xstrndup(s + p, q - p);
                t->slen = q - p;
                L->pos = r + 1;
                t->nextc = next_nonblank(L, L->pos, NULL);
                return;
            }
            t->t = T_CAST;
            t->op[0] = c;
            return;
        }
        if (d == '$') {
            // $$ alone is the process id; $$name is a dereference
            char e = peekc(L, 1);
            if (c == '$' && !(is_word_start(e) || e == '$' || e == '{' || e == ':')) {
                L->pos++;
                t->t = T_SVAR;
                t->s = xstrdup("$");
                t->slen = 1;
                t->nextc = next_nonblank(L, L->pos, NULL);
                return;
            }
            t->t = T_CAST;
            t->op[0] = c;
            return;
        }
        Buf b = {0};
        if (read_varname(L, &b, c == '&' || c == '*' ? 0 : c)) {
            t->t = c == '$' ? T_SVAR : c == '@' ? T_AVAR : c == '%' ? T_HVAR : c == '&' ? T_FVAR : T_GLOBVAR;
            t->s = buf_cstr(&b);
            t->slen = b.len;
            t->nextc = next_nonblank(L, L->pos, NULL);
            return;
        }
        free(b.p);
        if (c == '%' || c == '&' || c == '*') { // an operator after all
            L->pos--;
        } else
            lex_error(L, "syntax error near \"%c%c\"", c, d);
    }

    t->t = T_OP;
    // patterns, here-documents, readline and file tests where a term is expected
    if (term) {
        if (c == '/' ) {
            L->pos++;
            t->t = T_MATCH;
            t->delim = '/';
            t->s = read_delim(L, '/', &t->slen);
            read_flags(L, t);
            t->nextc = next_nonblank(L, L->pos, NULL);
            return;
        }
        if (c == '?' && 0) {
        }
        if (c == '<' && peekc(L, 1) == '<' && (peekc(L, 2) == '"' || peekc(L, 2) == '\'' || peekc(L, 2) == '~' || is_word_start(peekc(L, 2)))) {
            L->pos += 2;
            read_heredoc(L, t);
            t->nextc = next_nonblank(L, L->pos, NULL);
            return;
        }
        if (c == '<' && peekc(L, 1) != '=' && peekc(L, 1) != '<') {
            // <FH>, <$fh>, <>, <STDIN>, or a file glob <*.c>
            const char *gt = memchr(s + L->pos + 1, '>', L->len - L->pos - 1);
            const char *nl = memchr(s + L->pos + 1, '\n', L->len - L->pos - 1);
            if (gt && (!nl || gt < nl)) {
                size_t n = gt - (s + L->pos + 1);
                t->t = T_READLINE;
                t->s = xstrndup(s + L->pos + 1, n);
                t->slen = n;
                L->pos = gt - s + 1;
                t->nextc = next_nonblank(L, L->pos, NULL);
                return;
            }
        }
        if (c == '-' && isalpha((unsigned char)peekc(L, 1)) && !is_word(peekc(L, 2)) && strchr("edfsrwxzlMACopSbcugkRWXOt", peekc(L, 1))) {
            size_t at;
            char nc = next_nonblank(L, L->pos + 2, &at);
            if (nc != '=' && nc != ',' && nc != '}' ) {
                t->op[0] = '-';
                t->op[1] = peekc(L, 1);
                t->op[2] = 'X'; // a file test
                L->pos += 2;
                t->nextc = nc;
                return;
            }
        }
    }
    for (int i = 0; ops3[i]; i++)
        if (!strncmp(s + L->pos, ops3[i], 3)) {
            memcpy(t->op, ops3[i], 3);
            L->pos += 3;
            t->nextc = next_nonblank(L, L->pos, NULL);
            return;
        }
    for (int i = 0; ops2[i]; i++)
        if (!strncmp(s + L->pos, ops2[i], 2)) {
            // `x=` only as an operator after a term
            if (ops2[i][0] == 'x') continue;
            memcpy(t->op, ops2[i], 2);
            L->pos += 2;
            t->nextc = next_nonblank(L, L->pos, NULL);
            return;
        }
    t->op[0] = c;
    L->pos++;
    t->nextc = next_nonblank(L, L->pos, NULL);
}
