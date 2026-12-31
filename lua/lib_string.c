// exs Lua: the string library, with Lua patterns and string.format.
#include "lua.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define ARG(i) lua_arg(L, i)
#define NARGS lua_gettop(L)

// string positions: negative counts from the end
static size_t posrelat_start(lua_Integer pos, size_t len) {
    if (pos > 0) return (size_t)pos;
    if (pos == 0) return 1;
    if (pos < -(lua_Integer)len) return 1;
    return len + (size_t)pos + 1;
}

static size_t getendpos(lua_Integer pos, size_t len) {
    if (pos > (lua_Integer)len) return len;
    if (pos >= 0) return (size_t)pos;
    if (pos < -(lua_Integer)len) return 0;
    return len + (size_t)pos + 1;
}

static int s_len(lua_State *L) {
    size_t n;
    check_lstr(L, 1, &n);
    lua_pushint(L, (lua_Integer)n);
    return 1;
}

static int s_sub(lua_State *L) {
    size_t l;
    const char *s = check_lstr(L, 1, &l);
    size_t i = posrelat_start(check_int(L, 2), l);
    size_t j = getendpos(opt_int(L, 3, -1), l);
    if (i <= j) lua_pushlstr(L, s + i - 1, j - i + 1);
    else lua_pushlstr(L, "", 0);
    return 1;
}

static int s_upper(lua_State *L) {
    size_t l;
    const char *s = check_lstr(L, 1, &l);
    Buf b = {0};
    for (size_t i = 0; i < l; i++) buf_addc(&b, (char)toupper((unsigned char)s[i]));
    lua_pushlstr(L, b.s ? b.s : "", b.n);
    buf_free(&b);
    return 1;
}

static int s_lower(lua_State *L) {
    size_t l;
    const char *s = check_lstr(L, 1, &l);
    Buf b = {0};
    for (size_t i = 0; i < l; i++) buf_addc(&b, (char)tolower((unsigned char)s[i]));
    lua_pushlstr(L, b.s ? b.s : "", b.n);
    buf_free(&b);
    return 1;
}

static int s_rep(lua_State *L) {
    size_t l, lsep;
    const char *s = check_lstr(L, 1, &l);
    lua_Integer n = check_int(L, 2);
    const char *sep = opt_lstr(L, 3, "", &lsep);
    if (n <= 0 || (l + lsep == 0)) {
        lua_pushlstr(L, "", 0);
        return 1;
    }
    if ((l + lsep) * (size_t)n / (size_t)n != l + lsep || (l + lsep) * (size_t)n > ((size_t)1 << 31))
        lib_error(L, "resulting string too large");
    Buf b = {0};
    for (lua_Integer i = 0; i < n; i++) {
        buf_add(&b, s, l);
        if (i + 1 < n) buf_add(&b, sep, lsep);
    }
    lua_pushlstr(L, b.s, b.n);
    buf_free(&b);
    return 1;
}

static int s_reverse(lua_State *L) {
    size_t l;
    const char *s = check_lstr(L, 1, &l);
    Buf b = {0};
    for (size_t i = l; i > 0; i--) buf_addc(&b, s[i - 1]);
    lua_pushlstr(L, b.s ? b.s : "", b.n);
    buf_free(&b);
    return 1;
}

static int s_byte(lua_State *L) {
    size_t l;
    const char *s = check_lstr(L, 1, &l);
    lua_Integer pi = opt_int(L, 2, 1);
    size_t i = posrelat_start(pi, l);
    size_t j = getendpos(opt_int(L, 3, (lua_Integer)i), l);
    if (i > j) return 0;
    if (j - i >= 1000000) lib_error(L, "string slice too long");
    int n = (int)(j - i) + 1;
    stack_ensure(L, n);
    for (int k = 0; k < n; k++) lua_pushint(L, (unsigned char)s[i + k - 1]);
    return n;
}

static int s_char(lua_State *L) {
    int n = NARGS;
    Buf b = {0};
    for (int i = 1; i <= n; i++) {
        lua_Integer c = check_int(L, i);
        if ((lua_Unsigned)c > 255) {
            buf_free(&b);
            arg_error(L, i, "value out of range");
        }
        buf_addc(&b, (char)c);
    }
    lua_pushlstr(L, b.s ? b.s : "", b.n);
    buf_free(&b);
    return 1;
}

// --- patterns --------------------------------------------------------------------------------

#define MAXCAPTURES 32
#define CAP_UNFINISHED (-1)
#define CAP_POSITION (-2)
#define L_ESC '%'
#define SPECIALS "^$*+?.([%-"

typedef struct MatchState {
    const char *src_init, *src_end, *p_end;
    lua_State *L;
    int matchdepth;
    int level;
    struct {
        const char *init;
        ptrdiff_t len;
    } capture[MAXCAPTURES];
} MatchState;

static const char *match(MatchState *ms, const char *s, const char *p);

static int check_capture(MatchState *ms, int l) {
    l -= '1';
    if (l < 0 || l >= ms->level || ms->capture[l].len == CAP_UNFINISHED)
        lib_error(ms->L, "invalid capture index %%%d", l + 1);
    return l;
}

static int capture_to_close(MatchState *ms) {
    int level = ms->level;
    for (level--; level >= 0; level--)
        if (ms->capture[level].len == CAP_UNFINISHED) return level;
    lib_error(ms->L, "invalid pattern capture");
}

static const char *classEnd(MatchState *ms, const char *p) {
    switch (*p++) {
    case L_ESC:
        if (p == ms->p_end) lib_error(ms->L, "malformed pattern (ends with '%%')");
        return p + 1;
    case '[':
        if (*p == '^') p++;
        do {
            if (p == ms->p_end) lib_error(ms->L, "malformed pattern (missing ']')");
            if (*(p++) == L_ESC && p < ms->p_end) p++;
        } while (*p != ']');
        return p + 1;
    default: return p;
    }
}

static int match_class(int c, int cl) {
    int res;
    switch (tolower(cl)) {
    case 'a': res = isalpha(c); break;
    case 'c': res = iscntrl(c); break;
    case 'd': res = isdigit(c); break;
    case 'g': res = isgraph(c); break;
    case 'l': res = islower(c); break;
    case 'p': res = ispunct(c); break;
    case 's': res = isspace(c); break;
    case 'u': res = isupper(c); break;
    case 'w': res = isalnum(c); break;
    case 'x': res = isxdigit(c); break;
    default: return cl == c;
    }
    if (isupper(cl)) res = !res;
    return res;
}

static int matchbracketclass(int c, const char *p, const char *ec) {
    int sig = 1;
    if (*(p + 1) == '^') {
        sig = 0;
        p++;
    }
    while (++p < ec) {
        if (*p == L_ESC) {
            p++;
            if (match_class(c, (unsigned char)*p)) return sig;
        } else if (*(p + 1) == '-' && (p + 2 < ec)) {
            p += 2;
            if ((unsigned char)*(p - 2) <= c && c <= (unsigned char)*p) return sig;
        } else if ((unsigned char)*p == c) return sig;
    }
    return !sig;
}

static int singlematch(MatchState *ms, const char *s, const char *p, const char *ep) {
    if (s >= ms->src_end) return 0;
    int c = (unsigned char)*s;
    switch (*p) {
    case '.': return 1;
    case L_ESC: return match_class(c, (unsigned char)*(p + 1));
    case '[': return matchbracketclass(c, p, ep - 1);
    default: return ((unsigned char)*p == c);
    }
}

static const char *matchbalance(MatchState *ms, const char *s, const char *p) {
    if (p >= ms->p_end - 1) lib_error(ms->L, "malformed pattern (missing arguments to '%%b')");
    if (*s != *p) return NULL;
    int b = *p, e = *(p + 1), cont = 1;
    while (++s < ms->src_end) {
        if (*s == e) {
            if (--cont == 0) return s + 1;
        } else if (*s == b) cont++;
    }
    return NULL;
}

static const char *max_expand(MatchState *ms, const char *s, const char *p, const char *ep) {
    ptrdiff_t i = 0;
    while (singlematch(ms, s + i, p, ep)) i++;
    while (i >= 0) {
        const char *res = match(ms, (s + i), ep + 1);
        if (res) return res;
        i--;
    }
    return NULL;
}

static const char *min_expand(MatchState *ms, const char *s, const char *p, const char *ep) {
    for (;;) {
        const char *res = match(ms, s, ep + 1);
        if (res != NULL) return res;
        else if (singlematch(ms, s, p, ep)) s++;
        else return NULL;
    }
}

static const char *start_capture(MatchState *ms, const char *s, const char *p, int what) {
    int level = ms->level;
    if (level >= MAXCAPTURES) lib_error(ms->L, "too many captures");
    ms->capture[level].init = s;
    ms->capture[level].len = what;
    ms->level = level + 1;
    const char *res;
    if ((res = match(ms, s, p)) == NULL) ms->level--;
    return res;
}

static const char *end_capture(MatchState *ms, const char *s, const char *p) {
    int l = capture_to_close(ms);
    ms->capture[l].len = s - ms->capture[l].init;
    const char *res;
    if ((res = match(ms, s, p)) == NULL) ms->capture[l].len = CAP_UNFINISHED;
    return res;
}

static const char *match_capture(MatchState *ms, const char *s, int l) {
    l = check_capture(ms, l);
    size_t len = (size_t)ms->capture[l].len;
    if ((size_t)(ms->src_end - s) >= len && memcmp(ms->capture[l].init, s, len) == 0) return s + len;
    return NULL;
}

static const char *match(MatchState *ms, const char *s, const char *p) {
    if (ms->matchdepth-- == 0) lib_error(ms->L, "pattern too complex");
    while (p != ms->p_end) {
        switch (*p) {
        case '(':
            if (*(p + 1) == ')') s = start_capture(ms, s, p + 2, CAP_POSITION);
            else s = start_capture(ms, s, p + 1, CAP_UNFINISHED);
            goto done;
        case ')': s = end_capture(ms, s, p + 1); goto done;
        case '$':
            if ((p + 1) != ms->p_end) goto dflt;
            s = (s == ms->src_end) ? s : NULL;
            goto done;
        case L_ESC:
            switch (*(p + 1)) {
            case 'b':
                s = matchbalance(ms, s, p + 2);
                if (s != NULL) {
                    p += 4;
                    continue;
                }
                goto done;
            case 'f': {
                p += 2;
                if (*p != '[') lib_error(ms->L, "missing '[' after '%%f' in pattern");
                const char *ep = classEnd(ms, p);
                int previous = (s == ms->src_init) ? '\0' : (unsigned char)*(s - 1);
                int current = (s < ms->src_end) ? (unsigned char)*s : '\0';
                if (!matchbracketclass(previous, p, ep - 1) && matchbracketclass(current, p, ep - 1)) {
                    p = ep;
                    continue;
                }
                s = NULL;
                goto done;
            }
            case '0': case '1': case '2': case '3': case '4':
            case '5': case '6': case '7': case '8': case '9':
                s = match_capture(ms, s, (unsigned char)*(p + 1));
                if (s != NULL) {
                    p += 2;
                    continue;
                }
                goto done;
            default: goto dflt;
            }
        default:
        dflt: {
            const char *ep = classEnd(ms, p);
            if (!singlematch(ms, s, p, ep)) {
                if (*ep == '*' || *ep == '?' || *ep == '-') {
                    p = ep + 1;
                    continue;
                }
                s = NULL;
            } else {
                switch (*ep) {
                case '?': {
                    const char *res;
                    if ((res = match(ms, s + 1, ep + 1)) != NULL) s = res;
                    else {
                        p = ep + 1;
                        continue;
                    }
                    break;
                }
                case '+': s = max_expand(ms, s + 1, p, ep); break;
                case '*': s = max_expand(ms, s, p, ep); break;
                case '-': s = min_expand(ms, s, p, ep); break;
                default:
                    s++;
                    p = ep;
                    continue;
                }
            }
            goto done;
        }
        }
    }
done:
    ms->matchdepth++;
    return s;
}

static void get_onecapture(MatchState *ms, int i, const char *s, const char *e, Value *out) {
    if (i >= ms->level) {
        if (i != 0) lib_error(ms->L, "invalid capture index %%%d", i + 1);
        setstr(out, str_new(ms->L, s, (size_t)(e - s)));
        return;
    }
    ptrdiff_t l = ms->capture[i].len;
    if (l == CAP_UNFINISHED) lib_error(ms->L, "unfinished capture");
    if (l == CAP_POSITION) setint(out, (ms->capture[i].init - ms->src_init) + 1);
    else setstr(out, str_new(ms->L, ms->capture[i].init, (size_t)l));
}

static int push_captures(MatchState *ms, const char *s, const char *e) {
    int nlevels = (ms->level == 0 && s) ? 1 : ms->level;
    stack_ensure(ms->L, nlevels);
    for (int i = 0; i < nlevels; i++) {
        Value v;
        get_onecapture(ms, i, s, e, &v);
        lua_pushvalue_v(ms->L, &v);
    }
    return nlevels;
}

static int nospecials(const char *p, size_t l) {
    for (size_t i = 0; i < l; i++)
        if (strchr(SPECIALS, p[i])) return 0;
    return 1;
}

static void prepstate(MatchState *ms, lua_State *L, const char *s, size_t ls, const char *p, size_t lp) {
    ms->L = L;
    ms->matchdepth = 200;
    ms->src_init = s;
    ms->src_end = s + ls;
    ms->p_end = p + lp;
}

static const char *lmemfind(const char *s1, size_t l1, const char *s2, size_t l2) {
    if (l2 == 0) return s1;
    if (l2 > l1) return NULL;
    l1 = l1 - l2 + 1;
    for (size_t i = 0; i < l1; i++)
        if (s1[i] == s2[0] && memcmp(s1 + i, s2, l2) == 0) return s1 + i;
    return NULL;
}

static int str_find_aux(lua_State *L, int find) {
    size_t ls, lp;
    const char *s = check_lstr(L, 1, &ls);
    const char *p = check_lstr(L, 2, &lp);
    size_t init = posrelat_start(opt_int(L, 3, 1), ls);
    if (init > ls + 1) {
        lua_pushnil(L);
        return 1;
    }
    Value *plain = ARG(4);
    if (find && ((plain && !isfalse(plain)) || nospecials(p, lp))) {
        const char *s2 = lmemfind(s + init - 1, ls - init + 1, p, lp);
        if (s2) {
            lua_pushint(L, (s2 - s) + 1);
            lua_pushint(L, (lua_Integer)((s2 - s) + (ptrdiff_t)lp));
            return 2;
        }
    } else {
        MatchState ms;
        const char *s1 = s + init - 1;
        int anchor = (*p == '^');
        if (anchor) {
            p++;
            lp--;
        }
        prepstate(&ms, L, s, ls, p, lp);
        do {
            const char *res;
            ms.level = 0;
            ms.matchdepth = 200;
            if ((res = match(&ms, s1, p)) != NULL) {
                if (find) {
                    lua_pushint(L, (s1 - s) + 1);
                    lua_pushint(L, res - s);
                    return push_captures(&ms, NULL, 0) + 2;
                }
                return push_captures(&ms, s1, res);
            }
        } while (s1++ < ms.src_end && !anchor);
    }
    lua_pushnil(L);
    return 1;
}

static int s_find(lua_State *L) { return str_find_aux(L, 1); }
static int s_match(lua_State *L) { return str_find_aux(L, 0); }

static int gmatch_aux(lua_State *L) {
    // upvalues: string, pattern, position (integer), last match end (integer or -1)
    String *s = strv(lua_upv(L, 0)), *p = strv(lua_upv(L, 1));
    lua_Integer pos = lua_upv(L, 2)->u.i, lastmatch = lua_upv(L, 3)->u.i;
    MatchState ms;
    prepstate(&ms, L, s->s, s->len, p->s, p->len);
    for (const char *src = s->s + pos; src <= ms.src_end; src++) {
        const char *e;
        ms.level = 0;
        ms.matchdepth = 200;
        if ((e = match(&ms, src, p->s)) != NULL && (lastmatch < 0 || e != s->s + lastmatch)) {
            lua_upv(L, 2)->u.i = e - s->s;
            lua_upv(L, 3)->u.i = e - s->s;
            return push_captures(&ms, src, e);
        }
    }
    return 0;
}

static int s_gmatch(lua_State *L) {
    size_t ls;
    check_lstr(L, 1, &ls);
    check_str(L, 2);
    size_t init = posrelat_start(opt_int(L, 3, 1), ls);
    if (init > ls + 1) init = ls + 1;
    lua_pushvalue_v(L, ARG(1));
    lua_pushvalue_v(L, ARG(2));
    lua_pushint(L, (lua_Integer)init - 1);
    lua_pushint(L, -1);
    lua_pushcfn(L, gmatch_aux, "gmatch_aux", 4);
    return 1;
}

static void add_s(MatchState *ms, Buf *b, const char *s, const char *e, String *news) {
    const char *p = news->s;
    size_t l = news->len;
    for (size_t i = 0; i < l; i++) {
        if (p[i] != L_ESC) buf_addc(b, p[i]);
        else {
            i++;
            if (i >= l) lib_error(ms->L, "invalid use of '%c' in replacement string", L_ESC);
            if (p[i] == L_ESC) buf_addc(b, p[i]);
            else if (isdigit((unsigned char)p[i])) {
                Value v;
                if (p[i] == '0') setstr(&v, str_new(ms->L, s, (size_t)(e - s)));
                else get_onecapture(ms, p[i] - '1', s, e, &v);
                String *str = tostring_basic(ms->L, &v);
                buf_add(b, str->s, str->len);
            } else lib_error(ms->L, "invalid use of '%c' in replacement string", L_ESC);
        }
    }
}

static int add_value(MatchState *ms, Buf *b, const char *s, const char *e, const Value *repl) {
    lua_State *L = ms->L;
    Value result;
    switch (repl->t) {
    case T_LFUNC:
    case T_CFUNC: {
        int func = L->top;
        lua_pushvalue_v(L, repl);
        int n = push_captures(ms, s, e);
        vm_call(L, func, 1);
        (void)n;
        result = S(func);
        L->top = func;
        break;
    }
    case T_TABLE: {
        Value k;
        get_onecapture(ms, 0, s, e, &k);
        vm_gettable(L, repl, &k, &result);
        break;
    }
    default:
        add_s(ms, b, s, e, strv(repl));
        return 1;
    }
    if (isfalse(&result)) {
        buf_add(b, s, (size_t)(e - s));
        return 0;
    }
    if (result.t != T_STR && !isnum(&result)) lib_error(L, "invalid replacement value (a %s)", typename_of(result.t));
    String *str = tostring_basic(L, &result);
    buf_add(b, str->s, str->len);
    return 1;
}

static int s_gsub(lua_State *L) {
    size_t srcl, lp;
    const char *src = check_lstr(L, 1, &srcl);
    const char *p = check_lstr(L, 2, &lp);
    Value *repl = ARG(3);
    int tr = repl ? repl->t : T_NIL;
    if (!(tr == T_INT || tr == T_FLT || tr == T_STR || tr == T_TABLE || tr == T_LFUNC || tr == T_CFUNC))
        type_error(L, 3, "string/function/table");
    if (tr == T_INT || tr == T_FLT) check_str(L, 3);
    Value rv = *ARG(3);
    lua_Integer max_s = opt_int(L, 4, (lua_Integer)srcl + 1);
    int anchor = (*p == '^');
    if (anchor) {
        p++;
        lp--;
    }
    const char *lastmatch = NULL;
    lua_Integer n = 0;
    MatchState ms;
    Buf b = {0};
    prepstate(&ms, L, src, srcl, p, lp);
    while (n < max_s) {
        const char *e;
        ms.level = 0;
        ms.matchdepth = 200;
        if ((e = match(&ms, src, p)) != NULL && e != lastmatch) {
            n++;
            add_value(&ms, &b, src, e, &rv);
            src = lastmatch = e;
        } else if (src < ms.src_end) buf_addc(&b, *src++);
        else break;
        if (anchor) break;
    }
    buf_add(&b, src, (size_t)(ms.src_end - src));
    lua_pushlstr(L, b.s ? b.s : "", b.n);
    buf_free(&b);
    lua_pushint(L, n);
    return 2;
}

// --- format ----------------------------------------------------------------------------------

static void addquoted(Buf *b, const char *s, size_t len) {
    buf_addc(b, '"');
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\' || c == '\n') {
            buf_addc(b, '\\');
            buf_addc(b, (char)c);
        } else if (iscntrl(c)) {
            char tmp[8];
            if (i + 1 < len && isdigit((unsigned char)s[i + 1])) snprintf(tmp, sizeof tmp, "\\%03d", c);
            else snprintf(tmp, sizeof tmp, "\\%d", c);
            buf_addstr(b, tmp);
        } else buf_addc(b, (char)c);
    }
    buf_addc(b, '"');
}

static int s_format(lua_State *L) {
    int top = NARGS, arg = 1;
    size_t sfl;
    const char *strfrmt = check_lstr(L, arg, &sfl);
    const char *strfrmt_end = strfrmt + sfl;
    Buf b = {0};
    while (strfrmt < strfrmt_end) {
        if (*strfrmt != '%') buf_addc(&b, *strfrmt++);
        else if (*++strfrmt == '%') buf_addc(&b, *strfrmt++);
        else {
            char form[32], buff[512];
            if (++arg > top) {
                buf_free(&b);
                arg_error(L, arg, "no value");
            }
            // flags, width, precision
            const char *start = strfrmt;
            while (*strfrmt && strchr("-+ #0", *strfrmt)) strfrmt++;
            for (int d = 0; d < 2 && isdigit((unsigned char)*strfrmt); d++) strfrmt++;
            if (*strfrmt == '.') {
                strfrmt++;
                for (int d = 0; d < 2 && isdigit((unsigned char)*strfrmt); d++) strfrmt++;
            }
            if (isdigit((unsigned char)*strfrmt) || strfrmt - start > 20)
                lib_error(L, "invalid conversion '%%%.*s' to 'format'", (int)(strfrmt - start + 1), start);
            size_t flen = (size_t)(strfrmt - start);
            form[0] = '%';
            memcpy(form + 1, start, flen);
            form[flen + 1] = 0;
            char conv = *strfrmt++;
            switch (conv) {
            case 'c': {
                strcat(form, "c");
                snprintf(buff, sizeof buff, form, (int)check_int(L, arg));
                buf_add(&b, buff, strlen(buff) ? strlen(buff) : 1);
                break;
            }
            case 'd':
            case 'i': {
                lua_Integer n = check_int(L, arg);
                strcat(form, "lld");
                snprintf(buff, sizeof buff, form, (long long)n);
                buf_addstr(&b, buff);
                break;
            }
            case 'u':
            case 'o':
            case 'x':
            case 'X': {
                lua_Integer n = check_int(L, arg);
                size_t fl = strlen(form);
                form[fl] = 'l';
                form[fl + 1] = 'l';
                form[fl + 2] = conv;
                form[fl + 3] = 0;
                snprintf(buff, sizeof buff, form, (unsigned long long)n);
                buf_addstr(&b, buff);
                break;
            }
            case 'a':
            case 'A':
            case 'e':
            case 'E':
            case 'f':
            case 'F':
            case 'g':
            case 'G': {
                lua_Number n = check_num(L, arg);
                size_t fl = strlen(form);
                form[fl] = conv;
                form[fl + 1] = 0;
                if (n != n || n == 1.0 / 0.0 || n == -1.0 / 0.0) {
                    // inf and nan the way Lua prints them
                    const char *t = n != n ? (conv >= 'a' ? "nan" : "NAN") : n > 0 ? (conv >= 'a' ? "inf" : "INF") : (conv >= 'a' ? "-inf" : "-INF");
                    if (n != n && __builtin_signbit(n)) t = conv >= 'a' ? "-nan" : "-NAN";
                    form[fl] = 's';
                    snprintf(buff, sizeof buff, form, t);
                } else snprintf(buff, sizeof buff, form, n);
                buf_addstr(&b, buff);
                break;
            }
            case 'q': {
                if (flen) lib_error(L, "specifier '%%q' cannot have modifiers");
                Value *v = ARG(arg);
                switch (v->t) {
                case T_STR: addquoted(&b, strv(v)->s, strv(v)->len); break;
                case T_INT:
                    if (v->u.i == INT64_MIN) buf_addstr(&b, "0x8000000000000000");
                    else {
                        snprintf(buff, sizeof buff, "%lld", (long long)v->u.i);
                        buf_addstr(&b, buff);
                    }
                    break;
                case T_FLT: {
                    double d = v->u.n;
                    if (d == 1.0 / 0.0) buf_addstr(&b, "1e9999");
                    else if (d == -1.0 / 0.0) buf_addstr(&b, "-1e9999");
                    else if (d != d) buf_addstr(&b, "(0/0)");
                    else {
                        lua_Integer i;
                        if (flt_to_int(d, &i)) snprintf(buff, sizeof buff, "%lld.0", (long long)i);
                        else snprintf(buff, sizeof buff, "%a", d);
                        if (flt_to_int(d, &i)) snprintf(buff, sizeof buff, "%a", d);
                        buf_addstr(&b, buff);
                    }
                    break;
                }
                case T_NIL: buf_addstr(&b, "nil"); break;
                case T_BOOL: buf_addstr(&b, v->u.b ? "true" : "false"); break;
                default: buf_free(&b); arg_error(L, arg, "value has no literal form");
                }
                break;
            }
            case 's': {
                String *s = tostring_meta(L, ARG(arg));
                if (flen == 0) buf_add(&b, s->s, s->len);
                else {
                    if (strlen(s->s) != s->len) arg_error(L, arg, "string contains zeros");
                    strcat(form, "s");
                    if (!strchr(form, '.') && s->len >= 100) buf_add(&b, s->s, s->len);
                    else {
                        char *big = malloc(s->len + 600);
                        sprintf(big, form, s->s);
                        buf_addstr(&b, big);
                        free(big);
                    }
                }
                break;
            }
            default:
                buf_free(&b);
                lib_error(L, "invalid conversion '%%%.*s' to 'format'", (int)(flen + 1), start);
            }
        }
    }
    lua_pushlstr(L, b.s ? b.s : "", b.n);
    buf_free(&b);
    return 1;
}

void open_string(lua_State *L) {
    static const struct LReg funcs[] = {
        {"len", s_len}, {"sub", s_sub}, {"upper", s_upper}, {"lower", s_lower}, {"rep", s_rep},
        {"reverse", s_reverse}, {"byte", s_byte}, {"char", s_char}, {"find", s_find},
        {"match", s_match}, {"gmatch", s_gmatch}, {"gsub", s_gsub}, {"format", s_format},
        {NULL, NULL},
    };
    Table *t = new_lib(L, "string", funcs);
    Table *mt = tab_new(L, 0, 2);
    Value v;
    settab(&v, t);
    set_field(L, mt, "__index", &v);
    L->G->strmeta = mt;
}
