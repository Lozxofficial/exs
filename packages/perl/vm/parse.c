// The parser: tokens -> syntax tree (Node). Recursive descent by precedence.

enum {
    // named unary operators
    BI_DEFINED = 1, BI_REF, BI_LC, BI_UC, BI_LCFIRST, BI_UCFIRST, BI_LENGTH, BI_CHR, BI_ORD, BI_HEX, BI_OCT,
    BI_ABS, BI_INT, BI_SQRT, BI_SIN, BI_COS, BI_EXP, BI_LOG, BI_QUOTEMETA, BI_CHOMP, BI_CHOP, BI_FC, BI_RMDIR,
    BI_READLINK, BI_POS, BI_CHDIR, BI_SCALAR, BI_EXISTS, BI_DELETE, BI_EACH, BI_KEYS, BI_VALUES, BI_SHIFT,
    BI_POP, BI_CALLER, BI_EXIT, BI_RAND, BI_SRAND, BI_SLEEP, BI_LOCALTIME, BI_GMTIME, BI_UNDEF, BI_CLOSE,
    BI_READLINE, BI_CLOSEDIR, BI_READDIR, BI_REWINDDIR, BI_UMASK, BI_STAT, BI_LSTAT, BI_FILENO, BI_GETC,
    BI_EOF, BI_REQUIRE, BI_LOCK, BI_ALARM, BI_EVAL_DUMMY,
    // list operators
    BI_PRINT, BI_PRINTF, BI_SAY, BI_PUSH, BI_UNSHIFT, BI_SPLICE, BI_JOIN, BI_SPLIT, BI_SPRINTF, BI_DIE, BI_WARN,
    BI_REVERSE, BI_UNLINK, BI_OPEN, BI_BINMODE, BI_SYSTEM, BI_EXEC, BI_KILL, BI_PACK, BI_UNPACK, BI_CHMOD,
    BI_MKDIR, BI_RENAME, BI_OPENDIR, BI_SEEK, BI_TELL, BI_READ, BI_ATAN2, BI_INDEX, BI_RINDEX, BI_SUBSTR,
    BI_BLESS, BI_SELECT, BI_WAITPID, BI_UTIME, BI_LINK, BI_SYMLINK, BI_TRUNCATE, BI_CHOWN, BI_SPRINTF2, BI_GLOB,
    BI_LOCAL_DUMMY, BI_SYSWRITE, BI_SYSREAD, BI_VEC,
    // no arguments
    BI_TIME, BI_TIMES, BI_WAIT, BI_WANTARRAY, BI_FORK, BI_GETPPID,
    BI_COUNT
};

enum { BK_UNARY, BK_UNARY_DEF, BK_LIST, BK_NOARG };

static const struct Builtin {
    const char *name;
    int id, kind;
} builtins[] = {
    {"defined", BI_DEFINED, BK_UNARY_DEF}, {"ref", BI_REF, BK_UNARY_DEF}, {"lc", BI_LC, BK_UNARY_DEF},
    {"uc", BI_UC, BK_UNARY_DEF}, {"lcfirst", BI_LCFIRST, BK_UNARY_DEF}, {"ucfirst", BI_UCFIRST, BK_UNARY_DEF},
    {"length", BI_LENGTH, BK_UNARY_DEF}, {"chr", BI_CHR, BK_UNARY_DEF}, {"ord", BI_ORD, BK_UNARY_DEF},
    {"hex", BI_HEX, BK_UNARY_DEF}, {"oct", BI_OCT, BK_UNARY_DEF}, {"abs", BI_ABS, BK_UNARY_DEF},
    {"int", BI_INT, BK_UNARY_DEF}, {"sqrt", BI_SQRT, BK_UNARY_DEF}, {"sin", BI_SIN, BK_UNARY_DEF},
    {"cos", BI_COS, BK_UNARY_DEF}, {"exp", BI_EXP, BK_UNARY_DEF}, {"log", BI_LOG, BK_UNARY_DEF},
    {"quotemeta", BI_QUOTEMETA, BK_UNARY_DEF}, {"chomp", BI_CHOMP, BK_UNARY_DEF}, {"chop", BI_CHOP, BK_UNARY_DEF},
    {"fc", BI_FC, BK_UNARY_DEF}, {"rmdir", BI_RMDIR, BK_UNARY_DEF}, {"readlink", BI_READLINK, BK_UNARY_DEF},
    {"pos", BI_POS, BK_UNARY_DEF}, {"chdir", BI_CHDIR, BK_UNARY}, {"scalar", BI_SCALAR, BK_UNARY},
    {"exists", BI_EXISTS, BK_UNARY}, {"delete", BI_DELETE, BK_UNARY}, {"each", BI_EACH, BK_UNARY},
    {"keys", BI_KEYS, BK_UNARY}, {"values", BI_VALUES, BK_UNARY}, {"shift", BI_SHIFT, BK_UNARY},
    {"pop", BI_POP, BK_UNARY}, {"caller", BI_CALLER, BK_UNARY}, {"exit", BI_EXIT, BK_UNARY},
    {"rand", BI_RAND, BK_UNARY}, {"srand", BI_SRAND, BK_UNARY}, {"sleep", BI_SLEEP, BK_UNARY},
    {"localtime", BI_LOCALTIME, BK_UNARY}, {"gmtime", BI_GMTIME, BK_UNARY}, {"undef", BI_UNDEF, BK_UNARY},
    {"close", BI_CLOSE, BK_UNARY}, {"readline", BI_READLINE, BK_UNARY}, {"closedir", BI_CLOSEDIR, BK_UNARY},
    {"readdir", BI_READDIR, BK_UNARY}, {"rewinddir", BI_REWINDDIR, BK_UNARY}, {"umask", BI_UMASK, BK_UNARY},
    {"stat", BI_STAT, BK_UNARY_DEF}, {"lstat", BI_LSTAT, BK_UNARY_DEF}, {"fileno", BI_FILENO, BK_UNARY},
    {"getc", BI_GETC, BK_UNARY}, {"eof", BI_EOF, BK_UNARY}, {"require", BI_REQUIRE, BK_UNARY_DEF},
    {"lock", BI_LOCK, BK_UNARY}, {"alarm", BI_ALARM, BK_UNARY_DEF},
    {"print", BI_PRINT, BK_LIST}, {"printf", BI_PRINTF, BK_LIST}, {"say", BI_SAY, BK_LIST},
    {"push", BI_PUSH, BK_LIST}, {"unshift", BI_UNSHIFT, BK_LIST}, {"splice", BI_SPLICE, BK_LIST},
    {"join", BI_JOIN, BK_LIST}, {"split", BI_SPLIT, BK_LIST}, {"sprintf", BI_SPRINTF, BK_LIST},
    {"die", BI_DIE, BK_LIST}, {"warn", BI_WARN, BK_LIST}, {"reverse", BI_REVERSE, BK_LIST},
    {"unlink", BI_UNLINK, BK_LIST}, {"open", BI_OPEN, BK_LIST}, {"binmode", BI_BINMODE, BK_LIST},
    {"system", BI_SYSTEM, BK_LIST}, {"exec", BI_EXEC, BK_LIST}, {"kill", BI_KILL, BK_LIST},
    {"pack", BI_PACK, BK_LIST}, {"unpack", BI_UNPACK, BK_LIST}, {"chmod", BI_CHMOD, BK_LIST},
    {"mkdir", BI_MKDIR, BK_LIST}, {"rename", BI_RENAME, BK_LIST}, {"opendir", BI_OPENDIR, BK_LIST},
    {"seek", BI_SEEK, BK_LIST}, {"tell", BI_TELL, BK_LIST}, {"read", BI_READ, BK_LIST},
    {"atan2", BI_ATAN2, BK_LIST}, {"index", BI_INDEX, BK_LIST}, {"rindex", BI_RINDEX, BK_LIST},
    {"substr", BI_SUBSTR, BK_LIST}, {"bless", BI_BLESS, BK_LIST}, {"select", BI_SELECT, BK_LIST},
    {"waitpid", BI_WAITPID, BK_LIST}, {"utime", BI_UTIME, BK_LIST}, {"link", BI_LINK, BK_LIST},
    {"symlink", BI_SYMLINK, BK_LIST}, {"truncate", BI_TRUNCATE, BK_LIST}, {"chown", BI_CHOWN, BK_LIST},
    {"glob", BI_GLOB, BK_LIST}, {"syswrite", BI_SYSWRITE, BK_LIST}, {"sysread", BI_SYSREAD, BK_LIST},
    {"vec", BI_VEC, BK_LIST},
    {"time", BI_TIME, BK_NOARG}, {"times", BI_TIMES, BK_NOARG}, {"wait", BI_WAIT, BK_NOARG},
    {"wantarray", BI_WANTARRAY, BK_NOARG}, {"fork", BI_FORK, BK_NOARG}, {"getppid", BI_GETPPID, BK_NOARG},
    {NULL, 0, 0}};

static const struct Builtin *find_builtin(const char *s) {
    for (int i = 0; builtins[i].name; i++)
        if (!strcmp(builtins[i].name, s)) return &builtins[i];
    return NULL;
}

static const char *builtin_name(int id) {
    for (int i = 0; builtins[i].name; i++)
        if (builtins[i].id == id) return builtins[i].name;
    return "?";
}

// --- nodes -------------------------------------------------------------------

#define NF_PAREN 1     // written in parentheses: (list)
#define NF_AMP 2       // &foo: called with & (no prototype; &foo; passes @_)
#define NF_NOARGS 4    // &foo; without parentheses: shares the caller's @_
#define NF_REGEX_E 8
#define NF_NEG 16      // !~
#define NF_BLOCK 32    // map/grep/sort with a block
#define NF_UNTIL 64
#define NF_LOOPBLOCK 128 // a bare block: a loop that runs once
#define NF_CLASS 256   // a bareword class name: Foo->new
#define NF_POSTFIX 512 // statement modifier form
#define NF_DOLLAR_UNDERSCORE 1024
#define NF_FH_BLOCK 2048
#define NF_SUPER 4096
#define NF_HASPROTO 8192

static Node *mk(int t, int line) {
    Node *n = xcalloc(1, sizeof *n);
    n->t = t;
    n->line = line;
    n->slot = -1;
    return n;
}

static void add_kid(Node *n, Node *k) {
    if (n->nk == n->capk) {
        n->capk = n->capk ? n->capk * 2 : 4;
        n->k = xrealloc(n->k, n->capk * sizeof(Node *));
    }
    n->k[n->nk++] = k;
}

static Node *mk_str(const char *s, size_t n, int line) {
    Node *x = mk(N_STR, line);
    x->s = xstrndup(s, n);
    x->slen = n;
    return x;
}

static Node *mk_num(double v, int line) {
    Node *x = mk(N_NUM, line);
    x->n = v;
    if (v == floor(v) && fabs(v) < 9e18) {
        x->i = (int64_t)v;
        x->flags = 1; // integer
    }
    return x;
}

static Node *mk_var(int t, const char *name, int line) {
    Node *x = mk(t, line);
    x->s = xstrdup(name);
    x->slen = strlen(name);
    return x;
}

static Node *mk_func(int id, int line) {
    Node *x = mk(N_FUNC, line);
    x->op = id;
    return x;
}

static Node *mk_bin(int op, Node *a, Node *b, int line) {
    Node *x = mk(N_BINOP, line);
    x->op = op;
    x->a = a;
    x->b = b;
    return x;
}

static Node *mk_list(int line) {
    Node *x = mk(N_LIST, line);
    x->flags = NF_PAREN;
    return x;
}

// binary operators (Node.op for N_BINOP)
enum {
    OPB_ADD = 1, OPB_SUB, OPB_MUL, OPB_DIV, OPB_MOD, OPB_POW, OPB_CONCAT, OPB_REPEAT, OPB_NUM_EQ, OPB_NUM_NE,
    OPB_NUM_LT, OPB_NUM_GT, OPB_NUM_LE, OPB_NUM_GE, OPB_NCMP, OPB_STR_EQ, OPB_STR_NE, OPB_STR_LT, OPB_STR_GT,
    OPB_STR_LE, OPB_STR_GE, OPB_SCMP, OPB_BAND, OPB_BOR, OPB_BXOR, OPB_SHL, OPB_SHR, OPB_LIST_REPEAT,
    OPB_SMARTMATCH, OPB_XOR,
    OPB_ANDASSIGN, OPB_ORASSIGN, OPB_DORASSIGN // only as N_ASSIGN ops
};

// --- the parser --------------------------------------------------------------

typedef struct Parser {
    Lexer L;
    Tok tok;
    bool have;
    bool term; // expecting a term
    // lexer state before tok was read, to read it again in the other mode
    size_t save_pos, save_hd;
    int save_line, save_hdl, save_prev_t;
    char save_prev_op[5];
    const char *pkg;
    const char *file;
    struct Compiler *comp; // for BEGIN and use: run code while parsing
} Parser;

static Node *parse_expr(Parser *P);
static Node *parse_assign(Parser *P);
static Node *parse_comma(Parser *P);
static Node *parse_block(Parser *P);
static Node *parse_statement(Parser *P);
static Node *parse_primary(Parser *P);
static Node *parse_unary(Parser *P);
static Node *parse_shift(Parser *P);
static Node *parse_ternary(Parser *P);
static Node *parse_interp(Parser *P, const char *s, size_t n, int mode, int line);
static Node *parse_postfix_ops(Parser *P, Node *n, bool subscripts_only);
static Node *parse_sub_body(Parser *P, const char *name, int line);
static void do_use(Parser *P, Node *st, int line);
static void run_begin_block(Parser *P, Node *block);
static void define_constants(Parser *P, Node *list, int line);

static Tok *peek(Parser *P) {
    if (P->have && P->tok.term != P->term) {
        // read again in the other mode
        tok_free(&P->tok);
        P->L.pos = P->save_pos;
        P->L.line = P->save_line;
        P->L.heredoc_end = P->save_hd;
        P->L.heredoc_lines = P->save_hdl;
        P->have = false;
    }
    if (!P->have) {
        P->save_pos = P->L.pos;
        P->save_line = P->L.line;
        P->save_hd = P->L.heredoc_end;
        P->save_hdl = P->L.heredoc_lines;
        lex(&P->L, &P->tok, P->term);
        P->have = true;
    }
    return &P->tok;
}

static Tok *peek_term(Parser *P) {
    P->term = true;
    return peek(P);
}

static Tok *peek_op(Parser *P) {
    P->term = false;
    return peek(P);
}

// takes the current token; the caller owns its strings
static Tok take(Parser *P) {
    peek(P);
    Tok t = P->tok;
    P->have = false;
    P->L.prev_t = t.t;
    memcpy(P->L.prev_op, t.op, sizeof t.op);
    // after a term comes an operator, after an operator a term
    switch (t.t) {
    case T_NUM: case T_STR: case T_ISTR: case T_SVAR: case T_AVAR: case T_HVAR: case T_ARYLEN: case T_QW:
    case T_MATCH: case T_SUBST: case T_TRANS: case T_READLINE: case T_QR: case T_BACKTICK: case T_FVAR:
    case T_GLOBVAR:
        P->term = false;
        break;
    case T_IDENT:
        P->term = word_wants_term(t.s, t.slen);
        break;
    case T_OP:
        P->term = !(!strcmp(t.op, ")") || !strcmp(t.op, "]") || !strcmp(t.op, "}"));
        break;
    default:
        P->term = true;
    }
    return t;
}

static void skip(Parser *P) {
    Tok t = take(P);
    tok_free(&t);
}

static void syntax_error(Parser *P, const char *what) {
    Tok *t = &P->tok;
    char near[64] = "";
    if (P->have) {
        if (t->t == T_OP) snprintf(near, sizeof near, "%s", t->op);
        else if (t->t == T_IDENT || t->t == T_SVAR) snprintf(near, sizeof near, "%s%.40s", t->t == T_SVAR ? "$" : "", t->s);
        else if (t->t == T_EOF) snprintf(near, sizeof near, "end of file");
        else snprintf(near, sizeof near, "%.40s", P->L.src + t->start);
        char *nl = strchr(near, '\n');
        if (nl) *nl = 0;
    }
    die_fmt("syntax error at %s line %d, near \"%s\"%s%s\n", P->file, P->have ? t->line : P->L.line, near,
            what ? ": " : "", what ? what : "");
}

static bool is_op(Tok *t, const char *op) { return t->t == T_OP && !strcmp(t->op, op); }
static bool is_word_tok(Tok *t, const char *w) { return t->t == T_IDENT && !strcmp(t->s, w); }

static void expect(Parser *P, const char *op) {
    Tok *t = peek(P);
    if (!is_op(t, op)) {
        char msg[64];
        snprintf(msg, sizeof msg, "expected \"%s\"", op);
        syntax_error(P, msg);
    }
    skip(P);
}

static bool accept(Parser *P, const char *op) {
    Tok *t = peek(P);
    if (is_op(t, op)) {
        skip(P);
        return true;
    }
    return false;
}

static const char *op_words[] = {"x", "lt", "gt", "le", "ge", "eq", "ne", "cmp", "and", "or", "xor", "not", "if",
                                 "unless", "while", "until", "for", "foreach", "isa", NULL};

static bool is_op_word(const char *w) {
    for (int i = 0; op_words[i]; i++)
        if (!strcmp(op_words[i], w)) return true;
    if (w[0] == 'x' && w[1] && isdigit((unsigned char)w[1])) {
        for (const char *p = w + 1; *p; p++)
            if (!isdigit((unsigned char)*p)) return false;
        return true;
    }
    return false;
}

// does the next token start a term? (for operators that may take no argument)
static bool starts_term(Parser *P) {
    Tok *t = peek_term(P);
    switch (t->t) {
    case T_EOF: return false;
    case T_IDENT: return !is_op_word(t->s) && !(t->s[0] == 'x' && t->slen == 1);
    case T_OP:
        return is_op(t, "(") || is_op(t, "[") || is_op(t, "\\") || is_op(t, "-") || is_op(t, "!") ||
               is_op(t, "+") || is_op(t, "~") || is_op(t, "{") || (t->op[2] == 'X') || is_op(t, "<") ||
               is_op(t, "++") || is_op(t, "--");
    default: return true;
    }
}

static GV *sub_gv(Parser *P, const char *name, bool create) {
    return gv_fetch(P->pkg, name, strlen(name), create);
}

static bool known_sub(Parser *P, const char *name) {
    GV *g = sub_gv(P, name, false);
    if (g && (g->cv || g->declared)) return true;
    // CORE::GLOBAL and main:: fallbacks
    return false;
}

// --- string interpolation ----------------------------------------------------

enum { IM_DQ, IM_REGEX, IM_SUBST_REPL };

static int hexval(char c) {
    if (isdigit((unsigned char)c)) return c - '0';
    return tolower((unsigned char)c) - 'a' + 10;
}

static void add_utf8(Buf *b, uint32_t cp) {
    if (cp < 0x80) buf_addc(b, (char)cp);
    else if (cp < 0x800) {
        buf_addc(b, (char)(0xC0 | (cp >> 6)));
        buf_addc(b, (char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        buf_addc(b, (char)(0xE0 | (cp >> 12)));
        buf_addc(b, (char)(0x80 | ((cp >> 6) & 0x3F)));
        buf_addc(b, (char)(0x80 | (cp & 0x3F)));
    } else {
        buf_addc(b, (char)(0xF0 | (cp >> 18)));
        buf_addc(b, (char)(0x80 | ((cp >> 12) & 0x3F)));
        buf_addc(b, (char)(0x80 | ((cp >> 6) & 0x3F)));
        buf_addc(b, (char)(0x80 | (cp & 0x3F)));
    }
}

// one escape after a backslash in a double-quoted string; *i is at the
// character after the backslash and is left after the escape
static void dq_escape(const char *s, size_t n, size_t *i, Buf *b) {
    char c = s[(*i)++];
    switch (c) {
    case 'n': buf_addc(b, '\n'); break;
    case 't': buf_addc(b, '\t'); break;
    case 'r': buf_addc(b, '\r'); break;
    case 'f': buf_addc(b, '\f'); break;
    case 'b': buf_addc(b, '\b'); break;
    case 'a': buf_addc(b, '\a'); break;
    case 'e': buf_addc(b, 27); break;
    case '0': case '1': case '2': case '3': case '4': case '5': case '6': case '7': {
        int v = c - '0';
        for (int k = 0; k < 2 && *i < n && s[*i] >= '0' && s[*i] <= '7'; k++) v = v * 8 + (s[(*i)++] - '0');
        if (v > 255) add_utf8(b, v);
        else buf_addc(b, (char)v);
        break;
    }
    case 'x': {
        uint32_t v = 0;
        if (*i < n && s[*i] == '{') {
            (*i)++;
            while (*i < n && s[*i] != '}') {
                if (isxdigit((unsigned char)s[*i])) v = v * 16 + hexval(s[*i]);
                (*i)++;
            }
            if (*i < n) (*i)++;
            if (v > 127) add_utf8(b, v);
            else buf_addc(b, (char)v);
        } else {
            for (int k = 0; k < 2 && *i < n && isxdigit((unsigned char)s[*i]); k++) v = v * 16 + hexval(s[(*i)++]);
            buf_addc(b, (char)v);
        }
        break;
    }
    case 'N': // \N{U+263A}
        if (*i + 2 < n && s[*i] == '{' && s[*i + 1] == 'U' && s[*i + 2] == '+') {
            *i += 3;
            uint32_t v = 0;
            while (*i < n && s[*i] != '}') v = v * 16 + hexval(s[(*i)++]);
            if (*i < n) (*i)++;
            add_utf8(b, v);
        }
        break;
    case 'c':
        if (*i < n) buf_addc(b, toupper((unsigned char)s[(*i)++]) ^ 64);
        break;
    default: buf_addc(b, c);
    }
}

// how far a variable expression in a string reaches: $x, ${x}, $x[1], $x{a},
// $x->[1]{b}, @{[ ... ]}. Returns the end offset or 0 if there is none.
static size_t skip_brackets(const char *s, size_t n, size_t i) {
    char open = s[i], close = closing_delim(open);
    int depth = 0;
    for (; i < n; i++) {
        if (s[i] == '\\') {
            i++;
            continue;
        }
        if (s[i] == open) depth++;
        else if (s[i] == close && --depth == 0) return i + 1;
    }
    return 0;
}

static size_t var_extent(const char *s, size_t n, size_t i, int mode) {
    // s[i] is the sigil
    size_t j = i + 1;
    char sig = s[i];
    if (sig == '$' && j + 1 < n && s[j] == '#' && (is_word_start(s[j + 1]) || s[j + 1] == '{' || s[j + 1] == '$')) {
        // $#array, $#{expr}, $#$ref
        j++;
        while (j < n && s[j] == '$') j++;
        if (j < n && s[j] == '{') return skip_brackets(s, n, j);
        while (j < n && (is_word(s[j]) || (s[j] == ':' && j + 2 < n && s[j + 1] == ':' && is_word_start(s[j + 2])))) j += s[j] == ':' ? 2 : 1;
        return j;
    }
    while (j < n && s[j] == '$') j++; // $$x
    if (sig == '$' && j > i + 1 && !(j < n && (is_word_start(s[j]) || s[j] == '{' || s[j] == ':')))
        return i + 2; // $$, the process id
    if (j < n && s[j] == '{') {
        size_t e = skip_brackets(s, n, j);
        if (!e) return 0;
        j = e;
    } else if (j < n && (s[j] == ':' && j + 2 < n && s[j + 1] == ':' && is_word_start(s[j + 2]))) {
        j += 2;
        while (j < n && (is_word(s[j]) || (s[j] == ':' && j + 2 < n && s[j + 1] == ':' && is_word_start(s[j + 2])))) j += s[j] == ':' ? 2 : 1;
    } else if (j < n && is_word_start(s[j])) {
        while (j < n && (is_word(s[j]) || (s[j] == ':' && j + 2 < n && s[j + 1] == ':' && is_word_start(s[j + 2])))) j += s[j] == ':' ? 2 : 1;
    } else if (j < n && isdigit((unsigned char)s[j]) && sig == '$') {
        while (j < n && isdigit((unsigned char)s[j])) j++;
        return j; // $1 takes no subscripts
    } else if (sig == '$' && j < n && j == i + 1 && strchr("&`'+!@/\\,;.0_", s[j])) {
        if (mode == IM_REGEX && strchr("|)", s[j])) return 0;
        j++;
        if (s[j - 1] != '_' && !(s[j - 1] == '@' && j + 2 < n && s[j] == '-' && s[j + 1] == '>') &&
            !(s[j - 1] == '+' && j < n && s[j] == '{'))
            return j;
    } else if (sig == '@' && j < n && s[j] == '_' ) {
        j++;
    } else
        return 0;
    // subscripts
    for (;;) {
        if (j < n && s[j] == '[') {
            if (mode == IM_REGEX) {
                // in a pattern, [ after a variable is a subscript only if it looks like one
                size_t k = j + 1;
                if (k < n && s[k] == '-') k++;
                if (!(k < n && (isdigit((unsigned char)s[k]) || s[k] == '$'))) break;
                size_t e = skip_brackets(s, n, j);
                if (!e) break;
                bool ok = true;
                for (size_t q = j + 1; q < e - 1; q++)
                    if (!(is_word(s[q]) || s[q] == '$' || s[q] == '-' || s[q] == '+')) ok = false;
                if (!ok) break;
                j = e;
                continue;
            }
            size_t e = skip_brackets(s, n, j);
            if (!e) break;
            // "[...]" after a scalar in a plain string: an element unless it can't be
            j = e;
        } else if (j < n && s[j] == '{') {
            if (mode == IM_REGEX) { // {2,3} is a quantifier
                size_t k = j + 1;
                while (k < n && (isdigit((unsigned char)s[k]) || s[k] == ',')) k++;
                if (k < n && s[k] == '}') break;
            }
            size_t e = skip_brackets(s, n, j);
            if (!e) break;
            j = e;
        } else if (j + 2 < n && s[j] == '-' && s[j + 1] == '>' && (s[j + 2] == '[' || s[j + 2] == '{')) {
            if (mode == IM_REGEX && s[j + 2] == '{') {
                size_t k = j + 3;
                while (k < n && (isdigit((unsigned char)s[k]) || s[k] == ',')) k++;
                if (k < n && s[k] == '}') break;
            }
            size_t e = skip_brackets(s, n, j + 2);
            if (!e) break;
            j = e;
        } else
            break;
    }
    return j;
}

static Node *parse_snippet(Parser *P, const char *s, size_t n, int line);

// "abc $x def @y" -> N_INTERP (or N_STR). mode: IM_DQ for strings,
// IM_REGEX for patterns (escapes are kept for the regex engine)
static Node *parse_interp(Parser *P, const char *s, size_t n, int mode, int line) {
    Node *res = mk(N_INTERP, line);
    Buf lit = {0};
    // case modification: \U \L \Q ... \E, and \u \l for the next character
    struct { int kind; Node *node; size_t lit_start; } cm[8];
    int ncm = 0;
    int pending_one = 0; // 'u' or 'l'
    Node *cur = res;
#define FLUSH_LIT()                                                 \
    do {                                                            \
        if (lit.len) {                                              \
            add_kid(cur, mk_str(lit.p, lit.len, line));             \
            lit.len = 0;                                            \
        }                                                           \
    } while (0)
    for (size_t i = 0; i < n;) {
        char c = s[i];
        if (c == '\\' && i + 1 < n) {
            char d = s[i + 1];
            if (mode != IM_REGEX && (d == 'U' || d == 'L' || d == 'Q' || d == 'F')) {
                FLUSH_LIT();
                if (ncm < 8) {
                    Node *g = mk(N_INTERP, line);
                    cm[ncm].kind = d;
                    cm[ncm].node = g;
                    ncm++;
                    cur = g;
                }
                i += 2;
                continue;
            }
            if (mode == IM_REGEX && d == 'Q') {
                FLUSH_LIT();
                Node *g = mk(N_INTERP, line);
                cm[ncm].kind = 'Q';
                cm[ncm].node = g;
                ncm++;
                cur = g;
                i += 2;
                continue;
            }
            if (d == 'E') {
                FLUSH_LIT();
                if (ncm > 0) {
                    ncm--;
                    Node *g = cm[ncm].node;
                    Node *f = mk_func(cm[ncm].kind == 'U' ? BI_UC : cm[ncm].kind == 'L' ? BI_LC : cm[ncm].kind == 'F' ? BI_FC : BI_QUOTEMETA, line);
                    add_kid(f, g);
                    cur = ncm > 0 ? cm[ncm - 1].node : res;
                    add_kid(cur, f);
                }
                i += 2;
                continue;
            }
            if (mode != IM_REGEX && (d == 'u' || d == 'l')) {
                FLUSH_LIT();
                pending_one = d;
                i += 2;
                continue;
            }
            if (mode == IM_REGEX && ncm == 0) {
                buf_addc(&lit, c);
                buf_addc(&lit, d);
                i += 2;
                continue;
            }
            if (mode == IM_REGEX) { // inside \Q: the escaped character itself
                buf_addc(&lit, d);
                i += 2;
                continue;
            }
            size_t before = lit.len;
            i++;
            dq_escape(s, n, &i, &lit);
            if (pending_one && lit.len > before) {
                lit.p[before] = pending_one == 'u' ? toupper((unsigned char)lit.p[before]) : tolower((unsigned char)lit.p[before]);
                pending_one = 0;
            }
            continue;
        }
        if ((c == '$' || c == '@') && i + 1 < n) {
            size_t e = var_extent(s, n, i, mode);
            if (c == '@' && e) {
                // only arrays that look like arrays: @name, @{...}, @$x
                char d = s[i + 1];
                if (!(is_word_start(d) || d == '{' || d == '$' || d == ':' || d == '_')) e = 0;
            }
            if (mode == IM_REGEX && c == '$' && e) {
                char d = s[i + 1];
                if (d == ')' || d == '|') e = 0;
            }
            if (e) {
                FLUSH_LIT();
                Node *v = parse_snippet(P, s + i, e - i, line);
                if (c == '@') {
                    Node *j = mk(N_STRINGIFY, line); // join($", ...)
                    j->a = v;
                    v = j;
                }
                if (pending_one) {
                    Node *f = mk_func(pending_one == 'u' ? BI_UCFIRST : BI_LCFIRST, line);
                    add_kid(f, v);
                    v = f;
                    pending_one = 0;
                }
                add_kid(cur, v);
                i = e;
                continue;
            }
        }
        if (pending_one && mode != IM_REGEX) {
            c = pending_one == 'u' ? toupper((unsigned char)c) : tolower((unsigned char)c);
            pending_one = 0;
        }
        buf_addc(&lit, c);
        i++;
    }
    FLUSH_LIT();
    while (ncm > 0) {
        ncm--;
        Node *g = cm[ncm].node;
        Node *f = mk_func(cm[ncm].kind == 'U' ? BI_UC : cm[ncm].kind == 'L' ? BI_LC : cm[ncm].kind == 'F' ? BI_FC : BI_QUOTEMETA, line);
        add_kid(f, g);
        cur = ncm > 0 ? cm[ncm - 1].node : res;
        add_kid(cur, f);
    }
    free(lit.p);
#undef FLUSH_LIT
    if (res->nk == 0) return mk_str("", 0, line);
    if (res->nk == 1 && res->k[0]->t == N_STR) return res->k[0];
    return res;
}

// a single-quoted string: only \\ and \<delimiter> are escapes
static Node *single_quoted(const char *s, size_t n, char delim, int line) {
    Buf b = {0};
    char close = closing_delim(delim);
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '\\' && i + 1 < n && (s[i + 1] == '\\' || s[i + 1] == delim || s[i + 1] == close) && delim != 'H') {
            buf_addc(&b, s[i + 1]);
            i++;
        } else
            buf_addc(&b, s[i]);
    }
    Node *r = mk_str(b.p ? b.p : "", b.len, line);
    free(b.p);
    return r;
}

// parses a piece of code (from a string or s///e) with a fresh lexer
static Node *parse_snippet(Parser *P, const char *s, size_t n, int line) {
    Parser sub = *P;
    memset(&sub.L, 0, sizeof sub.L);
    sub.L.src = s;
    sub.L.len = n;
    sub.L.line = line;
    sub.L.file = P->file;
    sub.have = false;
    sub.term = true;
    Node *e = parse_expr(&sub);
    Tok *t = peek_op(&sub);
    if (t->t != T_EOF) syntax_error(&sub, "in interpolation");
    return e;
}

// --- patterns ----------------------------------------------------------------

static Node *make_match(Parser *P, Tok *t, int line) {
    Node *m = mk(N_MATCH, line);
    bool sq = t->delim == '\'';
    m->b = sq ? mk_str(t->s, t->slen, line) : parse_interp(P, t->s, t->slen, IM_REGEX, line);
    snprintf(m->s = xmalloc(16), 16, "%s", t->flags);
    m->slen = strlen(m->s);
    return m;
}

static Node *make_subst(Parser *P, Tok *t, int line) {
    Node *m = mk(N_SUBST, line);
    bool sq = t->delim == '\'';
    m->b = sq ? mk_str(t->s, t->slen, line) : parse_interp(P, t->s, t->slen, IM_REGEX, line);
    m->s = xstrdup(t->flags);
    m->slen = strlen(m->s);
    int ecount = 0;
    for (char *f = t->flags; *f; f++)
        if (*f == 'e') ecount++;
    if (ecount) {
        m->flags |= NF_REGEX_E;
        Node *code = parse_snippet(P, t->s2, t->s2len, line);
        if (ecount > 1) {
            Node *ev = mk(N_EVAL_STR, line);
            ev->a = code;
            code = ev;
        }
        m->c = code;
    } else if (sq)
        m->c = single_quoted(t->s2, t->s2len, '\'', line);
    else
        m->c = parse_interp(P, t->s2, t->s2len, IM_DQ, line);
    return m;
}

// expands tr/// lists: a-z ranges and escapes
static char *tr_expand(const char *s, size_t n, size_t *outlen) {
    Buf raw = {0};
    for (size_t i = 0; i < n;) {
        if (s[i] == '\\' && i + 1 < n) {
            i++;
            if (s[i] == '-') {
                buf_addc(&raw, '\\'); // a literal dash, marked
                buf_addc(&raw, '-');
                i++;
            } else
                dq_escape(s, n, &i, &raw);
        } else
            buf_addc(&raw, s[i++]);
    }
    Buf b = {0};
    for (size_t i = 0; i < raw.len; i++) {
        if (raw.p[i] == '\\' && i + 1 < raw.len && raw.p[i + 1] == '-') {
            buf_addc(&b, '-');
            i++;
            continue;
        }
        if (i + 2 < raw.len && raw.p[i + 1] == '-') {
            unsigned char a = raw.p[i], z = raw.p[i + 2];
            for (unsigned c = a; c <= z; c++) buf_addc(&b, (char)c);
            i += 2;
            continue;
        }
        buf_addc(&b, raw.p[i]);
    }
    free(raw.p);
    *outlen = b.len;
    return b.p ? b.p : xstrdup("");
}

static Node *make_trans(Tok *t, int line) {
    Node *m = mk(N_TRANS, line);
    size_t l1, l2;
    char *from = tr_expand(t->s, t->slen, &l1);
    char *to = tr_expand(t->s2, t->s2len, &l2);
    m->b = mk_str(from, l1, line);
    m->c = mk_str(to, l2, line);
    free(from);
    free(to);
    m->s = xstrdup(t->flags);
    return m;
}

// --- expressions -------------------------------------------------------------

static Node *mk_dollar_underscore(int line) { return mk_var(N_SVAR, "_", line); }

// ( LIST ) after a function name, or a list operator's arguments up to the
// next low-precedence operator
static void parse_call_args(Parser *P, Node *call, bool *had_parens) {
    Tok *t = peek_term(P);
    if (is_op(t, "(")) {
        skip(P);
        if (had_parens) *had_parens = true;
        if (!accept(P, ")")) {
            Node *e = parse_expr(P);
            expect(P, ")");
            if (e->t == N_LIST && !(e->flags & NF_PAREN && 0)) {
                for (int i = 0; i < e->nk; i++) add_kid(call, e->k[i]);
            } else
                add_kid(call, e);
        }
        P->term = false;
        return;
    }
    if (had_parens) *had_parens = false;
    if (is_op(t, "{") && call->t == N_CALL && call->s) {
        GV *g = sub_gv(P, call->s, false);
        if (g && (g->block_proto || (g->cv && g->cv->block_proto))) {
            // first { ... } @list: the block is an anonymous sub
            int line = t->line;
            Node *body = parse_block(P);
            Node *s = mk(N_ANONSUB, line);
            s->a = body;
            s->x = (void *)P->pkg;
            add_kid(call, s);
            P->term = true;
            accept(P, ",");
            P->term = true;
            if (!starts_term(P)) return;
        }
    }
    if (!starts_term(P)) return;
    Node *e = parse_comma(P);
    if (e->t == N_LIST && !(e->flags & NF_PAREN)) {
        for (int i = 0; i < e->nk; i++) add_kid(call, e->k[i]);
    } else
        add_kid(call, e);
}

// the operand of a named unary operator: (EXPR), a term, or nothing
static Node *parse_unary_arg(Parser *P) {
    {
        // shift // 'default': an operator, not an empty pattern
        size_t q = P->have ? P->save_pos : P->L.pos;
        while (q < P->L.len && (P->L.src[q] == ' ' || P->L.src[q] == '\t')) q++;
        if (q + 1 < P->L.len && P->L.src[q] == '/' && P->L.src[q + 1] == '/') {
            P->term = false;
            return NULL;
        }
    }
    Tok *t = peek_term(P);
    if (is_op(t, "(")) {
        skip(P);
        if (accept(P, ")")) {
            P->term = false;
            return NULL;
        }
        Node *e = parse_expr(P);
        expect(P, ")");
        P->term = false;
        return e;
    }
    if (is_op(t, "{") ) return NULL;
    if (!starts_term(P)) return NULL;
    if (t->t == T_OP && (is_op(t, "-") || is_op(t, "<"))) {
        // `shift - 1` is rare; `rand -5` rarer still. Treat as a term.
    }
    return parse_shift(P);
}

static Node *bareword_fh(Parser *P, Tok *t) {
    Node *f = mk(N_FH, t->line);
    f->s = xstrdup(t->s);
    (void)P;
    return f;
}

static bool is_fh_name(const char *s) {
    return !strcmp(s, "STDIN") || !strcmp(s, "STDOUT") || !strcmp(s, "STDERR") || !strcmp(s, "ARGV") ||
           !strcmp(s, "DATA") || !strcmp(s, "ARGVOUT");
}

static bool all_upper(const char *s) {
    bool any = false;
    for (; *s; s++) {
        if (islower((unsigned char)*s)) return false;
        if (isupper((unsigned char)*s)) any = true;
    }
    return any;
}

// the first argument of open/close/eof/binmode/opendir/...: a bareword is a handle
static Node *parse_fh_arg(Parser *P) {
    Tok *t = peek_term(P);
    if (t->t == T_IDENT && !known_sub(P, t->s) && !find_builtin(t->s) && t->nextc != '(' && !t->fatcomma &&
        strcmp(t->s, "my") && strcmp(t->s, "our") && strcmp(t->s, "local") && strcmp(t->s, "state") &&
        strcmp(t->s, "do") && strcmp(t->s, "__PACKAGE__") && !(t->nextc == ':' && P->L.pos + 1 < P->L.len && P->L.src[P->L.pos + 1] == ':')) {
        Tok w = take(P);
        Node *f = bareword_fh(P, &w);
        tok_free(&w);
        return f;
    }
    if (t->t == T_GLOBVAR) {
        Tok w = take(P);
        Node *f = mk(N_FH, w.line);
        f->s = xstrdup(w.s);
        tok_free(&w);
        return f;
    }
    return parse_assign(P);
}

static Node *parse_builtin_fh_list(Parser *P, int id, int line) {
    // open(FH, ...), close FH, eof(FH), binmode STDOUT, ':utf8'
    Node *f = mk_func(id, line);
    Tok *t = peek_term(P);
    bool parens = false;
    if (is_op(t, "(")) {
        skip(P);
        parens = true;
        if (accept(P, ")")) {
            P->term = false;
            return f;
        }
    } else if (!starts_term(P))
        return f;
    add_kid(f, parse_fh_arg(P));
    while (accept(P, ",") || accept(P, "=>")) {
        if (parens && is_op(peek_term(P), ")")) break;
        if (!parens && !starts_term(P)) break;
        add_kid(f, parse_assign(P));
    }
    if (parens) {
        expect(P, ")");
        P->term = false;
    }
    return f;
}

// print/printf/say [FILEHANDLE] LIST
static Node *parse_print(Parser *P, int id, int line) {
    Node *n = mk(N_PRINT, line);
    n->op = id;
    Tok *t = peek_term(P);
    bool parens = false;
    if (is_op(t, "(")) {
        skip(P);
        parens = true;
        t = peek_term(P);
    }
    // the file handle
    if (is_op(t, "{")) {
        skip(P);
        n->a = parse_expr(P);
        expect(P, "}");
        P->term = true;
        n->flags |= NF_FH_BLOCK;
    } else if (t->t == T_IDENT && (is_fh_name(t->s) || (all_upper(t->s) && !known_sub(P, t->s))) && t->nextc != '(' &&
               t->nextc != ',' && !t->fatcomma && !(t->nextc == '-' && P->L.src[P->L.pos + 1] == '>')) {
        Tok w = take(P);
        n->a = bareword_fh(P, &w);
        tok_free(&w);
        P->term = true;
    } else if (t->t == T_SVAR && t->nextc && (t->nextc == '"' || t->nextc == '\'' || t->nextc == '$' || t->nextc == '@' ||
                                               isalnum((unsigned char)t->nextc) || t->nextc == '<' || t->nextc == '\\')) {
        // print $fh "..."; but not print $x eq ...
        size_t at;
        next_nonblank(&P->L, P->L.pos, &at);
        bool opword = false;
        if (isalpha((unsigned char)t->nextc)) {
            size_t e = at;
            while (e < P->L.len && is_word(P->L.src[e])) e++;
            char w[16] = {0};
            if (e - at < sizeof w) {
                memcpy(w, P->L.src + at, e - at);
                opword = is_op_word(w);
            }
        }
        if (t->nextc == '<' && !(at + 1 < P->L.len && P->L.src[at + 1] == '<')) opword = true;
        if (!opword) {
            Tok w = take(P);
            n->a = mk_var(N_SVAR, w.s, w.line);
            tok_free(&w);
            P->term = true;
        }
    }
    Node *args = mk_list(line);
    if (parens) {
        if (!is_op(peek_term(P), ")")) {
            Node *e = parse_expr(P);
            if (e->t == N_LIST && !(e->flags & NF_PAREN))
                for (int i = 0; i < e->nk; i++) add_kid(args, e->k[i]);
            else
                add_kid(args, e);
        }
        expect(P, ")");
        P->term = false;
    } else if (starts_term(P)) {
        Node *e = parse_comma(P);
        if (e->t == N_LIST && !(e->flags & NF_PAREN))
            for (int i = 0; i < e->nk; i++) add_kid(args, e->k[i]);
        else
            add_kid(args, e);
    }
    if (args->nk == 0 && id != BI_PRINTF) add_kid(args, mk_dollar_underscore(line));
    n->b = args;
    return n;
}

// sort/map/grep: BLOCK LIST, EXPR, LIST (map/grep), or SUBNAME LIST (sort)
static Node *parse_listfn(Parser *P, int t, int line) {
    Node *n = mk(t, line);
    bool parens = false;
    Tok *k = peek_term(P);
    if (is_op(k, "(")) {
        skip(P);
        parens = true;
        k = peek_term(P);
    }
    if (is_op(k, "{")) {
        skip(P);
        // the block (map { ... } LIST)
        Node *blk = mk(N_BLOCK, line);
        P->term = true;
        while (!is_op(peek_term(P), "}")) {
            if (peek(P)->t == T_EOF) syntax_error(P, "missing }");
            Node *s = parse_statement(P);
            if (s) add_kid(blk, s);
        }
        skip(P);
        P->term = true;
        n->a = blk;
        n->flags |= NF_BLOCK;
        accept(P, ",");
    } else if (t == N_SORT && (k->t == T_SVAR || (k->t == T_IDENT && !find_builtin(k->s) && !is_op_word(k->s) &&
                                                   k->nextc != '(' && k->nextc != ',' && (known_sub(P, k->s) || k->nextc == '@' || k->nextc == '$')))) {
        // sort subname LIST, sort $subref LIST
        bool is_var = k->t == T_SVAR;
        char nc = k->nextc;
        if (!is_var || nc == '@' || nc == '(' || nc == '$') {
            Tok w = take(P);
            if (is_var)
                n->a = mk_var(N_SVAR, w.s, w.line);
            else {
                n->a = mk(N_FUNCVAR, w.line);
                n->a->s = xstrdup(w.s);
            }
            tok_free(&w);
            P->term = true;
        }
    } else if (t != N_SORT) {
        n->a = parse_assign(P);
        if (!accept(P, ",")) expect(P, "=>");
    }
    Node *list = mk_list(line);
    if (parens) {
        if (!is_op(peek_term(P), ")")) {
            Node *e = parse_expr(P);
            if (e->t == N_LIST && !(e->flags & NF_PAREN))
                for (int i = 0; i < e->nk; i++) add_kid(list, e->k[i]);
            else
                add_kid(list, e);
        }
        expect(P, ")");
        P->term = false;
    } else if (starts_term(P)) {
        Node *e = parse_comma(P);
        if (e->t == N_LIST && !(e->flags & NF_PAREN))
            for (int i = 0; i < e->nk; i++) add_kid(list, e->k[i]);
        else
            add_kid(list, e);
    }
    n->b = list;
    return n;
}

// my $x, my ($x, @y), our, local, state
static Node *parse_decl_var(Parser *P) {
    Tok *t = peek_term(P);
    if (t->t == T_SVAR || t->t == T_AVAR || t->t == T_HVAR) {
        Tok w = take(P);
        Node *v = mk_var(w.t == T_SVAR ? N_SVAR : w.t == T_AVAR ? N_AVAR : N_HVAR, w.s, w.line);
        tok_free(&w);
        return v;
    }
    if (t->t == T_IDENT && !strcmp(t->s, "undef")) {
        skip(P);
        return mk(N_UNDEF, t->line);
    }
    syntax_error(P, "expected a variable");
    return NULL;
}

static Node *parse_my(Parser *P, int kind, int line) {
    Node *n = mk(N_MY, line);
    n->flags = kind;
    Tok *t = peek_term(P);
    if (t->t == T_IDENT && t->nextc && (t->nextc == '$' || t->nextc == '@' || t->nextc == '%' || t->nextc == '(')) {
        skip(P); // my Dog $spot: the class is ignored
        t = peek_term(P);
    }
    if (is_op(t, "(")) {
        skip(P);
        n->flags |= NF_PAREN << 8;
        while (!is_op(peek_term(P), ")")) {
            add_kid(n, parse_decl_var(P));
            if (!accept(P, ",")) break;
        }
        expect(P, ")");
    } else
        add_kid(n, parse_decl_var(P));
    P->term = false;
    return n;
}

// a block in braces as an expression: ${ ... }, @{ ... }
static Node *parse_brace_expr(Parser *P) {
    expect(P, "{");
    P->term = true;
    // ${ \ ... } or ${ $x } - parse statements, the value is the last one
    Node *e = parse_expr(P);
    accept(P, ";");
    expect(P, "}");
    P->term = false;
    return e;
}

// after a sigil cast ($ @ % & $#): { EXPR } or a scalar variable (or another cast)
static Node *parse_cast_target(Parser *P) {
    Tok *t = peek_term(P);
    if (is_op(t, "{")) return parse_brace_expr(P);
    if (t->t == T_SVAR) {
        Tok w = take(P);
        Node *v = mk_var(N_SVAR, w.s, w.line);
        tok_free(&w);
        return v;
    }
    if (t->t == T_CAST && t->op[0] == '$') {
        Tok w = take(P);
        tok_free(&w);
        Node *d = mk(N_DEREF_SV, w.line);
        d->a = parse_cast_target(P);
        return d;
    }
    syntax_error(P, "expected a reference");
    return NULL;
}

static Node *parse_subscript_key(Parser *P) {
    // inside { }: a bareword (or -bareword) is a string
    Tok *t = peek_term(P);
    if (t->t == T_IDENT && t->nextc == '}') {
        Tok w = take(P);
        Node *s = mk_str(w.s, w.slen, w.line);
        tok_free(&w);
        return s;
    }
    if (is_op(t, "-")) {
        size_t at;
        char c = next_nonblank(&P->L, P->L.pos, &at);
        if (is_word_start(c)) {
            size_t e = at;
            while (e < P->L.len && is_word(P->L.src[e])) e++;
            char nc = next_nonblank(&P->L, e, NULL);
            if (nc == '}') {
                skip(P);
                Tok w = take(P);
                Buf b = {0};
                buf_addc(&b, '-');
                buf_add(&b, w.s, w.slen);
                Node *s = mk_str(b.p, b.len, w.line);
                free(b.p);
                tok_free(&w);
                return s;
            }
        }
    }
    return parse_expr(P);
}

// element and slice access after a variable: $x[..] $x{..} @x[..] @x{..}
static Node *parse_subscripts(Parser *P, Node *base) {
    return parse_postfix_ops(P, base, false);
}

static Node *elem_of(Node *agg, Node *idx, int line) {
    Node *e = mk(N_ELEM, line);
    e->a = agg;
    e->b = idx;
    return e;
}

static Node *helem_of(Node *agg, Node *key, int line) {
    Node *e = mk(N_HELEM, line);
    e->a = agg;
    e->b = key;
    return e;
}

static Node *deref(int t, Node *ref, int line) {
    Node *d = mk(t, line);
    d->a = ref;
    return d;
}

// -> chains and implicit arrows between subscripts
static Node *parse_postfix_ops(Parser *P, Node *n, bool subscripts_only) {
    for (;;) {
        Tok *t = peek_op(P);
        bool is_sub_node = n->t == N_ELEM || n->t == N_HELEM || (n->t == N_DEREF_CALL) || (n->t == N_CALL && (n->flags & NF_PAREN)) || n->t == N_METHOD;
        if (is_op(t, "->")) {
            skip(P);
            {
                // postfix dereference ->@* ->%* ->$* ->&* ->$#*, read from the source
                const char *src = P->L.src;
                size_t q = P->L.pos;
                if (!P->have && q + 1 < P->L.len && strchr("@%$&", src[q])) {
                    bool arylen = src[q] == '$' && src[q + 1] == '#';
                    size_t st = q + (arylen ? 2 : 1);
                    if (st < P->L.len && src[st] == '*') {
                        char sig = src[q];
                        P->L.pos = st + 1;
                        P->term = false;
                        if (arylen) {
                            Node *a = mk(N_ARYLEN, t->line);
                            a->a = n;
                            n = a;
                        } else if (sig == '&') {
                            Node *c = mk(N_DEREF_CALL, t->line);
                            c->a = n;
                            c->flags |= NF_AMP;
                            n = c;
                        } else
                            n = deref(sig == '@' ? N_DEREF_AV : sig == '%' ? N_DEREF_HV : N_DEREF_SV, n, t->line);
                        continue;
                    }
                }
            }
            Tok *u = peek_term(P);
            if (is_op(u, "[")) {
                skip(P);
                Node *i = parse_expr(P);
                expect(P, "]");
                P->term = false;
                n = elem_of(deref(N_DEREF_AV, n, t->line), i, t->line);
            } else if (is_op(u, "{")) {
                skip(P);
                Node *k = parse_subscript_key(P);
                expect(P, "}");
                P->term = false;
                n = helem_of(deref(N_DEREF_HV, n, t->line), k, t->line);
            } else if (is_op(u, "(")) {
                Node *c = mk(N_DEREF_CALL, t->line);
                c->a = n;
                parse_call_args(P, c, NULL);
                n = c;
            } else if (u->t == T_CAST && u->op[0] == '$' && u->op[1] != '#') {
                // $obj->${\ 'name'} or $obj->$$ref: a method named by an expression
                int line = u->line;
                Tok w = take(P);
                tok_free(&w);
                Node *m = mk(N_METHOD, line);
                m->a = n;
                Node *d = mk(N_DEREF_SV, line);
                d->a = parse_cast_target(P);
                m->b = d;
                P->term = false;
                if (is_op(peek_op(P), "(")) {
                    P->term = true;
                    parse_call_args(P, m, NULL);
                }
                n = m;
            } else if (u->t == T_CAST || u->t == T_AVAR || u->t == T_HVAR || (u->t == T_OP && (is_op(u, "@") || is_op(u, "%") || is_op(u, "$")))) {
                // postfix dereference: ->@* ->%* ->$* ->$#*
                Tok w = take(P);
                char sig = w.t == T_CAST ? w.op[0] : w.t == T_AVAR ? '@' : w.t == T_HVAR ? '%' : w.op[0];
                bool arylen = w.t == T_CAST && w.op[1] == '#';
                tok_free(&w);
                if (!arylen && peek(P)->t == T_OP && is_op(peek(P), "*")) skip(P);
                else if (arylen) {
                    if (is_op(peek(P), "*")) skip(P);
                }
                P->term = false;
                if (arylen) {
                    Node *a = mk(N_ARYLEN, t->line);
                    a->a = n;
                    n = a;
                } else
                    n = deref(sig == '@' ? N_DEREF_AV : sig == '%' ? N_DEREF_HV : N_DEREF_SV, n, t->line);
            } else if (u->t == T_IDENT || u->t == T_SVAR) {
                // a method call
                Tok w = take(P);
                Node *m = mk(N_METHOD, w.line);
                m->a = n;
                if (w.t == T_SVAR)
                    m->b = mk_var(N_SVAR, w.s, w.line);
                else {
                    m->s = xstrdup(w.s);
                    m->slen = w.slen;
                }
                tok_free(&w);
                P->term = false;
                Tok *v = peek_op(P);
                if (is_op(v, "(")) {
                    P->term = true;
                    parse_call_args(P, m, NULL);
                }
                n = m;
            } else
                syntax_error(P, "after ->");
            continue;
        }
        if ((is_sub_node || subscripts_only) && is_op(t, "[") && !t->space_before) {
            skip(P);
            Node *i = parse_expr(P);
            expect(P, "]");
            P->term = false;
            n = elem_of(deref(N_DEREF_AV, n, t->line), i, t->line);
            continue;
        }
        if ((is_sub_node || subscripts_only) && is_op(t, "{") && !t->space_before) {
            skip(P);
            Node *k = parse_subscript_key(P);
            expect(P, "}");
            P->term = false;
            n = helem_of(deref(N_DEREF_HV, n, t->line), k, t->line);
            continue;
        }
        if ((n->t == N_DEREF_CALL || (n->t == N_ELEM || n->t == N_HELEM)) && is_op(t, "(") && !t->space_before) {
            Node *c = mk(N_DEREF_CALL, t->line);
            c->a = n;
            P->term = true;
            parse_call_args(P, c, NULL);
            n = c;
            continue;
        }
        break;
    }
    return n;
}

// a sub's signature: ($x, $y = 5, @rest) -> my ($x, $y, @rest) = @_; $y = 5 if @_ < 2;
static Node *parse_signature(Parser *P, int line) {
    Node *blk = mk(N_BLOCK, line);
    Node *my = mk(N_MY, line);
    my->flags = MY_MY | (NF_PAREN << 8);
    Node *defaults = mk(N_BLOCK, line);
    int idx = 0;
    while (!is_op(peek_term(P), ")")) {
        Tok *t = peek_term(P);
        Node *v;
        if (t->t == T_SVAR || t->t == T_AVAR || t->t == T_HVAR) {
            Tok w = take(P);
            v = mk_var(w.t == T_SVAR ? N_SVAR : w.t == T_AVAR ? N_AVAR : N_HVAR, w.s, w.line);
            tok_free(&w);
        } else if (t->t == T_OP && (is_op(t, "$") || is_op(t, "@") || is_op(t, "%"))) {
            skip(P); // an unnamed placeholder
            v = mk(N_UNDEF, line);
        } else {
            syntax_error(P, "in signature");
            return NULL;
        }
        add_kid(my, v);
        if (accept(P, "=") || accept(P, "//=") || accept(P, "||=")) {
            Node *def = parse_assign(P);
            // $v = def if @_ <= idx
            Node *cond = mk_bin(OPB_NUM_LE, mk(N_ARGS, line), mk_num(idx, line), line);
            Node *as = mk(N_ASSIGN, line);
            as->a = mk_var(N_SVAR, v->s, line);
            as->b = def;
            Node *iff = mk(N_IF, line);
            iff->a = cond;
            iff->b = as;
            add_kid(defaults, iff);
        }
        idx++;
        if (!accept(P, ",")) break;
    }
    expect(P, ")");
    Node *as = mk(N_ASSIGN, line);
    as->a = my;
    as->b = mk(N_ARGS, line);
    Node *st = mk(N_EXPR, line);
    st->a = as;
    add_kid(blk, st);
    for (int i = 0; i < defaults->nk; i++) add_kid(blk, defaults->k[i]);
    return blk;
}

// sub NAME? (prototype or signature)? BLOCK
static Node *parse_sub_body(Parser *P, const char *name, int line) {
    Node *sig = NULL;
    Tok *t = peek_term(P);
    if (is_op(t, "(")) {
        // a prototype ($$;@) or a signature ($x, $y)
        size_t p = P->L.pos;
        bool proto = true;
        for (size_t i = p; i < P->L.len && P->L.src[i] != ')'; i++)
            if (is_word(P->L.src[i])) proto = false;
        size_t q = p;
        while (q < P->L.len && isspace((unsigned char)P->L.src[q])) q++;
        if (proto && name && q < P->L.len && P->L.src[q] == '&') sub_gv(P, name, true)->block_proto = true;
        skip(P);
        if (proto) {
            while (!is_op(peek_term(P), ")")) skip(P);
            skip(P);
        } else
            sig = parse_signature(P, line);
    }
    // attributes  :lvalue etc.
    while (is_op(peek_term(P), ":")) {
        skip(P);
        if (peek(P)->t == T_IDENT) skip(P);
    }
    if (!is_op(peek_term(P), "{")) {
        if (name && is_op(peek(P), ";")) return NULL; // a forward declaration
        syntax_error(P, "expected a block");
    }
    Node *body = parse_block(P);
    if (sig) {
        Node *all = mk(N_BLOCK, line);
        for (int i = 0; i < sig->nk; i++) add_kid(all, sig->k[i]);
        for (int i = 0; i < body->nk; i++) add_kid(all, body->k[i]);
        body = all;
    }
    Node *s = mk(name ? N_SUBDEF : N_ANONSUB, line);
    s->a = body;
    if (name) {
        s->s = xstrdup(name);
    }
    s->x = (void *)P->pkg;
    return s;
}

static Node *parse_primary(Parser *P) {
    Tok *t = peek_term(P);
    int line = t->line;
    switch (t->t) {
    case T_NUM: {
        Tok w = take(P);
        Node *n = mk(N_NUM, line);
        n->n = w.n;
        if (w.isint) {
            n->i = w.i;
            n->flags = 1;
        }
        return n;
    }
    case T_STR: {
        Tok w = take(P);
        Node *n = single_quoted(w.s, w.slen, w.delim, line);
        tok_free(&w);
        return n;
    }
    case T_ISTR: {
        Tok w = take(P);
        Node *n = parse_interp(P, w.s, w.slen, IM_DQ, line);
        tok_free(&w);
        P->term = false;
        return n;
    }
    case T_BACKTICK: {
        Tok w = take(P);
        Node *n = mk(N_BACKTICK, line);
        n->a = w.delim == '\'' ? single_quoted(w.s, w.slen, '\'', line) : parse_interp(P, w.s, w.slen, IM_DQ, line);
        tok_free(&w);
        P->term = false;
        return n;
    }
    case T_QW: {
        Tok w = take(P);
        Node *l = mk_list(line);
        size_t i = 0;
        while (i < w.slen) {
            while (i < w.slen && isspace((unsigned char)w.s[i])) i++;
            size_t s = i;
            while (i < w.slen && !isspace((unsigned char)w.s[i])) i++;
            if (i > s) add_kid(l, single_quoted(w.s + s, i - s, w.delim, line));
        }
        tok_free(&w);
        P->term = false;
        // qw(a b c)[1]
        return l;
    }
    case T_MATCH: {
        Tok w = take(P);
        Node *m = make_match(P, &w, line);
        tok_free(&w);
        P->term = false;
        return m;
    }
    case T_QR: {
        Tok w = take(P);
        Node *m = make_match(P, &w, line);
        m->flags |= 1 << 20; // qr
        tok_free(&w);
        P->term = false;
        return m;
    }
    case T_SUBST: {
        Tok w = take(P);
        Node *m = make_subst(P, &w, line);
        tok_free(&w);
        P->term = false;
        return m;
    }
    case T_TRANS: {
        Tok w = take(P);
        Node *m = make_trans(&w, line);
        tok_free(&w);
        P->term = false;
        return m;
    }
    case T_READLINE: {
        Tok w = take(P);
        P->term = false;
        Node *r = mk(N_READLINE, line);
        if (w.slen == 0) {
            r->s = xstrdup("ARGV");
        } else if (w.s[0] == '$' && w.slen > 1) {
            bool simple = true;
            for (size_t i = 1; i < w.slen; i++)
                if (!is_word(w.s[i])) simple = false;
            if (simple) {
                r->a = mk_var(N_SVAR, w.s + 1, line);
            } else {
                r->t = N_GLOBPAT;
                r->a = parse_interp(P, w.s, w.slen, IM_DQ, line);
            }
        } else {
            bool simple = true;
            for (size_t i = 0; i < w.slen; i++)
                if (!is_word(w.s[i]) && w.s[i] != ':') simple = false;
            if (simple)
                r->s = xstrdup(w.s);
            else {
                r->t = N_GLOBPAT;
                r->a = parse_interp(P, w.s, w.slen, IM_DQ, line);
            }
        }
        tok_free(&w);
        return r;
    }
    case T_SVAR: {
        Tok w = take(P);
        Node *v = mk_var(N_SVAR, w.s, line);
        tok_free(&w);
        Tok *u = peek_op(P);
        if (is_op(u, "[") ) {
            skip(P);
            Node *i = parse_expr(P);
            expect(P, "]");
            P->term = false;
            v->t = v->s && !strcmp(v->s, "_") ? N_ARGS : N_AVAR;
            return parse_postfix_ops(P, elem_of(v, i, line), true);
        }
        if (is_op(u, "{") ) {
            skip(P);
            Node *k = parse_subscript_key(P);
            expect(P, "}");
            P->term = false;
            v->t = N_HVAR;
            return parse_postfix_ops(P, helem_of(v, k, line), true);
        }
        return v;
    }
    case T_AVAR: {
        Tok w = take(P);
        Node *v = mk_var(w.s[0] == '_' && w.slen == 1 ? N_ARGS : N_AVAR, w.s, line);
        tok_free(&w);
        Tok *u = peek_op(P);
        if (is_op(u, "[")) { // a slice
            skip(P);
            Node *i = is_op(peek_term(P), "]") ? mk_list(line) : parse_expr(P);
            expect(P, "]");
            P->term = false;
            Node *s = mk(N_SLICE, line);
            s->a = v;
            s->b = i;
            return s;
        }
        if (is_op(u, "{")) {
            skip(P);
            Node *k = parse_subscript_key(P);
            expect(P, "}");
            P->term = false;
            v->t = N_HVAR;
            Node *s = mk(N_HSLICE, line);
            s->a = v;
            s->b = k;
            return s;
        }
        return v;
    }
    case T_HVAR: {
        Tok w = take(P);
        Node *v = mk_var(N_HVAR, w.s, line);
        tok_free(&w);
        Tok *u = peek_op(P);
        if (is_op(u, "{") && !u->space_before) {
            skip(P);
            Node *k = parse_subscript_key(P);
            expect(P, "}");
            P->term = false;
            Node *s = mk(N_KVSLICE, line);
            s->a = v;
            s->b = k;
            return s;
        }
        return v;
    }
    case T_ARYLEN: {
        Tok w = take(P);
        Node *v = mk(N_ARYLEN, line);
        v->a = mk_var(w.s[0] == '_' && w.slen == 1 ? N_ARGS : N_AVAR, w.s, line);
        tok_free(&w);
        return v;
    }
    case T_FVAR: {
        Tok w = take(P);
        Node *f = mk(N_FUNCVAR, line);
        f->s = xstrdup(w.s);
        tok_free(&w);
        Tok *u = peek_op(P);
        if (is_op(u, "(")) {
            Node *c = mk(N_CALL, line);
            c->s = f->s;
            c->flags |= NF_AMP | NF_PAREN;
            P->term = true;
            parse_call_args(P, c, NULL);
            return c;
        }
        return f;
    }
    case T_GLOBVAR: {
        Tok w = take(P);
        Node *g = mk(N_FH, line);
        g->s = xstrdup(w.s);
        g->flags = 1; // *NAME
        tok_free(&w);
        return g;
    }
    case T_CAST: {
        Tok w = take(P);
        char sig = w.op[0];
        bool arylen = w.op[1] == '#';
        tok_free(&w);
        Node *ref = parse_cast_target(P);
        if (arylen) {
            Node *a = mk(N_ARYLEN, line);
            a->a = deref(N_DEREF_AV, ref, line);
            return a;
        }
        Tok *u = peek_op(P);
        if (sig == '$') {
            if (is_op(u, "[")) {
                skip(P);
                Node *i = parse_expr(P);
                expect(P, "]");
                P->term = false;
                return parse_postfix_ops(P, elem_of(deref(N_DEREF_AV, ref, line), i, line), true);
            }
            if (is_op(u, "{")) {
                skip(P);
                Node *k = parse_subscript_key(P);
                expect(P, "}");
                P->term = false;
                return parse_postfix_ops(P, helem_of(deref(N_DEREF_HV, ref, line), k, line), true);
            }
            return deref(N_DEREF_SV, ref, line);
        }
        if (sig == '@') {
            if (is_op(u, "[")) {
                skip(P);
                Node *i = parse_expr(P);
                expect(P, "]");
                P->term = false;
                Node *s = mk(N_SLICE, line);
                s->a = deref(N_DEREF_AV, ref, line);
                s->b = i;
                return s;
            }
            if (is_op(u, "{")) {
                skip(P);
                Node *k = parse_subscript_key(P);
                expect(P, "}");
                P->term = false;
                Node *s = mk(N_HSLICE, line);
                s->a = deref(N_DEREF_HV, ref, line);
                s->b = k;
                return s;
            }
            return deref(N_DEREF_AV, ref, line);
        }
        if (sig == '%') return deref(N_DEREF_HV, ref, line);
        if (sig == '&') {
            Node *c = mk(N_DEREF_CALL, line);
            c->a = ref;
            if (is_op(u, "(")) {
                P->term = true;
                parse_call_args(P, c, NULL);
            } else
                c->flags |= NF_NOARGS;
            return c;
        }
        if (sig == '*') {
            Node *g = mk(N_GLOBREF, line);
            g->a = ref;
            return g;
        }
        syntax_error(P, NULL);
        return NULL;
    }
    case T_OP:
        break;
    case T_EOF:
        syntax_error(P, "unexpected end of file");
        return NULL;
    case T_IDENT:
        goto ident;
    default:
        syntax_error(P, NULL);
    }

    // operators that start a term
    if (is_op(t, "(")) {
        skip(P);
        Node *l;
        if (is_op(peek_term(P), ")")) {
            l = mk_list(line);
        } else {
            Node *e = parse_expr(P);
            if (e->t == N_LIST && !(e->flags & NF_PAREN)) {
                e->flags |= NF_PAREN;
                l = e;
            } else {
                l = mk_list(line);
                add_kid(l, e);
            }
        }
        expect(P, ")");
        P->term = false;
        // a list slice: (LIST)[...]
        Tok *u = peek_op(P);
        if (is_op(u, "[")) {
            skip(P);
            Node *i = parse_expr(P);
            expect(P, "]");
            P->term = false;
            Node *s = mk(N_SLICE, line);
            s->a = l;
            s->b = i;
            s->flags |= NF_PAREN; // slice of a list
            return s;
        }
        return l;
    }
    if (is_op(t, "[")) {
        skip(P);
        Node *a = mk(N_ANONARRAY, line);
        if (!is_op(peek_term(P), "]")) a->a = parse_expr(P);
        expect(P, "]");
        P->term = false;
        return a;
    }
    if (is_op(t, "{")) {
        skip(P);
        Node *h = mk(N_ANONHASH, line);
        if (!is_op(peek_term(P), "}")) h->a = parse_expr(P);
        expect(P, "}");
        P->term = false;
        return h;
    }
    if (t->op[2] == 'X') { // -e $file
        char test = t->op[1];
        skip(P);
        Node *f = mk(N_FILETEST, line);
        f->op = test;
        Tok *u = peek_term(P);
        if (u->t == T_IDENT && (is_fh_name(u->s) || !strcmp(u->s, "_"))) {
            Tok w = take(P);
            f->a = bareword_fh(P, &w);
            tok_free(&w);
        } else {
            f->a = parse_unary_arg(P);
            if (!f->a) f->a = mk_dollar_underscore(line);
        }
        return f;
    }
    if (is_op(t, "<")) { // <$fh> that the lexer saw as an operator
        syntax_error(P, NULL);
    }
    syntax_error(P, NULL);
    return NULL;

ident:;
    Tok w = take(P);
    char *name = w.s;
    if (w.fatcomma) {
        P->term = false;
        Node *s = mk_str(name, w.slen, line);
        free(name);
        return s;
    }
    // Foo:: is the class name Foo
    if (w.slen > 2 && name[w.slen - 1] == ':' && name[w.slen - 2] == ':') {
        Node *s = mk_str(name, w.slen - 2, line);
        s->flags |= NF_CLASS;
        free(name);
        P->term = false;
        return s;
    }
    Tok *nx = peek_op(P);
    // Class->method
    if (is_op(nx, "->") && !known_sub(P, name) && !find_builtin(name)) {
        Node *s = mk_str(name, w.slen, line);
        s->flags |= NF_CLASS;
        free(name);
        return s;
    }
    P->term = true;
    // keywords
    if (!strcmp(name, "my") || !strcmp(name, "our") || !strcmp(name, "state")) {
        int k = name[0] == 'm' ? MY_MY : name[0] == 'o' ? MY_OUR : MY_STATE;
        free(name);
        return parse_my(P, k, line);
    }
    if (!strcmp(name, "local")) {
        free(name);
        Node *l = mk(N_LOCAL, line);
        l->a = parse_unary(P);
        return l;
    }
    if (!strcmp(name, "sub")) {
        free(name);
        Node *s = parse_sub_body(P, NULL, line);
        P->term = false;
        return s;
    }
    if (!strcmp(name, "do")) {
        free(name);
        if (is_op(peek_term(P), "{")) {
            Node *d = mk(N_DO_BLOCK, line);
            d->a = parse_block(P);
            P->term = false;
            return d;
        }
        Node *d = mk(N_DO_FILE, line);
        d->a = parse_unary_arg(P);
        return d;
    }
    if (!strcmp(name, "eval")) {
        free(name);
        if (is_op(peek_term(P), "{")) {
            Node *d = mk(N_EVAL_BLOCK, line);
            d->a = parse_block(P);
            P->term = false;
            return d;
        }
        Node *d = mk(N_EVAL_STR, line);
        d->a = parse_unary_arg(P);
        if (!d->a) d->a = mk_dollar_underscore(line);
        return d;
    }
    if (!strcmp(name, "__PACKAGE__")) {
        free(name);
        P->term = false;
        Node *s = mk_str(P->pkg, strlen(P->pkg), line);
        s->flags |= NF_CLASS;
        return s;
    }
    if (!strcmp(name, "__FILE__")) {
        free(name);
        P->term = false;
        return mk_str(P->file, strlen(P->file), line);
    }
    if (!strcmp(name, "__LINE__")) {
        free(name);
        P->term = false;
        return mk_num(line, line);
    }
    if (!strcmp(name, "__SUB__")) {
        free(name);
        P->term = false;
        return mk_func(BI_CALLER, line); // not supported: caller
    }
    if (!strcmp(name, "wantarray")) {
        free(name);
        if (accept(P, "(")) expect(P, ")");
        P->term = false;
        return mk(N_WANTARRAY, line);
    }
    if (!strcmp(name, "return")) {
        free(name);
        Node *r = mk(N_RETURN, line);
        r->a = NULL;
        if (starts_term(P)) {
            Node *e = parse_comma(P);
            r->a = e;
        }
        return r;
    }
    if (!strcmp(name, "last") || !strcmp(name, "next") || !strcmp(name, "redo")) {
        Node *r = mk(name[0] == 'l' ? N_LAST : name[0] == 'n' ? N_NEXT : N_REDO, line);
        free(name);
        Tok *u = peek_term(P);
        if (u->t == T_IDENT && !is_op_word(u->s)) {
            Tok lw = take(P);
            r->s = lw.s;
        }
        P->term = false;
        return r;
    }
    if (!strcmp(name, "goto")) {
        free(name);
        Tok *u = peek_term(P);
        if (u->t == T_FVAR) {
            Tok fw = take(P);
            Node *g = mk(N_GOTO_SUB, line);
            g->a = mk(N_FUNCVAR, line);
            g->a->s = fw.s;
            return g;
        }
        Node *g = mk(N_GOTO_SUB, line);
        g->a = parse_unary(P);
        return g;
    }
    if (!strcmp(name, "not")) {
        free(name);
        // handled by parse_lowor; here as a function: not(...)
        Node *n = mk(N_NOT, line);
        n->a = parse_unary_arg(P);
        if (!n->a) n->a = mk_list(line);
        return n;
    }
    if (!strcmp(name, "print") || !strcmp(name, "printf") || !strcmp(name, "say")) {
        int id = name[0] == 's' ? BI_SAY : name[5] == 'f' ? BI_PRINTF : BI_PRINT;
        free(name);
        return parse_print(P, id, line);
    }
    if (!strcmp(name, "sort") || !strcmp(name, "map") || !strcmp(name, "grep")) {
        int k = name[0] == 's' ? N_SORT : name[0] == 'm' ? N_MAP : N_GREP;
        free(name);
        return parse_listfn(P, k, line);
    }
    if (!strcmp(name, "undef")) {
        free(name);
        Node *u = mk(N_UNDEF, line);
        Tok *v = peek_term(P);
        if (is_op(v, "(")) {
            skip(P);
            if (!is_op(peek_term(P), ")")) u->a = parse_expr(P);
            expect(P, ")");
            P->term = false;
        } else if (v->t == T_SVAR || v->t == T_AVAR || v->t == T_HVAR || v->t == T_CAST || v->t == T_FVAR) {
            u->a = parse_unary(P);
        }
        return u;
    }
    if (!strcmp(name, "qw")) {
        // qw without a delimiter the lexer took: shouldn't happen
    }
    const struct Builtin *bi = find_builtin(name);
    bool user = known_sub(P, name);
    if (bi && !(user && 0)) {
        int id = bi->id;
        free(name);
        if (id == BI_OPEN || id == BI_CLOSE || id == BI_EOF || id == BI_BINMODE || id == BI_OPENDIR ||
            id == BI_READDIR || id == BI_CLOSEDIR || id == BI_REWINDDIR || id == BI_SEEK || id == BI_TELL ||
            id == BI_FILENO || id == BI_GETC || id == BI_READ || id == BI_SELECT || id == BI_TRUNCATE ||
            id == BI_SYSREAD || id == BI_SYSWRITE || id == BI_READLINE || (id == BI_STAT) || id == BI_LSTAT) {
            if (bi->kind == BK_UNARY || bi->kind == BK_UNARY_DEF) {
                Node *f = mk_func(id, line);
                Tok *u = peek_term(P);
                bool par = is_op(u, "(");
                if (par) skip(P);
                if (par ? !is_op(peek_term(P), ")") : starts_term(P)) add_kid(f, parse_fh_arg(P));
                if (par) {
                    expect(P, ")");
                    P->term = false;
                }
                if (f->nk == 0 && bi->kind == BK_UNARY_DEF) add_kid(f, mk_dollar_underscore(line));
                return f;
            }
            return parse_builtin_fh_list(P, id, line);
        }
        if (bi->kind == BK_NOARG) {
            if (is_op(peek_term(P), "(")) {
                skip(P);
                expect(P, ")");
            }
            P->term = false;
            return mk_func(id, line);
        }
        if (bi->kind == BK_UNARY || bi->kind == BK_UNARY_DEF) {
            Node *f = mk_func(id, line);
            Node *a = parse_unary_arg(P);
            if (a) {
                if (a->t == N_LIST && (id != BI_DEFINED) && a->nk > 0 && (id == BI_CHOMP || id == BI_CHOP || id == BI_UNDEF)) {
                    for (int i = 0; i < a->nk; i++) add_kid(f, a->k[i]);
                } else
                    add_kid(f, a);
            } else if (bi->kind == BK_UNARY_DEF)
                add_kid(f, mk_dollar_underscore(line));
            P->term = false;
            return f;
        }
        // list operators
        Node *f = mk_func(id, line);
        bool par = false;
        if (id == BI_SPLIT) {
            Tok *u = peek_term(P);
            par = is_op(u, "(");
            if (par) skip(P);
            if (!(par && is_op(peek_term(P), ")")) && (par || starts_term(P))) {
                Node *e = parse_expr(P);
                if (e->t == N_LIST && !(e->flags & NF_PAREN))
                    for (int i = 0; i < e->nk; i++) add_kid(f, e->k[i]);
                else
                    add_kid(f, e);
            }
            if (par) {
                expect(P, ")");
                P->term = false;
            }
            if (P->term) P->term = false;
            return f;
        }
        parse_call_args(P, f, &par);
        if (par) f->flags |= NF_PAREN;
        P->term = false;
        return f;
    }
    // a user sub, or a bareword
    if (user || is_op(peek_op(P), "(")) {
        Node *c = mk(N_CALL, line);
        c->s = name;
        P->term = true;
        bool par = false;
        // `foo;` and `foo $x` for declared subs; foo(...) always
        GV *g = sub_gv(P, name, false);
        if (g && g->cv && g->cv->constval) {
            // a constant: never takes arguments
            if (is_op(peek_op(P), "(")) {
                skip(P);
                expect(P, ")");
            }
            P->term = false;
            c->flags |= NF_PAREN;
            return c;
        }
        parse_call_args(P, c, &par);
        if (par) c->flags |= NF_PAREN;
        P->term = false;
        return c;
    }
    if (is_fh_name(name)) {
        Node *f = mk(N_FH, line);
        f->s = name;
        P->term = false;
        return f;
    }
    // a bareword: a string (Class names, hash keys, constants not yet seen)
    P->term = false;
    Node *s = mk(N_CALL, line);
    s->s = name;
    s->flags |= NF_CLASS; // called if a sub of that name exists, else the string
    return s;
}

static Node *parse_postfix(Parser *P) {
    Node *n = parse_primary(P);
    n = parse_postfix_ops(P, n, false);
    // postfix ++ --
    Tok *t = peek_op(P);
    if (is_op(t, "++") || is_op(t, "--")) {
        bool inc = t->op[0] == '+';
        skip(P);
        P->term = false;
        Node *x = mk(inc ? N_POSTINC : N_POSTDEC, t->line);
        x->a = n;
        return x;
    }
    return n;
}

static Node *parse_incdec(Parser *P) {
    Tok *t = peek_term(P);
    if (is_op(t, "++") || is_op(t, "--")) {
        bool inc = t->op[0] == '+';
        int line = t->line;
        skip(P);
        Node *x = mk(inc ? N_PREINC : N_PREDEC, line);
        x->a = parse_incdec(P);
        return x;
    }
    return parse_postfix(P);
}

static Node *parse_pow(Parser *P) {
    Node *a = parse_incdec(P);
    Tok *t = peek_op(P);
    if (is_op(t, "**")) {
        int line = t->line;
        skip(P);
        Node *b = parse_unary(P); // right associative, binds tighter than unary minus on the left
        return mk_bin(OPB_POW, a, b, line);
    }
    return a;
}

static Node *parse_unary(Parser *P) {
    Tok *t = peek_term(P);
    int line = t->line;
    if (is_op(t, "!")) {
        skip(P);
        Node *n = mk(N_NOT, line);
        n->a = parse_unary(P);
        return n;
    }
    if (is_op(t, "~")) {
        skip(P);
        Node *n = mk(N_BITNOT, line);
        n->a = parse_unary(P);
        return n;
    }
    if (is_op(t, "\\")) {
        skip(P);
        Node *n = mk(N_REFGEN, line);
        n->a = parse_unary(P);
        return n;
    }
    if (is_op(t, "-")) {
        skip(P);
        Tok *u = peek_term(P);
        if (u->t == T_IDENT && !known_sub(P, u->s) && !find_builtin(u->s) && u->nextc != '(') {
            // -bareword is the string "-bareword"
            Tok w = take(P);
            Buf b = {0};
            buf_addc(&b, '-');
            buf_add(&b, w.s, w.slen);
            Node *s = mk_str(b.p, b.len, line);
            free(b.p);
            tok_free(&w);
            P->term = false;
            return s;
        }
        Node *n = mk(N_NEG, line);
        n->a = parse_pow(P);
        if (n->a->t == N_NUM) {
            n->a->n = -n->a->n;
            n->a->i = -n->a->i;
            return n->a;
        }
        return n;
    }
    if (is_op(t, "+")) {
        skip(P);
        return parse_unary(P);
    }
    return parse_pow(P);
}

static Node *parse_bind(Parser *P) {
    Node *a = parse_unary(P);
    for (;;) {
        Tok *t = peek_op(P);
        if (!is_op(t, "=~") && !is_op(t, "!~")) return a;
        bool neg = t->op[0] == '!';
        int line = t->line;
        skip(P);
        Node *b = parse_unary(P);
        if (b->t == N_MATCH || b->t == N_SUBST || b->t == N_TRANS) {
            b->a = a;
            if (neg) b->flags |= NF_NEG;
            a = b;
        } else {
            // $x =~ $re: a pattern from an expression
            Node *m = mk(N_MATCH, line);
            m->a = a;
            m->b = b;
            m->s = xstrdup("");
            if (neg) m->flags |= NF_NEG;
            a = m;
        }
    }
}

static Node *parse_mult(Parser *P) {
    Node *a = parse_bind(P);
    for (;;) {
        Tok *t = peek_op(P);
        int line = t->line;
        if (is_op(t, "*") || is_op(t, "/") || is_op(t, "%")) {
            int op = t->op[0] == '*' ? OPB_MUL : t->op[0] == '/' ? OPB_DIV : OPB_MOD;
            skip(P);
            a = mk_bin(op, a, parse_bind(P), line);
            continue;
        }
        if (t->t == T_IDENT && t->s[0] == 'x' && (t->slen == 1 || isdigit((unsigned char)t->s[1]))) {
            bool digits = true;
            for (size_t i = 1; i < t->slen; i++)
                if (!isdigit((unsigned char)t->s[i])) digits = false;
            if (!digits) return a;
            // x= is an assignment
            if (t->slen == 1 && P->L.pos < P->L.len && P->L.src[P->L.pos] == '=' &&
                !(P->L.pos + 1 < P->L.len && (P->L.src[P->L.pos + 1] == '=' || P->L.src[P->L.pos + 1] == '~')))
                return a;
            Tok w = take(P);
            Node *b;
            if (w.slen > 1)
                b = mk_num(atof(w.s + 1), line);
            else
                b = parse_bind(P);
            tok_free(&w);
            bool listrep = (a->t == N_LIST && (a->flags & NF_PAREN)) || a->t == N_MY;
            a = mk_bin(listrep ? OPB_LIST_REPEAT : OPB_REPEAT, a, b, line);
            P->term = false;
            continue;
        }
        return a;
    }
}

static Node *parse_add(Parser *P) {
    Node *a = parse_mult(P);
    for (;;) {
        Tok *t = peek_op(P);
        int line = t->line;
        if (is_op(t, "+") || is_op(t, "-") || is_op(t, ".")) {
            int op = t->op[0] == '+' ? OPB_ADD : t->op[0] == '-' ? OPB_SUB : OPB_CONCAT;
            skip(P);
            a = mk_bin(op, a, parse_mult(P), line);
            continue;
        }
        return a;
    }
}

static Node *parse_shift(Parser *P) {
    Node *a = parse_add(P);
    for (;;) {
        Tok *t = peek_op(P);
        int line = t->line;
        if (is_op(t, "<<") || is_op(t, ">>")) {
            int op = t->op[0] == '<' ? OPB_SHL : OPB_SHR;
            skip(P);
            a = mk_bin(op, a, parse_add(P), line);
            continue;
        }
        return a;
    }
}

static Node *parse_relational(Parser *P) {
    Node *a = parse_shift(P);
    for (;;) {
        Tok *t = peek_op(P);
        int line = t->line;
        int op = 0;
        if (is_op(t, "<")) op = OPB_NUM_LT;
        else if (is_op(t, ">")) op = OPB_NUM_GT;
        else if (is_op(t, "<=")) op = OPB_NUM_LE;
        else if (is_op(t, ">=")) op = OPB_NUM_GE;
        else if (is_word_tok(t, "lt")) op = OPB_STR_LT;
        else if (is_word_tok(t, "gt")) op = OPB_STR_GT;
        else if (is_word_tok(t, "le")) op = OPB_STR_LE;
        else if (is_word_tok(t, "ge")) op = OPB_STR_GE;
        else if (is_word_tok(t, "isa")) {
            skip(P);
            P->term = true;
            Node *cls = parse_shift(P);
            if (cls->t == N_CALL && (cls->flags & NF_CLASS)) {
                cls->t = N_STR;
                cls->slen = strlen(cls->s);
            }
            Node *m = mk(N_METHOD, line);
            m->a = a;
            m->s = xstrdup("isa");
            add_kid(m, cls);
            Node *chk = mk_func(BI_REF, line); // blessed?
            (void)chk;
            a = m;
            continue;
        }
        if (!op) return a;
        skip(P);
        P->term = true;
        a = mk_bin(op, a, parse_shift(P), line);
    }
}

static Node *parse_equality(Parser *P) {
    Node *a = parse_relational(P);
    for (;;) {
        Tok *t = peek_op(P);
        int line = t->line;
        int op = 0;
        if (is_op(t, "==")) op = OPB_NUM_EQ;
        else if (is_op(t, "!=")) op = OPB_NUM_NE;
        else if (is_op(t, "<=>")) op = OPB_NCMP;
        else if (is_word_tok(t, "eq")) op = OPB_STR_EQ;
        else if (is_word_tok(t, "ne")) op = OPB_STR_NE;
        else if (is_word_tok(t, "cmp")) op = OPB_SCMP;
        else if (is_op(t, "~") && 0) op = OPB_SMARTMATCH;
        if (!op) return a;
        skip(P);
        P->term = true;
        a = mk_bin(op, a, parse_relational(P), line);
    }
}

static Node *parse_bitand(Parser *P) {
    Node *a = parse_equality(P);
    for (;;) {
        Tok *t = peek_op(P);
        if (!is_op(t, "&")) return a;
        int line = t->line;
        skip(P);
        a = mk_bin(OPB_BAND, a, parse_equality(P), line);
    }
}

static Node *parse_bitor(Parser *P) {
    Node *a = parse_bitand(P);
    for (;;) {
        Tok *t = peek_op(P);
        if (!is_op(t, "|") && !is_op(t, "^")) return a;
        int op = t->op[0] == '|' ? OPB_BOR : OPB_BXOR;
        int line = t->line;
        skip(P);
        a = mk_bin(op, a, parse_bitand(P), line);
    }
}

static Node *parse_andand(Parser *P) {
    Node *a = parse_bitor(P);
    for (;;) {
        Tok *t = peek_op(P);
        if (!is_op(t, "&&")) return a;
        int line = t->line;
        skip(P);
        Node *n = mk(N_LOGAND, line);
        n->a = a;
        n->b = parse_bitor(P);
        a = n;
    }
}

static Node *parse_oror(Parser *P) {
    Node *a = parse_andand(P);
    for (;;) {
        Tok *t = peek_op(P);
        if (!is_op(t, "||") && !is_op(t, "//")) return a;
        int line = t->line;
        bool dor = t->op[0] == '/';
        skip(P);
        Node *n = mk(dor ? N_DOR : N_LOGOR, line);
        n->a = a;
        n->b = parse_andand(P);
        a = n;
    }
}

static Node *parse_range(Parser *P) {
    Node *a = parse_oror(P);
    Tok *t = peek_op(P);
    if (is_op(t, "..") || is_op(t, "...")) {
        int line = t->line;
        skip(P);
        Node *n = mk(N_RANGE, line);
        n->a = a;
        n->b = parse_oror(P);
        return n;
    }
    return a;
}

static Node *parse_ternary(Parser *P) {
    Node *c = parse_range(P);
    Tok *t = peek_op(P);
    if (!is_op(t, "?")) return c;
    int line = t->line;
    skip(P);
    Node *n = mk(N_TERNARY, line);
    n->a = c;
    n->b = parse_assign(P);
    expect(P, ":");
    n->c = parse_assign(P);
    return n;
}

static Node *parse_assign(Parser *P) {
    Node *a = parse_ternary(P);
    Tok *t = peek_op(P);
    int line = t->line;
    static const struct { const char *op; int code; } aops[] = {
        {"=", 0}, {"+=", OPB_ADD}, {"-=", OPB_SUB}, {"*=", OPB_MUL}, {"/=", OPB_DIV}, {".=", OPB_CONCAT},
        {"%=", OPB_MOD}, {"**=", OPB_POW}, {"&=", OPB_BAND}, {"|=", OPB_BOR}, {"^=", OPB_BXOR}, {"<<=", OPB_SHL},
        {">>=", OPB_SHR}, {"||=", OPB_ORASSIGN}, {"&&=", OPB_ANDASSIGN}, {"//=", OPB_DORASSIGN}, {NULL, 0}};
    if (t->t == T_IDENT && !strcmp(t->s, "x") && P->L.pos < P->L.len && P->L.src[P->L.pos] == '=') {
        skip(P);
        skip(P); // =
        Node *n = mk(N_ASSIGN, line);
        n->op = OPB_REPEAT;
        n->a = a;
        n->b = parse_assign(P);
        return n;
    }
    if (t->t != T_OP) return a;
    for (int i = 0; aops[i].op; i++)
        if (!strcmp(t->op, aops[i].op)) {
            skip(P);
            Node *n = mk(N_ASSIGN, line);
            n->op = aops[i].code;
            n->a = a;
            n->b = parse_assign(P);
            return n;
        }
    return a;
}

// a comma list: EXPR, EXPR => EXPR, ...
static Node *parse_comma(Parser *P) {
    Node *a = parse_assign(P);
    Tok *t = peek_op(P);
    if (!is_op(t, ",") && !is_op(t, "=>")) return a;
    Node *l = mk(N_LIST, a->line);
    add_kid(l, a);
    while (is_op(peek_op(P), ",") || is_op(peek_op(P), "=>")) {
        skip(P);
        // a trailing comma
        Tok *u = peek_term(P);
        if (u->t == T_EOF || is_op(u, ")") || is_op(u, "]") || is_op(u, "}") || is_op(u, ";") || is_op(u, ":") ||
            (u->t == T_IDENT && is_op_word(u->s) && !u->fatcomma))
            break;
        add_kid(l, parse_assign(P));
    }
    return l;
}

static Node *parse_not(Parser *P) {
    Tok *t = peek_term(P);
    if (is_word_tok(t, "not")) {
        int line = t->line;
        skip(P);
        Node *n = mk(N_NOT, line);
        if (is_op(peek_term(P), ")") || is_op(peek_term(P), ";")) n->a = mk_list(line);
        else n->a = parse_not(P);
        return n;
    }
    return parse_comma(P);
}

static Node *parse_lowand(Parser *P) {
    Node *a = parse_not(P);
    for (;;) {
        Tok *t = peek_op(P);
        if (!is_word_tok(t, "and")) return a;
        int line = t->line;
        skip(P);
        Node *n = mk(N_LOGAND, line);
        n->a = a;
        n->b = parse_not(P);
        a = n;
    }
}

static Node *parse_expr(Parser *P) {
    Node *a = parse_lowand(P);
    for (;;) {
        Tok *t = peek_op(P);
        if (is_word_tok(t, "or")) {
            int line = t->line;
            skip(P);
            Node *n = mk(N_LOGOR, line);
            n->a = a;
            n->b = parse_lowand(P);
            a = n;
        } else if (is_word_tok(t, "xor")) {
            int line = t->line;
            skip(P);
            a = mk_bin(OPB_XOR, a, parse_lowand(P), line);
        } else
            return a;
    }
}

// --- statements --------------------------------------------------------------

static Node *parse_block(Parser *P) {
    Tok *t = peek_term(P);
    int line = t->line;
    expect(P, "{");
    P->term = true;
    Node *b = mk(N_BLOCK, line);
    const char *pkg = P->pkg;
    for (;;) {
        Tok *u = peek_term(P);
        if (is_op(u, "}")) break;
        if (u->t == T_EOF) syntax_error(P, "missing right curly");
        Node *s = parse_statement(P);
        if (s) add_kid(b, s);
    }
    skip(P);
    P->pkg = pkg; // package NAME; ends with the block
    P->term = true;
    return b;
}

static Node *parse_cond(Parser *P) {
    expect(P, "(");
    Node *c = is_op(peek_term(P), ")") ? mk_num(1, P->L.line) : parse_expr(P);
    expect(P, ")");
    return c;
}

// while (<FH>) means while (defined($_ = <FH>)); same for readdir, each, shift
static Node *implicit_defined(Node *c) {
    int line = c->line;
    if (c->t == N_READLINE || c->t == N_GLOBPAT || (c->t == N_FUNC && (c->op == BI_READDIR || c->op == BI_READLINE || c->op == BI_SHIFT || c->op == BI_EACH) && 0) ||
        (c->t == N_FUNC && (c->op == BI_READDIR || c->op == BI_READLINE))) {
        Node *as = mk(N_ASSIGN, line);
        as->a = mk_dollar_underscore(line);
        as->b = c;
        c = as;
    }
    if (c->t == N_ASSIGN && c->op == 0 && c->b &&
        (c->b->t == N_READLINE || c->b->t == N_GLOBPAT || (c->b->t == N_FUNC && (c->b->op == BI_READDIR || c->b->op == BI_READLINE || c->b->op == BI_SHIFT || c->b->op == BI_POP))) &&
        !(c->a->t == N_MY && (c->a->flags >> 8 & NF_PAREN))) {
        Node *d = mk_func(BI_DEFINED, line);
        add_kid(d, c);
        return d;
    }
    return c;
}

// `{` at the start of a statement: an anonymous hash if it starts like
// one ({ word => ..., { 'str', ..., { $x => ...), else a block
static bool brace_starts_hash(Parser *P) {
    const char *s = P->L.src;
    size_t n = P->L.len, q = P->L.pos;
    while (q < n && isspace((unsigned char)s[q])) q++;
    if (q >= n) return false;
    if (s[q] == '\'' || s[q] == '"') {
        char c = s[q++];
        while (q < n && s[q] != c) q += s[q] == '\\' ? 2 : 1;
        q++;
    } else if (s[q] == '$' || is_word_start(s[q])) {
        q++;
        while (q < n && is_word(s[q])) q++;
    } else
        return false;
    while (q < n && (s[q] == ' ' || s[q] == '\t')) q++;
    return q < n && (s[q] == ',' || (s[q] == '=' && q + 1 < n && s[q + 1] == '>'));
}

static Node *stmt_expr(Node *e) {
    Node *s = mk(N_EXPR, e->line);
    s->a = e;
    return s;
}

static Node *parse_statement(Parser *P) {
    Tok *t = peek_term(P);
    int line = t->line;
    if (is_op(t, ";")) {
        skip(P);
        return NULL;
    }
    if (is_op(t, "{") && !brace_starts_hash(P)) {
        Node *b = parse_block(P);
        b->flags |= NF_LOOPBLOCK;
        return b;
    }
    if (t->t == T_IDENT) {
        // a label
        if (t->nextc == ':' && !is_op_word(t->s) && strcmp(t->s, "default")) {
            size_t at;
            next_nonblank(&P->L, P->L.pos, &at);
            if (at + 1 >= P->L.len || P->L.src[at + 1] != ':') {
                Tok w = take(P);
                expect(P, ":");
                P->term = true;
                Node *s = parse_statement(P);
                if (s && (s->t == N_WHILE || s->t == N_FOREACH || s->t == N_FOR_C || s->t == N_BLOCK)) {
                    s->s = w.s;
                    return s;
                }
                free(w.s);
                return s;
            }
        }
        const char *w = t->s;
        if (!strcmp(w, "sub") && (P->L.pos < P->L.len)) {
            size_t at;
            char c = next_nonblank(&P->L, P->L.pos, &at);
            if (is_word_start(c)) {
                skip(P);
                Tok nm = take(P);
                GV *g = sub_gv(P, nm.s, true);
                g->declared = true;
                Node *s = parse_sub_body(P, nm.s, line);
                tok_free(&nm);
                P->term = true;
                if (!s) {
                    accept(P, ";");
                    return NULL;
                }
                s->x = (void *)P->pkg;
                return s;
            }
        }
        if (!strcmp(w, "if") || !strcmp(w, "unless")) {
            bool unless = w[0] == 'u';
            skip(P);
            Node *n = mk(N_IF, line);
            Node *c = parse_cond(P);
            if (unless) {
                Node *x = mk(N_NOT, line);
                x->a = c;
                c = x;
            }
            n->a = c;
            n->b = parse_block(P);
            Node *cur = n;
            for (;;) {
                Tok *u = peek_term(P);
                if (is_word_tok(u, "elsif")) {
                    int l2 = u->line;
                    skip(P);
                    Node *e = mk(N_IF, l2);
                    e->a = parse_cond(P);
                    e->b = parse_block(P);
                    cur->c = e;
                    cur = e;
                } else if (is_word_tok(u, "else")) {
                    skip(P);
                    cur->c = parse_block(P);
                    break;
                } else
                    break;
            }
            P->term = true;
            return n;
        }
        if (!strcmp(w, "while") || !strcmp(w, "until")) {
            bool until = w[0] == 'u';
            skip(P);
            Node *n = mk(N_WHILE, line);
            Node *c = parse_cond(P);
            if (!until) c = implicit_defined(c);
            if (until) n->flags |= NF_UNTIL;
            n->a = c;
            n->b = parse_block(P);
            if (is_word_tok(peek_term(P), "continue")) {
                skip(P);
                n->c = parse_block(P);
            }
            P->term = true;
            return n;
        }
        if (!strcmp(w, "for") || !strcmp(w, "foreach")) {
            skip(P);
            Tok *u = peek_term(P);
            Node *var = NULL;
            if (u->t == T_IDENT && (!strcmp(u->s, "my") || !strcmp(u->s, "our") || !strcmp(u->s, "state"))) {
                bool our = u->s[0] == 'o';
                skip(P);
                Tok v = take(P);
                if (v.t != T_SVAR) syntax_error(P, "expected a loop variable");
                var = mk(N_MY, line);
                var->flags = our ? MY_OUR : MY_MY;
                add_kid(var, mk_var(N_SVAR, v.s, line));
                tok_free(&v);
            } else if (u->t == T_SVAR) {
                Tok v = take(P);
                var = mk_var(N_SVAR, v.s, line);
                tok_free(&v);
            }
            P->term = true;
            expect(P, "(");
            if (!var) {
                // for (init; cond; step) or foreach (LIST)
                Node *init = NULL;
                if (!is_op(peek_term(P), ";")) init = parse_expr(P);
                if (accept(P, ";")) {
                    Node *n = mk(N_FOR_C, line);
                    n->a = init;
                    n->b = is_op(peek_term(P), ";") ? NULL : parse_expr(P);
                    if (n->b) n->b = implicit_defined(n->b);
                    expect(P, ";");
                    n->c = is_op(peek_term(P), ")") ? NULL : parse_expr(P);
                    expect(P, ")");
                    n->d = parse_block(P);
                    P->term = true;
                    return n;
                }
                expect(P, ")");
                Node *n = mk(N_FOREACH, line);
                n->b = init ? init : mk_list(line);
                n->c = parse_block(P);
                if (is_word_tok(peek_term(P), "continue")) {
                    skip(P);
                    n->d = parse_block(P);
                }
                P->term = true;
                return n;
            }
            Node *n = mk(N_FOREACH, line);
            n->a = var;
            n->b = is_op(peek_term(P), ")") ? mk_list(line) : parse_expr(P);
            expect(P, ")");
            n->c = parse_block(P);
            if (is_word_tok(peek_term(P), "continue")) {
                skip(P);
                n->d = parse_block(P);
            }
            P->term = true;
            return n;
        }
        if (!strcmp(w, "do") && 0) {
        }
        if (!strcmp(w, "package")) {
            skip(P);
            Tok nm = take(P);
            if (nm.t != T_IDENT) syntax_error(P, "expected a package name");
            const char *pkg = intern(nm.s);
            tok_free(&nm);
            P->term = false;
            if (peek_op(P)->t == T_NUM) skip(P); // package Foo 1.0;
            Node *n = mk(N_PACKAGE, line);
            n->s = xstrdup(pkg);
            if (is_op(peek_term(P), "{")) {
                const char *old = P->pkg;
                P->pkg = pkg;
                n->a = parse_block(P);
                P->pkg = old;
            } else {
                accept(P, ";");
                P->pkg = pkg;
            }
            P->term = true;
            return n;
        }
        if (!strcmp(w, "use") || !strcmp(w, "no")) {
            bool no = w[0] == 'n';
            skip(P);
            Node *n = mk(N_USE, line);
            Tok *u = peek_term(P);
            if (u->t == T_NUM || (u->t == T_IDENT && u->s[0] == 'v' && isdigit((unsigned char)u->s[1]))) {
                // use 5.010; use v5.36;
                skip(P);
                while (!is_op(peek_op(P), ";") && peek(P)->t != T_EOF) skip(P);
                accept(P, ";");
                P->term = true;
                return NULL;
            }
            Tok nm = take(P);
            if (nm.t != T_IDENT) syntax_error(P, "expected a module name");
            n->s = nm.s;
            P->term = true;
            // a version number
            if (peek_term(P)->t == T_NUM && peek(P)->nextc != ',' && peek(P)->nextc != '=') skip(P);
            Node *args = NULL;
            if (!is_op(peek_term(P), ";")) args = parse_expr(P);
            n->a = args;
            accept(P, ";");
            P->term = true;
            if (!no) do_use(P, n, line);
            return NULL;
        }
        if (!strcmp(w, "BEGIN") || !strcmp(w, "END") || !strcmp(w, "INIT") || !strcmp(w, "CHECK") || !strcmp(w, "UNITCHECK")) {
            if (t->nextc == '{') {
                bool end = w[0] == 'E';
                skip(P);
                Node *b = parse_block(P);
                if (end) {
                    Node *s = mk(N_SUBDEF, line);
                    s->a = b;
                    s->s = xstrdup("END");
                    s->x = (void *)P->pkg;
                    return s;
                }
                if (w[0] == 'B') {
                    run_begin_block(P, b);
                    return NULL;
                }
                b->flags |= NF_LOOPBLOCK;
                return b;
            }
        }
        if (!strcmp(w, "format")) syntax_error(P, "formats are not supported");
    }
    // an expression statement, with an optional modifier
    Node *e = parse_expr(P);
    Tok *u = peek_op(P);
    Node *st = NULL;
    if (u->t == T_IDENT) {
        const char *w = u->s;
        int l2 = u->line;
        if (!strcmp(w, "if") || !strcmp(w, "unless")) {
            bool unless = w[0] == 'u';
            skip(P);
            Node *c = parse_expr(P);
            if (unless) {
                Node *x = mk(N_NOT, l2);
                x->a = c;
                c = x;
            }
            st = mk(N_IF, line);
            st->a = c;
            st->b = stmt_expr(e);
            st->flags |= NF_POSTFIX;
        } else if (!strcmp(w, "while") || !strcmp(w, "until")) {
            bool until = w[0] == 'u';
            skip(P);
            Node *c = parse_expr(P);
            if (e->t == N_DO_BLOCK) {
                st = mk(N_DO_WHILE, line);
                st->a = e->a;
                st->b = c;
                if (until) st->flags |= NF_UNTIL;
            } else {
                if (!until) c = implicit_defined(c);
                st = mk(N_WHILE, line);
                st->a = c;
                st->b = stmt_expr(e);
                st->flags |= NF_POSTFIX;
                if (until) st->flags |= NF_UNTIL;
            }
        } else if (!strcmp(w, "for") || !strcmp(w, "foreach")) {
            skip(P);
            st = mk(N_FOREACH, line);
            st->b = parse_expr(P);
            st->c = stmt_expr(e);
            st->flags |= NF_POSTFIX;
        }
    }
    if (!st) st = stmt_expr(e);
    Tok *v = peek_op(P);
    if (is_op(v, ";")) {
        skip(P);
    } else if (!is_op(v, "}") && v->t != T_EOF) {
        syntax_error(P, NULL);
    }
    P->term = true;
    return st;
}

static Node *parse_program(Parser *P) {
    Node *b = mk(N_BLOCK, 1);
    P->term = true;
    for (;;) {
        Tok *t = peek_term(P);
        if (t->t == T_EOF) break;
        if (is_op(t, "}")) syntax_error(P, "unmatched right curly bracket");
        Node *s = parse_statement(P);
        if (s) add_kid(b, s);
    }
    return b;
}
