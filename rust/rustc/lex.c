// The lexer: source text to tokens.
#include <stdlib.h>
#include <string.h>
#include "rustc.h"

static const char *puncts[] = {
    "<<=", ">>=", "...", "..=", "::", "->", "=>", "==", "!=", "<=", ">=", "&&", "||", "+=", "-=", "*=",
    "/=", "%=", "^=", "&=", "|=", "<<", ">>", "..", "+", "-", "*", "/", "%", "^", "!", "&", "|", "=",
    "<", ">", "@", ".", ",", ";", ":", "#", "$", "?", "~", "{", "}", "[", "]", "(", ")", NULL,
};

typedef struct {
    SrcFile *f;
    const char *p, *end;
    int line;
    const char *line_start;
    Token *toks;
    int n, cap;
} Lexer;

static Loc here(Lexer *L, const char *p) { return (Loc){L->f, L->line, (int)(p - L->line_start) + 1}; }

static Token *push(Lexer *L, int kind, const char *start) {
    if (L->n == L->cap) {
        L->cap = L->cap ? L->cap * 2 : 1024;
        L->toks = xrealloc(L->toks, L->cap * sizeof(Token));
    }
    Token *t = &L->toks[L->n++];
    memset(t, 0, sizeof *t);
    t->kind = kind;
    t->loc = here(L, start);
    return t;
}

static bool ident_start(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c >= 0x80; }
static bool ident_char(int c) { return ident_start(c) || (c >= '0' && c <= '9'); }

static void put_utf8(Buf *b, uint32_t c) {
    if (c < 0x80) buf_addc(b, c);
    else if (c < 0x800) {
        buf_addc(b, 0xC0 | (c >> 6));
        buf_addc(b, 0x80 | (c & 63));
    } else if (c < 0x10000) {
        buf_addc(b, 0xE0 | (c >> 12));
        buf_addc(b, 0x80 | ((c >> 6) & 63));
        buf_addc(b, 0x80 | (c & 63));
    } else {
        buf_addc(b, 0xF0 | (c >> 18));
        buf_addc(b, 0x80 | ((c >> 12) & 63));
        buf_addc(b, 0x80 | ((c >> 6) & 63));
        buf_addc(b, 0x80 | (c & 63));
    }
}

static uint32_t read_utf8(const char **pp) {
    const uint8_t *p = (const uint8_t *)*pp;
    uint32_t c = *p++;
    int extra = 0;
    if (c >= 0xF0) c &= 7, extra = 3;
    else if (c >= 0xE0) c &= 15, extra = 2;
    else if (c >= 0xC0) c &= 31, extra = 1;
    while (extra-- && (*p & 0xC0) == 0x80) c = (c << 6) | (*p++ & 63);
    *pp = (const char *)p;
    return c;
}

static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// one escape after the backslash; returns the code point (bytes: < 256)
static uint32_t escape(Lexer *L, const char **pp, bool byte) {
    const char *p = *pp;
    uint32_t c;
    switch (*p++) {
    case 'n': c = '\n'; break;
    case 't': c = '\t'; break;
    case 'r': c = '\r'; break;
    case '0': c = 0; break;
    case '\\': c = '\\'; break;
    case '\'': c = '\''; break;
    case '"': c = '"'; break;
    case 'x': {
        int h = hexval(p[0]), l = hexval(p[1]);
        if (h < 0 || l < 0) fatal_at(here(L, p), "bad \\x escape");
        c = h * 16 + l;
        if (!byte && c > 0x7f) fatal_at(here(L, p), "out of range hex escape");
        p += 2;
        break;
    }
    case 'u': {
        if (*p != '{') fatal_at(here(L, p), "expected { after \\u");
        p++;
        c = 0;
        while (*p && *p != '}') {
            if (*p != '_') {
                int v = hexval(*p);
                if (v < 0) fatal_at(here(L, p), "bad \\u escape");
                c = c * 16 + v;
            }
            p++;
        }
        p++;
        break;
    }
    default: fatal_at(here(L, p - 1), "unknown character escape: `%c`", p[-1]);
    }
    *pp = p;
    return c;
}

static void lex_string(Lexer *L, const char *start, bool byte) {
    const char *p = L->p;  // after the quote
    Buf b = {0};
    buf_add(&b, "", 0);
    while (p < L->end && *p != '"') {
        if (*p == '\\') {
            p++;
            if (*p == '\n') {  // line continuation: skip whitespace
                while (p < L->end && (*p == '\n' || *p == ' ' || *p == '\t' || *p == '\r')) {
                    if (*p == '\n') L->line++, L->line_start = p + 1;
                    p++;
                }
                continue;
            }
            uint32_t c = escape(L, &p, byte);
            if (byte) buf_addc(&b, (char)c);
            else put_utf8(&b, c);
            continue;
        }
        if (*p == '\n') L->line++, L->line_start = p + 1;
        if (*p == '\r' && p[1] == '\n') {
            p++;
            continue;
        }
        buf_addc(&b, *p++);
    }
    if (p >= L->end) fatal_at(here(L, start), "unterminated string literal");
    Token *t = push(L, byte ? TK_BSTR : TK_STR, start);
    t->str = b.s;
    t->slen = b.len;
    L->p = p + 1;
}

static void lex_raw_string(Lexer *L, const char *start, bool byte) {
    const char *p = L->p;  // at the first # or "
    int hashes = 0;
    while (*p == '#') hashes++, p++;
    if (*p != '"') fatal_at(here(L, p), "expected \" in raw string");
    p++;
    const char *s = p;
    for (;;) {
        if (p >= L->end) fatal_at(here(L, start), "unterminated raw string");
        if (*p == '\n') L->line++, L->line_start = p + 1;
        if (*p == '"') {
            int h = 0;
            while (h < hashes && p[1 + h] == '#') h++;
            if (h == hashes) break;
        }
        p++;
    }
    Token *t = push(L, byte ? TK_BSTR : TK_STR, start);
    t->str = xstrndup(s, p - s);
    t->slen = p - s;
    L->p = p + 1 + hashes;
}

static const char *suffix(Lexer *L) {
    const char *s = L->p;
    if (!ident_start(*s)) return NULL;
    while (ident_char(*L->p)) L->p++;
    return intern(s, L->p - s);
}

static void lex_number(Lexer *L, const char *start, bool after_dot) {
    const char *p = start;
    int base = 10;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'o' || p[1] == 'b')) {
        base = p[1] == 'x' ? 16 : p[1] == 'o' ? 8 : 2;
        p += 2;
    }
    char digits[128];
    int nd = 0;
    bool is_float = false;
    for (;;) {
        int c = *p;
        if (c == '_') {
            p++;
            continue;
        }
        int v = hexval(c);
        if (base == 16 ? v >= 0 : (c >= '0' && c <= '9')) {
            if (nd < 120) digits[nd++] = c;
            p++;
            continue;
        }
        break;
    }
    if (base == 10 && !after_dot) {
        // fraction: a '.' not followed by '.', an identifier or another '.'
        if (*p == '.' && p[1] != '.' && !ident_start(p[1])) {
            is_float = true;
            digits[nd++] = *p++;
            while ((*p >= '0' && *p <= '9') || *p == '_') {
                if (*p != '_' && nd < 120) digits[nd++] = *p;
                p++;
            }
        }
        if ((*p == 'e' || *p == 'E') && ((p[1] >= '0' && p[1] <= '9') || ((p[1] == '+' || p[1] == '-') && p[2] >= '0' && p[2] <= '9'))) {
            is_float = true;
            digits[nd++] = *p++;
            if (*p == '+' || *p == '-') digits[nd++] = *p++;
            while ((*p >= '0' && *p <= '9') || *p == '_') {
                if (*p != '_' && nd < 120) digits[nd++] = *p;
                p++;
            }
        }
    }
    digits[nd] = 0;
    L->p = p;
    const char *suf = suffix(L);
    if (suf && (suf == intern0("f32") || suf == intern0("f64")) && base == 10) is_float = true;
    Token *t = push(L, is_float ? TK_FLOAT : TK_INT, start);
    t->suffix = suf;
    if (is_float) t->fval = strtod(digits, NULL);
    else {
        uint64_t v = 0;
        for (int i = 0; i < nd; i++) v = v * base + hexval(digits[i]);
        t->ival = v;
    }
}

Token *lex(SrcFile *f, int *count) {
    Lexer L = {.f = f, .p = f->text, .end = f->text + f->len, .line = 1, .line_start = f->text};
    if (L.p[0] == '#' && L.p[1] == '!' && L.p[2] != '[') // shebang
        while (L.p < L.end && *L.p != '\n') L.p++;
    bool space = true;
    while (L.p < L.end) {
        const char *p = L.p;
        int c = *p;
        if (c == '\n') {
            L.line++;
            L.line_start = ++L.p;
            space = true;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r') {
            L.p++;
            space = true;
            continue;
        }
        if (c == '/' && p[1] == '/') {
            while (L.p < L.end && *L.p != '\n') L.p++;
            space = true;
            continue;
        }
        if (c == '/' && p[1] == '*') {
            int depth = 0;
            do {
                if (L.p >= L.end) fatal_at(here(&L, p), "unterminated block comment");
                if (L.p[0] == '/' && L.p[1] == '*') depth++, L.p += 2;
                else if (L.p[0] == '*' && L.p[1] == '/') depth--, L.p += 2;
                else {
                    if (*L.p == '\n') L.line++, L.line_start = L.p + 1;
                    L.p++;
                }
            } while (depth > 0);
            space = true;
            continue;
        }
        int before = L.n;
        bool after_dot = L.n > 0 && L.toks[L.n - 1].kind == TK_PUNCT && L.toks[L.n - 1].text[0] == '.' &&
                         L.toks[L.n - 1].text[1] == 0;
        if (c == 'b' && p[1] == '\'') {
            const char *q = p + 2;
            uint32_t v = *q == '\\' ? (q++, escape(&L, &q, true)) : (uint8_t)*q++;
            if (*q != '\'') fatal_at(here(&L, p), "unterminated byte literal");
            L.p = q + 1;
            Token *t = push(&L, TK_INT, p);
            t->ival = v;
            t->suffix = intern0("u8");
        } else if (c == 'b' && p[1] == '"') {
            L.p = p + 2;
            lex_string(&L, p, true);
        } else if (c == 'b' && p[1] == 'r' && (p[2] == '"' || p[2] == '#')) {
            L.p = p + 2;
            lex_raw_string(&L, p, true);
        } else if (c == 'r' && (p[1] == '"' || (p[1] == '#' && (p[2] == '"' || p[2] == '#')))) {
            L.p = p + 1;
            lex_raw_string(&L, p, false);
        } else if (c == 'r' && p[1] == '#' && ident_start(p[2])) {  // raw identifier
            L.p = p + 2;
            while (ident_char(*L.p)) L.p++;
            Token *t = push(&L, TK_IDENT, p);
            t->text = intern(p + 2, L.p - p - 2);
        } else if (ident_start(c)) {
            while (L.p < L.end && ident_char(*L.p)) {
                if ((uint8_t)*L.p >= 0x80) read_utf8(&L.p);
                else L.p++;
            }
            Token *t = push(&L, TK_IDENT, p);
            t->text = intern(p, L.p - p);
        } else if (c >= '0' && c <= '9') {
            lex_number(&L, p, after_dot);
        } else if (c == '"') {
            L.p = p + 1;
            lex_string(&L, p, false);
        } else if (c == '\'') {
            // char literal or lifetime
            const char *q = p + 1;
            if (*q == '\\') {
                q++;
                uint32_t v = escape(&L, &q, false);
                if (*q != '\'') fatal_at(here(&L, p), "unterminated character literal");
                L.p = q + 1;
                Token *t = push(&L, TK_CHAR, p);
                t->ival = v;
            } else {
                const char *r = q;
                uint32_t v = read_utf8(&r);
                if (*r == '\'') {
                    L.p = r + 1;
                    Token *t = push(&L, TK_CHAR, p);
                    t->ival = v;
                } else if (ident_start(*q)) {
                    while (ident_char(*q)) q++;
                    L.p = q;
                    Token *t = push(&L, TK_LIFETIME, p);
                    t->text = intern(p + 1, q - p - 1);
                } else fatal_at(here(&L, p), "bad character literal");
            }
        } else {
            int i;
            for (i = 0; puncts[i]; i++) {
                int n = strlen(puncts[i]);
                if (strncmp(p, puncts[i], n) == 0) {
                    L.p = p + n;
                    Token *t = push(&L, TK_PUNCT, p);
                    t->text = intern(puncts[i], n);
                    break;
                }
            }
            if (!puncts[i]) fatal_at(here(&L, p), "unknown start of token: %c", c);
        }
        if (L.n > before) L.toks[before].space_before = space;
        space = false;
    }
    Token *t = push(&L, TK_EOF, L.p);
    t->text = intern0("<eof>");
    *count = L.n;
    return L.toks;
}
