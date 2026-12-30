// printf-style formatting with exactly rounded floating point output, so
// numbers print the same on exs (whose libc printf rounds approximately) as
// on glibc. r.h maps snprintf and vsnprintf here for the rest of R.
#define R_FMT_IMPL
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>
#include <stddef.h>

int r_snprintf(char *buf, size_t n, const char *fmt, ...);
int r_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);

// The exact decimal digits of a finite x > 0: x = 0.d1d2d3... * 10^*point.
// Returns a malloc'd string of digits without leading or trailing zeros.
static char *exact_digits(double x, int *point) {
    int e2;
    double m = frexp(x, &e2); // x = m * 2^e2, 0.5 <= m < 1
    uint64_t M = (uint64_t)ldexp(m, 53);
    int E = e2 - 53;          // x = M * 2^E
    while (M && !(M & 1)) { M >>= 1; E++; }
    // big number in base 1e9 limbs, least significant first
    int cap = 160, len = 0;
    uint32_t *d = calloc((size_t)cap, sizeof(uint32_t));
    uint64_t t = M;
    while (t) { d[len++] = (uint32_t)(t % 1000000000u); t /= 1000000000u; }
    int mul = E >= 0 ? 2 : 5, times = E >= 0 ? E : -E;
    while (times > 0) {
        // multiply by mul^k with k as large as fits
        uint32_t f = 1;
        int k = 0;
        while (k < times && (uint64_t)f * mul < 1000000000u) { f *= mul; k++; }
        uint64_t carry = 0;
        for (int i = 0; i < len; i++) {
            uint64_t v = (uint64_t)d[i] * f + carry;
            d[i] = (uint32_t)(v % 1000000000u);
            carry = v / 1000000000u;
        }
        while (carry) {
            if (len == cap) { cap *= 2; d = realloc(d, sizeof(uint32_t) * (size_t)cap); }
            d[len++] = (uint32_t)(carry % 1000000000u);
            carry /= 1000000000u;
        }
        times -= k;
    }
    // to a digit string
    char *s = malloc((size_t)len * 9 + 2);
    int sl = sprintf(s, "%u", d[len - 1]);
    for (int i = len - 2; i >= 0; i--) sl += sprintf(s + sl, "%09u", d[i]);
    free(d);
    // value = s * 10^(E<0 ? E : 0)
    int dec = E < 0 ? E : 0;
    *point = sl + dec;
    while (sl > 1 && s[sl - 1] == '0') s[--sl] = 0;
    return s;
}

// keep the first `keep` digits (keep may be <= 0), rounding half to even;
// returns a new string (maybe "" for zero) and adjusts *point on a carry
static char *round_digits(const char *s, int keep, int *point) {
    int n = (int)strlen(s);
    if (keep >= n) return strdup(s);
    char *r = malloc((size_t)(keep > 0 ? keep : 0) + 2);
    int up;
    if (keep < 0) up = 0;
    else {
        char first = s[keep];
        int rest_nonzero = 0;
        for (int i = keep + 1; i < n; i++) if (s[i] != '0') { rest_nonzero = 1; break; }
        if (first > '5' || (first == '5' && rest_nonzero)) up = 1;
        else if (first == '5') up = keep > 0 ? (s[keep - 1] - '0') & 1 : 0; // tie: to even (0 is even)
        else up = 0;
    }
    if (keep <= 0) {
        if (up || (keep == 0 && 0)) { strcpy(r, "1"); (*point)++; }
        else r[0] = 0;
        return r;
    }
    memcpy(r, s, (size_t)keep);
    r[keep] = 0;
    if (up) {
        int i = keep - 1;
        while (i >= 0 && r[i] == '9') r[i--] = '0';
        if (i < 0) {
            memmove(r + 1, r, (size_t)keep + 1);
            r[0] = '1';
            r[keep] = 0;
            (*point)++;
        } else r[i]++;
    }
    return r;
}

typedef struct { char *s; size_t n, cap; } SBuf;
static void sb_add(SBuf *b, const char *s, size_t n) {
    if (b->n + n + 1 > b->cap) {
        b->cap = (b->n + n + 1) * 2;
        b->s = realloc(b->s, b->cap);
    }
    memcpy(b->s + b->n, s, n);
    b->n += n;
    b->s[b->n] = 0;
}
static void sb_ch(SBuf *b, char c, int times) { for (int i = 0; i < times; i++) sb_add(b, &c, 1); }

// digits of |x| (finite) in %f style with prec decimals
static void fixed_body(SBuf *b, double ax, int prec, int alt) {
    if (ax == 0) {
        sb_add(b, "0", 1);
        if (prec > 0 || alt) sb_add(b, ".", 1);
        sb_ch(b, '0', prec);
        return;
    }
    int point;
    char *d = exact_digits(ax, &point);
    char *r = round_digits(d, point + prec, &point);
    free(d);
    int nd = (int)strlen(r);
    // integer part: digits before point
    if (point <= 0 || nd == 0) sb_add(b, "0", 1);
    else for (int i = 0; i < point; i++) sb_add(b, i < nd ? r + i : "0", 1);
    if (prec > 0 || alt) sb_add(b, ".", 1);
    for (int i = 0; i < prec; i++) {
        int k = point + i; // digit index
        sb_add(b, k >= 0 && k < nd ? r + k : "0", 1);
    }
    free(r);
}

static void exp_body(SBuf *b, double ax, int prec, int alt, int upper) {
    int x10 = 0;
    char *r;
    if (ax == 0) { r = strdup("0"); x10 = 0; }
    else {
        int point;
        char *d = exact_digits(ax, &point);
        r = round_digits(d, prec + 1, &point);
        free(d);
        x10 = point - 1;
    }
    int nd = (int)strlen(r);
    sb_add(b, r, 1);
    if (prec > 0 || alt) sb_add(b, ".", 1);
    for (int i = 1; i <= prec; i++) sb_add(b, i < nd ? r + i : "0", 1);
    free(r);
    char e[16];
    snprintf(e, sizeof e, "%c%c%02d", upper ? 'E' : 'e', x10 < 0 ? '-' : '+', x10 < 0 ? -x10 : x10);
    sb_add(b, e, strlen(e));
}

static void strip_zeros(SBuf *b, size_t from) {
    char *s = b->s + from;
    char *dot = strchr(s, '.');
    if (!dot) return;
    char *e = strpbrk(s, "eE");
    size_t end = e ? (size_t)(e - b->s) : b->n;
    size_t i = end;
    while (i > (size_t)(dot - b->s) + 1 && b->s[i - 1] == '0') i--;
    if (i == (size_t)(dot - b->s) + 1) i--; // drop the point too
    memmove(b->s + i, b->s + end, b->n - end + 1);
    b->n -= end - i;
}

static void format_float(SBuf *out, double x, char conv, const char *flags, int width, int prec) {
    int left = strchr(flags, '-') != NULL, plus = strchr(flags, '+') != NULL, space = strchr(flags, ' ') != NULL;
    int zero = strchr(flags, '0') != NULL, alt = strchr(flags, '#') != NULL;
    int upper = conv == 'E' || conv == 'G' || conv == 'F';
    SBuf b = {0};
    sb_add(&b, "", 0);
    int neg = signbit(x) != 0;
    double ax = fabs(x);
    if (isnan(x) || isinf(x)) {
        zero = 0;
        neg = isnan(x) ? signbit(x) != 0 : neg;
        const char *t = isnan(x) ? (upper ? "NAN" : "nan") : (upper ? "INF" : "inf");
        sb_add(&b, t, 3);
    } else {
        if (prec < 0) prec = 6;
        char c = (char)(conv | 32);
        if (c == 'f') fixed_body(&b, ax, prec, alt);
        else if (c == 'e') exp_body(&b, ax, prec, alt, upper);
        else { // g
            int P = prec == 0 ? 1 : prec;
            int X = 0;
            if (ax != 0) {
                int point;
                char *d = exact_digits(ax, &point);
                char *r = round_digits(d, P, &point);
                free(d);
                free(r);
                X = point - 1;
            }
            if (P > X && X >= -4) fixed_body(&b, ax, P - 1 - X, alt);
            else exp_body(&b, ax, P - 1, alt, upper);
            if (!alt) strip_zeros(&b, 0);
        }
    }
    const char *sign = neg ? "-" : plus ? "+" : space ? " " : "";
    int len = (int)(strlen(sign) + b.n);
    int pad = width > len ? width - len : 0;
    if (!left && !zero) sb_ch(out, ' ', pad);
    sb_add(out, sign, strlen(sign));
    if (!left && zero) sb_ch(out, '0', pad);
    sb_add(out, b.s, b.n);
    if (left) sb_ch(out, ' ', pad);
    free(b.s);
}

int r_vsnprintf(char *buf, size_t n, const char *fmt, va_list ap) {
    SBuf out = {0};
    sb_add(&out, "", 0);
    const char *p = fmt;
    while (*p) {
        if (*p != '%') {
            const char *q = strchr(p, '%');
            size_t k = q ? (size_t)(q - p) : strlen(p);
            sb_add(&out, p, k);
            p += k;
            continue;
        }
        const char *start = p++;
        char flags[8];
        int nf = 0;
        while (*p && strchr("-+ #0", *p)) { if (nf < 7) flags[nf++] = *p; p++; }
        flags[nf] = 0;
        int width = 0, prec = -1;
        if (*p == '*') { width = va_arg(ap, int); if (width < 0) { width = -width; if (nf < 7) { flags[nf++] = '-'; flags[nf] = 0; } } p++; }
        else while (*p >= '0' && *p <= '9') width = width * 10 + (*p++ - '0');
        if (*p == '.') {
            p++;
            prec = 0;
            if (*p == '*') { prec = va_arg(ap, int); p++; }
            else while (*p >= '0' && *p <= '9') prec = prec * 10 + (*p++ - '0');
        }
        int lmod = 0; // 1 l, 2 ll, 3 z, -1 h, -2 hh, 4 L
        for (;;) {
            if (*p == 'l') { lmod = lmod == 1 ? 2 : 1; p++; }
            else if (*p == 'h') { lmod = lmod == -1 ? -2 : -1; p++; }
            else if (*p == 'z' || *p == 'j' || *p == 't') { lmod = 3; p++; }
            else if (*p == 'L') { lmod = 4; p++; }
            else break;
        }
        char conv = *p ? *p++ : 0;
        char spec[64], tmp[512];
        if (conv == 'f' || conv == 'F' || conv == 'e' || conv == 'E' || conv == 'g' || conv == 'G') {
            double v = lmod == 4 ? (double)va_arg(ap, long double) : va_arg(ap, double);
            format_float(&out, v, conv, flags, width, prec);
            continue;
        }
        if (conv == '%') { sb_add(&out, "%", 1); continue; }
        // everything else: the C library, one conversion at a time
        int sl = snprintf(spec, sizeof spec, "%%%s", flags);
        if (width) sl += snprintf(spec + sl, sizeof spec - (size_t)sl, "%d", width);
        if (prec >= 0) sl += snprintf(spec + sl, sizeof spec - (size_t)sl, ".%d", prec);
        const char *mods[] = {"hh", "h", "", "l", "ll", "z", "L"};
        sl += snprintf(spec + sl, sizeof spec - (size_t)sl, "%s%c", mods[lmod + 2], conv);
        int k = 0;
        char *heap = NULL;
        switch (conv) {
        case 'd': case 'i':
            if (lmod == 2) k = snprintf(tmp, sizeof tmp, spec, va_arg(ap, long long));
            else if (lmod == 1) k = snprintf(tmp, sizeof tmp, spec, va_arg(ap, long));
            else if (lmod == 3) k = snprintf(tmp, sizeof tmp, spec, va_arg(ap, ptrdiff_t));
            else k = snprintf(tmp, sizeof tmp, spec, va_arg(ap, int));
            break;
        case 'u': case 'x': case 'X': case 'o':
            if (lmod == 2) k = snprintf(tmp, sizeof tmp, spec, va_arg(ap, unsigned long long));
            else if (lmod == 1) k = snprintf(tmp, sizeof tmp, spec, va_arg(ap, unsigned long));
            else if (lmod == 3) k = snprintf(tmp, sizeof tmp, spec, va_arg(ap, size_t));
            else k = snprintf(tmp, sizeof tmp, spec, va_arg(ap, unsigned));
            break;
        case 'c': k = snprintf(tmp, sizeof tmp, spec, va_arg(ap, int)); break;
        case 'p': k = snprintf(tmp, sizeof tmp, spec, va_arg(ap, void *)); break;
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            size_t sl2 = strlen(s);
            if (prec >= 0 && (size_t)prec < sl2) sl2 = (size_t)prec;
            int pad = width > (int)sl2 ? width - (int)sl2 : 0;
            int left = strchr(flags, '-') != NULL;
            if (!left) sb_ch(&out, ' ', pad);
            sb_add(&out, s, sl2);
            if (left) sb_ch(&out, ' ', pad);
            continue;
        }
        default:
            sb_add(&out, start, (size_t)(p - start));
            continue;
        }
        if (k >= (int)sizeof tmp) {
            heap = malloc((size_t)k + 1);
            // re-format is not possible after va_arg; numbers never get here
            k = (int)sizeof tmp - 1;
        }
        sb_add(&out, tmp, (size_t)k);
        free(heap);
    }
    int total = (int)out.n;
    if (n > 0) {
        size_t c = out.n < n - 1 ? out.n : n - 1;
        memcpy(buf, out.s, c);
        buf[c] = 0;
    }
    free(out.s);
    return total;
}

int r_snprintf(char *buf, size_t n, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = r_vsnprintf(buf, n, fmt, ap);
    va_end(ap);
    return r;
}
