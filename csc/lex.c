// The C# lexer.
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include "csc.h"

static const char *keywords[] = {
    "abstract", "as", "base", "bool", "break", "byte", "case", "catch", "char", "checked",
    "class", "const", "continue", "decimal", "default", "delegate", "do", "double", "else",
    "enum", "event", "explicit", "extern", "false", "finally", "fixed", "float", "for",
    "foreach", "goto", "if", "implicit", "in", "int", "interface", "internal", "is", "lock",
    "long", "namespace", "new", "null", "object", "operator", "out", "override", "params",
    "private", "protected", "public", "readonly", "ref", "return", "sbyte", "sealed", "short",
    "sizeof", "stackalloc", "static", "string", "struct", "switch", "this", "throw", "true",
    "try", "typeof", "uint", "ulong", "unchecked", "unsafe", "ushort", "using", "virtual",
    "void", "volatile", "while", 0};

static const char *puncts[] = {
    "<<=", "?" "?=", "...", "=>", "==", "!=", "<=", ">=", "&&", "||", "++", "--", "+=", "-=", "*=",
    "/=", "%=", "&=", "|=", "^=", "<<", "??", "?.", "::", "->", "..", 0};

static bool is_keyword(const char *s, int n) {
    for (int i = 0; keywords[i]; i++)
        if ((int)strlen(keywords[i]) == n && !memcmp(keywords[i], s, n)) return true;
    return false;
}

typedef struct {
    char *buf;
    int len, cap;
} Buf;

static void bput(Buf *b, int c) {
    if (b->len + 4 >= b->cap) {
        b->cap = b->cap ? b->cap * 2 : 64;
        b->buf = xrealloc(b->buf, b->cap);
    }
    b->buf[b->len++] = c;
}

// Strings are kept as UTF-8; a \u escape is encoded.
static void bput_utf8(Buf *b, uint32_t c) {
    if (c < 0x80) bput(b, c);
    else if (c < 0x800) {
        bput(b, 0xC0 | c >> 6);
        bput(b, 0x80 | (c & 63));
    } else if (c < 0x10000) {
        bput(b, 0xE0 | c >> 12);
        bput(b, 0x80 | (c >> 6 & 63));
        bput(b, 0x80 | (c & 63));
    } else {
        bput(b, 0xF0 | c >> 18);
        bput(b, 0x80 | (c >> 12 & 63));
        bput(b, 0x80 | (c >> 6 & 63));
        bput(b, 0x80 | (c & 63));
    }
}

static int hexval(int c) {
    if (isdigit(c)) return c - '0';
    return tolower(c) - 'a' + 10;
}

// One escape after the backslash at *p; returns the code point.
static uint32_t escape(const char **pp, int line) {
    const char *p = *pp;
    uint32_t c;
    switch (*p++) {
    case 'n': c = '\n'; break;
    case 't': c = '\t'; break;
    case 'r': c = '\r'; break;
    case '0': c = 0; break;
    case 'a': c = 7; break;
    case 'b': c = 8; break;
    case 'f': c = 12; break;
    case 'v': c = 11; break;
    case 'e': c = 27; break;
    case '\\': c = '\\'; break;
    case '\'': c = '\''; break;
    case '"': c = '"'; break;
    case 'u':
    case 'x':
    case 'U': {
        int max = p[-1] == 'U' ? 8 : 4, n = 0;
        c = 0;
        while (n < max && isxdigit((unsigned char)*p)) c = c * 16 + hexval(*p++), n++;
        if (!n) error_at(line, "bad escape");
        break;
    }
    default: error_at(line, "unknown escape \\%c", p[-1]); c = p[-1];
    }
    *pp = p;
    return c;
}

// Decodes one UTF-8 character.
static uint32_t utf8(const char **pp) {
    const unsigned char *p = (const unsigned char *)*pp;
    uint32_t c = *p++;
    if (c >= 0xC0) {
        int n = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
        c &= 0x3F >> n;
        while (n-- && (*p & 0xC0) == 0x80) c = c << 6 | (*p++ & 0x3F);
    }
    *pp = (const char *)p;
    return c;
}

// Unescapes the text of a regular (not verbatim) string piece.
char *unescape(const char *s, int n, int *outlen, int line) {
    Buf b = {0};
    const char *end = s + n;
    while (s < end) {
        if (*s == '\\') {
            s++;
            bput_utf8(&b, escape(&s, line));
        } else bput(&b, *s++);
    }
    bput(&b, 0);
    *outlen = b.len - 1;
    return b.buf;
}

// Skips a string or char literal starting at p (inside an interpolation hole).
static const char *skip_literal(const char *p) {
    bool verbatim = false;
    while (*p == '@' || *p == '$') {
        if (*p == '@') verbatim = true;
        p++;
    }
    char q = *p++;
    while (*p && *p != q) {
        if (*p == '\\' && !verbatim) p++;
        else if (*p == '{' && q == '"') {
            // a nested interpolated string's holes are skipped by depth
        }
        if (*p) p++;
        if (verbatim && *p == q && p[1] == q) p += 2;
    }
    return *p ? p + 1 : p;
}

Token *lex(const char *src, int *ntok) {
    VEC(Token) toks = {0};
    const char *p = src;
    int line = 1;
    bool line_start = true;
    while (*p) {
        if (*p == '\n') {
            line++;
            p++;
            line_start = true;
            continue;
        }
        if (isspace((unsigned char)*p)) {
            p++;
            continue;
        }
        if (p[0] == '/' && p[1] == '/') {
            while (*p && *p != '\n') p++;
            continue;
        }
        if (p[0] == '/' && p[1] == '*') {
            p += 2;
            while (*p && !(p[0] == '*' && p[1] == '/')) {
                if (*p == '\n') line++;
                p++;
            }
            if (*p) p += 2;
            continue;
        }
        if (*p == '#' && line_start) { // #region, #nullable, #pragma ...
            while (*p && *p != '\n') p++;
            continue;
        }
        if (p[0] == 0xEF - 256 && (unsigned char)p[1] == 0xBB) { // BOM
            p += 3;
            continue;
        }
        line_start = false;
        Token t = {0};
        t.line = line;
        t.pos = p - src;
        // interpolated strings
        if ((p[0] == '$' && p[1] == '"') || (p[0] == '$' && p[1] == '@' && p[2] == '"') ||
            (p[0] == '@' && p[1] == '$' && p[2] == '"')) {
            t.verbatim = p[1] == '@' || p[0] == '@';
            p += t.verbatim ? 3 : 2;
            const char *start = p;
            int depth = 0;
            while (*p) {
                if (depth == 0) {
                    if (*p == '"') {
                        if (t.verbatim && p[1] == '"') {
                            p += 2;
                            continue;
                        }
                        break;
                    }
                    if (*p == '\\' && !t.verbatim) {
                        p += 2;
                        continue;
                    }
                    if (*p == '{') {
                        if (p[1] == '{') {
                            p += 2;
                            continue;
                        }
                        depth = 1;
                    }
                } else {
                    if (*p == '"' || *p == '\'' ||
                        ((*p == '$' || *p == '@') && (p[1] == '"' || p[1] == '$' || p[1] == '@'))) {
                        p = skip_literal(p);
                        continue;
                    }
                    if (*p == '{') depth++;
                    else if (*p == '}') depth--;
                }
                if (*p == '\n') line++;
                p++;
            }
            if (!*p) error_at(t.line, "unterminated string");
            t.kind = TK_INTERP;
            t.str = xstrndup(start, p - start);
            t.len = p - start;
            if (*p) p++;
            vpush(toks, t);
            continue;
        }
        // strings
        if (*p == '"' || (p[0] == '@' && p[1] == '"')) {
            Buf b = {0};
            if (*p == '@') {
                p += 2;
                while (*p && !(*p == '"' && p[1] != '"')) {
                    if (*p == '"') p++;
                    if (*p == '\n') line++;
                    bput(&b, *p++);
                }
            } else if (p[1] == '"' && p[2] == '"') { // raw string literal """..."""
                p += 3;
                int extra = 0;
                while (*p == '"') p++, extra++;
                const char *start = p;
                const char *end = strstr(p, "\"\"\"");
                if (!end) fatal("unterminated raw string");
                // strip the first newline and the common indentation of the last line
                const char *s = start, *e = end;
                if (*s == '\n') s++;
                else if (*s == '\r' && s[1] == '\n') s += 2;
                const char *ls = e;
                while (ls > s && (ls[-1] == ' ' || ls[-1] == '\t')) ls--;
                int indent = e - ls;
                if (ls > s && ls[-1] == '\n') e = ls - 1;
                bool bol = true;
                for (const char *q = s; q < e; q++) {
                    if (bol) {
                        for (int i = 0; i < indent && (*q == ' ' || *q == '\t'); i++) q++;
                        bol = false;
                        if (q >= e) break;
                    }
                    if (*q == '\n') bol = true, line++;
                    bput(&b, *q);
                }
                p = end + 3;
                (void)extra;
                goto done_string;
            } else {
                p++;
                while (*p && *p != '"') {
                    if (*p == '\n') {
                        error_at(line, "newline in string");
                        break;
                    }
                    if (*p == '\\') {
                        p++;
                        bput_utf8(&b, escape(&p, line));
                    } else bput(&b, *p++);
                }
            }
            if (*p) p++;
        done_string:
            bput(&b, 0);
            t.kind = TK_STRING;
            t.str = b.buf;
            t.len = b.len - 1;
            vpush(toks, t);
            continue;
        }
        if (*p == '\'') {
            p++;
            uint32_t c;
            if (*p == '\\') {
                p++;
                c = escape(&p, line);
            } else c = utf8(&p);
            if (*p != '\'') error_at(line, "bad character literal");
            else p++;
            t.kind = TK_CHAR;
            t.ival = c;
            vpush(toks, t);
            continue;
        }
        if (isdigit((unsigned char)*p) || (*p == '.' && isdigit((unsigned char)p[1]))) {
            char num[128];
            int n = 0;
            bool real = false;
            if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X' || p[1] == 'b' || p[1] == 'B')) {
                int base = tolower(p[1]) == 'x' ? 16 : 2;
                p += 2;
                uint64_t v = 0;
                while (isxdigit((unsigned char)*p) || *p == '_') {
                    if (*p != '_') v = v * base + hexval(*p);
                    p++;
                }
                t.ival = v;
                if (v > 0xFFFFFFFFu) t.is_long = true;
                else if (v > 0x7FFFFFFF) t.is_unsigned = true;
            } else {
                while ((isdigit((unsigned char)*p) || *p == '_' || *p == '.' ||
                        ((*p == 'e' || *p == 'E') && n) ||
                        ((*p == '+' || *p == '-') && n && tolower(num[n - 1]) == 'e')) &&
                       n < 120) {
                    if (*p == '.') {
                        if (!isdigit((unsigned char)p[1])) break; // 1..2, x.ToString()
                        real = true;
                    }
                    if (*p == 'e' || *p == 'E') real = true;
                    if (*p != '_') num[n++] = *p;
                    p++;
                }
                num[n] = 0;
                if (real) t.dval = strtod(num, 0);
                else {
                    uint64_t v = strtoull(num, 0, 10);
                    t.ival = v;
                    if (v > 0xFFFFFFFFu) t.is_long = true;
                    else if (v > 0x7FFFFFFF) t.is_unsigned = true;
                }
            }
            for (;;) {
                char c = tolower(*p);
                if (c == 'l') t.is_long = true;
                else if (c == 'u') t.is_unsigned = true;
                else if (c == 'f') real = true, t.is_float = true;
                else if (c == 'd') real = true;
                else if (c == 'm') real = true, t.is_decimal = true;
                else break;
                p++;
            }
            if (real && !t.dval && t.ival) t.dval = (double)t.ival;
            t.kind = real ? TK_REAL : TK_INT;
            vpush(toks, t);
            continue;
        }
        if (isalpha((unsigned char)*p) || *p == '_' || (*p == '@' && (isalpha((unsigned char)p[1]) || p[1] == '_')) ||
            (unsigned char)*p >= 0x80) {
            bool at = *p == '@';
            if (at) p++;
            const char *s = p;
            while (isalnum((unsigned char)*p) || *p == '_' || (unsigned char)*p >= 0x80) p++;
            t.text = xstrndup(s, p - s);
            t.kind = !at && is_keyword(s, p - s) ? TK_KEYWORD : TK_IDENT;
            vpush(toks, t);
            continue;
        }
        int n = 1;
        for (int i = 0; puncts[i]; i++) {
            int l = strlen(puncts[i]);
            if (!strncmp(p, puncts[i], l)) {
                n = l;
                break;
            }
        }
        if (!strchr("{}()[];,.:+-*/%&|^!~=<>?", *p) && n == 1) {
            error_at(line, "stray character '%c'", *p);
            p++;
            continue;
        }
        t.kind = TK_PUNCT;
        t.text = xstrndup(p, n);
        p += n;
        vpush(toks, t);
    }
    Token eof = {0};
    eof.kind = TK_EOF;
    eof.line = line;
    eof.pos = p - src;
    eof.text = "";
    vpush(toks, eof);
    *ntok = toks.len;
    return toks.data;
}
