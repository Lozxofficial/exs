// Reading source files into tokens.
#include "cc.h"
#include <strings.h>

static File *current_file;
static File **input_files;
static bool at_bol;
static bool has_space;

static void verror_at(char *filename, char *input, int line_no, char *loc, const char *fmt, va_list ap) {
    char *line = loc;
    while (input < line && line[-1] != '\n') line--;
    char *end = loc;
    while (*end && *end != '\n') end++;
    int col = (int)(loc - line) + 1;
    fprintf(stderr, "%s:%d:%d: error: ", filename, line_no, col);
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n  %.*s\n  %*s^\n", (int)(end - line), line, (int)(loc - line), "");
}

void error_at(char *loc, const char *fmt, ...) {
    int line_no = 1;
    for (char *p = current_file->contents; p < loc; p++)
        if (*p == '\n') line_no++;
    va_list ap;
    va_start(ap, fmt);
    verror_at(current_file->name, current_file->contents, line_no, loc, fmt, ap);
    exit(1);
}

void error_tok(Token *tok, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    verror_at(tok->file->display_name, tok->file->contents, tok->line_no, tok->loc, fmt, ap);
    for (Token *o = tok->origin; o; o = o->origin)
        fprintf(stderr, "%s:%d: note: in expansion of macro '%.*s'\n", o->file->display_name,
                o->line_no, o->len, o->loc);
    exit(1);
}

void warn_tok(Token *tok, const char *fmt, ...) {
    if (opt_w) return;
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "%s:%d: warning: ", tok->filename ? tok->filename : tok->file->display_name, tok->line_no);
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
}

bool equal(Token *tok, const char *op) {
    return (int)strlen(op) == tok->len && !memcmp(tok->loc, op, tok->len) && tok->kind != TK_STR;
}

Token *skip(Token *tok, const char *op) {
    if (!equal(tok, op)) error_tok(tok, "expected '%s'", op);
    return tok->next;
}

bool consume(Token **rest, Token *tok, const char *str) {
    if (equal(tok, str)) {
        *rest = tok->next;
        return true;
    }
    *rest = tok;
    return false;
}

static Token *new_token(TokenKind kind, char *start, char *end) {
    Token *tok = xcalloc(1, sizeof(Token));
    tok->kind = kind;
    tok->loc = start;
    tok->len = (int)(end - start);
    tok->file = current_file;
    tok->filename = current_file->display_name;
    tok->at_bol = at_bol;
    tok->has_space = has_space;
    at_bol = has_space = false;
    return tok;
}

static bool startswith(char *p, const char *q) { return strncmp(p, q, strlen(q)) == 0; }

static bool is_ident1(int c) { return isalpha(c) || c == '_' || c == '$' || c >= 0x80; }
static bool is_ident2(int c) { return is_ident1(c) || isdigit(c); }

static int read_ident(char *start) {
    char *p = start;
    if (!is_ident1((unsigned char)*p)) return 0;
    while (is_ident2((unsigned char)*p)) p++;
    return (int)(p - start);
}

static int from_hex(char c) {
    if ('0' <= c && c <= '9') return c - '0';
    if ('a' <= c && c <= 'f') return c - 'a' + 10;
    return c - 'A' + 10;
}

static int read_punct(char *p) {
    static const char *kw[] = {
        "<<=", ">>=", "...", "->*", "==", "!=", "<=", ">=", "->", "+=", "-=", "*=", "/=", "++", "--", "%=", "&=",
        "|=", "^=", "&&", "||", "<<", ">>", "##", "::", ".*",
    };
    for (size_t i = 0; i < sizeof(kw) / sizeof(*kw); i++)
        if (startswith(p, kw[i])) {
            if ((!strcmp(kw[i], "->*") || !strcmp(kw[i], ".*") || !strcmp(kw[i], "::")) && !cplusplus) continue;
            return (int)strlen(kw[i]);
        }
    return ispunct((unsigned char)*p) ? 1 : 0;
}

static HashMap keywords_c, keywords_cxx;

bool is_keyword(Token *tok) {
    HashMap *map = cplusplus ? &keywords_cxx : &keywords_c;
    if (map->capacity == 0) {
        static const char *kw[] = {
            "return", "if", "else", "for", "while", "int", "sizeof", "char", "struct", "union", "short", "long",
            "void", "typedef", "_Bool", "enum", "static", "goto", "break", "continue", "switch", "case",
            "default", "extern", "_Alignof", "_Alignas", "do", "signed", "unsigned", "const", "volatile",
            "auto", "register", "restrict", "__restrict", "__restrict__", "_Noreturn", "float", "double",
            "typeof", "asm", "_Thread_local", "__thread", "_Atomic", "__attribute__", "inline", "__inline",
            "__inline__", "_Static_assert", "__typeof__", "__typeof", "__asm__", "__asm", "__volatile__",
            "__const", "__const__", "__signed__", "__extension__", "_Generic", "__builtin_va_arg",
            "__builtin_offsetof", "__alignof__", "__label__",
        };
        static const char *cxx[] = {
            "bool", "true", "false", "class", "public", "private", "protected", "virtual", "template",
            "typename", "namespace", "using", "new", "delete", "this", "operator", "nullptr", "friend",
            "explicit", "constexpr", "consteval", "constinit", "mutable", "try", "catch", "throw",
            "static_cast", "dynamic_cast", "reinterpret_cast", "const_cast", "noexcept", "decltype",
            "static_assert", "alignof", "alignas", "thread_local", "typeid", "override", "final",
        };
        for (size_t i = 0; i < sizeof(kw) / sizeof(*kw); i++) {
            hashmap_put(&keywords_c, kw[i], (void *)1);
            hashmap_put(&keywords_cxx, kw[i], (void *)1);
        }
        for (size_t i = 0; i < sizeof(cxx) / sizeof(*cxx); i++)
            if (strcmp(cxx[i], "override") && strcmp(cxx[i], "final")) // contextual
                hashmap_put(&keywords_cxx, cxx[i], (void *)1);
        hashmap_put(&keywords_c, "bool", NULL);
    }
    return hashmap_get2(map, tok->loc, tok->len);
}

static int read_escaped_char(char **new_pos, char *p) {
    if ('0' <= *p && *p <= '7') {
        int c = *p++ - '0';
        if ('0' <= *p && *p <= '7') {
            c = (c << 3) + (*p++ - '0');
            if ('0' <= *p && *p <= '7') c = (c << 3) + (*p++ - '0');
        }
        *new_pos = p;
        return c;
    }
    if (*p == 'x') {
        p++;
        if (!isxdigit((unsigned char)*p)) error_at(p, "invalid hex escape sequence");
        int c = 0;
        for (; isxdigit((unsigned char)*p); p++) c = (c << 4) + from_hex(*p);
        *new_pos = p;
        return c;
    }
    *new_pos = p + 1;
    switch (*p) {
    case 'a': return '\a';
    case 'b': return '\b';
    case 't': return '\t';
    case 'n': return '\n';
    case 'v': return '\v';
    case 'f': return '\f';
    case 'r': return '\r';
    case 'e': return 27;
    default: return *p;
    }
}

static char *string_literal_end(char *p) {
    char *start = p;
    for (; *p != '"'; p++) {
        if (*p == '\n' || *p == '\0') error_at(start, "unclosed string literal");
        if (*p == '\\') p++;
    }
    return p;
}

static Token *read_string_literal(char *start, char *quote) {
    char *end = string_literal_end(quote + 1);
    char *buf = xcalloc(1, end - quote);
    int len = 0;
    for (char *p = quote + 1; p < end;) {
        if (*p == '\\') buf[len++] = (char)read_escaped_char(&p, p + 1);
        else buf[len++] = *p++;
    }
    Token *tok = new_token(TK_STR, start, end + 1);
    tok->ty = array_of(ty_char, len + 1);
    tok->str = buf;
    return tok;
}

// Decodes one UTF-8 character.
static uint32_t decode_utf8(char **new_pos, char *p) {
    unsigned char c = (unsigned char)*p;
    if (c < 0x80) {
        *new_pos = p + 1;
        return c;
    }
    int len;
    uint32_t cp;
    if (c >= 0xF0) len = 4, cp = c & 7;
    else if (c >= 0xE0) len = 3, cp = c & 15;
    else len = 2, cp = c & 31;
    for (int i = 1; i < len; i++) {
        if ((p[i] & 0xC0) != 0x80) error_at(p, "invalid UTF-8 sequence");
        cp = (cp << 6) | (p[i] & 0x3F);
    }
    *new_pos = p + len;
    return cp;
}

// A wide string (L"", u"", U""): elements of `ty` holding code points.
static Token *read_wide_string_literal(char *start, char *quote, Type *ty) {
    char *end = string_literal_end(quote + 1);
    int cap = (int)(end - quote) + 1;
    uint32_t *buf = xcalloc(cap, sizeof(uint32_t));
    int len = 0;
    for (char *p = quote + 1; p < end;) {
        if (*p == '\\') buf[len++] = read_escaped_char(&p, p + 1);
        else buf[len++] = decode_utf8(&p, p);
    }
    char *out = xcalloc(len + 1, ty->size);
    for (int i = 0; i < len; i++) memcpy(out + i * ty->size, &buf[i], ty->size);
    Token *tok = new_token(TK_STR, start, end + 1);
    tok->ty = array_of(ty, len + 1);
    tok->str = out;
    return tok;
}

// ty is NULL for a plain 'c' literal, else the type of a prefixed one
static Token *read_char_literal(char *start, char *quote, Type *ty) {
    char *p = quote + 1;
    if (*p == '\0') error_at(start, "unclosed char literal");
    int64_t c;
    if (*p == '\\') c = read_escaped_char(&p, p + 1);
    else c = ty ? (int64_t)decode_utf8(&p, p) : (unsigned char)*p++;
    int n = 1;
    while (!ty && *p != '\'') { // multi-character constants like 'ab'
        if (*p == '\n' || !*p) error_at(start, "unclosed char literal");
        int d = *p == '\\' ? read_escaped_char(&p, p + 1) : (unsigned char)*p++;
        c = (c << 8) | (d & 0xff);
        n++;
    }
    if (*p != '\'') error_at(p, "unclosed char literal");
    Token *tok = new_token(TK_NUM, start, p + 1);
    if (!ty) {
        tok->val = n == 1 ? (int64_t)(char)c : (int32_t)c;
        tok->ty = cplusplus && n == 1 ? ty_char : ty_int;
    } else {
        tok->val = c;
        tok->ty = ty;
    }
    return tok;
}

static bool convert_pp_int(Token *tok) {
    char *p = tok->loc;
    int base = 10;
    if (!strncasecmp(p, "0x", 2) && isxdigit((unsigned char)p[2])) {
        p += 2;
        base = 16;
    } else if (!strncasecmp(p, "0b", 2) && (p[2] == '0' || p[2] == '1')) {
        p += 2;
        base = 2;
    } else if (*p == '0') {
        base = 8;
    }
    uint64_t val = 0;
    for (;; p++) {
        if (*p == '\'') continue; // digit separators
        int d;
        if (isdigit((unsigned char)*p)) d = *p - '0';
        else if (isalpha((unsigned char)*p) && base == 16 && isxdigit((unsigned char)*p)) d = from_hex(*p);
        else break;
        if (d >= base) return false;
        val = val * base + d;
    }
    bool l = false, u = false;
    if (startswith(p, "LLU") || startswith(p, "LLu") || startswith(p, "llU") || startswith(p, "llu") ||
        startswith(p, "ULL") || startswith(p, "Ull") || startswith(p, "uLL") || startswith(p, "ull")) {
        p += 3;
        l = u = true;
    } else if (!strncasecmp(p, "lu", 2) || !strncasecmp(p, "ul", 2)) {
        p += 2;
        l = u = true;
    } else if (startswith(p, "LL") || startswith(p, "ll")) {
        p += 2;
        l = true;
    } else if (*p == 'L' || *p == 'l') {
        p++;
        l = true;
    } else if (*p == 'U' || *p == 'u') {
        p++;
        u = true;
    }
    if (p != tok->loc + tok->len) return false;

    Type *ty;
    if (base == 10) {
        if (l && u) ty = ty_ulong;
        else if (l) ty = ty_long;
        else if (u) ty = (val >> 32) ? ty_ulong : ty_uint;
        else ty = (val >> 31) ? ty_long : ty_int;
    } else {
        if (l && u) ty = ty_ulong;
        else if (l) ty = (val >> 63) ? ty_ulong : ty_long;
        else if (u) ty = (val >> 32) ? ty_ulong : ty_uint;
        else if (val >> 63) ty = ty_ulong;
        else if (val >> 32) ty = ty_long;
        else if (val >> 31) ty = ty_uint;
        else ty = ty_int;
    }
    tok->kind = TK_NUM;
    tok->val = (int64_t)val;
    tok->ty = ty;
    return true;
}

static void convert_pp_number(Token *tok) {
    if (convert_pp_int(tok)) return;
    char *buf = xstrndup(tok->loc, tok->len), *w = buf;
    for (char *r = buf; *r; r++)
        if (*r != '\'') *w++ = *r;
    *w = 0;
    char *end;
    double val = strtod(buf, &end);
    Type *ty;
    if (*end == 'f' || *end == 'F') {
        ty = ty_float;
        end++;
    } else if (*end == 'l' || *end == 'L') {
        ty = ty_ldouble;
        end++;
    } else {
        ty = ty_double;
    }
    if (*end) error_tok(tok, "invalid numeric constant");
    tok->kind = TK_NUM;
    tok->fval = val;
    tok->ty = ty;
}

void convert_pp_tokens(Token *tok) {
    for (Token *t = tok; t->kind != TK_EOF; t = t->next) {
        if (is_keyword(t)) t->kind = TK_KEYWORD;
        else if (t->kind == TK_PP_NUM) convert_pp_number(t);
    }
}

static void add_line_numbers(Token *tok) {
    char *p = current_file->contents;
    int n = 1;
    do {
        if (p == tok->loc) {
            tok->line_no = n;
            tok = tok->next;
        }
        if (*p == '\n') n++;
    } while (*p++);
}

Token *tokenize_string_literal(Token *tok, Type *basety) {
    Token *t;
    current_file = tok->file;
    char *quote = strchr(tok->loc, '"');
    if (basety->size == 2 || basety->size == 4) t = read_wide_string_literal(tok->loc, quote, basety);
    else t = read_string_literal(tok->loc, quote);
    t->next = tok->next;
    return t;
}

Token *tokenize(File *file) {
    current_file = file;
    char *p = file->contents;
    Token head = {0};
    Token *cur = &head;
    at_bol = true;
    has_space = false;

    while (*p) {
        if (startswith(p, "//")) {
            p += 2;
            while (*p && *p != '\n') p++;
            has_space = true;
            continue;
        }
        if (startswith(p, "/*")) {
            char *q = strstr(p + 2, "*/");
            if (!q) error_at(p, "unclosed block comment");
            p = q + 2;
            has_space = true;
            continue;
        }
        if (*p == '\n') {
            p++;
            at_bol = true;
            has_space = false;
            continue;
        }
        if (isspace((unsigned char)*p)) {
            p++;
            has_space = true;
            continue;
        }
        // numbers
        if (isdigit((unsigned char)*p) || (*p == '.' && isdigit((unsigned char)p[1]))) {
            char *q = p++;
            for (;;) {
                if (p[0] && p[1] && strchr("eEpP", p[0]) && strchr("+-", p[1])) p += 2;
                else if (isalnum((unsigned char)*p) || *p == '.') p++;
                else if (*p == '\'' && isalnum((unsigned char)p[1]) && cplusplus) p++;
                else break;
            }
            cur = cur->next = new_token(TK_PP_NUM, q, p);
            continue;
        }
        if (*p == '"') {
            cur = cur->next = read_string_literal(p, p);
            p += cur->len;
            continue;
        }
        if (startswith(p, "u8\"")) {
            cur = cur->next = read_string_literal(p, p + 2);
            p += cur->len;
            continue;
        }
        if (startswith(p, "u\"")) {
            cur = cur->next = read_wide_string_literal(p, p + 1, ty_ushort);
            p += cur->len;
            continue;
        }
        if (startswith(p, "L\"")) {
            cur = cur->next = read_wide_string_literal(p, p + 1, ty_int);
            p += cur->len;
            continue;
        }
        if (startswith(p, "U\"")) {
            cur = cur->next = read_wide_string_literal(p, p + 1, ty_uint);
            p += cur->len;
            continue;
        }
        // raw strings R"delim(...)delim" (C++)
        if (cplusplus && (startswith(p, "R\"") || startswith(p, "u8R\""))) {
            char *q = strchr(p, '"') + 1;
            char *paren = strchr(q, '(');
            if (!paren) error_at(p, "bad raw string");
            int dlen = (int)(paren - q);
            char close[32];
            if (dlen > 16) error_at(p, "raw string delimiter too long");
            close[0] = ')';
            memcpy(close + 1, q, dlen);
            close[dlen + 1] = '"';
            close[dlen + 2] = 0;
            char *e = strstr(paren + 1, close);
            if (!e) error_at(p, "unclosed raw string");
            Token *t = new_token(TK_STR, p, e + dlen + 2);
            int len = (int)(e - paren - 1);
            t->str = xstrndup(paren + 1, len);
            t->ty = array_of(ty_char, len + 1);
            cur = cur->next = t;
            p = e + dlen + 2;
            continue;
        }
        if (*p == '\'') {
            cur = cur->next = read_char_literal(p, p, NULL);
            p += cur->len;
            continue;
        }
        if (startswith(p, "u'")) {
            cur = cur->next = read_char_literal(p, p + 1, ty_ushort);
            cur->val &= 0xffff;
            p += cur->len;
            continue;
        }
        if (startswith(p, "L'")) {
            cur = cur->next = read_char_literal(p, p + 1, ty_int);
            p += cur->len;
            continue;
        }
        if (startswith(p, "U'")) {
            cur = cur->next = read_char_literal(p, p + 1, ty_uint);
            p += cur->len;
            continue;
        }
        int ident_len = read_ident(p);
        if (ident_len) {
            cur = cur->next = new_token(TK_IDENT, p, p + ident_len);
            p += cur->len;
            continue;
        }
        int punct_len = read_punct(p);
        if (punct_len) {
            cur = cur->next = new_token(TK_PUNCT, p, p + punct_len);
            p += cur->len;
            continue;
        }
        error_at(p, "invalid token");
    }
    cur = cur->next = new_token(TK_EOF, p, p);
    add_line_numbers(head.next);
    return head.next;
}

char *read_file(char *path) {
    size_t len;
    uint8_t *data = read_whole_file(path, &len);
    if (!data) return NULL;
    // make sure the last line ends with a newline
    if (len == 0 || data[len - 1] != '\n') {
        data = realloc(data, len + 2);
        data[len] = '\n';
        data[len + 1] = 0;
    }
    return (char *)data;
}

File **get_input_files(void) { return input_files; }

File *new_file(char *name, int file_no, char *contents) {
    File *file = xcalloc(1, sizeof(File));
    file->name = name;
    file->display_name = name;
    file->file_no = file_no;
    file->contents = contents;
    return file;
}

// Replaces \r\n with \n.
static void canonicalize_newline(char *p) {
    int i = 0, j = 0;
    while (p[i]) {
        if (p[i] == '\r' && p[i + 1] == '\n') {
            i += 2;
            p[j++] = '\n';
        } else if (p[i] == '\r') {
            i++;
            p[j++] = '\n';
        } else {
            p[j++] = p[i++];
        }
    }
    p[j] = '\0';
}

// Removes backslash-newlines, keeping the line count by adding the
// newlines back after the logical line ends.
static void remove_backslash_newline(char *p) {
    int i = 0, j = 0, n = 0;
    while (p[i]) {
        if (p[i] == '\\' && p[i + 1] == '\n') {
            i += 2;
            n++;
        } else if (p[i] == '\n') {
            p[j++] = p[i++];
            for (; n > 0; n--) p[j++] = '\n';
        } else {
            p[j++] = p[i++];
        }
    }
    for (; n > 0; n--) p[j++] = '\n';
    p[j] = '\0';
}

Token *tokenize_file(char *path, bool is_system) {
    char *p = read_file(path);
    if (!p) return NULL;
    // UTF-8 byte order mark
    if (!memcmp(p, "\xef\xbb\xbf", 3)) p += 3;
    canonicalize_newline(p);
    remove_backslash_newline(p);
    static int file_no;
    File *file = new_file(path, file_no + 1, p);
    file->is_system = is_system;
    input_files = realloc(input_files, sizeof(File *) * (file_no + 2));
    input_files[file_no] = file;
    input_files[file_no + 1] = NULL;
    file_no++;
    return tokenize(file);
}
