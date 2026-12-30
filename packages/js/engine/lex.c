// The lexer: source text (UTF-8) to tokens.

enum {
    TK_EOF, TK_NUM, TK_STR, TK_TEMPLATE, TK_NAME, TK_PRIVATE, TK_REGEX, TK_BIGINT,
    // punctuators
    TK_LBRACE, TK_RBRACE, TK_LPAREN, TK_RPAREN, TK_LBRACK, TK_RBRACK, TK_DOT, TK_ELLIPSIS, TK_SEMI, TK_COMMA,
    TK_LT, TK_GT, TK_LE, TK_GE, TK_EQ, TK_NE, TK_SEQ, TK_SNE, TK_PLUS, TK_MINUS, TK_STAR, TK_SLASH, TK_PERCENT,
    TK_POW, TK_INC, TK_DEC, TK_SHL, TK_SAR, TK_SHR, TK_AMP, TK_PIPE, TK_CARET, TK_BANG, TK_TILDE, TK_AND, TK_OR,
    TK_NULLISH, TK_QUESTION, TK_OPTCHAIN, TK_COLON, TK_ASSIGN, TK_ARROW,
    // compound assignment: same order as their operators
    TK_PLUS_ASSIGN, TK_MINUS_ASSIGN, TK_STAR_ASSIGN, TK_SLASH_ASSIGN, TK_PERCENT_ASSIGN, TK_POW_ASSIGN,
    TK_SHL_ASSIGN, TK_SAR_ASSIGN, TK_SHR_ASSIGN, TK_AMP_ASSIGN, TK_PIPE_ASSIGN, TK_CARET_ASSIGN, TK_AND_ASSIGN,
    TK_OR_ASSIGN, TK_NULLISH_ASSIGN,
};

// keywords (TK_NAME tokens carry one of these in .kw)
enum {
    KW_NONE, KW_BREAK, KW_CASE, KW_CATCH, KW_CLASS, KW_CONST, KW_CONTINUE, KW_DEBUGGER, KW_DEFAULT, KW_DELETE,
    KW_DO, KW_ELSE, KW_EXPORT, KW_EXTENDS, KW_FINALLY, KW_FOR, KW_FUNCTION, KW_IF, KW_IMPORT, KW_IN,
    KW_INSTANCEOF, KW_NEW, KW_RETURN, KW_SUPER, KW_SWITCH, KW_THIS, KW_THROW, KW_TRY, KW_TYPEOF, KW_VAR,
    KW_VOID, KW_WHILE, KW_WITH, KW_NULL, KW_TRUE, KW_FALSE, KW_ENUM,
    // contextual: still usable as names
    KW_LET, KW_STATIC, KW_YIELD, KW_AWAIT, KW_ASYNC, KW_OF, KW_GET, KW_SET, KW_FROM, KW_AS, KW_TARGET,
    KW_CONTEXTUAL = KW_LET,
};

static const char *const keywords[] = {
    "", "break", "case", "catch", "class", "const", "continue", "debugger", "default", "delete", "do", "else",
    "export", "extends", "finally", "for", "function", "if", "import", "in", "instanceof", "new", "return",
    "super", "switch", "this", "throw", "try", "typeof", "var", "void", "while", "with", "null", "true", "false",
    "enum", "let", "static", "yield", "await", "async", "of", "get", "set", "from", "as", "target",
};

typedef struct Token {
    int type, kw;
    bool nl;          // a line break came before it
    bool escaped;     // a name written with \u escapes (not a keyword)
    uint32_t start, end, line, col;
    double num;
    Str *str;         // names (interned), strings, template cooked text, regex pattern
    Str *raw;         // template raw text; regex flags
    bool tail;        // template: last part
    bool bad_escape;  // template: cooked is undefined
    bool legacy_octal;
} Token;

typedef struct Lexer {
    const char *src;
    uint32_t len, pos, line, linestart;
    Token tok;
    int prev_type, prev_kw;
    const char *file;
    char err[256];
    jmp_buf *fail;
    uint32_t err_line, err_col;
    uint32_t prev_end;
} Lexer;

static Str *kw_atoms[sizeof(keywords) / sizeof(*keywords)];

static _Noreturn void lex_error_at(Lexer *L, uint32_t line, uint32_t col, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(L->err, sizeof(L->err), fmt, ap);
    va_end(ap);
    L->err_line = line;
    L->err_col = col;
    longjmp(*L->fail, 1);
}

#define lex_error(L, ...) lex_error_at(L, (L)->line, (L)->pos - (L)->linestart + 1, __VA_ARGS__)

static int kw_lookup(Str *s) {
    for (size_t i = 1; i < sizeof(keywords) / sizeof(*keywords); i++)
        if (kw_atoms[i] == s) return (int)i;
    return KW_NONE;
}

static uint32_t utf8_next(Lexer *L) { // decodes the code point at pos and advances
    const unsigned char *s = (const unsigned char *)L->src;
    uint32_t c = s[L->pos];
    if (c < 0x80) {
        L->pos++;
        return c;
    }
    int need = (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : 0;
    c &= need == 1 ? 0x1F : need == 2 ? 0x0F : 0x07;
    L->pos++;
    for (int i = 0; i < need && L->pos < L->len; i++) c = c << 6 | (s[L->pos++] & 0x3F);
    return c;
}

static bool id_start(uint32_t c) { return isalpha(c) || c == '$' || c == '_' || c >= 0x80; }
static bool id_part(uint32_t c) { return isalnum(c) || c == '$' || c == '_' || c >= 0x80 || c == 0x200C || c == 0x200D; }

__attribute__((unused)) static bool is_line_term(uint32_t c) { return c == '\n' || c == '\r' || c == 0x2028 || c == 0x2029; }

static void newline(Lexer *L) {
    L->line++;
    L->linestart = L->pos;
}

static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    c |= 32;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

// Reads \u{...} or \uXXXX after the "\u"; -1 if malformed.
static int32_t read_unicode_escape(Lexer *L) {
    const char *s = L->src;
    if (L->pos < L->len && s[L->pos] == '{') {
        L->pos++;
        uint32_t v = 0;
        int n = 0;
        while (L->pos < L->len && s[L->pos] != '}') {
            int h = hexval(s[L->pos]);
            if (h < 0 || v > 0x10FFFF) return -1;
            v = v * 16 + h;
            L->pos++;
            n++;
        }
        if (L->pos >= L->len || !n || v > 0x10FFFF) return -1;
        L->pos++;
        return v;
    }
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        if (L->pos >= L->len) return -1;
        int h = hexval(s[L->pos]);
        if (h < 0) return -1;
        v = v * 16 + h;
        L->pos++;
    }
    return v;
}

// One escape sequence after a backslash, into b. Returns false if it is
// malformed (an error in strings, undefined cooked text in templates).
static bool read_escape(Lexer *L, SB *b, bool in_template, bool *octal) {
    const char *s = L->src;
    if (L->pos >= L->len) return false;
    char c = s[L->pos];
    switch (c) {
    case 'n': L->pos++; sb_ch(b, '\n'); return true;
    case 't': L->pos++; sb_ch(b, '\t'); return true;
    case 'r': L->pos++; sb_ch(b, '\r'); return true;
    case 'b': L->pos++; sb_ch(b, '\b'); return true;
    case 'f': L->pos++; sb_ch(b, '\f'); return true;
    case 'v': L->pos++; sb_ch(b, '\v'); return true;
    case '\r':
        L->pos++;
        if (L->pos < L->len && s[L->pos] == '\n') L->pos++;
        newline(L);
        return true;
    case '\n':
        L->pos++;
        newline(L);
        return true;
    case 'x': {
        L->pos++;
        if (L->pos + 2 > L->len) return false;
        int h1 = hexval(s[L->pos]), h2 = hexval(s[L->pos + 1]);
        if (h1 < 0 || h2 < 0) return false;
        L->pos += 2;
        sb_ch(b, h1 * 16 + h2);
        return true;
    }
    case 'u': {
        L->pos++;
        int32_t v = read_unicode_escape(L);
        if (v < 0) return false;
        sb_ch(b, v);
        return true;
    }
    default:
        if (c >= '0' && c <= '7') {
            if (c == '0' && !(L->pos + 1 < L->len && s[L->pos + 1] >= '0' && s[L->pos + 1] <= '9')) {
                L->pos++;
                sb_ch(b, 0);
                return true;
            }
            if (in_template) return false;
            *octal = true;
            int v = 0, n = 0;
            while (n < 3 && L->pos < L->len && s[L->pos] >= '0' && s[L->pos] <= '7' && v * 8 + (s[L->pos] - '0') < 256) {
                v = v * 8 + (s[L->pos++] - '0');
                n++;
            }
            sb_ch(b, v);
            return true;
        }
        if ((c == '8' || c == '9') && in_template) return false;
        uint32_t cp = utf8_next(L);
        if (cp == 0x2028 || cp == 0x2029) {
            newline(L);
            return true;
        }
        sb_ch(b, cp);
        return true;
    }
}

static void lex_string(Lexer *L, char q) {
    SB b;
    sb_init(&b);
    L->pos++;
    for (;;) {
        if (L->pos >= L->len) {
            sb_free(&b);
            lex_error(L, "Invalid or unexpected token (unterminated string)");
        }
        char c = L->src[L->pos];
        if (c == q) {
            L->pos++;
            break;
        }
        if (c == '\n' || c == '\r') {
            sb_free(&b);
            lex_error(L, "Invalid or unexpected token (unterminated string)");
        }
        if (c == '\\') {
            L->pos++;
            bool oct = false;
            if (!read_escape(L, &b, false, &oct)) {
                sb_free(&b);
                lex_error(L, "Invalid escape sequence");
            }
            if (oct) L->tok.legacy_octal = true;
            continue;
        }
        sb_ch(&b, utf8_next(L));
    }
    L->tok.type = TK_STR;
    L->tok.str = sb_done(&b);
}

// Reads a template part starting after ` or }: up to ${ or `.
static void lex_template_part(Lexer *L) {
    SB b, raw;
    sb_init(&b);
    sb_init(&raw);
    bool bad = false;
    for (;;) {
        if (L->pos >= L->len) {
            sb_free(&b);
            sb_free(&raw);
            lex_error(L, "Unterminated template literal");
        }
        char c = L->src[L->pos];
        if (c == '`') {
            L->pos++;
            L->tok.tail = true;
            break;
        }
        if (c == '$' && L->pos + 1 < L->len && L->src[L->pos + 1] == '{') {
            L->pos += 2;
            L->tok.tail = false;
            break;
        }
        if (c == '\\') {
            uint32_t st = L->pos;
            L->pos++;
            bool oct = false;
            if (!read_escape(L, &b, true, &oct)) {
                bad = true;
                if (L->pos < L->len) L->pos++;
            }
            for (uint32_t i = st; i < L->pos; i++) {
                if (L->src[i] == '\r') {
                    sb_ch(&raw, '\n');
                    if (i + 1 < L->pos && L->src[i + 1] == '\n') i++;
                } else
                    sb_ch(&raw, (unsigned char)L->src[i]);
            }
            continue;
        }
        if (c == '\r') {
            L->pos++;
            if (L->pos < L->len && L->src[L->pos] == '\n') L->pos++;
            newline(L);
            sb_ch(&b, '\n');
            sb_ch(&raw, '\n');
            continue;
        }
        if (c == '\n') {
            L->pos++;
            newline(L);
            sb_ch(&b, '\n');
            sb_ch(&raw, '\n');
            continue;
        }
        uint32_t cp = utf8_next(L);
        sb_ch(&b, cp);
        sb_ch(&raw, cp);
    }
    L->tok.type = TK_TEMPLATE;
    L->tok.bad_escape = bad;
    L->tok.str = sb_done(&b);
    L->tok.raw = sb_done(&raw);
}

static void lex_number(Lexer *L) {
    const char *s = L->src;
    uint32_t st = L->pos;
    if (s[L->pos] == '0' && L->pos + 1 < L->len && strchr("xXoObB", s[L->pos + 1]) && s[L->pos + 1]) {
        int base = (s[L->pos + 1] | 32) == 'x' ? 16 : (s[L->pos + 1] | 32) == 'o' ? 8 : 2;
        L->pos += 2;
        double v = 0;
        int n = 0;
        while (L->pos < L->len) {
            int c = s[L->pos];
            if (c == '_') {
                L->pos++;
                continue;
            }
            int d = hexval(c);
            if (c >= 'g' && c <= 'z') d = 99;
            if (d < 0 || d >= base) break;
            v = v * base + d;
            L->pos++;
            n++;
        }
        if (!n) lex_error(L, "Invalid or unexpected token");
        if (L->pos < L->len && s[L->pos] == 'n') {
            L->pos++;
            L->tok.type = TK_BIGINT;
        } else
            L->tok.type = TK_NUM;
        L->tok.num = v;
        if (L->pos < L->len && id_start((unsigned char)s[L->pos])) lex_error(L, "Invalid or unexpected token");
        return;
    }
    // legacy octal 0777
    if (s[L->pos] == '0' && L->pos + 1 < L->len && s[L->pos + 1] >= '0' && s[L->pos + 1] <= '9') {
        uint32_t p = L->pos + 1;
        bool octal = true;
        while (p < L->len && isdigit((unsigned char)s[p])) {
            if (s[p] >= '8') octal = false;
            p++;
        }
        if (octal) {
            double v = 0;
            for (uint32_t i = L->pos + 1; i < p; i++) v = v * 8 + (s[i] - '0');
            L->pos = p;
            L->tok.type = TK_NUM;
            L->tok.num = v;
            return;
        }
    }
    while (L->pos < L->len && (isdigit((unsigned char)s[L->pos]) || s[L->pos] == '_')) L->pos++;
    if (L->pos < L->len && s[L->pos] == 'n') {
        L->tok.type = TK_BIGINT;
        L->tok.num = parse_number_exact(s + st, L->pos - st);
        L->pos++;
        return;
    }
    if (L->pos < L->len && s[L->pos] == '.') {
        L->pos++;
        while (L->pos < L->len && (isdigit((unsigned char)s[L->pos]) || s[L->pos] == '_')) L->pos++;
    }
    if (L->pos < L->len && (s[L->pos] | 32) == 'e') {
        uint32_t p = L->pos + 1;
        if (p < L->len && (s[p] == '+' || s[p] == '-')) p++;
        if (p < L->len && isdigit((unsigned char)s[p])) {
            while (p < L->len && isdigit((unsigned char)s[p])) p++;
            L->pos = p;
        } else
            lex_error(L, "Invalid or unexpected token");
    }
    if (L->pos < L->len && id_start((unsigned char)s[L->pos])) lex_error(L, "Invalid or unexpected token");
    L->tok.type = TK_NUM;
    L->tok.num = parse_number_exact(s + st, L->pos - st);
}

static bool regex_allowed(Lexer *L) {
    int t = L->prev_type;
    if (t == TK_NUM || t == TK_STR || t == TK_TEMPLATE || t == TK_REGEX || t == TK_RPAREN || t == TK_RBRACK ||
        t == TK_RBRACE || t == TK_INC || t == TK_DEC || t == TK_PRIVATE || t == TK_BIGINT)
        return false;
    if (t == TK_NAME) {
        int k = L->prev_kw;
        return k != KW_NONE && k < KW_CONTEXTUAL && k != KW_THIS && k != KW_SUPER && k != KW_NULL &&
               k != KW_TRUE && k != KW_FALSE;
    }
    return true;
}

static void lex_regex(Lexer *L) {
    SB b;
    sb_init(&b);
    L->pos++;
    bool in_class = false;
    for (;;) {
        if (L->pos >= L->len || L->src[L->pos] == '\n' || L->src[L->pos] == '\r') {
            sb_free(&b);
            lex_error(L, "Invalid regular expression: missing /");
        }
        char c = L->src[L->pos];
        if (c == '\\') {
            sb_ch(&b, '\\');
            L->pos++;
            if (L->pos < L->len) sb_ch(&b, utf8_next(L));
            continue;
        }
        if (c == '[') in_class = true;
        else if (c == ']') in_class = false;
        else if (c == '/' && !in_class) {
            L->pos++;
            break;
        }
        sb_ch(&b, utf8_next(L));
    }
    uint32_t fs = L->pos;
    while (L->pos < L->len && id_part((unsigned char)L->src[L->pos])) L->pos++;
    L->tok.type = TK_REGEX;
    L->tok.str = sb_done(&b);
    L->tok.raw = str_from_utf8(L->src + fs, L->pos - fs);
}

static void lex_name(Lexer *L, int type) {
    SB b;
    sb_init(&b);
    bool esc = false;
    uint32_t st = L->pos;
    bool plain = true;
    while (L->pos < L->len) {
        unsigned char c = L->src[L->pos];
        if (c == '\\') {
            if (L->pos + 1 >= L->len || L->src[L->pos + 1] != 'u') lex_error(L, "Invalid or unexpected token");
            if (plain) {
                for (uint32_t i = st; i < L->pos; i++) sb_ch(&b, (unsigned char)L->src[i]);
                plain = false;
            }
            L->pos += 2;
            int32_t v = read_unicode_escape(L);
            if (v < 0) lex_error(L, "Invalid Unicode escape sequence");
            sb_ch(&b, v);
            esc = true;
            continue;
        }
        if (c < 0x80 ? !id_part(c) : false) break;
        if (c >= 0x80) {
            uint32_t save = L->pos;
            uint32_t cp = utf8_next(L);
            if (cp == 0x2028 || cp == 0x2029 || cp == 0xA0 || cp == 0xFEFF || (cp >= 0x2000 && cp <= 0x200A) ||
                cp == 0x3000 || cp == 0x202F || cp == 0x205F) {
                L->pos = save;
                break;
            }
            if (!plain) sb_ch(&b, cp);
            continue;
        }
        if (!plain) sb_ch(&b, c);
        L->pos++;
    }
    Str *s;
    if (plain) {
        sb_free(&b);
        s = intern_utf8(L->src + st, L->pos - st);
    } else
        s = intern_str(sb_done(&b));
    L->tok.type = type;
    L->tok.str = s;
    L->tok.escaped = esc;
    L->tok.kw = type == TK_NAME && !esc ? kw_lookup(s) : KW_NONE;
}

static void lex_next(Lexer *L) {
    L->prev_type = L->tok.type;
    L->prev_end = L->tok.end;
    L->prev_kw = L->tok.kw;
    const char *s = L->src;
    bool nl = false;
    for (;;) {
        if (L->pos >= L->len) break;
        unsigned char c = s[L->pos];
        if (c == '\n') {
            L->pos++;
            newline(L);
            nl = true;
        } else if (c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f')
            L->pos++;
        else if (c == '/' && L->pos + 1 < L->len && s[L->pos + 1] == '/') {
            while (L->pos < L->len && s[L->pos] != '\n') L->pos++;
        } else if (c == '/' && L->pos + 1 < L->len && s[L->pos + 1] == '*') {
            L->pos += 2;
            for (;;) {
                if (L->pos + 1 >= L->len) lex_error(L, "Unterminated comment");
                if (s[L->pos] == '*' && s[L->pos + 1] == '/') {
                    L->pos += 2;
                    break;
                }
                if (s[L->pos] == '\n') {
                    L->pos++;
                    newline(L);
                    nl = true;
                } else
                    L->pos++;
            }
        } else if (c == '#' && L->pos == 0 && L->pos + 1 < L->len && s[1] == '!') {
            while (L->pos < L->len && s[L->pos] != '\n') L->pos++;
        } else if (c >= 0x80) {
            uint32_t save = L->pos;
            uint32_t cp = utf8_next(L);
            if (cp == 0x2028 || cp == 0x2029) {
                newline(L);
                nl = true;
            } else if (!(cp == 0xA0 || cp == 0xFEFF || (cp >= 0x2000 && cp <= 0x200A) || cp == 0x3000 ||
                         cp == 0x202F || cp == 0x205F || cp == 0x1680)) {
                L->pos = save;
                break;
            }
        } else
            break;
    }
    Token *t = &L->tok;
    t->nl = nl;
    t->kw = KW_NONE;
    t->escaped = false;
    t->legacy_octal = false;
    t->start = L->pos;
    t->line = L->line;
    t->col = L->pos - L->linestart + 1;
    if (L->pos >= L->len) {
        t->type = TK_EOF;
        t->end = L->pos;
        return;
    }
    unsigned char c = s[L->pos];
    unsigned char c1 = L->pos + 1 < L->len ? s[L->pos + 1] : 0;
    unsigned char c2 = L->pos + 2 < L->len ? s[L->pos + 2] : 0;
    unsigned char c3 = L->pos + 3 < L->len ? s[L->pos + 3] : 0;
#define P(n, ty) do { L->pos += n; t->type = ty; t->end = L->pos; return; } while (0)
    if (isdigit(c) || (c == '.' && isdigit(c1))) {
        lex_number(L);
        t->end = L->pos;
        return;
    }
    if (id_start(c) || c == '\\') {
        lex_name(L, TK_NAME);
        t->end = L->pos;
        return;
    }
    switch (c) {
    case '#':
        L->pos++;
        if (L->pos < L->len && (id_start((unsigned char)s[L->pos]) || s[L->pos] == '\\')) {
            uint32_t st = L->pos - 1;
            lex_name(L, TK_PRIVATE);
            // keep the '#' in the name
            t->str = intern_utf8(s + st, L->pos - st);
            t->end = L->pos;
            return;
        }
        lex_error(L, "Invalid or unexpected token");
    case '"': case '\'':
        lex_string(L, c);
        t->end = L->pos;
        return;
    case '`':
        L->pos++;
        lex_template_part(L);
        t->end = L->pos;
        return;
    case '{': P(1, TK_LBRACE);
    case '}': P(1, TK_RBRACE);
    case '(': P(1, TK_LPAREN);
    case ')': P(1, TK_RPAREN);
    case '[': P(1, TK_LBRACK);
    case ']': P(1, TK_RBRACK);
    case ';': P(1, TK_SEMI);
    case ',': P(1, TK_COMMA);
    case ':': P(1, TK_COLON);
    case '~': P(1, TK_TILDE);
    case '.':
        if (c1 == '.' && c2 == '.') P(3, TK_ELLIPSIS);
        P(1, TK_DOT);
    case '<':
        if (c1 == '<') {
            if (c2 == '=') P(3, TK_SHL_ASSIGN);
            P(2, TK_SHL);
        }
        if (c1 == '=') P(2, TK_LE);
        P(1, TK_LT);
    case '>':
        if (c1 == '>') {
            if (c2 == '>') {
                if (c3 == '=') P(4, TK_SHR_ASSIGN);
                P(3, TK_SHR);
            }
            if (c2 == '=') P(3, TK_SAR_ASSIGN);
            P(2, TK_SAR);
        }
        if (c1 == '=') P(2, TK_GE);
        P(1, TK_GT);
    case '=':
        if (c1 == '=') {
            if (c2 == '=') P(3, TK_SEQ);
            P(2, TK_EQ);
        }
        if (c1 == '>') P(2, TK_ARROW);
        P(1, TK_ASSIGN);
    case '!':
        if (c1 == '=') {
            if (c2 == '=') P(3, TK_SNE);
            P(2, TK_NE);
        }
        P(1, TK_BANG);
    case '+':
        if (c1 == '+') P(2, TK_INC);
        if (c1 == '=') P(2, TK_PLUS_ASSIGN);
        P(1, TK_PLUS);
    case '-':
        if (c1 == '-') P(2, TK_DEC);
        if (c1 == '=') P(2, TK_MINUS_ASSIGN);
        P(1, TK_MINUS);
    case '*':
        if (c1 == '*') {
            if (c2 == '=') P(3, TK_POW_ASSIGN);
            P(2, TK_POW);
        }
        if (c1 == '=') P(2, TK_STAR_ASSIGN);
        P(1, TK_STAR);
    case '%':
        if (c1 == '=') P(2, TK_PERCENT_ASSIGN);
        P(1, TK_PERCENT);
    case '&':
        if (c1 == '&') {
            if (c2 == '=') P(3, TK_AND_ASSIGN);
            P(2, TK_AND);
        }
        if (c1 == '=') P(2, TK_AMP_ASSIGN);
        P(1, TK_AMP);
    case '|':
        if (c1 == '|') {
            if (c2 == '=') P(3, TK_OR_ASSIGN);
            P(2, TK_OR);
        }
        if (c1 == '=') P(2, TK_PIPE_ASSIGN);
        P(1, TK_PIPE);
    case '^':
        if (c1 == '=') P(2, TK_CARET_ASSIGN);
        P(1, TK_CARET);
    case '?':
        if (c1 == '?') {
            if (c2 == '=') P(3, TK_NULLISH_ASSIGN);
            P(2, TK_NULLISH);
        }
        if (c1 == '.' && !isdigit(c2)) P(2, TK_OPTCHAIN);
        P(1, TK_QUESTION);
    case '/':
        if (regex_allowed(L)) {
            lex_regex(L);
            t->end = L->pos;
            return;
        }
        if (c1 == '=') P(2, TK_SLASH_ASSIGN);
        P(1, TK_SLASH);
    }
#undef P
    lex_error(L, "Invalid or unexpected token");
}

static void lex_init(Lexer *L, const char *src, uint32_t len, const char *file, jmp_buf *fail) {
    memset(L, 0, sizeof(*L));
    L->src = src;
    L->len = len;
    L->line = 1;
    L->file = file;
    L->fail = fail;
    L->tok.type = TK_SEMI; // so that a regex can start the program
    if (!kw_atoms[1])
        for (size_t i = 1; i < sizeof(keywords) / sizeof(*keywords); i++) kw_atoms[i] = intern_c(keywords[i]);
}
