// The lexer: PHP source to a token array.
#include "php.h"

enum {
    TK_EOF = 0,
    TK_HTML = 256, // inline HTML outside <?php ?>
    TK_OPEN_ECHO,  // <?=
    TK_CLOSE,      // ?> (acts as ;)
    TK_VAR,        // $name
    TK_IDENT,      // names, keywords; may contain backslashes
    TK_INT,
    TK_FLOAT,
    TK_STR,  // a string with no interpolation
    TK_TMPL, // a double-quoted string or heredoc with $ or {$ inside: raw text
    TK_CAST, // (int) etc: op = the type letter
    // operators
    TK_INC, TK_DEC, TK_ARROW, TK_NSARROW, TK_DCOLON, TK_DARROW, TK_EQ, TK_NE, TK_IDENT_EQ, TK_NIDENT, TK_LE,
    TK_GE, TK_SPACESHIP, TK_AND, TK_OR, TK_COALESCE, TK_SHL, TK_SHR, TK_POW, TK_ELLIPSIS,
    TK_PLUS_EQ, TK_MINUS_EQ, TK_MUL_EQ, TK_DIV_EQ, TK_CONCAT_EQ, TK_MOD_EQ, TK_AND_EQ, TK_OR_EQ, TK_XOR_EQ,
    TK_SHL_EQ, TK_SHR_EQ, TK_POW_EQ, TK_COALESCE_EQ, TK_ATTR, // #[
};

typedef struct Token {
    int t;
    int line;
    Str *s; // identifiers, variables (without $), strings, raw template text
    int64_t i;
    double d;
    int op;
} Token;

typedef struct Lexer {
    const char *src;
    size_t n, pos;
    int line;
    Token *toks;
    int ntoks, cap;
    char err[256];
    bool in_php;
} Lexer;

static void lex_push(Lexer *L, Token t) {
    if (L->ntoks == L->cap) {
        L->cap = L->cap ? L->cap * 2 : 256;
        L->toks = xrealloc(L->toks, sizeof(Token) * L->cap);
    }
    L->toks[L->ntoks++] = t;
}

static bool is_id_start(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c >= 0x80; }
static bool is_id(int c) { return is_id_start(c) || (c >= '0' && c <= '9'); }

static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void put_utf8(Buf *b, uint32_t cp) {
    if (cp < 0x80) buf_putc(b, cp);
    else if (cp < 0x800) {
        buf_putc(b, 0xC0 | (cp >> 6));
        buf_putc(b, 0x80 | (cp & 63));
    } else if (cp < 0x10000) {
        buf_putc(b, 0xE0 | (cp >> 12));
        buf_putc(b, 0x80 | ((cp >> 6) & 63));
        buf_putc(b, 0x80 | (cp & 63));
    } else {
        buf_putc(b, 0xF0 | (cp >> 18));
        buf_putc(b, 0x80 | ((cp >> 12) & 63));
        buf_putc(b, 0x80 | ((cp >> 6) & 63));
        buf_putc(b, 0x80 | (cp & 63));
    }
}

// Processes double-quoted string escapes in s[0..n) into b.
void unescape_dq(Buf *b, const char *s, size_t n, char quote) {
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c != '\\' || i + 1 >= n) {
            buf_putc(b, c);
            continue;
        }
        char e = s[++i];
        switch (e) {
        case 'n': buf_putc(b, '\n'); break;
        case 't': buf_putc(b, '\t'); break;
        case 'r': buf_putc(b, '\r'); break;
        case 'v': buf_putc(b, '\v'); break;
        case 'f': buf_putc(b, '\f'); break;
        case 'e': buf_putc(b, 27); break;
        case '0': case '1': case '2': case '3': case '4': case '5': case '6': case '7': {
            int v = 0, k = 0;
            while (k < 3 && i < n && s[i] >= '0' && s[i] <= '7') v = v * 8 + (s[i++] - '0'), k++;
            i--;
            buf_putc(b, (char)v);
            break;
        }
        case 'x':
            if (i + 1 < n && hexval(s[i + 1]) >= 0) {
                int v = hexval(s[++i]);
                if (i + 1 < n && hexval(s[i + 1]) >= 0) v = v * 16 + hexval(s[++i]);
                buf_putc(b, (char)v);
            } else {
                buf_putc(b, '\\');
                buf_putc(b, 'x');
            }
            break;
        case 'u':
            if (i + 1 < n && s[i + 1] == '{') {
                size_t j = i + 2;
                uint32_t cp = 0;
                while (j < n && s[j] != '}') cp = cp * 16 + hexval(s[j++]);
                put_utf8(b, cp);
                i = j;
            } else {
                buf_putc(b, '\\');
                buf_putc(b, 'u');
            }
            break;
        case '\\': buf_putc(b, '\\'); break;
        case '$': buf_putc(b, '$'); break;
        case '"':
            if (quote == '"') buf_putc(b, '"');
            else {
                buf_putc(b, '\\');
                buf_putc(b, '"');
            }
            break;
        default:
            buf_putc(b, '\\');
            buf_putc(b, e);
        }
    }
}

// Does a double-quoted body need interpolation?
static bool has_interp(const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '\\') {
            i++;
            continue;
        }
        if (s[i] == '$' && i + 1 < n && (is_id_start((uint8_t)s[i + 1]) || s[i + 1] == '{')) return true;
        if (s[i] == '{' && i + 1 < n && s[i + 1] == '$') return true;
    }
    return false;
}

static const struct {
    const char *s;
    int t;
} ops[] = {
    {"<=>", TK_SPACESHIP}, {"**=", TK_POW_EQ}, {"...", TK_ELLIPSIS}, {"<<=", TK_SHL_EQ}, {">>=", TK_SHR_EQ},
    {"===", TK_IDENT_EQ}, {"!==", TK_NIDENT}, {"?\?=", TK_COALESCE_EQ}, {"?->", TK_NSARROW}, {"++", TK_INC},
    {"--", TK_DEC}, {"->", TK_ARROW}, {"::", TK_DCOLON}, {"=>", TK_DARROW}, {"==", TK_EQ}, {"!=", TK_NE},
    {"<>", TK_NE}, {"<=", TK_LE}, {">=", TK_GE}, {"&&", TK_AND}, {"||", TK_OR}, {"??", TK_COALESCE},
    {"<<", TK_SHL}, {">>", TK_SHR}, {"**", TK_POW}, {"+=", TK_PLUS_EQ}, {"-=", TK_MINUS_EQ}, {"*=", TK_MUL_EQ},
    {"/=", TK_DIV_EQ}, {".=", TK_CONCAT_EQ}, {"%=", TK_MOD_EQ}, {"&=", TK_AND_EQ}, {"|=", TK_OR_EQ},
    {"^=", TK_XOR_EQ}, {"#[", TK_ATTR},
};

static bool lex_heredoc(Lexer *L) {
    // at <<<
    const char *s = L->src;
    size_t p = L->pos + 3;
    while (p < L->n && (s[p] == ' ' || s[p] == '\t')) p++;
    bool nowdoc = false, quoted = false;
    if (p < L->n && s[p] == '\'') {
        nowdoc = true;
        p++;
    } else if (p < L->n && s[p] == '"') {
        quoted = true;
        p++;
    }
    size_t ls = p;
    while (p < L->n && is_id((uint8_t)s[p])) p++;
    size_t ln = p - ls;
    if (!ln) return false;
    if (nowdoc || quoted) p++;
    if (p < L->n && s[p] == '\r') p++;
    if (p >= L->n || s[p] != '\n') return false;
    p++;
    int startline = L->line;
    L->line++;
    size_t body = p;
    // find the closing label: a line of optional whitespace + label, not followed by an id char
    size_t q = p;
    size_t close_at = 0, indent = 0, end_after = 0;
    for (;;) {
        if (q >= L->n) {
            snprintf(L->err, sizeof(L->err), "unterminated heredoc on line %d", startline);
            return false;
        }
        size_t ws = q;
        while (ws < L->n && (s[ws] == ' ' || s[ws] == '\t')) ws++;
        if (ws + ln <= L->n && !memcmp(s + ws, s + ls, ln) && (ws + ln == L->n || !is_id((uint8_t)s[ws + ln]))) {
            close_at = q;
            indent = ws - q;
            end_after = ws + ln;
            break;
        }
        while (q < L->n && s[q] != '\n') q++;
        q++;
    }
    // body is [body, close_at - 1) (dropping the final newline)
    size_t bend = close_at > body ? close_at - 1 : body;
    if (bend > body && s[bend - 1] == '\r') bend--;
    Buf raw = {0};
    // remove the closing indentation from every line
    size_t i = body;
    while (i < bend) {
        size_t k = 0;
        while (k < indent && i < bend && (s[i] == ' ' || s[i] == '\t')) i++, k++;
        while (i < bend && s[i] != '\n') buf_putc(&raw, s[i++]);
        if (i < bend) {
            buf_putc(&raw, '\n');
            i++;
        }
    }
    for (size_t j = body; j < end_after; j++)
        if (s[j] == '\n') L->line++;
    Token t = {0};
    t.line = startline;
    if (nowdoc) {
        t.t = TK_STR;
        t.s = buf_str(&raw);
    } else if (has_interp(raw.s ? raw.s : "", raw.len)) {
        t.t = TK_TMPL;
        t.op = 'h';
        t.s = buf_str(&raw);
    } else {
        Buf b = {0};
        unescape_dq(&b, raw.s ? raw.s : "", raw.len, 'h');
        free(raw.s);
        t.t = TK_STR;
        t.s = buf_str(&b);
    }
    lex_push(L, t);
    L->pos = end_after;
    return true;
}

static const char *cast_names[] = {"int", "integer", "bool", "boolean", "float", "double", "real", "string",
                                   "array", "object", "unset", "binary", NULL};

bool lex_all(Lexer *L) {
    const char *s = L->src;
    while (L->pos < L->n) {
        if (!L->in_php) {
            // inline HTML up to <?php or <?=
            size_t st = L->pos;
            const char *open = NULL;
            for (size_t i = L->pos; i + 1 < L->n; i++) {
                if (s[i] == '<' && s[i + 1] == '?') {
                    if (i + 5 <= L->n && !strncasecmp(s + i + 2, "php", 3) &&
                        (i + 5 == L->n || s[i + 5] == ' ' || s[i + 5] == '\n' || s[i + 5] == '\t' || s[i + 5] == '\r')) {
                        open = s + i;
                        break;
                    }
                    if (i + 2 < L->n && s[i + 2] == '=') {
                        open = s + i;
                        break;
                    }
                }
            }
            size_t end = open ? (size_t)(open - s) : L->n;
            if (end > st) {
                Token t = {.t = TK_HTML, .line = L->line, .s = str_new(s + st, end - st)};
                lex_push(L, t);
                for (size_t i = st; i < end; i++)
                    if (s[i] == '\n') L->line++;
            }
            if (!open) {
                L->pos = L->n;
                break;
            }
            L->in_php = true;
            if (s[end + 2] == '=') {
                Token t = {.t = TK_OPEN_ECHO, .line = L->line};
                lex_push(L, t);
                L->pos = end + 3;
            } else {
                L->pos = end + 5;
                if (L->pos < L->n && s[L->pos] == '\n') {
                    L->line++;
                    L->pos++;
                } else if (L->pos < L->n)
                    L->pos++;
            }
            continue;
        }
        char c = s[L->pos];
        if (c == '\n') {
            L->line++;
            L->pos++;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') {
            L->pos++;
            continue;
        }
        // comments
        if (c == '#' && !(L->pos + 1 < L->n && s[L->pos + 1] == '[')) goto line_comment;
        if (c == '/' && L->pos + 1 < L->n && s[L->pos + 1] == '/') {
        line_comment:
            while (L->pos < L->n && s[L->pos] != '\n') {
                if (s[L->pos] == '?' && L->pos + 1 < L->n && s[L->pos + 1] == '>') break;
                L->pos++;
            }
            continue;
        }
        if (c == '/' && L->pos + 1 < L->n && s[L->pos + 1] == '*') {
            L->pos += 2;
            while (L->pos + 1 < L->n && !(s[L->pos] == '*' && s[L->pos + 1] == '/')) {
                if (s[L->pos] == '\n') L->line++;
                L->pos++;
            }
            L->pos += 2;
            continue;
        }
        Token t = {0};
        t.line = L->line;
        if (c == '?' && L->pos + 1 < L->n && s[L->pos + 1] == '>') {
            t.t = TK_CLOSE;
            lex_push(L, t);
            L->pos += 2;
            if (L->pos < L->n && s[L->pos] == '\n') {
                L->line++;
                L->pos++;
            }
            L->in_php = false;
            continue;
        }
        if (c == '$' && L->pos + 1 < L->n && is_id_start((uint8_t)s[L->pos + 1])) {
            size_t st = ++L->pos;
            while (L->pos < L->n && is_id((uint8_t)s[L->pos])) L->pos++;
            t.t = TK_VAR;
            t.s = str_new(s + st, L->pos - st);
            lex_push(L, t);
            continue;
        }
        if (is_id_start((uint8_t)c) || (c == '\\' && L->pos + 1 < L->n && is_id_start((uint8_t)s[L->pos + 1]))) {
            size_t st = L->pos;
            while (L->pos < L->n &&
                   (is_id((uint8_t)s[L->pos]) ||
                    (s[L->pos] == '\\' && L->pos + 1 < L->n && is_id_start((uint8_t)s[L->pos + 1]))))
                L->pos++;
            t.t = TK_IDENT;
            t.s = str_new(s + st, L->pos - st);
            lex_push(L, t);
            continue;
        }
        if ((c >= '0' && c <= '9') || (c == '.' && L->pos + 1 < L->n && s[L->pos + 1] >= '0' && s[L->pos + 1] <= '9')) {
            size_t st = L->pos;
            char num[128];
            int nn = 0;
            int base = 10;
            if (c == '0' && L->pos + 1 < L->n && (s[L->pos + 1] == 'x' || s[L->pos + 1] == 'X')) base = 16;
            else if (c == '0' && L->pos + 1 < L->n && (s[L->pos + 1] == 'b' || s[L->pos + 1] == 'B')) base = 2;
            else if (c == '0' && L->pos + 1 < L->n && (s[L->pos + 1] == 'o' || s[L->pos + 1] == 'O')) base = 8;
            if (base != 10) {
                L->pos += 2;
                uint64_t v = 0;
                bool over = false;
                double dv = 0;
                while (L->pos < L->n && (hexval(s[L->pos]) >= 0 || s[L->pos] == '_')) {
                    if (s[L->pos] == '_') {
                        L->pos++;
                        continue;
                    }
                    int d = hexval(s[L->pos]);
                    if (d >= base) break;
                    dv = dv * base + d;
                    v = v * base + d;
                    if (dv > 9.2233720368547758e18) over = true;
                    L->pos++;
                }
                if (over) {
                    t.t = TK_FLOAT;
                    t.d = dv;
                } else {
                    t.t = TK_INT;
                    t.i = (int64_t)v;
                }
                lex_push(L, t);
                continue;
            }
            bool octal = c == '0';
            bool isf = false;
            while (L->pos < L->n && nn < 120) {
                char d = s[L->pos];
                if (d >= '0' && d <= '9') num[nn++] = d;
                else if (d == '_' && L->pos + 1 < L->n && s[L->pos + 1] >= '0' && s[L->pos + 1] <= '9') {
                } else if (d == '.' && !isf && L->pos + 1 < L->n && s[L->pos + 1] != '.') {
                    // "1." is a float; "1.." isn't
                    isf = true;
                    num[nn++] = d;
                } else if ((d == 'e' || d == 'E') && L->pos + 1 < L->n &&
                           ((s[L->pos + 1] >= '0' && s[L->pos + 1] <= '9') ||
                            ((s[L->pos + 1] == '+' || s[L->pos + 1] == '-') && L->pos + 2 < L->n &&
                             s[L->pos + 2] >= '0' && s[L->pos + 2] <= '9'))) {
                    isf = true;
                    num[nn++] = d;
                    num[nn++] = s[++L->pos];
                } else
                    break;
                L->pos++;
            }
            num[nn] = 0;
            (void)st;
            if (!isf && octal && nn > 1) {
                uint64_t v = 0;
                for (int i = 1; i < nn; i++) v = v * 8 + (num[i] - '0');
                t.t = TK_INT;
                t.i = (int64_t)v;
            } else if (!isf) {
                int64_t iv;
                double dv;
                int r = numeric_str(num, nn, &iv, &dv, false);
                if (r == 1) {
                    t.t = TK_INT;
                    t.i = iv;
                } else {
                    t.t = TK_FLOAT;
                    t.d = dv;
                }
            } else {
                t.t = TK_FLOAT;
                t.d = strtod(num, NULL);
            }
            lex_push(L, t);
            continue;
        }
        if (c == '\'') {
            Buf b = {0};
            L->pos++;
            while (L->pos < L->n && s[L->pos] != '\'') {
                if (s[L->pos] == '\\' && L->pos + 1 < L->n && (s[L->pos + 1] == '\'' || s[L->pos + 1] == '\\')) {
                    buf_putc(&b, s[L->pos + 1]);
                    L->pos += 2;
                    continue;
                }
                if (s[L->pos] == '\n') L->line++;
                buf_putc(&b, s[L->pos++]);
            }
            if (L->pos >= L->n) {
                snprintf(L->err, sizeof(L->err), "unterminated string starting on line %d", t.line);
                free(b.s);
                return false;
            }
            L->pos++;
            t.t = TK_STR;
            t.s = buf_str(&b);
            lex_push(L, t);
            continue;
        }
        if (c == '"' || c == '`') {
            size_t st = ++L->pos;
            while (L->pos < L->n && s[L->pos] != c) {
                if (s[L->pos] == '\\') L->pos++;
                else if (s[L->pos] == '\n') L->line++;
                L->pos++;
            }
            if (L->pos >= L->n) {
                snprintf(L->err, sizeof(L->err), "unterminated string starting on line %d", t.line);
                return false;
            }
            size_t len = L->pos - st;
            L->pos++;
            if (has_interp(s + st, len)) {
                t.t = TK_TMPL;
                t.op = '"';
                t.s = str_new(s + st, len);
            } else {
                Buf b = {0};
                unescape_dq(&b, s + st, len, '"');
                t.t = TK_STR;
                t.s = buf_str(&b);
            }
            if (c == '`') t.op = '`'; // shell_exec: kept as a string
            lex_push(L, t);
            continue;
        }
        if (c == '<' && L->pos + 2 < L->n && s[L->pos + 1] == '<' && s[L->pos + 2] == '<') {
            if (lex_heredoc(L)) continue;
            if (L->err[0]) return false;
        }
        if (c == '(') {
            // a cast?
            size_t p = L->pos + 1;
            while (p < L->n && (s[p] == ' ' || s[p] == '\t')) p++;
            size_t ws = p;
            while (p < L->n && is_id((uint8_t)s[p])) p++;
            size_t we = p;
            while (p < L->n && (s[p] == ' ' || s[p] == '\t')) p++;
            if (we > ws && p < L->n && s[p] == ')') {
                for (int i = 0; cast_names[i]; i++) {
                    if (strlen(cast_names[i]) == we - ws && !strncasecmp(s + ws, cast_names[i], we - ws)) {
                        t.t = TK_CAST;
                        const char *nm = cast_names[i];
                        t.op = !strcmp(nm, "integer") ? 'i' : !strcmp(nm, "boolean") ? 'b'
                             : !strcmp(nm, "double") || !strcmp(nm, "real") ? 'f'
                             : !strcmp(nm, "binary") ? 's' : !strcmp(nm, "unset") ? 'u' : nm[0];
                        if (!strcmp(nm, "float")) t.op = 'f';
                        if (!strcmp(nm, "object")) t.op = 'o';
                        if (!strcmp(nm, "array")) t.op = 'a';
                        lex_push(L, t);
                        L->pos = p + 1;
                        goto next;
                    }
                }
            }
        }
        for (size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
            size_t len = strlen(ops[i].s);
            if (L->pos + len <= L->n && !memcmp(s + L->pos, ops[i].s, len)) {
                t.t = ops[i].t;
                L->pos += len;
                lex_push(L, t);
                goto next;
            }
        }
        if (strchr("+-*/%=<>!.,;:?()[]{}&|^~@\\$", c)) {
            t.t = (uint8_t)c;
            L->pos++;
            lex_push(L, t);
            continue;
        }
        snprintf(L->err, sizeof(L->err), "syntax error, unexpected character '%c' (0x%02x) on line %d", c,
                 (uint8_t)c, L->line);
        return false;
    next:;
    }
    Token e = {.t = TK_EOF, .line = L->line};
    lex_push(L, e);
    return true;
}
