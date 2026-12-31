// IDE: write, build and run the code of a project.
//
//     ide [folder | file]
//
// A project is a folder. Its files are in a tree on the left; open files are
// tabs of a code editor with syntax highlighting (C, Java, Kotlin, Python,
// shell, XML, Makefiles, Markdown, JSON and config files), line numbers,
// bracket matching, auto-indent, undo, and find and replace. Below the editor
// an output panel shows what Build (Ctrl+B) and Run (F5) print; a double click
// on a "file:line" in it goes there.
//
// Build runs the project's build command: `build` in its .ide file, else
// `sh build.sh`. Run runs `run` from .ide, else `sh run.sh`, else the file in
// the editor (a script with sh, a .class or .jar with java, a program as it is).
#include <dirent.h>
#include <errno.h>
#include <exs/input.h>
#include <exsui.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 1024
#endif

// --- colours --------------------------------------------------------------------------------

#define C_BG HEX(0x1F2229)      // the editor
#define C_PANEL HEX(0x191B21)   // tree, tabs, toolbar, output
#define C_BORDER HEX(0x2B2F38)
#define C_TEXT HEX(0xD5D9E0)
#define C_DIM HEX(0x7D8592)
#define C_LINE_NO HEX(0x4E5563)
#define C_LINE_NO_CUR HEX(0xB8BECA)
#define C_CUR_LINE HEX(0x262A32)
#define C_SEL HEX(0x324A70)
#define C_SEL_BLUR HEX(0x33405A)
#define C_MATCH HEX(0x5B4A1C)
#define C_BRACKET HEX(0x3A4150)
#define C_CARET HEX(0x6EA4FF)
#define C_ACCENT HEX(0x3B82F6)
#define C_HOVER HEX(0x23262E)
#define C_ROW_SEL HEX(0x2A3240)
#define C_GREEN HEX(0x4CB670)
#define C_RED HEX(0xE0565B)

enum {
    T_TEXT,
    T_KEYWORD,
    T_TYPE,
    T_CONST,
    T_STRING,
    T_NUMBER,
    T_COMMENT,
    T_PREPROC,
    T_FUNC,
    T_TAG,
    T_ATTR,
    T_HEADING,
    T_PUNCT,
    T_ERROR,
    T_WARN,
    T_OK,
};

static const uint32_t tok_color[] = {
    [T_TEXT] = HEX(0xD5D9E0),    [T_KEYWORD] = HEX(0xC594E8), [T_TYPE] = HEX(0x56B8D6),
    [T_CONST] = HEX(0xE8A15F),   [T_STRING] = HEX(0x9CCB7A),  [T_NUMBER] = HEX(0xE8A15F),
    [T_COMMENT] = HEX(0x6C7686), [T_PREPROC] = HEX(0xE67AA8), [T_FUNC] = HEX(0x6DB0F2),
    [T_TAG] = HEX(0xE5737A),     [T_ATTR] = HEX(0xDDB46A),    [T_HEADING] = HEX(0x6DB0F2),
    [T_PUNCT] = HEX(0xA4ABB8),   [T_ERROR] = HEX(0xF0787C),   [T_WARN] = HEX(0xE6C06A),
    [T_OK] = HEX(0x7CC98F),
};

// --- languages ------------------------------------------------------------------------------

enum { L_TEXT, L_C, L_JAVA, L_KOTLIN, L_PYTHON, L_SHELL, L_RUBY, L_XML, L_MAKE, L_MARKDOWN, L_JSON, L_CONF, L_SQL, L_SAS, L_ASM, L_CSHARP, L_MATLAB, L_OUTPUT };

struct lang {
    const char *name;
    const char *exts; // space separated extensions (".c") and whole names
    const char *keywords, *types, *consts;
    const char *line_comment;
    bool block_comment; // /* ... */
    bool preproc;       // # directives
    bool triple;        // """ strings
    bool dollar_vars;   // $NAME, ${...}, $(...)
    bool annotations;   // @Name
    char icon;          // the letter in the tree and on tabs
    uint32_t icon_color;
};

static const struct lang langs[] = {
    [L_TEXT] = {"Plain text", "", 0, 0, 0, 0, false, false, false, false, false, 0, HEX(0x8A93A3)},
    [L_C] = {"C", ".c .h .cc .cpp .cxx .hpp .hh .inc",
             "auto break case const continue default do else enum extern for goto if inline register restrict "
             "return sizeof static struct switch typedef union volatile while _Alignas _Alignof _Atomic _Generic "
             "_Noreturn _Static_assert _Thread_local alignas alignof static_assert class namespace template "
             "typename public private protected virtual new delete this using operator try catch throw "
             "constexpr noexcept override final",
             "void char short int long float double signed unsigned bool _Bool size_t ssize_t int8_t int16_t "
             "int32_t int64_t uint8_t uint16_t uint32_t uint64_t uintptr_t intptr_t ptrdiff_t off_t pid_t FILE "
             "DIR va_list auto",
             "NULL true false nullptr EOF stdin stdout stderr errno",
             "//", true, true, false, false, false, 'C', HEX(0x5C9CE6)},
    [L_JAVA] = {"Java", ".java",
                "abstract assert break case catch class continue default do else enum extends final finally for "
                "if implements import instanceof interface native new package private protected public return "
                "static strictfp super switch synchronized this throw throws transient try volatile while var "
                "record sealed permits yield",
                "boolean byte char short int long float double void String Object Integer Long Double Boolean "
                "Character List Map Set ArrayList HashMap",
                "true false null", "//", true, false, true, false, true, 'J', HEX(0xE8954A)},
    [L_KOTLIN] = {"Kotlin", ".kt .kts",
                  "as break class continue do else for fun if in interface is object package return super this "
                  "throw try typealias typeof val var when while by catch constructor init companion data enum "
                  "sealed open override private protected public internal abstract final inline lateinit suspend "
                  "import vararg const operator infix annotation inner finally out reified tailrec value",
                  "Int Long Short Byte Double Float Boolean Char String Unit Any Nothing List MutableList Map "
                  "MutableMap Set Array IntArray ByteArray",
                  "true false null it", "//", true, false, true, true, true, 'K', HEX(0xA77BF3)},
    [L_PYTHON] = {"Python", ".py .pyw",
                  "and as assert async await break class continue def del elif else except finally for from "
                  "global if import in is lambda nonlocal not or pass raise return try while with yield match case",
                  "int float str bytes bool list dict set tuple object type complex frozenset bytearray",
                  "True False None self cls", "#", false, false, true, false, true, 'P', HEX(0xE5C453)},
    [L_SHELL] = {"Shell", ".sh .bash .shrc .profile .bashrc",
                 "if then else elif fi for while until do done case esac in function return exit export unset "
                 "local readonly shift",
                 "cd echo printf test read pwd sleep cat ls cp mv rm mkdir grep sed pkg sh",
                 "true false", "#", false, false, false, true, false, '$', HEX(0x6CC08B)},
    [L_RUBY] = {"Ruby", ".rb .rake Gemfile Rakefile",
                "BEGIN END alias and begin break case class def defined? do else elsif end ensure for if in "
                "module next not or redo rescue retry return super then undef unless until when while yield "
                "require require_relative attr_reader attr_writer attr_accessor private public protected "
                "raise puts lambda proc loop",
                "Integer Float String Symbol Array Hash Range Proc Struct Set Comparable Enumerable Kernel "
                "Object Exception StandardError",
                "true false nil self __FILE__ __LINE__ __method__", "#", false, false, false, false, false, 'R',
                HEX(0xE0525A)},
    [L_XML] = {"XML", ".xml .html .htm .svg .xhtml .plist .xsd .xsl .iml", 0, 0, 0, 0, false, false, false, false,
               false, '<', HEX(0xE5737A)},
    [L_MAKE] = {"Makefile", "Makefile makefile GNUmakefile .mk .make",
                "ifeq ifneq ifdef ifndef else endif include define endef export unexport override vpath",
                ".PHONY .SUFFIXES .DEFAULT .PRECIOUS .INTERMEDIATE .SECONDARY .DELETE_ON_ERROR", 0, "#", false,
                false, false, true, false, 'M', HEX(0xB9C26A)},
    [L_MARKDOWN] = {"Markdown", ".md .markdown", 0, 0, 0, 0, false, false, false, false, false, 'M',
                    HEX(0x6DB0F2)},
    [L_JSON] = {"JSON", ".json .jsonc", 0, 0, "true false null", "//", true, false, false, false, false, '{',
                HEX(0xE8C25F)},
    [L_CONF] = {"Config", ".toml .ini .conf .cfg .properties .yaml .yml PKGINFO .ide .gitignore", 0, 0,
                "true false yes no on off", "#", false, false, false, false, false, '#', HEX(0x9AA3B2)},
    [L_SQL] = {"SQL", ".sql", // matched in lower case: SQL words are written either way
               "select from where group by order having limit offset union all intersect except join left inner "
               "cross natural outer on using as and or not in is like glob between case when then else end insert "
               "into values update set delete create drop table index unique primary key default check references "
               "foreign constraint alter add column rename to distinct exists cast collate asc desc begin commit "
               "rollback transaction explain replace ignore if autoincrement view",
               "integer int real text blob numeric boolean varchar char float double date datetime",
               "null true false current_timestamp current_date current_time", "--", true, false, false, false,
               false, 'Q', HEX(0xD98FCB)},
    [L_SAS] = {"SAS", ".sas",
               "data set merge by if then else do end to while until output delete stop return retain keep drop "
               "length format informat label array input infile datalines cards put file run quit proc select "
               "when otherwise where and or not in eq ne lt le gt ge var class tables title libname options "
               "create table as from group order having",
               "print sort means summary freq contents datasets import export transpose sql",
               "_n_ _error_ _null_ _all_ _numeric_ _character_ _temporary_", 0, true, false, false, false,
               false, 'S', HEX(0x4FB3BF)},
    [L_ASM] = {"Assembly", ".s .S .asm",
               "mov movb movw movl movq movabs movzx movsx movzbl movzwl movsbl movswl movslq lea leaq add addl "
               "addq sub subl subq inc dec neg not and andl andq or orl orq xor xorl xorq cmp cmpl cmpq cmpb test "
               "testl testq testb shl shr sar rol ror imul mul idiv div push pushq pop popq call callq ret retq jmp "
               "je jne jz jnz jl jle jg jge jb jbe ja jae js jns cmove cmovne sete setne cqto cltq syscall nop leave "
               "int hlt xchg rep movsb stosb movss movsd addsd subsd mulsd divsd cvtsi2sd ucomisd xorps",
               "rax rbx rcx rdx rsi rdi rbp rsp r8 r9 r10 r11 r12 r13 r14 r15 eax ebx ecx edx esi edi ebp esp r8d "
               "r9d r10d r11d r12d r13d r14d r15d ax bx cx dx al bl cl dl ah sil dil rip xmm0 xmm1 xmm2 xmm3 xmm4 "
               "xmm5 xmm6 xmm7 fs gs qword dword word byte ptr offset",
               0, "#", true, false, false, false, false, 'A', HEX(0xD98C5F)},
    [L_CSHARP] = {"C#", ".cs",
                  "abstract as base break case catch checked class const continue default delegate do else enum "
                  "event explicit extern finally fixed for foreach goto if implicit in interface internal is lock "
                  "namespace new operator out override params private protected public readonly record ref return "
                  "sealed sizeof static struct switch this throw try typeof unchecked using virtual volatile while "
                  "var yield get set init when where with async await nameof",
                  "bool byte sbyte char decimal double float int uint long ulong short ushort object string void "
                  "dynamic Console List Dictionary HashSet Func Action Exception Math StringBuilder",
                  "true false null value", "//", true, false, false, false, false, '#', HEX(0x9B6FE0)},
    [L_MATLAB] = {"MATLAB", ".m",
                  "if elseif else end for parfor while switch case otherwise break continue return function try "
                  "catch global persistent",
                  "double single logical char cell struct string int8 int16 int32 int64 uint8 uint16 uint32 uint64",
                  "true false pi Inf NaN eps nargin nargout varargin varargout ans", "%", false, false, false,
                  false, false, 'M', HEX(0xE07A3C)},
    [L_OUTPUT] = {"Output", "", 0, 0, 0, 0, false, false, false, false, false, 0, 0},
};

static bool word_in(const char *list, const char *w, int n) {
    if (!list) return false;
    for (const char *p = list; *p;) {
        const char *e = strchr(p, ' ');
        int len = e ? e - p : (int)strlen(p);
        if (len == n && !memcmp(p, w, n)) return true;
        if (!e) break;
        p = e + 1;
    }
    return false;
}

static const char *base_name(const char *p) {
    const char *s = strrchr(p, '/');
    return s && s[1] ? s + 1 : p;
}

static int lang_of(const char *path) {
    const char *name = base_name(path), *dot = strrchr(name, '.');
    for (int i = 1; i < L_OUTPUT; i++) {
        if (word_in(langs[i].exts, name, strlen(name))) return i;
        if (dot && dot != name && word_in(langs[i].exts, dot, strlen(dot))) return i;
    }
    if (dot && dot == name && word_in(langs[L_SHELL].exts, name, strlen(name))) return L_SHELL;
    return L_TEXT;
}

// --- syntax highlighting ----------------------------------------------------------------------

// What a line starts inside of (and ends inside of).
enum { S_NONE, S_COMMENT, S_TRIPLE2, S_TRIPLE1, S_TAG, S_FENCE };

static bool is_ident(char c) { return (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z') || c == '_'; }
static bool is_digit(char c) { return c >= '0' && c <= '9'; }

static void mark(uint8_t *k, int from, int to, int kind) {
    for (int i = from; i < to; i++) k[i] = kind;
}

// The end of a quoted string that starts at s[i] (the quote), or n.
static int string_end(const char *s, int n, int i, bool escapes) {
    char q = s[i];
    for (i++; i < n; i++) {
        if (escapes && s[i] == '\\') i++;
        else if (s[i] == q) return i + 1;
    }
    return n;
}

static int find(const char *s, int n, int from, const char *what) {
    int w = strlen(what);
    for (int i = from; i + w <= n; i++)
        if (!memcmp(s + i, what, w)) return i;
    return -1;
}

static int lex_xml(const char *s, int n, int state, uint8_t *k) {
    int i = 0;
    while (i < n) {
        if (state == S_COMMENT) {
            int e = find(s, n, i, "-->");
            int end = e < 0 ? n : e + 3;
            mark(k, i, end, T_COMMENT);
            i = end;
            if (e >= 0) state = S_NONE;
        } else if (state == S_TAG) {
            char c = s[i];
            if (c == '>' || (c == '/' && i + 1 < n && s[i + 1] == '>') || (c == '?' && i + 1 < n && s[i + 1] == '>')) {
                int end = c == '>' ? i + 1 : i + 2;
                mark(k, i, end, T_PUNCT);
                i = end;
                state = S_NONE;
            } else if (c == '"' || c == '\'') {
                int end = string_end(s, n, i, false);
                mark(k, i, end, T_STRING);
                i = end;
            } else if (is_ident(c) || c == ':' || c == '-') {
                int st = i;
                while (i < n && (is_ident(s[i]) || s[i] == ':' || s[i] == '-' || s[i] == '.')) i++;
                mark(k, st, i, T_ATTR);
            } else {
                k[i++] = T_PUNCT;
            }
        } else if (s[i] == '<' && find(s, n, i, "<!--") == i) {
            state = S_COMMENT;
        } else if (s[i] == '<') {
            int st = i++;
            if (i < n && (s[i] == '/' || s[i] == '?' || s[i] == '!')) i++;
            mark(k, st, i, T_PUNCT);
            st = i;
            while (i < n && (is_ident(s[i]) || s[i] == ':' || s[i] == '-' || s[i] == '.')) i++;
            mark(k, st, i, T_TAG);
            state = S_TAG;
        } else if (s[i] == '&') {
            int st = i;
            while (i < n && s[i] != ';' && s[i] != ' ' && i - st < 10) i++;
            if (i < n && s[i] == ';') i++;
            mark(k, st, i, T_CONST);
        } else {
            k[i++] = T_TEXT;
        }
    }
    return state;
}

static int lex_markdown(const char *s, int n, int state, uint8_t *k) {
    int ind = 0;
    while (ind < n && s[ind] == ' ') ind++;
    if (n - ind >= 3 && (!memcmp(s + ind, "```", 3) || !memcmp(s + ind, "~~~", 3))) {
        mark(k, 0, n, T_PUNCT);
        return state == S_FENCE ? S_NONE : S_FENCE;
    }
    if (state == S_FENCE) {
        mark(k, 0, n, T_STRING);
        return state;
    }
    if (ind < n && s[ind] == '#') {
        mark(k, 0, n, T_HEADING);
        return state;
    }
    if (ind < n && s[ind] == '>') {
        mark(k, 0, n, T_COMMENT);
        return state;
    }
    int i = ind;
    if (i + 1 < n && (s[i] == '-' || s[i] == '*' || s[i] == '+') && s[i + 1] == ' ') {
        k[i] = T_KEYWORD;
        i += 2;
    } else {
        int d = i;
        while (d < n && is_digit(s[d])) d++;
        if (d > i && d + 1 < n && s[d] == '.' && s[d + 1] == ' ') {
            mark(k, i, d + 1, T_KEYWORD);
            i = d + 2;
        }
    }
    while (i < n) {
        if (s[i] == '`') {
            int e = i + 1;
            while (e < n && s[e] != '`') e++;
            if (e < n) e++;
            mark(k, i, e, T_STRING);
            i = e;
        } else if (s[i] == '*' && i + 1 < n && s[i + 1] == '*') {
            int e = find(s, n, i + 2, "**");
            int end = e < 0 ? n : e + 2;
            mark(k, i, end, T_CONST);
            i = end;
        } else if (s[i] == '[') {
            int close = find(s, n, i, "](");
            int paren = close < 0 ? -1 : find(s, n, close, ")");
            if (paren < 0) {
                k[i++] = T_TEXT;
                continue;
            }
            mark(k, i, close + 1, T_FUNC);
            mark(k, close + 1, paren + 1, T_COMMENT);
            i = paren + 1;
        } else {
            k[i++] = T_TEXT;
        }
    }
    return state;
}

static int lex_output(const char *s, int n, uint8_t *k) {
    int kind = T_TEXT;
    char low[160];
    int m = n < (int)sizeof(low) - 1 ? n : (int)sizeof(low) - 1;
    for (int i = 0; i < m; i++) low[i] = (s[i] >= 'A' && s[i] <= 'Z') ? s[i] + 32 : s[i];
    low[m] = 0;
    if (n >= 2 && s[0] == '$' && s[1] == ' ') kind = T_FUNC;
    else if (n >= 1 && s[0] == '[') kind = strstr(low, "code 0,") || strstr(low, "finished") ? T_OK : T_COMMENT;
    else if (strstr(low, "error") || strstr(low, "not found") || strstr(low, "exception") || strstr(low, "fail") ||
             strstr(low, "can't") || strstr(low, "no such"))
        kind = T_ERROR;
    else if (strstr(low, "warning")) kind = T_WARN;
    if (n >= 1 && s[0] == '[' && strstr(low, "exited with code") && !strstr(low, "code 0,")) kind = T_ERROR;
    mark(k, 0, n, kind);
    return S_NONE;
}

// Colours one line: k[i] gets the kind of token s[i] is part of. state is what
// the line starts inside of; returns what it ends inside of.
// MATLAB: ' right after a value is the transpose operator, not a string
static bool matlab_transpose(int lang, const char *s, int i) {
    if (lang != L_MATLAB || i == 0) return false;
    char p = s[i - 1];
    return is_ident(p) || p == ')' || p == ']' || p == '}' || p == '.';
}

static int lex(int lang, const char *s, int n, int state, uint8_t *k) {
    memset(k, T_TEXT, n);
    if (lang == L_TEXT) return S_NONE;
    if (lang == L_OUTPUT) return lex_output(s, n, k);
    if (lang == L_XML) return lex_xml(s, n, state, k);
    if (lang == L_MARKDOWN) return lex_markdown(s, n, state, k);
    const struct lang *L = &langs[lang];
    int i = 0, first = 0;
    while (first < n && (s[first] == ' ' || s[first] == '\t')) first++;
    if (lang == L_CONF && first < n && s[first] == '[' && state == S_NONE) {
        mark(k, 0, n, T_HEADING);
        return S_NONE;
    }
    if (lang == L_MAKE && n > 0 && s[0] == '\t') { // a recipe: shell
        int r = lex(L_SHELL, s, n, S_NONE, k);
        (void)r;
        return S_NONE;
    }
    bool key_done = false; // L_CONF / L_MAKE: the key or target at the start was coloured
    while (i < n) {
        if (state == S_COMMENT) {
            int e = find(s, n, i, "*/");
            int end = e < 0 ? n : e + 2;
            mark(k, i, end, T_COMMENT);
            i = end;
            if (e >= 0) state = S_NONE;
            continue;
        }
        if (state == S_TRIPLE2 || state == S_TRIPLE1) {
            int e = find(s, n, i, state == S_TRIPLE2 ? "\"\"\"" : "'''");
            int end = e < 0 ? n : e + 3;
            mark(k, i, end, T_STRING);
            i = end;
            if (e >= 0) state = S_NONE;
            continue;
        }
        char c = s[i];
        if (L->preproc && c == '#' && i == first) {
            int st = i++;
            while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
            while (i < n && is_ident(s[i])) i++;
            mark(k, st, i, T_PREPROC);
            while (i < n && s[i] == ' ') i++;
            if (i < n && s[i] == '<') { // #include <file>
                int e = i;
                while (e < n && s[e] != '>') e++;
                mark(k, i, e < n ? e + 1 : n, T_STRING);
                i = e < n ? e + 1 : n;
            }
            continue;
        }
        if (L->line_comment) {
            int cl = strlen(L->line_comment);
            if (i + cl <= n && !memcmp(s + i, L->line_comment, cl) &&
                (lang != L_SHELL || i == 0 || s[i - 1] == ' ' || s[i - 1] == '\t' || s[i - 1] == ';')) {
                mark(k, i, n, T_COMMENT);
                break;
            }
        }
        if (L->block_comment && c == '/' && i + 1 < n && s[i + 1] == '*') {
            state = S_COMMENT;
            continue;
        }
        if (L->triple && i + 2 < n && (c == '"' || (c == '\'' && lang == L_PYTHON)) && s[i + 1] == c &&
            s[i + 2] == c) {
            mark(k, i, i + 3, T_STRING);
            i += 3;
            state = c == '"' ? S_TRIPLE2 : S_TRIPLE1;
            continue;
        }
        if (c == '"' || (c == '\'' && lang != L_MAKE && lang != L_CONF && !matlab_transpose(lang, s, i)) ||
            (c == '`' && lang == L_SHELL)) {
            int end = string_end(s, n, i, !(lang == L_SHELL && c == '\'') && lang != L_MATLAB);
            int kind = T_STRING;
            if (lang == L_JSON) { // a key?
                int j = end;
                while (j < n && s[j] == ' ') j++;
                if (j < n && s[j] == ':') kind = T_ATTR;
            }
            mark(k, i, end, kind);
            if (L->dollar_vars && c == '"') // variables inside double quotes
                for (int j = i; j < end; j++)
                    if (s[j] == '$' && j + 1 < end && (is_ident(s[j + 1]) || s[j + 1] == '{')) {
                        int e = j + 1;
                        if (s[e] == '{') {
                            while (e < end && s[e] != '}') e++;
                            if (e < end) e++;
                        } else
                            while (e < end && is_ident(s[e])) e++;
                        mark(k, j, e, T_ATTR);
                        j = e - 1;
                    }
            i = end;
            continue;
        }
        if (L->dollar_vars && c == '$' && i + 1 < n) {
            int e = i + 1;
            if (s[e] == '{' || s[e] == '(') {
                char close = s[e] == '{' ? '}' : ')';
                while (e < n && s[e] != close) e++;
                if (e < n) e++;
            } else if (is_ident(s[e]))
                while (e < n && is_ident(s[e])) e++;
            else
                e++;
            mark(k, i, e, T_ATTR);
            i = e;
            continue;
        }
        if (L->annotations && c == '@' && i + 1 < n && is_ident(s[i + 1])) {
            int e = i + 1;
            while (e < n && (is_ident(s[e]) || s[e] == '.')) e++;
            mark(k, i, e, T_PREPROC);
            i = e;
            continue;
        }
        if ((is_digit(c) || (c == '.' && i + 1 < n && is_digit(s[i + 1]))) && (i == 0 || !is_ident(s[i - 1]))) {
            int e = i + 1;
            while (e < n && (is_ident(s[e]) || s[e] == '.' ||
                             ((s[e] == '+' || s[e] == '-') && (s[e - 1] == 'e' || s[e - 1] == 'E') && s[i] != '0')))
                e++;
            mark(k, i, e, T_NUMBER);
            i = e;
            continue;
        }
        if (is_ident(c) || ((lang == L_CONF || lang == L_MAKE) && i == first && c == '.')) {
            int e = i + 1;
            while (e < n && (is_ident(s[e]) || ((lang == L_CONF || lang == L_MAKE) && (s[e] == '-' || s[e] == '.'))))
                e++;
            int kind = T_TEXT, len = e - i;
            int j = e;
            while (j < n && (s[j] == ' ' || s[j] == '\t')) j++;
            if ((lang == L_CONF || lang == L_MAKE) && !key_done && i == first) {
                key_done = true;
                if (j < n && (s[j] == '=' || s[j] == ':' || (s[j] == '?' || s[j] == '+'))) kind = T_ATTR;
            }
            if (kind == T_TEXT) {
                const char *w = s + i;
                char lower[32];
                if (lang == L_SQL && len < (int)sizeof(lower)) {
                    for (int x = 0; x < len; x++) lower[x] = s[i + x] >= 'A' && s[i + x] <= 'Z' ? s[i + x] + 32 : s[i + x];
                    w = lower;
                }
                if (word_in(L->keywords, w, len)) kind = T_KEYWORD;
                else if (word_in(L->types, w, len)) kind = T_TYPE;
                else if (word_in(L->consts, w, len)) kind = T_CONST;
                else if (j < n && s[j] == '(' && lang != L_MAKE && lang != L_CONF) kind = T_FUNC;
                else if ((lang == L_JAVA || lang == L_KOTLIN) && s[i] >= 'A' && s[i] <= 'Z') kind = T_TYPE;
                else if (lang == L_C && len > 2 && s[e - 2] == '_' && s[e - 1] == 't') kind = T_TYPE;
                else if (lang == L_C || lang == L_JAVA || lang == L_KOTLIN) {
                    bool upper = len > 1;
                    for (int x = i; x < e && upper; x++) upper = !(s[x] >= 'a' && s[x] <= 'z');
                    if (upper && s[i] >= 'A' && s[i] <= 'Z') kind = T_CONST; // MACROS and CONSTANTS
                }
            }
            mark(k, i, e, kind);
            i = e;
            continue;
        }
        if (strchr("{}()[];,.:=+-*/%<>!&|^~?", c)) k[i] = T_PUNCT;
        i++;
    }
    return state;
}

// --- documents --------------------------------------------------------------------------------

struct edit { // one undoable change: at pos, del was replaced by ins
    int pos;
    char *del, *ins;
    int dlen, ilen;
    int cursor_before, anchor_before;
    uint64_t when;
    bool typing;
};

struct doc {
    char path[PATH_MAX];
    char *s;
    int len, cap;
    int cursor, anchor;
    int want_col; // the column Up and Down try to keep, -1 none
    int top, left; // first line shown; horizontal scroll in pixels
    int lang;
    int *lines; // where each line starts
    int nlines, lines_cap;
    uint8_t *state; // the lexer state at the start of each line, valid up to state_ok
    int state_ok;
    struct edit *edits;
    int nedits, edits_cap, undo_pos, saved_pos;
    bool readonly;
};

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void index_lines(struct doc *d) {
    int n = 1;
    for (int i = 0; i < d->len; i++) n += d->s[i] == '\n';
    if (n > d->lines_cap) {
        d->lines_cap = n + 64;
        d->lines = realloc(d->lines, d->lines_cap * sizeof(int));
        d->state = realloc(d->state, d->lines_cap);
    }
    d->lines[0] = 0;
    for (int i = 0, l = 1; i < d->len; i++)
        if (d->s[i] == '\n') d->lines[l++] = i + 1;
    d->nlines = n;
    if (d->state_ok > n) d->state_ok = n;
}

static int line_start(struct doc *d, int l) { return d->lines[l]; }
static int line_end(struct doc *d, int l) { return l + 1 < d->nlines ? d->lines[l + 1] - 1 : d->len; }

static int line_of(struct doc *d, int pos) {
    int lo = 0, hi = d->nlines - 1;
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if (d->lines[mid] <= pos) lo = mid;
        else hi = mid - 1;
    }
    return lo;
}

static uint8_t *kbuf;
static int kbuf_cap;
static uint8_t *kinds_for(int n) {
    if (n + 1 > kbuf_cap) {
        kbuf_cap = n + 256;
        kbuf = realloc(kbuf, kbuf_cap);
    }
    return kbuf;
}

// The lexer state at the start of line l (computing what is missing).
static int state_at(struct doc *d, int l) {
    if (d->state_ok == 0) {
        d->state[0] = S_NONE;
        d->state_ok = 1;
    }
    while (d->state_ok <= l) {
        int p = d->state_ok - 1, a = line_start(d, p), n = line_end(d, p) - a;
        d->state[d->state_ok] = lex(d->lang, d->s + a, n, d->state[p], kinds_for(n));
        d->state_ok++;
    }
    return d->state[l];
}

static bool doc_modified(struct doc *d) { return d->undo_pos != d->saved_pos; }

static void free_edit(struct edit *e) {
    free(e->del);
    free(e->ins);
}

static char *dup_n(const char *s, int n) {
    char *r = malloc(n + 1);
    memcpy(r, s, n);
    r[n] = 0;
    return r;
}

// Replaces dlen bytes at pos with ins; the cursor goes after it.
static void raw_replace(struct doc *d, int pos, int dlen, const char *ins, int ilen) {
    int need = d->len - dlen + ilen + 1;
    if (need > d->cap) {
        d->cap = need + need / 2 + 256;
        d->s = realloc(d->s, d->cap);
    }
    memmove(d->s + pos + ilen, d->s + pos + dlen, d->len - pos - dlen + 1);
    memcpy(d->s + pos, ins, ilen);
    d->len += ilen - dlen;
    int l = line_of(d, pos);
    if (d->state_ok > l + 1) d->state_ok = l + 1;
    index_lines(d);
    d->cursor = d->anchor = pos + ilen;
    d->want_col = -1;
}

static void doc_replace(struct doc *d, int pos, int dlen, const char *ins, int ilen, bool typing) {
    if (d->readonly || (dlen == 0 && ilen == 0)) return;
    uint64_t t = now_ms();
    struct edit *last = d->undo_pos > 0 ? &d->edits[d->undo_pos - 1] : 0;
    bool merge = typing && last && last->typing && d->undo_pos == d->nedits && d->undo_pos != d->saved_pos &&
                 dlen == 0 && last->pos + last->ilen == pos && t - last->when < 1500 && ilen == 1 &&
                 !(ins[0] == ' ' && last->ilen > 0 && last->ins[last->ilen - 1] != ' ');
    if (merge) {
        last->ins = realloc(last->ins, last->ilen + ilen + 1);
        memcpy(last->ins + last->ilen, ins, ilen);
        last->ilen += ilen;
        last->ins[last->ilen] = 0;
        last->when = t;
    } else {
        for (int i = d->undo_pos; i < d->nedits; i++) free_edit(&d->edits[i]);
        d->nedits = d->undo_pos;
        if (d->saved_pos > d->nedits) d->saved_pos = -1; // the saved state can't be reached again
        if (d->nedits == d->edits_cap) {
            d->edits_cap = d->edits_cap ? d->edits_cap * 2 : 64;
            d->edits = realloc(d->edits, d->edits_cap * sizeof(struct edit));
        }
        struct edit *e = &d->edits[d->nedits++];
        e->pos = pos;
        e->del = dup_n(d->s + pos, dlen);
        e->dlen = dlen;
        e->ins = dup_n(ins, ilen);
        e->ilen = ilen;
        e->cursor_before = d->cursor;
        e->anchor_before = d->anchor;
        e->when = t;
        e->typing = typing;
        d->undo_pos = d->nedits;
    }
    raw_replace(d, pos, dlen, ins, ilen);
}

static bool doc_undo(struct doc *d) {
    if (d->undo_pos == 0) return false;
    struct edit *e = &d->edits[--d->undo_pos];
    raw_replace(d, e->pos, e->ilen, e->del, e->dlen);
    d->cursor = e->cursor_before;
    d->anchor = e->anchor_before;
    return true;
}

static bool doc_redo(struct doc *d) {
    if (d->undo_pos == d->nedits) return false;
    struct edit *e = &d->edits[d->undo_pos++];
    raw_replace(d, e->pos, e->dlen, e->ins, e->ilen);
    return true;
}

static struct doc *doc_new(const char *path) {
    struct doc *d = calloc(1, sizeof(*d));
    snprintf(d->path, sizeof(d->path), "%s", path);
    d->cap = 256;
    d->s = malloc(d->cap);
    d->s[0] = 0;
    d->want_col = -1;
    d->lang = lang_of(path);
    index_lines(d);
    return d;
}

static void doc_free(struct doc *d) {
    for (int i = 0; i < d->nedits; i++) free_edit(&d->edits[i]);
    free(d->edits);
    free(d->s);
    free(d->lines);
    free(d->state);
    free(d);
}

static bool has_sel(struct doc *d) { return d->cursor != d->anchor; }
static int sel_start(struct doc *d) { return d->cursor < d->anchor ? d->cursor : d->anchor; }
static int sel_end(struct doc *d) { return d->cursor > d->anchor ? d->cursor : d->anchor; }

// Display columns (tabs to the next multiple of 4) between line start a and pos.
static int col_at(struct doc *d, int a, int pos) {
    int col = 0;
    for (int i = a; i < pos; i++) {
        unsigned char c = d->s[i];
        if (c == '\t') col = (col / 4 + 1) * 4;
        else if ((c & 0xC0) != 0x80) col++;
    }
    return col;
}

static int pos_at_col(struct doc *d, int l, int want) {
    int a = line_start(d, l), e = line_end(d, l), col = 0, i = a;
    while (i < e) {
        unsigned char c = d->s[i];
        int next = c == '\t' ? (col / 4 + 1) * 4 : col + 1;
        if (next > want) {
            if (want - col > next - want) i = utf8_next_pos(d->s, i); // nearer the end of this character
            break;
        }
        col = next;
        i = utf8_next_pos(d->s, i);
    }
    return i > e ? e : i;
}

static int indent_of(struct doc *d, int l) { // bytes of leading whitespace
    int a = line_start(d, l), e = line_end(d, l), i = a;
    while (i < e && (d->s[i] == ' ' || d->s[i] == '\t')) i++;
    return i - a;
}

static int word_left(struct doc *d, int pos) {
    while (pos > 0 && (d->s[pos - 1] == ' ' || d->s[pos - 1] == '\t')) pos--;
    if (pos > 0 && is_ident(d->s[pos - 1]))
        while (pos > 0 && is_ident(d->s[pos - 1])) pos--;
    else if (pos > 0)
        pos--;
    return pos;
}

static int word_right(struct doc *d, int pos) {
    if (pos < d->len && is_ident(d->s[pos]))
        while (pos < d->len && is_ident(d->s[pos])) pos++;
    else if (pos < d->len)
        pos++;
    while (pos < d->len && (d->s[pos] == ' ' || d->s[pos] == '\t')) pos++;
    return pos;
}

// The bracket matching the one at pos, or -1.
static int match_bracket(struct doc *d, int pos) {
    if (pos < 0 || pos >= d->len) return -1;
    const char *open = "([{", *close = ")]}";
    char c = d->s[pos];
    const char *o = strchr(open, c), *cl = strchr(close, c);
    if (!c || (!o && !cl)) return -1;
    char want = o ? close[o - open] : open[cl - close];
    int dir = o ? 1 : -1, depth = 0;
    for (int i = pos, steps = 0; i >= 0 && i < d->len && steps < 200000; i += dir, steps++) {
        if (d->s[i] == c) depth++;
        else if (d->s[i] == want && --depth == 0) return i;
    }
    return -1;
}

// --- the app's state --------------------------------------------------------------------------

#define MAX_TABS 32

static ui_window *win;
static ui_widget *toolbar, *tree_w, *tabs_w, *editor_w, *findbar, *find_box, *replace_box, *find_count,
    *output_box, *output_w, *statusbar;
static char project[PATH_MAX];
static struct doc *tabs[MAX_TABS];
static int ntabs, cur = -1;
static struct doc *output;
static char status_text[256];
static bool caret_on = true;
static int caret_timer = -1;
static const struct ui_font *mono, *mono_bold, *regular, *small_font;
static int cw, lh; // monospace character width, editor line height

static void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void note(const char *fmt, ...) { // to the serial log, for the boot test
    va_list ap;
    va_start(ap, fmt);
    printf("ide: ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
    fflush(stdout);
}

static void set_status(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void set_status(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(status_text, sizeof(status_text), fmt, ap);
    va_end(ap);
    if (statusbar) ui_widget_redraw(statusbar);
}

static struct doc *current(void) { return cur >= 0 && cur < ntabs ? tabs[cur] : 0; }

static void update_title(void) {
    char t[PATH_MAX + 64];
    struct doc *d = current();
    if (d)
        snprintf(t, sizeof(t), "%s%s - %s - IDE", doc_modified(d) ? "• " : "", base_name(d->path), base_name(project));
    else
        snprintf(t, sizeof(t), "%s - IDE", base_name(project));
    ui_window_set_title(win, t);
}

static void redraw_all(void) {
    ui_widget_redraw(tabs_w);
    ui_widget_redraw(editor_w);
    ui_widget_redraw(statusbar);
    ui_widget_redraw(tree_w);
    ui_widget_redraw(toolbar);
}

// --- the editor view (also used, read-only, for the output panel) -----------------------------

struct view {
    struct doc *(*doc)(void);
    bool gutter;
    bool focused, dragging, scrolling;
    int scroll_grab;
};

static struct doc *output_doc(void) { return output; }
static struct view main_view = {.doc = current, .gutter = true};
static struct view out_view = {.doc = output_doc, .gutter = false};

#define PAD_X 8
#define SCROLLBAR_W 10

static int gutter_w(struct view *v, struct doc *d) {
    if (!v->gutter) return 0;
    int digits = 1;
    for (int n = d->nlines; n >= 10; n /= 10) digits++;
    if (digits < 3) digits = 3;
    return digits * cw + 24;
}

static int rows_of(ui_widget *w) {
    int r = ui_widget_height(w) / lh;
    return r < 1 ? 1 : r;
}

static void clamp_scroll(ui_widget *w, struct doc *d) {
    int rows = rows_of(w), max_top = d->nlines - rows / 2;
    if (d->top > max_top) d->top = max_top;
    if (d->top < 0) d->top = 0;
    if (d->left < 0) d->left = 0;
}

// Scrolls so the cursor can be seen.
static void reveal(ui_widget *w, struct view *v, struct doc *d) {
    if (!d || ui_widget_width(w) <= 0) return;
    int l = line_of(d, d->cursor), rows = rows_of(w);
    if (l < d->top) d->top = l;
    if (l >= d->top + rows) d->top = l - rows + 1;
    int x = col_at(d, line_start(d, l), d->cursor) * cw;
    int text_w = ui_widget_width(w) - gutter_w(v, d) - PAD_X - SCROLLBAR_W - cw;
    if (x < d->left) d->left = x - 8 * cw;
    if (x > d->left + text_w) d->left = x - text_w + 8 * cw;
    clamp_scroll(w, d);
}

static void center_on(ui_widget *w, struct doc *d, int line) {
    d->top = line - rows_of(w) / 3;
    clamp_scroll(w, d);
}

// Find: what is searched for, compared without case.
static char needle[256];

static void draw_view(ui_widget *w, struct gfx *g, int width, int height, void *data) {
    struct view *v = data;
    struct doc *d = v->doc();
    gfx_fill(g, 0, 0, width, height, v->gutter ? C_BG : C_PANEL);
    if (!d) {
        const char *hints[] = {"No file open",
                               "",
                               "Pick a file in the tree on the left, or",
                               "Ctrl+N  New file          Ctrl+O  Open folder",
                               "Ctrl+B  Build             F5      Run",
                               "Ctrl+F  Find              Ctrl+G  Go to line",
                               "Ctrl+J  Show or hide the output"};
        int y = height / 2 - 70;
        for (int i = 0; i < 7; i++, y += 22)
            if (i == 0) gfx_text(g, (width - gfx_text_width(&ui_font_large, hints[i])) / 2, y, &ui_font_large, hints[i], C_DIM);
            else gfx_text(g, (width - gfx_text_width(mono, hints[i])) / 2, y + 8, mono, hints[i], C_LINE_NO_CUR);
        return;
    }
    int gw = gutter_w(v, d), tx = gw + PAD_X - d->left, rows = rows_of(w) + 1;
    int cl = line_of(d, d->cursor), ss = sel_start(d), se = sel_end(d);
    int bracket_a = -1, bracket_b = -1;
    if (v->focused && !has_sel(d)) {
        bracket_a = match_bracket(d, d->cursor) >= 0 ? d->cursor : d->cursor > 0 && match_bracket(d, d->cursor - 1) >= 0 ? d->cursor - 1 : -1;
        if (bracket_a >= 0) bracket_b = match_bracket(d, bracket_a);
    }
    int nlen = strlen(needle);
    struct gfx_rect old = gfx_push_clip(g, 0, 0, width - SCROLLBAR_W, height);
    for (int r = 0; r < rows; r++) {
        int l = d->top + r;
        if (l >= d->nlines) break;
        int y = r * lh, a = line_start(d, l), e = line_end(d, l), n = e - a;
        if (l == cl && v->gutter && !has_sel(d)) gfx_fill(g, 0, y, width, lh, C_CUR_LINE);
        // find matches
        if (nlen > 0 && v->gutter)
            for (int i = a; i + nlen <= e; i++)
                if (!strncasecmp(d->s + i, needle, nlen)) {
                    int x0 = col_at(d, a, i) * cw, x1 = col_at(d, a, i + nlen) * cw;
                    gfx_fill(g, tx + x0, y + 1, x1 - x0, lh - 2, C_MATCH);
                    i += nlen - 1;
                }
        // the selection (over find matches)
        if (ss < se && ss <= e && se >= a && !(se == a && ss < a)) {
            int x0 = col_at(d, a, ss > a ? ss : a) * cw, x1 = col_at(d, a, se < e ? se : e) * cw;
            if (se > e) x1 += cw / 2; // the line break
            gfx_fill(g, tx + x0, y, x1 - x0, lh, v->focused ? C_SEL : C_SEL_BLUR);
        }
        if (bracket_a >= a && bracket_a <= e) {
            int x = col_at(d, a, bracket_a) * cw;
            gfx_fill(g, tx + x, y + 1, cw, lh - 2, C_BRACKET);
        }
        if (bracket_b >= a && bracket_b <= e) {
            int x = col_at(d, a, bracket_b) * cw;
            gfx_fill(g, tx + x, y + 1, cw, lh - 2, C_BRACKET);
        }
        // the text
        int st = state_at(d, l); // before kinds_for: it may move the buffer
        uint8_t *k = kinds_for(n);
        lex(d->lang, d->s + a, n, st, k);
        int base = y + (lh + mono->ascent - mono->descent) / 2, col = 0;
        int first_col = d->left / cw - 1;
        for (int i = a; i < e;) {
            unsigned char c = d->s[i];
            int kind = k[i - a];
            if (c == '\t') {
                col = (col / 4 + 1) * 4;
                i++;
                continue;
            }
            const char *p = d->s + i;
            uint32_t ch = utf8_next(&p);
            int next = p - d->s;
            if (col >= first_col && c != ' ') {
                int x = tx + col * cw;
                if (x > width) break;
                bool bold = kind == T_KEYWORD || kind == T_HEADING;
                gfx_char(g, x, base, bold ? mono_bold : mono, ch < 32 ? '?' : ch, tok_color[kind]);
            }
            col++;
            i = next > i ? next : i + 1;
        }
    }
    // the caret
    if (v->focused && caret_on && !d->readonly && cl >= d->top && cl < d->top + rows) {
        int x = tx + col_at(d, line_start(d, cl), d->cursor) * cw;
        if (x >= gw) gfx_fill(g, x, (cl - d->top) * lh + 1, 2, lh - 2, C_CARET);
    }
    gfx_set_clip(g, old);
    // the gutter
    if (gw) {
        gfx_fill(g, 0, 0, gw, height, C_BG);
        for (int r = 0; r < rows; r++) {
            int l = d->top + r;
            if (l >= d->nlines) break;
            char num[16];
            snprintf(num, sizeof(num), "%d", l + 1);
            int x = gw - 14 - (int)strlen(num) * cw, base = r * lh + (lh + mono->ascent - mono->descent) / 2;
            gfx_text(g, x, base, mono, num, l == cl ? C_LINE_NO_CUR : C_LINE_NO);
        }
        gfx_vline(g, gw - 1, 0, height, C_BORDER);
    }
    // the scroll bar
    int total = d->nlines + rows_of(w) / 2;
    if (d->nlines > rows_of(w) - 1) {
        int th = height * rows_of(w) / total, ty = height * d->top / total;
        if (th < 24) th = 24;
        if (ty + th > height) ty = height - th;
        gfx_round_fill(g, width - SCROLLBAR_W + 2, ty + 2, SCROLLBAR_W - 4, th - 4, 3,
                       v->scrolling ? HEX(0x5A6273) : HEX(0x3A404C));
        // where the cursor is
        gfx_fill(g, width - SCROLLBAR_W, height * cl / total, SCROLLBAR_W, 2, C_CARET);
    }
}

static int pos_from_point(ui_widget *w, struct view *v, struct doc *d, int x, int y) {
    int l = d->top + (y < 0 ? -1 - (-y / lh) : y / lh);
    if (l < 0) return 0;
    if (l >= d->nlines) return d->len;
    int col = (x - gutter_w(v, d) - PAD_X + d->left + cw / 2) / cw;
    return pos_at_col(d, l, col < 0 ? 0 : col);
}

static void restart_caret(void) {
    caret_on = true;
}

static void select_word_at(struct doc *d, int pos) {
    int a = pos, b = pos;
    while (a > 0 && is_ident(d->s[a - 1])) a--;
    while (b < d->len && is_ident(d->s[b])) b++;
    if (a == b && b < d->len && d->s[b] != '\n') b++;
    d->anchor = a;
    d->cursor = b;
}

static void after_change(void);
static bool editor_key(struct doc *d, const ui_event *e);
static bool jump_to_output_line(int line);

static bool view_event(ui_widget *w, const ui_event *e, void *data) {
    struct view *v = data;
    struct doc *d = v->doc();
    switch (e->type) {
    case UI_EVENT_FOCUS:
        v->focused = true;
        restart_caret();
        ui_widget_redraw(w);
        return true;
    case UI_EVENT_BLUR:
        v->focused = false;
        v->dragging = false;
        ui_widget_redraw(w);
        return true;
    case UI_EVENT_RESIZE:
        if (d) clamp_scroll(w, d);
        return true;
    }
    if (!d) return false;
    switch (e->type) {
    case UI_EVENT_MOUSE_DOWN:
        ui_widget_focus(w);
        if (e->button != 1) return true;
        if (e->x >= ui_widget_width(w) - SCROLLBAR_W) {
            v->scrolling = true;
            d->top = (int)((long)e->y * (d->nlines + rows_of(w) / 2) / ui_widget_height(w)) - rows_of(w) / 2;
            clamp_scroll(w, d);
        } else {
            int pos = pos_from_point(w, v, d, e->x, e->y);
            if (e->clicks >= 2) {
                select_word_at(d, pos);
                if (!v->gutter) jump_to_output_line(line_of(d, pos));
            } else {
                d->cursor = pos;
                if (!(e->mods & UI_MOD_SHIFT)) d->anchor = pos;
                v->dragging = true;
            }
            d->want_col = -1;
        }
        restart_caret();
        ui_widget_redraw(w);
        ui_widget_redraw(statusbar);
        return true;
    case UI_EVENT_MOUSE_MOVE:
        if (v->scrolling) {
            d->top = (int)((long)e->y * (d->nlines + rows_of(w) / 2) / ui_widget_height(w)) - rows_of(w) / 2;
            clamp_scroll(w, d);
            ui_widget_redraw(w);
        } else if (v->dragging) {
            d->cursor = pos_from_point(w, v, d, e->x, e->y);
            if (e->y < 0 || e->y > ui_widget_height(w)) reveal(w, v, d);
            ui_widget_redraw(w);
            ui_widget_redraw(statusbar);
        }
        return true;
    case UI_EVENT_MOUSE_UP:
        v->dragging = v->scrolling = false;
        ui_widget_redraw(w);
        return true;
    case UI_EVENT_WHEEL:
        if (e->mods & UI_MOD_SHIFT) d->left += e->wheel * cw * 6;
        else d->top += e->wheel * 3;
        clamp_scroll(w, d);
        ui_widget_redraw(w);
        return true;
    case UI_EVENT_KEY: {
        if (e->key == KEY_TAB && (e->mods & UI_MOD_CTRL)) return false;
        if (!v->gutter && (e->key == KEY_ENTER || e->key == KEY_KPENTER)) { // the output: go to its file:line
            jump_to_output_line(line_of(d, d->cursor));
            return true;
        }
        int before_len = d->len, before_undo = d->undo_pos;
        bool used = editor_key(d, e);
        if (!used) return false;
        restart_caret();
        reveal(w, v, d);
        if (d->len != before_len || d->undo_pos != before_undo) after_change();
        ui_widget_redraw(w);
        ui_widget_redraw(statusbar);
        return true;
    }
    }
    return false;
}

// --- editing keys ----------------------------------------------------------------------------

static void move_to(struct doc *d, int pos, bool extend) {
    d->cursor = pos < 0 ? 0 : pos > d->len ? d->len : pos;
    if (!extend) d->anchor = d->cursor;
}

static void insert_text(struct doc *d, const char *t, int n, bool typing) {
    int s = sel_start(d), e = sel_end(d);
    doc_replace(d, s, e - s, t, n, typing && s == e);
}

static void vertical(struct doc *d, int lines, bool extend) {
    int l = line_of(d, d->cursor);
    if (d->want_col < 0) d->want_col = col_at(d, line_start(d, l), d->cursor);
    int want = d->want_col, nl = l + lines;
    if (nl < 0) move_to(d, 0, extend);
    else if (nl >= d->nlines) move_to(d, d->len, extend);
    else move_to(d, pos_at_col(d, nl, want), extend);
    d->want_col = want;
}

static const char *close_for(char c) {
    switch (c) {
    case '(': return ")";
    case '[': return "]";
    case '{': return "}";
    }
    return 0;
}

static int lines_of_selection(struct doc *d, int *first) {
    int a = line_of(d, sel_start(d)), b = line_of(d, sel_end(d));
    if (b > a && sel_end(d) == line_start(d, b)) b--; // a selection ending at a line's start leaves it out
    *first = a;
    return b - a + 1;
}

// Replaces whole lines first..first+count-1 with text (one undo step), keeping a selection over them.
static void replace_lines(struct doc *d, int first, int count, const char *text, int n) {
    int a = line_start(d, first), b = line_end(d, first + count - 1);
    doc_replace(d, a, b - a, text, n, false);
    d->anchor = a;
    d->cursor = a + n;
}

static void indent_lines(struct doc *d, bool out) {
    int first, count = lines_of_selection(d, &first);
    int a = line_start(d, first), b = line_end(d, first + count - 1);
    char *t = malloc((b - a) + count * 4 + 1);
    int n = 0;
    for (int l = first; l < first + count; l++) {
        int ls = line_start(d, l), le = line_end(d, l), i = ls;
        if (out) {
            if (i < le && d->s[i] == '\t') i++;
            else
                for (int k = 0; k < 4 && i < le && d->s[i] == ' '; k++) i++;
        } else if (le > ls) {
            memcpy(t + n, "    ", 4);
            n += 4;
        }
        memcpy(t + n, d->s + i, le - i);
        n += le - i;
        if (l + 1 < first + count) t[n++] = '\n';
    }
    bool single = !has_sel(d);
    int keep_col = col_at(d, line_start(d, line_of(d, d->cursor)), d->cursor);
    replace_lines(d, first, count, t, n);
    if (single) { // Shift+Tab with no selection: the cursor stays in the text
        int c = keep_col + (out ? -4 : 4);
        move_to(d, pos_at_col(d, first, c < 0 ? 0 : c), false);
    }
    free(t);
}

static void toggle_comment(struct doc *d) {
    const char *mark_s = langs[d->lang].line_comment;
    if (!mark_s || d->lang == L_JSON) {
        if (d->lang == L_XML) mark_s = 0;
        else return;
    }
    int first, count = lines_of_selection(d, &first);
    const char *open = mark_s ? mark_s : "<!--", *close = mark_s ? "" : " -->";
    int ol = strlen(open), cl = strlen(close);
    bool all = true; // every non-blank line commented: uncomment
    int min_ind = 1 << 30;
    for (int l = first; l < first + count; l++) {
        int ls = line_start(d, l), le = line_end(d, l), ind = indent_of(d, l);
        if (ls + ind == le) continue;
        if (ind < min_ind) min_ind = ind;
        if (le - ls - ind < ol || memcmp(d->s + ls + ind, open, ol)) all = false;
    }
    if (min_ind == 1 << 30) return;
    int a = line_start(d, first), b = line_end(d, first + count - 1);
    char *t = malloc((b - a) + count * (ol + cl + 2) + 1);
    int n = 0;
    for (int l = first; l < first + count; l++) {
        int ls = line_start(d, l), le = line_end(d, l), ind = indent_of(d, l);
        if (ls + ind == le) {
            memcpy(t + n, d->s + ls, le - ls);
            n += le - ls;
        } else if (all) {
            memcpy(t + n, d->s + ls, ind);
            n += ind;
            int i = ls + ind + ol;
            if (i < le && d->s[i] == ' ') i++;
            int end = le;
            if (cl && end - i >= cl && !memcmp(d->s + end - cl, close, cl)) end -= cl;
            memcpy(t + n, d->s + i, end - i);
            n += end - i;
        } else {
            memcpy(t + n, d->s + ls, min_ind);
            n += min_ind;
            memcpy(t + n, open, ol);
            n += ol;
            t[n++] = ' ';
            memcpy(t + n, d->s + ls + min_ind, le - ls - min_ind);
            n += le - ls - min_ind;
            memcpy(t + n, close, cl);
            n += cl;
        }
        if (l + 1 < first + count) t[n++] = '\n';
    }
    bool single = !has_sel(d);
    int keep_col = col_at(d, line_start(d, first), d->cursor);
    replace_lines(d, first, count, t, n);
    if (single) { // no selection before: none after, the cursor stays by the same text
        int c = keep_col + (all ? -(ol + 1) : ol + 1);
        move_to(d, pos_at_col(d, first, c < 0 ? 0 : c), false);
    }
    free(t);
}

static void move_lines(struct doc *d, int dir) {
    int first, count = lines_of_selection(d, &first);
    int last = first + count - 1;
    if ((dir < 0 && first == 0) || (dir > 0 && last >= d->nlines - 1)) return;
    int a = line_start(d, dir < 0 ? first - 1 : first), b = line_end(d, dir < 0 ? last : last + 1);
    int ma = line_start(d, first), mb = line_end(d, last); // the lines that move
    int oa = dir < 0 ? line_start(d, first - 1) : line_start(d, last + 1);
    int ob = dir < 0 ? line_end(d, first - 1) : line_end(d, last + 1);
    int n = b - a;
    char *t = malloc(n + 2);
    int k = 0;
    if (dir < 0) {
        memcpy(t, d->s + ma, mb - ma), k = mb - ma;
        t[k++] = '\n';
        memcpy(t + k, d->s + oa, ob - oa), k += ob - oa;
    } else {
        memcpy(t, d->s + oa, ob - oa), k = ob - oa;
        t[k++] = '\n';
        memcpy(t + k, d->s + ma, mb - ma), k += mb - ma;
    }
    int cur_off = d->cursor - ma, anc_off = d->anchor - ma;
    doc_replace(d, a, n, t, k, false);
    int new_ma = dir < 0 ? a : a + (ob - oa) + 1;
    d->cursor = new_ma + cur_off;
    d->anchor = new_ma + anc_off;
    free(t);
}

static void copy_selection(struct doc *d, bool cut) {
    int a = sel_start(d), b = sel_end(d);
    bool whole_line = a == b;
    if (whole_line) { // no selection: the line
        int l = line_of(d, a);
        a = line_start(d, l);
        b = l + 1 < d->nlines ? line_start(d, l + 1) : line_end(d, l);
    }
    char *t = dup_n(d->s + a, b - a);
    if (whole_line && (b == a || t[b - a - 1] != '\n')) { // the last line: copy it with a line break
        t = realloc(t, b - a + 2);
        t[b - a] = '\n';
        t[b - a + 1] = 0;
    }
    ui_clipboard_set(t);
    free(t);
    if (cut && !d->readonly) {
        doc_replace(d, a, b - a, "", 0, false);
    }
}

static bool editor_key(struct doc *d, const ui_event *e) {
    bool shift = e->mods & UI_MOD_SHIFT, ctrl = e->mods & UI_MOD_CTRL, alt = e->mods & UI_MOD_ALT;
    int l = line_of(d, d->cursor);
    int ls = line_start(d, l), le = line_end(d, l);
    if (ctrl) {
        switch (e->key) {
        case KEY_A: d->anchor = 0, d->cursor = d->len; return true;
        case KEY_C: copy_selection(d, false); return true;
        case KEY_X: copy_selection(d, true); return true;
        case KEY_V: {
            if (d->readonly) return true;
            char *t = ui_clipboard_get();
            insert_text(d, t, strlen(t), false);
            free(t);
            return true;
        }
        case KEY_Z:
            if (shift) doc_redo(d);
            else doc_undo(d);
            return true;
        case KEY_Y: doc_redo(d); return true;
        case KEY_D: { // duplicate the line (or selection)
            if (d->readonly) return true;
            if (has_sel(d)) {
                int a = sel_start(d), b = sel_end(d);
                char *t = dup_n(d->s + a, b - a);
                doc_replace(d, b, 0, t, b - a, false);
                d->anchor = b;
                free(t);
                return true;
            }
            int off = d->cursor - ls;
            char *t = malloc(le - ls + 2);
            t[0] = '\n';
            memcpy(t + 1, d->s + ls, le - ls);
            doc_replace(d, le, 0, t, le - ls + 1, false);
            move_to(d, le + 1 + off, false);
            free(t);
            return true;
        }
        case KEY_K:
            if (shift && !d->readonly) { // delete the line
                int b = l + 1 < d->nlines ? line_start(d, l + 1) : le, a = ls;
                if (b == le && a > 0) a--; // the last line: take the break before it
                doc_replace(d, a, b - a, "", 0, false);
                return true;
            }
            return false;
        case 53: // Ctrl+/
            if (!d->readonly) toggle_comment(d);
            return true;
        case KEY_LEFT: move_to(d, word_left(d, d->cursor), shift); return true;
        case KEY_RIGHT: move_to(d, word_right(d, d->cursor), shift); return true;
        case KEY_HOME: move_to(d, 0, shift); return true;
        case KEY_END: move_to(d, d->len, shift); return true;
        case KEY_UP: d->top--; return true;
        case KEY_DOWN: d->top++; return true;
        case KEY_BACKSPACE:
            if (d->readonly) return true;
            if (has_sel(d)) insert_text(d, "", 0, false);
            else {
                int p = word_left(d, d->cursor);
                doc_replace(d, p, d->cursor - p, "", 0, false);
            }
            return true;
        case KEY_DELETE:
            if (d->readonly) return true;
            if (has_sel(d)) insert_text(d, "", 0, false);
            else {
                int p = word_right(d, d->cursor);
                doc_replace(d, d->cursor, p - d->cursor, "", 0, false);
            }
            return true;
        }
        return false;
    }
    if (alt && (e->key == KEY_UP || e->key == KEY_DOWN)) {
        if (!d->readonly) move_lines(d, e->key == KEY_UP ? -1 : 1);
        return true;
    }
    switch (e->key) {
    case KEY_LEFT:
        if (has_sel(d) && !shift) move_to(d, sel_start(d), false);
        else move_to(d, utf8_prev(d->s, d->cursor), shift);
        d->want_col = -1;
        return true;
    case KEY_RIGHT:
        if (has_sel(d) && !shift) move_to(d, sel_end(d), false);
        else move_to(d, d->cursor < d->len ? utf8_next_pos(d->s, d->cursor) : d->len, shift);
        d->want_col = -1;
        return true;
    case KEY_UP: vertical(d, -1, shift); return true;
    case KEY_DOWN: vertical(d, 1, shift); return true;
    case KEY_PAGEUP: vertical(d, -(rows_of(editor_w) - 2), shift), d->top -= rows_of(editor_w) - 2; return true;
    case KEY_PAGEDOWN: vertical(d, rows_of(editor_w) - 2, shift), d->top += rows_of(editor_w) - 2; return true;
    case KEY_HOME: { // the first non-blank character, then the line's start
        int first = ls + indent_of(d, l);
        move_to(d, d->cursor == first ? ls : first, shift);
        d->want_col = -1;
        return true;
    }
    case KEY_END: move_to(d, le, shift), d->want_col = -1; return true;
    case KEY_ESC:
        if (has_sel(d)) {
            d->anchor = d->cursor;
            return true;
        }
        return false;
    }
    if (d->readonly) return false;
    switch (e->key) {
    case KEY_BACKSPACE:
        if (has_sel(d)) insert_text(d, "", 0, false);
        else if (d->cursor > 0) {
            int p = utf8_prev(d->s, d->cursor), ind = indent_of(d, l);
            if (d->cursor > ls && d->cursor <= ls + ind && d->s[d->cursor - 1] == ' ') { // to the previous tab stop
                int col = col_at(d, ls, d->cursor), want = (col - 1) / 4 * 4;
                p = d->cursor;
                while (p > ls && d->s[p - 1] == ' ' && col_at(d, ls, p) > want) p--;
            } else if (d->cursor < d->len && close_for(d->s[p]) && d->s[d->cursor] == close_for(d->s[p])[0]) {
                doc_replace(d, p, 2, "", 0, false); // an empty pair
                return true;
            }
            doc_replace(d, p, d->cursor - p, "", 0, false);
        }
        return true;
    case KEY_DELETE:
        if (has_sel(d)) insert_text(d, "", 0, false);
        else if (d->cursor < d->len) doc_replace(d, d->cursor, utf8_next_pos(d->s, d->cursor) - d->cursor, "", 0, false);
        return true;
    case KEY_TAB:
        if (shift || (has_sel(d) && line_of(d, sel_start(d)) != line_of(d, sel_end(d)))) indent_lines(d, shift);
        else {
            int col = col_at(d, ls, sel_start(d)), n = 4 - col % 4;
            insert_text(d, "    ", n, false);
        }
        return true;
    case KEY_ENTER:
    case KEY_KPENTER: {
        // keep the indentation; one more level after an opening bracket (or ':' in Python)
        int ind = indent_of(d, l), cut = sel_start(d) - ls;
        if (cut < ind) ind = cut;
        char t[512];
        int n = 0;
        t[n++] = '\n';
        if (ind > 400) ind = 400;
        memcpy(t + n, d->s + ls, ind);
        n += ind;
        int p = sel_start(d) - 1;
        while (p >= ls && (d->s[p] == ' ' || d->s[p] == '\t')) p--;
        char before = p >= ls ? d->s[p] : 0, after = sel_end(d) < d->len ? d->s[sel_end(d)] : 0;
        bool opens = before == '{' || before == '(' || before == '[' || (before == ':' && d->lang == L_PYTHON) ||
                     (before == '>' && d->lang == L_XML && p > ls && d->s[p - 1] != '/' && p - 1 >= ls &&
                      !memchr(d->s + ls, '/', p - ls));
        int cursor_at = -1;
        if (opens) {
            memcpy(t + n, "    ", 4);
            n += 4;
            if (close_for(before) && after == close_for(before)[0]) { // between a pair: the closer on its own line
                cursor_at = n;
                t[n++] = '\n';
                memcpy(t + n, d->s + ls, ind);
                n += ind;
            }
        }
        int start = sel_start(d);
        insert_text(d, t, n, false);
        if (cursor_at >= 0) move_to(d, start + cursor_at, false);
        return true;
    }
    }
    if (e->ch >= 32 && e->ch != 127 && !alt) {
        char t[8];
        int n = utf8_encode(e->ch, t);
        char c = e->ch < 128 ? (char)e->ch : 0;
        // typing a closer just before the same closer steps over it
        if (!has_sel(d) && strchr(")]}", c ? c : 1) && d->cursor < d->len && d->s[d->cursor] == c && c) {
            move_to(d, d->cursor + 1, false);
            return true;
        }
        // a closer on a blank line goes back one level
        if (c == '}' && !has_sel(d) && d->cursor == le && indent_of(d, l) == le - ls && le - ls >= 4) {
            int open = -1, depth = 0;
            for (int i = ls - 1; i >= 0; i--) {
                if (d->s[i] == '}') depth++;
                else if (d->s[i] == '{' && depth-- == 0) {
                    open = i;
                    break;
                }
            }
            int ind = open >= 0 ? indent_of(d, line_of(d, open)) : le - ls - 4;
            char t2[512];
            if (ind > 500) ind = 500;
            memcpy(t2, open >= 0 ? d->s + line_start(d, line_of(d, open)) : d->s + ls, ind);
            t2[ind] = '}';
            doc_replace(d, ls, le - ls, t2, ind + 1, false);
            return true;
        }
        const char *closer = c ? close_for(c) : 0;
        bool before_word = d->cursor < d->len && is_ident(d->s[d->cursor]);
        if (closer && !has_sel(d) && !before_word && d->lang != L_TEXT && d->lang != L_MARKDOWN) {
            t[n++] = closer[0];
            insert_text(d, t, n, false);
            move_to(d, d->cursor - 1, false);
            return true;
        }
        if (closer && has_sel(d) && d->lang != L_TEXT) { // wrap the selection
            int a = sel_start(d), b = sel_end(d);
            char *w = malloc(b - a + 3);
            w[0] = c;
            memcpy(w + 1, d->s + a, b - a);
            w[b - a + 1] = closer[0];
            doc_replace(d, a, b - a, w, b - a + 2, false);
            d->anchor = a + 1;
            d->cursor = b + 1;
            free(w);
            return true;
        }
        insert_text(d, t, n, true);
        return true;
    }
    return false;
}

// --- files and tabs ---------------------------------------------------------------------------

static void refresh_tree(void);
static void tree_reveal(const char *path);

static void after_change(void) {
    update_title();
    ui_widget_redraw(tabs_w);
}

static bool load_into(struct doc *d, const char *path, char *err, int errlen) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        snprintf(err, errlen, "Can't open %s: %s", path, strerror(errno));
        return false;
    }
    struct stat st;
    if (fstat(fd, &st) == 0 && S_ISDIR(st.st_mode)) {
        close(fd);
        snprintf(err, errlen, "%s is a folder", path);
        return false;
    }
    size_t cap = 8192, len = 0;
    char *buf = malloc(cap);
    for (;;) {
        if (cap - len < 4096) buf = realloc(buf, cap *= 2);
        ssize_t n = read(fd, buf + len, cap - len - 1);
        if (n <= 0) break;
        len += n;
        if (len > 8 * 1024 * 1024) break;
    }
    close(fd);
    if (memchr(buf, 0, len < 8192 ? len : 8192)) {
        free(buf);
        snprintf(err, errlen, "%s is not a text file", base_name(path));
        return false;
    }
    // \r\n line ends are shown and saved as \n
    size_t w = 0;
    for (size_t i = 0; i < len; i++)
        if (!(buf[i] == '\r' && i + 1 < len && buf[i + 1] == '\n')) buf[w++] = buf[i];
    buf[w] = 0;
    free(d->s);
    d->s = buf;
    d->len = w;
    d->cap = cap;
    d->state_ok = 0;
    index_lines(d);
    if (d->lang == L_TEXT && d->len > 2 && !memcmp(d->s, "#!", 2) && line_end(d, 0) > 2) {
        if (strstr(d->s, "sh") && strstr(d->s, "sh") < d->s + line_end(d, 0)) d->lang = L_SHELL;
        if (strstr(d->s, "python") && strstr(d->s, "python") < d->s + line_end(d, 0)) d->lang = L_PYTHON;
        if (strstr(d->s, "ruby") && strstr(d->s, "ruby") < d->s + line_end(d, 0)) d->lang = L_RUBY;
    }
    return true;
}

static void switch_to(int i) {
    if (i < 0 || i >= ntabs) return;
    cur = i;
    update_title();
    tree_reveal(tabs[i]->path);
    redraw_all();
}

static int find_tab(const char *path) {
    for (int i = 0; i < ntabs; i++)
        if (!strcmp(tabs[i]->path, path)) return i;
    return -1;
}

// Opens path in a tab (or goes to its tab). Returns its doc, 0 on failure.
static struct doc *open_file(const char *path, bool focus) {
    char full[PATH_MAX];
    if (!realpath(path, full)) snprintf(full, sizeof(full), "%s", path);
    int i = find_tab(full);
    if (i < 0) {
        if (ntabs == MAX_TABS) {
            ui_message(win, "IDE", "Too many open files: close some tabs first.");
            return 0;
        }
        struct doc *d = doc_new(full);
        char err[PATH_MAX + 64];
        if (!load_into(d, full, err, sizeof(err))) {
            doc_free(d);
            set_status("%s", err);
            note("%s", err);
            return 0;
        }
        i = cur >= 0 ? cur + 1 : ntabs;
        memmove(tabs + i + 1, tabs + i, (ntabs - i) * sizeof(tabs[0]));
        tabs[i] = d;
        ntabs++;
        note("opened %s (%d lines, %s)", full, d->nlines, langs[d->lang].name);
        set_status("Opened %s", full);
    }
    switch_to(i);
    if (focus) ui_widget_focus(editor_w);
    return tabs[i];
}

static bool save_doc(struct doc *d) {
    FILE *f = fopen(d->path, "w");
    if (!f || fwrite(d->s, 1, d->len, f) != (size_t)d->len || fclose(f) != 0) {
        char msg[PATH_MAX + 64];
        snprintf(msg, sizeof(msg), "Can't save %s: %s", d->path, strerror(errno));
        ui_message(win, "IDE", msg);
        return false;
    }
    d->saved_pos = d->undo_pos;
    note("saved %s (%d bytes)", d->path, d->len);
    set_status("Saved %s", d->path);
    after_change();
    return true;
}

static int save_all(void) {
    int n = 0;
    for (int i = 0; i < ntabs; i++)
        if (doc_modified(tabs[i]) && save_doc(tabs[i])) n++;
    return n;
}

static void close_tab_now(int i) {
    if (i < 0 || i >= ntabs) return;
    doc_free(tabs[i]);
    memmove(tabs + i, tabs + i + 1, (ntabs - i - 1) * sizeof(tabs[0]));
    ntabs--;
    if (cur > i || cur >= ntabs) cur--;
    if (cur < 0 && ntabs) cur = 0;
    update_title();
    redraw_all();
}

static int closing_tab = -1;
static void close_answer(bool yes, void *data) {
    if (yes) close_tab_now(closing_tab);
    closing_tab = -1;
}

static void close_tab(int i) {
    if (i < 0 || i >= ntabs) return;
    if (!doc_modified(tabs[i])) {
        close_tab_now(i);
        return;
    }
    closing_tab = i;
    char q[PATH_MAX + 80];
    snprintf(q, sizeof(q), "%s has unsaved changes. Close it and discard them?", base_name(tabs[i]->path));
    ui_confirm(win, "Unsaved changes", q, "Discard", close_answer, 0);
}

static void go_to_line(struct doc *d, int line, int col) {
    if (line < 1) line = 1;
    if (line > d->nlines) line = d->nlines;
    int a = line_start(d, line - 1), e = line_end(d, line - 1);
    int pos = col > 0 ? pos_at_col(d, line - 1, col - 1) : a + indent_of(d, line - 1);
    move_to(d, pos > e ? e : pos, false);
    center_on(editor_w, d, line - 1);
    reveal(editor_w, &main_view, d);
    redraw_all();
}

// --- the project tree -------------------------------------------------------------------------

struct node {
    char *path;
    int depth;
    bool dir, open;
};

static struct node *nodes;
static int nnodes, nodes_cap, tree_sel = -1, tree_top, tree_hover = -1;
static char **open_dirs;
static int nopen_dirs;
static bool tree_focused;
#define TREE_ROW 24
#define TREE_HEAD 34

static bool dir_is_open(const char *p) {
    for (int i = 0; i < nopen_dirs; i++)
        if (!strcmp(open_dirs[i], p)) return true;
    return false;
}

static void set_dir_open(const char *p, bool open) {
    for (int i = 0; i < nopen_dirs; i++)
        if (!strcmp(open_dirs[i], p)) {
            if (!open) {
                free(open_dirs[i]);
                open_dirs[i] = open_dirs[--nopen_dirs];
            }
            return;
        }
    if (open) {
        open_dirs = realloc(open_dirs, (nopen_dirs + 1) * sizeof(char *));
        open_dirs[nopen_dirs++] = strdup(p);
    }
}

struct entry {
    char *name;
    bool dir;
};

static int entry_cmp(const void *a, const void *b) {
    const struct entry *x = a, *y = b;
    if (x->dir != y->dir) return x->dir ? -1 : 1;
    return strcasecmp(x->name, y->name);
}

static void add_dir(const char *path, int depth) {
    if (depth > 12 || nnodes > 20000) return;
    DIR *dir = opendir(path);
    if (!dir) return;
    struct entry *ents = 0;
    int n = 0, cap = 0;
    struct dirent *de;
    while ((de = readdir(dir))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..") || !strcmp(de->d_name, ".git")) continue;
        char full[PATH_MAX];
        snprintf(full, sizeof(full), "%s/%s", strcmp(path, "/") ? path : "", de->d_name);
        bool is_dir = de->d_type == DT_DIR;
        if (de->d_type == 0) {
            struct stat st;
            is_dir = stat(full, &st) == 0 && S_ISDIR(st.st_mode);
        }
        if (n == cap) ents = realloc(ents, (cap = cap ? cap * 2 : 32) * sizeof(*ents));
        ents[n].name = strdup(de->d_name);
        ents[n].dir = is_dir;
        n++;
    }
    closedir(dir);
    qsort(ents, n, sizeof(*ents), entry_cmp);
    for (int i = 0; i < n; i++) {
        char full[PATH_MAX];
        snprintf(full, sizeof(full), "%s/%s", strcmp(path, "/") ? path : "", ents[i].name);
        if (nnodes == nodes_cap) nodes = realloc(nodes, (nodes_cap = nodes_cap ? nodes_cap * 2 : 256) * sizeof(*nodes));
        struct node *nd = &nodes[nnodes++];
        nd->path = strdup(full);
        nd->depth = depth;
        nd->dir = ents[i].dir;
        nd->open = nd->dir && dir_is_open(full);
        if (nd->open) add_dir(full, depth + 1);
        free(ents[i].name);
    }
    free(ents);
}

static void refresh_tree(void) {
    char selected[PATH_MAX] = "";
    if (tree_sel >= 0 && tree_sel < nnodes) snprintf(selected, sizeof(selected), "%s", nodes[tree_sel].path);
    for (int i = 0; i < nnodes; i++) free(nodes[i].path);
    nnodes = 0;
    add_dir(project, 0);
    tree_sel = -1;
    for (int i = 0; i < nnodes && selected[0]; i++)
        if (!strcmp(nodes[i].path, selected)) tree_sel = i;
    if (tree_w) ui_widget_redraw(tree_w);
}

static int tree_rows(void) { return (ui_widget_height(tree_w) - TREE_HEAD) / TREE_ROW; }

static void tree_scroll_to(int i) {
    int rows = tree_rows();
    if (rows < 1) return;
    if (i < tree_top) tree_top = i;
    if (i >= tree_top + rows) tree_top = i - rows + 1;
    if (tree_top > nnodes - rows) tree_top = nnodes - rows;
    if (tree_top < 0) tree_top = 0;
}

// Opens the folders down to path and selects it.
static void tree_reveal(const char *path) {
    size_t pl = strlen(project);
    if (strncmp(path, project, pl) || (path[pl] != '/' && strcmp(project, "/"))) return;
    char p[PATH_MAX];
    snprintf(p, sizeof(p), "%s", path);
    bool changed = false;
    for (char *s = p + (strcmp(project, "/") ? pl + 1 : 1); (s = strchr(s, '/')); s++) {
        *s = 0;
        if (!dir_is_open(p)) {
            set_dir_open(p, true);
            changed = true;
        }
        *s = '/';
    }
    if (changed) refresh_tree();
    for (int i = 0; i < nnodes; i++)
        if (!strcmp(nodes[i].path, path)) {
            tree_sel = i;
            tree_scroll_to(i);
        }
    ui_widget_redraw(tree_w);
}

static void draw_file_icon(struct gfx *g, int x, int y, const char *path) {
    const struct lang *L = &langs[lang_of(path)];
    char letter[2] = {L->icon ? L->icon : 0, 0};
    uint32_t color = L->icon_color;
    if (!L->icon) { // a plain page
        gfx_round_outline(g, x + 2, y + 1, 11, 14, 2, HEX(0x8A93A3));
        gfx_hline(g, x + 5, y + 6, 5, HEX(0x8A93A3));
        gfx_hline(g, x + 5, y + 9, 5, HEX(0x8A93A3));
        return;
    }
    gfx_round_fill(g, x, y + 1, 15, 14, 3, WITH_ALPHA(color, 0x40));
    gfx_text(g, x + (15 - gfx_text_width(&ui_font_mono_bold, letter)) / 2, y + 13, &ui_font_mono_bold, letter, color);
}

static void draw_chevron(struct gfx *g, int x, int y, bool open, uint32_t c) {
    if (open) {
        gfx_line(g, x, y + 2, x + 4, y + 6, c);
        gfx_line(g, x + 4, y + 6, x + 8, y + 2, c);
    } else {
        gfx_line(g, x + 2, y, x + 6, y + 4, c);
        gfx_line(g, x + 6, y + 4, x + 2, y + 8, c);
    }
}

static void draw_tree(ui_widget *w, struct gfx *g, int width, int height, void *data) {
    gfx_fill(g, 0, 0, width, height, C_PANEL);
    char head[PATH_MAX];
    snprintf(head, sizeof(head), "%s", base_name(project));
    for (char *p = head; *p; p++)
        if (*p >= 'a' && *p <= 'z') *p -= 32;
    gfx_text_fit(g, 14, 22, small_font, head, width - 28, C_DIM);
    struct gfx_rect old = gfx_push_clip(g, 0, TREE_HEAD, width, height - TREE_HEAD);
    struct doc *d = current();
    for (int i = tree_top, y = TREE_HEAD; i < nnodes && y < height; i++, y += TREE_ROW) {
        struct node *nd = &nodes[i];
        if (i == tree_sel) gfx_fill(g, 0, y, width, TREE_ROW, tree_focused ? C_ROW_SEL : HEX(0x22262E));
        else if (i == tree_hover) gfx_fill(g, 0, y, width, TREE_ROW, C_HOVER);
        if (d && !strcmp(d->path, nd->path)) gfx_fill(g, 0, y, 2, TREE_ROW, C_ACCENT);
        int x = 10 + nd->depth * 14;
        for (int k = 0; k < nd->depth; k++) gfx_vline(g, 14 + k * 14, y, TREE_ROW, HEX(0x262A32));
        if (nd->dir) {
            draw_chevron(g, x, y + 8, nd->open, C_DIM);
            gfx_round_fill(g, x + 14, y + 6, 7, 4, 1, HEX(0xD9A949));
            gfx_round_fill(g, x + 14, y + 8, 15, 11, 2, HEX(0xD9A949));
        } else {
            draw_file_icon(g, x + 14, y + 4, nd->path);
        }
        bool modified = false;
        int t = find_tab(nd->path);
        if (t >= 0) modified = doc_modified(tabs[t]);
        gfx_text_fit(g, x + 36, y + 17, regular, base_name(nd->path), width - x - 44,
                     modified ? HEX(0xE6C06A) : C_TEXT);
    }
    gfx_set_clip(g, old);
    gfx_vline(g, width - 1, 0, height, C_BORDER);
}

static void tree_activate(int i, bool focus_editor) {
    if (i < 0 || i >= nnodes) return;
    tree_sel = i;
    if (nodes[i].dir) {
        set_dir_open(nodes[i].path, !nodes[i].open);
        refresh_tree();
    } else {
        char p[PATH_MAX];
        snprintf(p, sizeof(p), "%s", nodes[i].path);
        open_file(p, focus_editor);
    }
    ui_widget_redraw(tree_w);
}

static bool tree_event(ui_widget *w, const ui_event *e, void *data) {
    switch (e->type) {
    case UI_EVENT_FOCUS:
    case UI_EVENT_BLUR:
        tree_focused = e->type == UI_EVENT_FOCUS;
        ui_widget_redraw(w);
        return true;
    case UI_EVENT_MOUSE_DOWN: {
        ui_widget_focus(w);
        int i = e->y < TREE_HEAD ? -1 : tree_top + (e->y - TREE_HEAD) / TREE_ROW;
        if (i >= 0 && i < nnodes) tree_activate(i, !nodes[i].dir);
        return true;
    }
    case UI_EVENT_MOUSE_MOVE: {
        int i = e->y < TREE_HEAD ? -1 : tree_top + (e->y - TREE_HEAD) / TREE_ROW;
        if (i >= nnodes) i = -1;
        if (i != tree_hover) {
            tree_hover = i;
            ui_widget_redraw(w);
        }
        return true;
    }
    case UI_EVENT_LEAVE:
        tree_hover = -1;
        ui_widget_redraw(w);
        return true;
    case UI_EVENT_WHEEL:
        tree_top += e->wheel * 3;
        if (tree_top > nnodes - tree_rows()) tree_top = nnodes - tree_rows();
        if (tree_top < 0) tree_top = 0;
        ui_widget_redraw(w);
        return true;
    case UI_EVENT_KEY:
        switch (e->key) {
        case KEY_UP:
        case KEY_DOWN:
            if (!nnodes) return true;
            tree_sel = tree_sel < 0 ? 0 : tree_sel + (e->key == KEY_UP ? -1 : 1);
            if (tree_sel < 0) tree_sel = 0;
            if (tree_sel >= nnodes) tree_sel = nnodes - 1;
            tree_scroll_to(tree_sel);
            ui_widget_redraw(w);
            return true;
        case KEY_RIGHT:
        case KEY_LEFT:
            if (tree_sel >= 0 && nodes[tree_sel].dir && nodes[tree_sel].open != (e->key == KEY_RIGHT))
                tree_activate(tree_sel, false);
            else if (e->key == KEY_LEFT && tree_sel >= 0) // to the parent folder
                for (int i = tree_sel - 1; i >= 0; i--)
                    if (nodes[i].depth < nodes[tree_sel].depth) {
                        tree_sel = i;
                        tree_scroll_to(i);
                        break;
                    }
            ui_widget_redraw(w);
            return true;
        case KEY_ENTER:
        case KEY_KPENTER:
        case KEY_SPACE: tree_activate(tree_sel, true); return true;
        }
        return false;
    }
    return false;
}

// --- tabs --------------------------------------------------------------------------------------

#define TABS_H 34
static int tab_hover = -1, tab_hover_close = -1, tabs_offset;

static int tab_width(int i) {
    int w = gfx_text_width(regular, base_name(tabs[i]->path)) + 60;
    return w > 220 ? 220 : w;
}

static void tabs_layout_offset(int width) {
    int x = 0, ax = 0, aw = 0;
    for (int i = 0; i < ntabs; i++) {
        if (i == cur) ax = x, aw = tab_width(i);
        x += tab_width(i);
    }
    if (ax - tabs_offset < 0) tabs_offset = ax;
    if (ax + aw - tabs_offset > width) tabs_offset = ax + aw - width;
    if (x - tabs_offset < width) tabs_offset = x > width ? x - width : 0;
}

static void draw_tabs(ui_widget *w, struct gfx *g, int width, int height, void *data) {
    gfx_fill(g, 0, 0, width, height, C_PANEL);
    tabs_layout_offset(width);
    int x = -tabs_offset;
    for (int i = 0; i < ntabs; i++) {
        int tw = tab_width(i);
        bool active = i == cur;
        gfx_fill(g, x, 0, tw, height, active ? C_BG : i == tab_hover ? C_HOVER : C_PANEL);
        if (active) gfx_fill(g, x, 0, tw, 2, C_ACCENT);
        gfx_vline(g, x + tw - 1, 0, height, C_BORDER);
        draw_file_icon(g, x + 10, 9, tabs[i]->path);
        gfx_text_fit(g, x + 32, 22, regular, base_name(tabs[i]->path), tw - 60, active ? C_TEXT : C_DIM);
        int cx = x + tw - 22, cy = height / 2;
        if (doc_modified(tabs[i]) && tab_hover_close != i) gfx_circle_fill(g, cx + 4, cy, 4, C_TEXT);
        else if (active || i == tab_hover) {
            if (tab_hover_close == i) gfx_round_fill(g, cx - 4, cy - 8, 16, 16, 4, HEX(0x3A404C));
            gfx_line(g, cx, cy - 4, cx + 8, cy + 4, C_DIM);
            gfx_line(g, cx + 8, cy - 4, cx, cy + 4, C_DIM);
        }
        x += tw;
    }
    gfx_hline(g, 0, height - 1, width, C_BORDER);
    if (cur >= 0) {
        // the active tab has no line below, so it joins the editor
        int ax = -tabs_offset;
        for (int i = 0; i < cur; i++) ax += tab_width(i);
        gfx_hline(g, ax, height - 1, tab_width(cur) - 1, C_BG);
    }
}

static int tab_at(int x, bool *on_close) {
    int tx = -tabs_offset;
    for (int i = 0; i < ntabs; i++) {
        int tw = tab_width(i);
        if (x >= tx && x < tx + tw) {
            *on_close = x >= tx + tw - 28;
            return i;
        }
        tx += tw;
    }
    return -1;
}

static bool tabs_event(ui_widget *w, const ui_event *e, void *data) {
    bool on_close = false;
    switch (e->type) {
    case UI_EVENT_MOUSE_DOWN: {
        int i = tab_at(e->x, &on_close);
        if (i < 0) return true;
        if (e->button == 3 || (e->button == 1 && on_close)) close_tab(i);
        else if (e->button == 1) {
            switch_to(i);
            ui_widget_focus(editor_w);
        }
        return true;
    }
    case UI_EVENT_MOUSE_MOVE: {
        int i = tab_at(e->x, &on_close), c = on_close ? i : -1;
        if (i != tab_hover || c != tab_hover_close) {
            tab_hover = i;
            tab_hover_close = c;
            ui_widget_redraw(w);
        }
        return true;
    }
    case UI_EVENT_LEAVE:
        tab_hover = tab_hover_close = -1;
        ui_widget_redraw(w);
        return true;
    case UI_EVENT_WHEEL:
        if (ntabs) switch_to((cur + (e->wheel > 0 ? 1 : ntabs - 1)) % ntabs);
        return true;
    }
    return false;
}

// --- running commands --------------------------------------------------------------------------

static struct {
    pid_t pid;
    int fd;
    uint64_t start;
    char what[16];
} job = {-1, -1, 0, ""};
static int problem_line = -1; // the output line F8 went to last

static void output_append(const char *s, int n) {
    struct doc *d = output;
    bool at_end = d->cursor == d->len;
    if (d->len + n > 512 * 1024) { // keep the newest half
        int cut = d->len / 2;
        while (cut < d->len && d->s[cut - 1] != '\n') cut++;
        memmove(d->s, d->s + cut, d->len - cut + 1);
        d->len -= cut;
        d->state_ok = 0;
        d->cursor = d->anchor = d->len;
        at_end = true;
    }
    d->readonly = false;
    int keep_c = d->cursor, keep_a = d->anchor;
    raw_replace(d, d->len, 0, s, n);
    d->readonly = true;
    if (at_end) {
        d->cursor = d->anchor = d->len;
        reveal(output_w, &out_view, d);
    } else {
        d->cursor = keep_c;
        d->anchor = keep_a;
    }
    ui_widget_redraw(output_w);
}

static void output_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void output_printf(const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    output_append(buf, n < (int)sizeof(buf) ? n : (int)sizeof(buf) - 1);
}

static void show_output(bool show) {
    ui_widget_set_visible(output_box, show);
    ui_widget_relayout(ui_window_content(win));
}

static void job_output(int fd, void *data) {
    char buf[4096];
    ssize_t n = read(fd, buf, sizeof(buf));
    if (n > 0) { // without colour escapes (ls colours its output) and carriage returns
        static int esc; // 1 after ESC, 2 inside ESC [ ... letter
        int k = 0;
        for (ssize_t i = 0; i < n; i++) {
            char c = buf[i];
            if (esc == 1) esc = c == '[' ? 2 : 0;
            else if (esc == 2) esc = (c >= '@' && c <= '~') ? 0 : 2;
            else if (c == 0x1b) esc = 1;
            else if (c != '\r') buf[k++] = c;
        }
        if (k) output_append(buf, k);
        return;
    }
    ui_unwatch_fd(fd);
    close(fd);
    int st = 0;
    waitpid(job.pid, &st, 0);
    uint64_t ms = now_ms() - job.start;
    if (output->len && output->s[output->len - 1] != '\n') output_append("\n", 1);
    int code = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
    if (WIFSIGNALED(st))
        output_printf("[%s stopped by signal %d after %llu.%llu s]\n\n", job.what, WTERMSIG(st),
                      (unsigned long long)ms / 1000, (unsigned long long)ms % 1000 / 100);
    else
        output_printf("[%s exited with code %d, %llu.%llu s]\n\n", job.what, code, (unsigned long long)ms / 1000,
                      (unsigned long long)ms % 1000 / 100);
    note("%s finished %d", job.what, code);
    set_status("%s %s", job.what[0] == 'b' ? "Build" : "Run", code == 0 ? "finished" : "failed");
    job.pid = -1;
    job.fd = -1;
    refresh_tree(); // a build may have made files
    ui_widget_redraw(toolbar);
}

static void start_job(const char *what, const char *cmd) {
    if (job.pid >= 0) {
        set_status("Something is still running: stop it first (Shift+F5)");
        return;
    }
    int saved = save_all();
    if (saved) set_status("Saved %d file%s", saved, saved == 1 ? "" : "s");
    show_output(true);
    int p[2];
    if (pipe(p) < 0) {
        output_printf("Can't run %s: %s\n", cmd, strerror(errno));
        return;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(p[0]);
        close(p[1]);
        output_printf("Can't run %s: %s\n", cmd, strerror(errno));
        return;
    }
    if (pid == 0) {
        setpgid(0, 0);
        if (chdir(project) < 0) _exit(126);
        int null = open("/dev/null", O_RDONLY);
        if (null >= 0) dup2(null, 0);
        dup2(p[1], 1);
        dup2(p[1], 2);
        for (int fd = 3; fd < 64; fd++) close(fd);
        execl("/bin/sh", "sh", "-c", cmd, (char *)0);
        _exit(127);
    }
    setpgid(pid, pid);
    close(p[1]);
    job.pid = pid;
    job.fd = p[0];
    job.start = now_ms();
    snprintf(job.what, sizeof(job.what), "%s", what);
    output_printf("$ %s\n", cmd);
    problem_line = output->nlines - 2;
    note("%s started: %s", what, cmd);
    set_status("%s: %s", what[0] == 'b' ? "Building" : "Running", cmd);
    ui_watch_fd(p[0], job_output, 0);
    ui_widget_redraw(toolbar);
}

static void stop_job(void) {
    if (job.pid < 0) return;
    kill(-job.pid, SIGKILL);
    kill(job.pid, SIGKILL);
    set_status("Stopped");
}

// The project's .ide file: lines of "build = command" and "run = command".
static bool config_get(const char *key, char *out, int size) {
    char path[PATH_MAX + 8], line[1024];
    snprintf(path, sizeof(path), "%s/.ide", project);
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool found = false;
    int kl = strlen(key);
    while (fgets(line, sizeof(line), f)) {
        char *s = line;
        while (*s == ' ') s++;
        if (strncmp(s, key, kl) || (s[kl] != ' ' && s[kl] != '=')) continue;
        s += kl;
        while (*s == ' ' || *s == '=') s++;
        s[strcspn(s, "\r\n")] = 0;
        snprintf(out, size, "%s", s);
        found = *s != 0;
    }
    fclose(f);
    return found;
}

static void config_set(const char *key, const char *value) {
    char path[PATH_MAX + 8], other[1024] = "", line[1024];
    const char *other_key = strcmp(key, "build") ? "build" : "run";
    bool have_other = config_get(other_key, other, sizeof(other));
    snprintf(path, sizeof(path), "%s/.ide", project);
    // keep the lines that are not build or run
    char *rest = 0;
    size_t rest_len = 0;
    FILE *f = fopen(path, "r");
    if (f) {
        while (fgets(line, sizeof(line), f)) {
            char *s = line;
            while (*s == ' ') s++;
            if ((!strncmp(s, "build", 5) && (s[5] == ' ' || s[5] == '=')) ||
                (!strncmp(s, "run", 3) && (s[3] == ' ' || s[3] == '=')))
                continue;
            size_t n = strlen(line);
            rest = realloc(rest, rest_len + n + 1);
            memcpy(rest + rest_len, line, n + 1);
            rest_len += n;
        }
        fclose(f);
    }
    f = fopen(path, "w");
    if (!f) {
        set_status("Can't write %s: %s", path, strerror(errno));
        free(rest);
        return;
    }
    if (rest) fputs(rest, f);
    if (!strcmp(key, "build")) {
        if (*value) fprintf(f, "build = %s\n", value);
        if (have_other) fprintf(f, "run = %s\n", other);
    } else {
        if (have_other) fprintf(f, "build = %s\n", other);
        if (*value) fprintf(f, "run = %s\n", value);
    }
    fclose(f);
    free(rest);
    refresh_tree();
}

static bool project_has(const char *name) {
    char p[PATH_MAX + 64];
    snprintf(p, sizeof(p), "%s/%s", project, name);
    return access(p, F_OK) == 0;
}

// path relative to the project if it is inside it.
static const char *rel_path(const char *path) {
    size_t pl = strlen(project);
    if (!strcmp(project, "/")) return path + 1;
    if (!strncmp(path, project, pl) && path[pl] == '/') return path + pl + 1;
    return path;
}

// A C or C++ file that is a program (not a header)
static bool c_source(const char *path) {
    const char *dot = strrchr(path, '.');
    return dot && (!strcmp(dot, ".c") || !strcmp(dot, ".cc") || !strcmp(dot, ".cpp") || !strcmp(dot, ".cxx"));
}

// The program an assembly file is assembled into with as -x: its name
// without the extension.
static void asm_program(const char *rel, char *out, size_t n) {
    const char *dot = strrchr(base_name(rel), '.');
    snprintf(out, n, "%.*s", (int)(dot ? dot - rel : (long)strlen(rel)), rel);
}

static void build(void) {
    char cmd[1024];
    struct doc *d = current();
    if (config_get("build", cmd, sizeof(cmd))) start_job("build", cmd);
    else if (project_has("build.sh")) start_job("build", "sh build.sh");
    else if (d && d->lang == L_ASM) { // a program on its own: as -x
        char prog[PATH_MAX];
        asm_program(rel_path(d->path), prog, sizeof(prog));
        snprintf(cmd, sizeof(cmd), "as -x '%s' -o '%s'", rel_path(d->path), prog);
        start_job("build", cmd);
    } else if (d && d->lang == L_C && c_source(d->path)) { // the cc package: cc for C, c++ for C++
        char prog[PATH_MAX];
        asm_program(rel_path(d->path), prog, sizeof(prog));
        snprintf(cmd, sizeof(cmd), "cc '%s' -o '%s'", rel_path(d->path), prog);
        start_job("build", cmd);
    } else if (d && d->lang == L_CSHARP) { // the csc package: a jar next to it
        snprintf(cmd, sizeof(cmd), "csc '%s'", rel_path(d->path));
        start_job("build", cmd);
    } else {
        show_output(true);
        output_printf("Nothing to build: add a build.sh to the project, or set a build command with the gear "
                      "button.\n\n");
        set_status("No build command");
    }
}

static void run(void) {
    char cmd[PATH_MAX + 64];
    struct doc *d = current();
    if (config_get("run", cmd, sizeof(cmd))) {
        start_job("run", cmd);
        return;
    }
    if (project_has("run.sh")) {
        start_job("run", "sh run.sh");
        return;
    }
    if (!d) {
        show_output(true);
        output_printf("Nothing to run: open a file, add a run.sh, or set a run command with the gear button.\n\n");
        return;
    }
    const char *rel = rel_path(d->path), *dot = strrchr(base_name(d->path), '.');
    struct stat st;
    if (d->lang == L_SHELL) snprintf(cmd, sizeof(cmd), "sh '%s'", rel);
    else if (d->lang == L_SQL) // on a database in memory, unless the script opens one with .open
        snprintf(cmd, sizeof(cmd), "sql -header -table < '%s'", rel);
    else if (d->lang == L_SAS) snprintf(cmd, sizeof(cmd), "sable '%s'", rel); // the sable package
    else if (d->lang == L_ASM) { // assemble it, then run it
        char prog[PATH_MAX];
        asm_program(rel, prog, sizeof(prog));
        snprintf(cmd, sizeof(cmd), "as -x '%s' -o '%s' && '%s%s'", rel, prog, prog[0] == '/' ? "" : "./", prog);
    } else if (d->lang == L_C && c_source(d->path)) { // compile it, then run it
        char prog[PATH_MAX];
        asm_program(rel, prog, sizeof(prog));
        snprintf(cmd, sizeof(cmd), "cc '%s' -o '%s' && '%s%s'", rel, prog, prog[0] == '/' ? "" : "./", prog);
    } else if (d->lang == L_CSHARP) snprintf(cmd, sizeof(cmd), "csc -run '%s'", rel);
    else if (d->lang == L_MATLAB) snprintf(cmd, sizeof(cmd), "emat '%s'", rel);
    else if (d->lang == L_RUBY) snprintf(cmd, sizeof(cmd), "ruby '%s'", rel);
    else if (dot && !strcmp(dot, ".jar")) snprintf(cmd, sizeof(cmd), "java -jar '%s'", rel);
    else if (dot && (!strcmp(dot, ".class") || !strcmp(dot, ".java"))) {
        char cls[PATH_MAX], dir[PATH_MAX];
        snprintf(cls, sizeof(cls), "%.*s", (int)(dot - base_name(d->path)), base_name(d->path));
        snprintf(dir, sizeof(dir), "%.*s", (int)(base_name(d->path) - d->path - 1), d->path);
        if (!strcmp(dot, ".java")) { // run its compiled class, if it was built
            char c[PATH_MAX + 16];
            snprintf(c, sizeof(c), "%s/%s.class", dir, cls);
            if (access(c, F_OK) != 0) {
                show_output(true);
                output_printf("There is no %s.class next to %s: exs can't compile Java, so build it on another "
                              "computer, or set a run command with the gear button.\n\n",
                              cls, base_name(d->path));
                return;
            }
        }
        snprintf(cmd, sizeof(cmd), "java -cp '%s' %s", dir[0] ? dir : "/", cls);
    } else if (stat(d->path, &st) == 0 && (st.st_mode & S_IXUSR))
        snprintf(cmd, sizeof(cmd), "'%s'", d->path);
    else {
        show_output(true);
        output_printf("Don't know how to run %s (%s): add a run.sh, or set a run command with the gear button.\n\n",
                      base_name(d->path), langs[d->lang].name);
        set_status("No run command");
        return;
    }
    start_job("run", cmd);
}

static void config_run_answer(const char *t, void *data) {
    if (!t) return;
    config_set("run", t);
    set_status("Run command: %s", *t ? t : "(automatic)");
    note("run command set: %s", t);
}

static void config_build_answer(const char *t, void *data) {
    if (!t) return;
    config_set("build", t);
    char cur_run[1024] = "";
    config_get("run", cur_run, sizeof(cur_run));
    ui_prompt(win, "Run command", "Command for Run (F5), empty to run the open file", cur_run, config_run_answer, 0);
}

static void configure(void) {
    char b[1024] = "";
    if (!config_get("build", b, sizeof(b)) && project_has("build.sh")) snprintf(b, sizeof(b), "sh build.sh");
    ui_prompt(win, "Build command", "Command for Build (Ctrl+B), run in the project folder", b, config_build_answer, 0);
}

// "path:line[:col]" in an output line: opens the file there.
static bool jump_to_output_line(int line) {
    struct doc *o = output;
    int a = line_start(o, line), e = line_end(o, line);
    for (int i = a; i < e; i++) {
        if (o->s[i] != ':' || i + 1 >= e || !is_digit(o->s[i + 1])) continue;
        int st = i;
        while (st > a && o->s[st - 1] != ' ' && o->s[st - 1] != '\t' && o->s[st - 1] != '(' && o->s[st - 1] != '"' &&
               o->s[st - 1] != '\'')
            st--;
        if (st == i) continue;
        char name[PATH_MAX], full[PATH_MAX * 2];
        snprintf(name, sizeof(name), "%.*s", i - st, o->s + st);
        if (name[0] == '/') snprintf(full, sizeof(full), "%s", name);
        else snprintf(full, sizeof(full), "%s/%s", project, name);
        if (access(full, F_OK) != 0) continue;
        int ln = atoi(o->s + i + 1), col = 0;
        int j = i + 1;
        while (j < e && is_digit(o->s[j])) j++;
        if (j + 1 < e && o->s[j] == ':' && is_digit(o->s[j + 1])) col = atoi(o->s + j + 1);
        struct doc *d = open_file(full, true);
        if (d) {
            go_to_line(d, ln, col);
            note("goto %s:%d", base_name(full), ln);
        }
        return true;
    }
    return false;
}

// F8: the next output line that names a file:line (Shift+F8 the one before).
static void next_problem(bool back) {
    int n = output->nlines;
    for (int k = 1; k <= n; k++) {
        int l = ((problem_line + (back ? -k : k)) % n + n) % n;
        int a = line_start(output, l);
        if (output->s[a] == '$') continue; // the command itself
        if (jump_to_output_line(l)) {
            problem_line = l;
            output->anchor = line_start(output, l);
            output->cursor = line_end(output, l);
            reveal(output_w, &out_view, output);
            ui_widget_redraw(output_w);
            return;
        }
    }
    set_status("No file:line in the output");
}

// --- find and replace --------------------------------------------------------------------------

static int find_from(struct doc *d, int from, bool back) {
    int n = strlen(needle);
    if (!n || n > d->len) return -1;
    if (!back) {
        for (int k = 0; k <= d->len; k++) {
            int i = (from + k) % (d->len + 1);
            if (i + n <= d->len && !strncasecmp(d->s + i, needle, n)) return i;
        }
    } else {
        for (int k = 1; k <= d->len + 1; k++) {
            int i = ((from - k) % (d->len + 1) + d->len + 1) % (d->len + 1);
            if (i + n <= d->len && !strncasecmp(d->s + i, needle, n)) return i;
        }
    }
    return -1;
}

static void update_find_count(void) {
    struct doc *d = current();
    int n = strlen(needle), total = 0, which = 0;
    if (d && n)
        for (int i = 0; i + n <= d->len; i++)
            if (!strncasecmp(d->s + i, needle, n)) {
                total++;
                if (i <= sel_start(d)) which = total;
                i += n - 1;
            }
    char t[64];
    if (!n) t[0] = 0;
    else if (!total) snprintf(t, sizeof(t), "No results");
    else snprintf(t, sizeof(t), "%d of %d", which ? which : 1, total);
    ui_label_set_text(find_count, t);
}

static void find_next(bool back) {
    struct doc *d = current();
    if (!d || !needle[0]) return;
    int from = back ? sel_start(d) : (has_sel(d) ? sel_end(d) : d->cursor);
    int i = find_from(d, from, back);
    if (i < 0) {
        set_status("\"%s\" not found", needle);
        update_find_count();
        ui_widget_redraw(editor_w);
        return;
    }
    d->anchor = i;
    d->cursor = i + strlen(needle);
    int l = line_of(d, i);
    if (l < d->top || l >= d->top + rows_of(editor_w)) center_on(editor_w, d, l);
    reveal(editor_w, &main_view, d);
    update_find_count();
    redraw_all();
}

static void find_changed(ui_widget *w, void *data) {
    snprintf(needle, sizeof(needle), "%s", ui_textbox_text(find_box));
    struct doc *d = current();
    if (d && needle[0]) { // search as you type, from where the selection starts
        int i = find_from(d, sel_start(d), false);
        if (i >= 0) {
            d->anchor = i;
            d->cursor = i + strlen(needle);
            int l = line_of(d, i);
            if (l < d->top || l >= d->top + rows_of(editor_w)) center_on(editor_w, d, l);
            reveal(editor_w, &main_view, d);
        }
    }
    update_find_count();
    redraw_all();
}

static void find_enter(ui_widget *w, void *data) { find_next(false); }
static void find_next_clicked(ui_widget *w, void *data) { find_next(false); }
static void find_prev_clicked(ui_widget *w, void *data) { find_next(true); }

static bool selection_is_match(struct doc *d) {
    int n = strlen(needle);
    return n && sel_end(d) - sel_start(d) == n && !strncasecmp(d->s + sel_start(d), needle, n);
}

static void replace_one(ui_widget *w, void *data) {
    struct doc *d = current();
    if (!d || !needle[0]) return;
    if (!selection_is_match(d)) {
        find_next(false);
        return;
    }
    const char *r = ui_textbox_text(replace_box);
    insert_text(d, r, strlen(r), false);
    after_change();
    note("replaced 1");
    find_next(false);
}

static void replace_all(ui_widget *w, void *data) {
    struct doc *d = current();
    int n = strlen(needle);
    if (!d || !n) return;
    const char *r = ui_textbox_text(replace_box);
    int rl = strlen(r), count = 0;
    // build the new text and make it one undo step
    size_t cap = d->len + 64, len = 0;
    char *t = malloc(cap);
    for (int i = 0; i < d->len;) {
        if (i + n <= d->len && !strncasecmp(d->s + i, needle, n)) {
            if (len + rl + 1 > cap) t = realloc(t, cap = cap * 2 + rl);
            memcpy(t + len, r, rl);
            len += rl;
            i += n;
            count++;
        } else {
            if (len + 2 > cap) t = realloc(t, cap *= 2);
            t[len++] = d->s[i++];
        }
    }
    if (count) {
        int keep = d->top;
        doc_replace(d, 0, d->len, t, len, false);
        move_to(d, 0, false);
        d->top = keep;
        clamp_scroll(editor_w, d);
        after_change();
    }
    free(t);
    set_status("Replaced %d match%s", count, count == 1 ? "" : "es");
    note("replaced %d", count);
    update_find_count();
    redraw_all();
}

static void show_find(bool show, bool replace) {
    ui_widget_set_visible(findbar, show);
    ui_widget_relayout(ui_window_content(win));
    if (show) {
        struct doc *d = current();
        if (d && has_sel(d) && sel_end(d) - sel_start(d) < (int)sizeof(needle) &&
            !memchr(d->s + sel_start(d), '\n', sel_end(d) - sel_start(d))) {
            char t[256];
            snprintf(t, sizeof(t), "%.*s", sel_end(d) - sel_start(d), d->s + sel_start(d));
            ui_textbox_set_text(find_box, t);
            snprintf(needle, sizeof(needle), "%s", t);
        }
        ui_widget_focus(replace && needle[0] ? replace_box : find_box);
        update_find_count();
    } else {
        needle[0] = 0;
        ui_widget_focus(editor_w);
    }
    redraw_all();
}

static void find_close_clicked(ui_widget *w, void *data) { show_find(false, false); }

// --- toolbar and status bar --------------------------------------------------------------------

enum { B_OPEN, B_NEW, B_NEW_DIR, B_SAVE, B_BUILD, B_RUN, B_STOP, B_CONFIG, B_COUNT };
static const char *button_labels[B_COUNT] = {"Open folder", "New file", "New folder", "Save",
                                            "Build", "Run", "Stop", ""};
static int button_x[B_COUNT], button_w[B_COUNT], button_hover = -1, button_down = -1;
#define TOOLBAR_H 40

static void draw_icon(struct gfx *g, int b, int x, int cy, uint32_t c) {
    switch (b) {
    case B_OPEN:
        gfx_round_fill(g, x, cy - 5, 6, 3, 1, c);
        gfx_round_outline(g, x, cy - 3, 14, 10, 2, c);
        break;
    case B_NEW:
        gfx_round_outline(g, x + 1, cy - 7, 11, 14, 2, c);
        gfx_hline(g, x + 4, cy, 5, c);
        gfx_vline(g, x + 6, cy - 2, 5, c);
        break;
    case B_NEW_DIR:
        gfx_round_fill(g, x, cy - 5, 6, 3, 1, c);
        gfx_round_outline(g, x, cy - 3, 14, 10, 2, c);
        gfx_hline(g, x + 4, cy + 2, 6, c);
        gfx_vline(g, x + 7, cy - 1, 6, c);
        break;
    case B_SAVE:
        gfx_round_outline(g, x, cy - 7, 14, 14, 2, c);
        gfx_fill(g, x + 3, cy - 7, 8, 5, c);
        gfx_fill(g, x + 3, cy + 2, 8, 5, c);
        break;
    case B_BUILD: // a hammer
        gfx_fill(g, x + 1, cy - 6, 12, 5, c);
        gfx_fill(g, x + 6, cy - 1, 3, 9, c);
        break;
    case B_RUN:
        for (int i = 0; i < 12; i++) gfx_vline(g, x + 2 + i, cy - 7 + i / 2, 14 - i, C_GREEN);
        break;
    case B_STOP: gfx_round_fill(g, x + 1, cy - 6, 12, 12, 2, c); break;
    case B_CONFIG: // a gear
        gfx_circle_fill(g, x + 7, cy, 7, c);
        gfx_circle_fill(g, x + 7, cy, 3, C_PANEL);
        for (int k = 0; k < 4; k++) gfx_fill(g, k % 2 ? x + 5 : x - 1 + (k / 2) * 12, k % 2 ? cy - 9 + (k / 2) * 14 : cy - 2, 4, 4, c);
        break;
    }
}

static bool button_enabled(int b) {
    switch (b) {
    case B_SAVE: return current() != 0;
    case B_BUILD:
    case B_RUN: return job.pid < 0;
    case B_STOP: return job.pid >= 0;
    }
    return true;
}

static void draw_toolbar(ui_widget *w, struct gfx *g, int width, int height, void *data) {
    gfx_fill(g, 0, 0, width, height, C_PANEL);
    gfx_hline(g, 0, height - 1, width, C_BORDER);
    int x = 8;
    for (int b = 0; b < B_COUNT; b++) {
        if (b == B_BUILD || b == B_CONFIG) {
            gfx_vline(g, x + 4, 10, height - 20, C_BORDER);
            x += 12;
        }
        if (b == B_CONFIG) { // at the right
            int rx = width - 44;
            x = rx > x ? rx : x;
        }
        int tw = button_labels[b][0] ? gfx_text_width(regular, button_labels[b]) : 0;
        int bw = 14 + 16 + (tw ? 6 + tw : 0) + 8;
        if (b == B_CONFIG) bw = 34;
        button_x[b] = x;
        button_w[b] = bw;
        bool en = button_enabled(b);
        uint32_t c = en ? C_TEXT : HEX(0x4E5563);
        if (en && b == button_down) gfx_round_fill(g, x, 6, bw, height - 12, 6, HEX(0x323844));
        else if (en && b == button_hover) gfx_round_fill(g, x, 6, bw, height - 12, 6, C_HOVER);
        if (b == B_RUN && en) gfx_round_outline(g, x, 6, bw, height - 12, 6, WITH_ALPHA(C_GREEN, 0x90));
        if (b == B_STOP && en) c = C_RED;
        if (b == B_RUN && !en) {
            for (int i = 0; i < 12; i++) gfx_vline(g, x + 12 + i, height / 2 - 7 + i / 2, 14 - i, HEX(0x3E4450));
        } else
            draw_icon(g, b, x + 10, height / 2, c);
        if (tw) gfx_text(g, x + 32, height / 2 + 5, regular, button_labels[b], c);
        x += bw + 4;
    }
    // the project path, between the buttons
    int left = button_x[B_STOP] + button_w[B_STOP] + 24, right = button_x[B_CONFIG] - 16;
    if (right - left > 80) {
        const char *label = job.pid >= 0 ? (job.what[0] == 'b' ? "Building…" : "Running…") : project;
        int tw = gfx_text_width(small_font, label);
        if (tw > right - left) tw = right - left;
        gfx_text_fit(g, right - tw, height / 2 + 4, small_font, label, right - left, job.pid >= 0 ? C_GREEN : C_DIM);
    }
}

static void do_button(int b);

static bool toolbar_event(ui_widget *w, const ui_event *e, void *data) {
    int hit = -1;
    for (int b = 0; b < B_COUNT; b++)
        if (e->x >= button_x[b] && e->x < button_x[b] + button_w[b] && e->y >= 6 && e->y < TOOLBAR_H - 6) hit = b;
    switch (e->type) {
    case UI_EVENT_MOUSE_DOWN:
        if (e->button == 1) button_down = hit;
        ui_widget_redraw(w);
        return true;
    case UI_EVENT_MOUSE_UP: {
        int b = button_down;
        button_down = -1;
        ui_widget_redraw(w);
        if (b >= 0 && b == hit && button_enabled(b)) do_button(b);
        return true;
    }
    case UI_EVENT_MOUSE_MOVE:
        if (hit != button_hover) {
            button_hover = hit;
            ui_widget_redraw(w);
        }
        return true;
    case UI_EVENT_LEAVE:
        button_hover = -1;
        ui_widget_redraw(w);
        return true;
    }
    return false;
}

static void draw_statusbar(ui_widget *w, struct gfx *g, int width, int height, void *data) {
    gfx_fill(g, 0, 0, width, height, job.pid >= 0 ? HEX(0x2E6B47) : HEX(0x23272F));
    int base = height / 2 + 4;
    gfx_text_fit(g, 12, base, small_font, status_text, width / 2, C_TEXT);
    struct doc *d = current();
    if (!d) return;
    char right[160];
    int l = line_of(d, d->cursor), col = col_at(d, line_start(d, l), d->cursor) + 1;
    int sel = sel_end(d) - sel_start(d);
    if (sel)
        snprintf(right, sizeof(right), "%d selected    Ln %d, Col %d    Spaces: 4    UTF-8    %s", sel, l + 1, col,
                 langs[d->lang].name);
    else
        snprintf(right, sizeof(right), "Ln %d, Col %d    Spaces: 4    UTF-8    %s", l + 1, col, langs[d->lang].name);
    int tw = gfx_text_width(small_font, right);
    gfx_text(g, width - tw - 12, base, small_font, right, C_TEXT);
}

// --- project actions --------------------------------------------------------------------------

static bool set_project(const char *path) {
    char full[PATH_MAX];
    struct stat st;
    if (!realpath(path, full) || stat(full, &st) != 0) {
        set_status("Can't open %s: %s", path, strerror(errno));
        return false;
    }
    if (!S_ISDIR(st.st_mode)) { // a file: the project it is in, with the file open
        char dir[PATH_MAX];
        snprintf(dir, sizeof(dir), "%s", full);
        char *slash = strrchr(dir, '/');
        if (slash == dir) dir[1] = 0;
        else if (slash) *slash = 0;
        // the nearest folder above with a project file, else the file's own folder
        static const char *markers[] = {".ide", "build.sh", "run.sh", "Makefile", ".git", "PKGINFO"};
        char up[PATH_MAX], probe[PATH_MAX + 16];
        snprintf(up, sizeof(up), "%s", dir);
        for (int depth = 0; depth < 8 && strcmp(up, "/"); depth++) {
            bool found = false;
            for (unsigned k = 0; k < sizeof(markers) / sizeof(markers[0]) && !found; k++) {
                snprintf(probe, sizeof(probe), "%s/%s", up, markers[k]);
                found = access(probe, F_OK) == 0;
            }
            if (found) {
                snprintf(dir, sizeof(dir), "%s", up);
                break;
            }
            char *s2 = strrchr(up, '/');
            if (!s2 || s2 == up) break;
            *s2 = 0;
        }
        if (!set_project(dir)) return false;
        open_file(full, true);
        return true;
    }
    snprintf(project, sizeof(project), "%s", full);
    tree_top = 0;
    tree_sel = -1;
    refresh_tree();
    update_title();
    redraw_all();
    note("project %s (%d entries)", project, nnodes);
    return true;
}

static void open_folder_answer(const char *t, void *data) {
    if (t && *t) set_project(t);
}

// The folder selected in the tree (or the one holding the selected file), else the project.
static void selected_folder(char *out, int size) {
    snprintf(out, size, "%s", project);
    if (tree_sel < 0 || tree_sel >= nnodes) return;
    snprintf(out, size, "%s", nodes[tree_sel].path);
    if (!nodes[tree_sel].dir) {
        char *s = strrchr(out, '/');
        if (s && s != out) *s = 0;
    }
}

static void resolve(const char *t, char *out, int size) {
    if (t[0] == '/') snprintf(out, size, "%s", t);
    else snprintf(out, size, "%s/%s", strcmp(project, "/") ? project : "", t);
}

static void new_file_answer(const char *t, void *data) {
    if (!t || !*t) return;
    char p[PATH_MAX];
    resolve(t, p, sizeof(p));
    if (p[strlen(p) - 1] == '/') return;
    // make the folders it is in
    for (char *s = p + 1; (s = strchr(s, '/')); s++) {
        *s = 0;
        mkdir(p, 0755);
        *s = '/';
    }
    if (access(p, F_OK) != 0) {
        FILE *f = fopen(p, "w");
        if (!f) {
            char msg[PATH_MAX + 64];
            snprintf(msg, sizeof(msg), "Can't make %s: %s", p, strerror(errno));
            ui_message(win, "New file", msg);
            return;
        }
        fclose(f);
        note("new file %s", p);
    }
    refresh_tree();
    open_file(p, true);
}

static void new_dir_answer(const char *t, void *data) {
    if (!t || !*t) return;
    char p[PATH_MAX];
    resolve(t, p, sizeof(p));
    if (mkdir(p, 0755) < 0 && errno != EEXIST) {
        char msg[PATH_MAX + 64];
        snprintf(msg, sizeof(msg), "Can't make %s: %s", p, strerror(errno));
        ui_message(win, "New folder", msg);
        return;
    }
    set_dir_open(p, true);
    refresh_tree();
    tree_reveal(p);
}

static void prompt_in_folder(const char *title, const char *label, ui_input_fn cb) {
    char dir[PATH_MAX], initial[PATH_MAX + 2];
    selected_folder(dir, sizeof(dir));
    snprintf(initial, sizeof(initial), "%s/", strcmp(dir, "/") ? rel_path(dir) : "");
    if (!strcmp(dir, project)) initial[0] = 0;
    ui_prompt(win, title, label, initial, cb, 0);
}

static void go_to_answer(const char *t, void *data) {
    struct doc *d = current();
    if (!d || !t || !*t) return;
    int line = atoi(t), col = 0;
    const char *c = strchr(t, ':');
    if (c) col = atoi(c + 1);
    go_to_line(d, line, col);
    ui_widget_focus(editor_w);
}

static void do_button(int b) {
    switch (b) {
    case B_OPEN: ui_prompt(win, "Open folder", "Folder (or file) to open", project, open_folder_answer, 0); break;
    case B_NEW: prompt_in_folder("New file", "File name, in the project", new_file_answer); break;
    case B_NEW_DIR: prompt_in_folder("New folder", "Folder name, in the project", new_dir_answer); break;
    case B_SAVE:
        if (current()) save_doc(current());
        break;
    case B_BUILD: build(); break;
    case B_RUN: run(); break;
    case B_STOP: stop_job(); break;
    case B_CONFIG: configure(); break;
    }
    redraw_all();
}

static void do_quit(void) {
    stop_job();
    ui_quit();
}

static void quit_answer(bool yes, void *data) {
    if (yes) do_quit();
}

static bool closing(ui_window *w, void *data) {
    int n = 0;
    for (int i = 0; i < ntabs; i++) n += doc_modified(tabs[i]);
    if (!n) {
        do_quit();
        return false;
    }
    char q[128];
    snprintf(q, sizeof(q), "%d file%s unsaved changes. Close the IDE and discard them?", n,
             n == 1 ? " has" : "s have");
    ui_confirm(win, "Unsaved changes", q, "Discard", quit_answer, 0);
    return false;
}

static bool window_keys(ui_window *w, const ui_event *e, void *data) {
    bool ctrl = e->mods & UI_MOD_CTRL, shift = e->mods & UI_MOD_SHIFT;
    struct doc *d = current();
    if (ui_widget_is_visible(findbar) && (e->key == KEY_ENTER || e->key == KEY_KPENTER) && shift) {
        find_next(true);
        return true;
    }
    if (e->key == KEY_ESC && ui_widget_is_visible(findbar)) {
        show_find(false, false);
        return true;
    }
    switch (e->key) {
    case KEY_F5:
        if (shift) stop_job();
        else run();
        redraw_all();
        return true;
    case KEY_F7: build(); return true;
    case KEY_F8: next_problem(shift); return true;
    case KEY_F3: find_next(shift); return true;
    }
    if (!ctrl) return false;
    switch (e->key) {
    case KEY_S:
        if (shift) {
            int n = save_all();
            set_status("Saved %d file%s", n, n == 1 ? "" : "s");
        } else if (d)
            save_doc(d);
        redraw_all();
        return true;
    case KEY_O: do_button(B_OPEN); return true;
    case KEY_N: do_button(B_NEW); return true;
    case KEY_W: close_tab(cur); return true;
    case KEY_B: build(); return true;
    case KEY_R:
        if (shift) configure();
        else run();
        return true;
    case KEY_F: show_find(true, false); return true;
    case KEY_H: show_find(true, true); return true;
    case KEY_G:
        if (d) {
            char t[32];
            snprintf(t, sizeof(t), "%d", line_of(d, d->cursor) + 1);
            ui_prompt(win, "Go to line", "Line (or line:column)", t, go_to_answer, 0);
        }
        return true;
    case KEY_J: show_output(!ui_widget_is_visible(output_box)); return true;
    case KEY_TAB:
    case KEY_PAGEDOWN:
    case KEY_PAGEUP:
        if (ntabs) {
            bool back = e->key == KEY_PAGEUP || (e->key == KEY_TAB && shift);
            switch_to((cur + (back ? ntabs - 1 : 1)) % ntabs);
            ui_widget_focus(editor_w);
        }
        return true;
    case KEY_E: // the tree
        ui_widget_focus(tree_w);
        return true;
    }
    return false;
}

static void blink(void *data) {
    caret_on = !caret_on;
    if (main_view.focused) ui_widget_redraw(editor_w);
}

// --- output panel header ----------------------------------------------------------------------

static void clear_output(ui_widget *w, void *data) {
    output->len = 0;
    output->s[0] = 0;
    output->cursor = output->anchor = output->top = 0;
    output->state_ok = 0;
    index_lines(output);
    ui_widget_redraw(output_w);
}

static void hide_output(ui_widget *w, void *data) { show_output(false); }

static ui_widget *dark_label(const char *text, bool dim) {
    ui_widget *l = ui_label(text);
    ui_label_set_color(l, dim ? C_DIM : C_TEXT);
    ui_label_set_style(l, UI_TEXT_SMALL);
    return l;
}

int main(int argc, char **argv) {
    if (ui_init() < 0) return 1;
    mono = &ui_font_mono;
    mono_bold = &ui_font_mono_bold;
    regular = ui_font(UI_TEXT_NORMAL);
    small_font = ui_font(UI_TEXT_SMALL);
    cw = gfx_char_width(mono, 'M');
    lh = mono->ascent + mono->descent + 4;
    output = doc_new("output");
    output->lang = L_OUTPUT;
    output->readonly = true;

    int sw = ui_screen_width(), sh = ui_screen_height();
    int ww = sw > 1240 ? 1180 : sw - 60, wh = sh > 820 ? 700 : sh - 110;
    if (ww < 640) ww = 640;
    if (wh < 420) wh = 420;
    win = ui_window_new("IDE", ww, wh, UI_RESIZABLE);
    ui_window_on_close(win, closing, 0);
    ui_window_on_key(win, window_keys, 0);

    ui_widget *root = ui_vbox(0, 0);
    ui_box_set_background(root, C_PANEL);
    toolbar = ui_canvas(draw_toolbar, toolbar_event, 0);
    ui_widget_set_min_size(toolbar, 0, TOOLBAR_H);
    ui_box_add(root, toolbar, false);

    ui_widget *main_row = ui_hbox(0, 0);
    tree_w = ui_canvas(draw_tree, tree_event, 0);
    ui_canvas_set_focusable(tree_w, true);
    ui_widget_set_min_size(tree_w, ww > 900 ? 240 : 190, 0);
    ui_box_add(main_row, tree_w, false);

    ui_widget *column = ui_vbox(0, 0);
    tabs_w = ui_canvas(draw_tabs, tabs_event, 0);
    ui_widget_set_min_size(tabs_w, 0, TABS_H);
    ui_box_add(column, tabs_w, false);

    findbar = ui_hbox(6, 6);
    ui_box_set_background(findbar, HEX(0x252932));
    find_box = ui_textbox("Find");
    ui_widget_set_min_size(find_box, 200, 0);
    ui_textbox_on_change(find_box, find_changed, 0);
    ui_textbox_on_enter(find_box, find_enter, 0);
    ui_box_add(findbar, find_box, false);
    find_count = dark_label("", true);
    ui_widget_set_min_size(find_count, 80, 0);
    ui_box_add(findbar, find_count, false);
    ui_box_add(findbar, ui_button("Previous", find_prev_clicked, 0), false);
    ui_box_add(findbar, ui_button("Next", find_next_clicked, 0), false);
    replace_box = ui_textbox("Replace with");
    ui_widget_set_min_size(replace_box, 160, 0);
    ui_textbox_on_enter(replace_box, replace_one, 0);
    ui_box_add(findbar, replace_box, false);
    ui_box_add(findbar, ui_button("Replace", replace_one, 0), false);
    ui_box_add(findbar, ui_button("All", replace_all, 0), false);
    ui_box_add(findbar, ui_spacer(), true);
    ui_box_add(findbar, ui_button("Close", find_close_clicked, 0), false);
    ui_widget_set_visible(findbar, false);
    ui_box_add(column, findbar, false);

    editor_w = ui_canvas(draw_view, view_event, &main_view);
    ui_canvas_set_focusable(editor_w, true);
    ui_box_add(column, editor_w, true);

    output_box = ui_vbox(0, 0);
    ui_box_set_background(output_box, C_PANEL);
    ui_widget *out_head = ui_hbox(8, 4);
    ui_box_set_background(out_head, HEX(0x1C1E24));
    ui_widget *title = dark_label("  OUTPUT", true);
    ui_box_add(out_head, title, false);
    ui_box_add(out_head, ui_spacer(), true);
    ui_box_add(out_head, ui_button("Clear", clear_output, 0), false);
    ui_box_add(out_head, ui_button("Hide", hide_output, 0), false);
    ui_box_add(output_box, out_head, false);
    output_w = ui_canvas(draw_view, view_event, &out_view);
    ui_canvas_set_focusable(output_w, true);
    ui_widget_set_min_size(output_w, 0, wh > 600 ? 170 : 120);
    ui_box_add(output_box, output_w, false);
    ui_box_add(column, output_box, false);
    ui_box_add(main_row, column, true);
    ui_box_add(root, main_row, true);

    statusbar = ui_canvas(draw_statusbar, 0, 0);
    ui_widget_set_min_size(statusbar, 0, 24);
    ui_box_add(root, statusbar, false);
    ui_window_set_content(win, root);

    const char *start = argc > 1 ? argv[1] : getenv("HOME");
    if (!start || !set_project(start)) set_project("/");
    for (int i = 2; i < argc; i++) open_file(argv[i], false);
    set_status("Ready");
    output_printf("[Build (Ctrl+B) and Run (F5) print here. Double-click a file:line to go there.]\n");
    ui_window_show(win);
    ui_widget_focus(current() ? editor_w : tree_w);
    caret_timer = ui_timer_add(530, true, blink, 0);
    note("ready %s", project);
    ui_run();
    return 0;
}
