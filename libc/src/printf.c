// The printf family: one formatter writing through a sink, used for
// strings, file descriptors and streams.
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <math.h>
#include "xfloat.h"

struct sink {
    void (*put)(struct sink *s, const char *p, size_t n);
    size_t total;
    // string sink
    char *buf;
    size_t size;
    // stream sink
    FILE *f;
};

static void out(struct sink *s, const char *p, size_t n) {
    s->put(s, p, n);
    s->total += n;
}

static void pad(struct sink *s, char c, int n) {
    char tmp[32];
    memset(tmp, c, sizeof(tmp));
    while (n > 0) {
        int k = n < 32 ? n : 32;
        out(s, tmp, k);
        n -= k;
    }
}

enum { LEFT = 1, PLUS = 2, SPACE = 4, ALT = 8, ZERO = 16 };

// Writes prefix + digits with width, precision and flags applied.
static void emit_number(struct sink *s, const char *prefix, const char *digits, int ndigits, int width, int prec,
                        int flags) {
    int plen = strlen(prefix);
    int zeros = prec > ndigits ? prec - ndigits : 0;
    int len = plen + zeros + ndigits;
    if (!(flags & LEFT) && !(flags & ZERO && prec < 0)) pad(s, ' ', width - len);
    out(s, prefix, plen);
    if (!(flags & LEFT) && flags & ZERO && prec < 0) pad(s, '0', width - len);
    pad(s, '0', zeros);
    out(s, digits, ndigits);
    if (flags & LEFT) pad(s, ' ', width - len);
}

static int utoa(char *end, uintmax_t v, int base, int upper) {
    const char *dig = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    char *p = end;
    do *--p = dig[v % base];
    while (v /= base);
    return end - p;
}

// --- floating point ---

// Produces the decimal digits of v (>= 0) as a digit string and exponent,
// so that v ~= 0.d1d2d3... * 10^exp. Uses xfloat for headroom.
static int float_digits(xfloat v, char *digits, int ndig, int *exp10) {
    int e = 0;
    if (v != 0) {
        while (v >= XF(1e32)) v /= XF(1e32), e += 32;
        while (v >= 1) v /= 10, e++;
        while (v < XF(1e-32)) v *= XF(1e32), e -= 32;
        while (v < XF(0.1)) v *= 10, e--;
    }
    for (int i = 0; i < ndig; i++) {
        v *= 10;
        int d = (int)v;
        if (d > 9) d = 9;
        digits[i] = '0' + d;
        v -= d;
    }
    // round on the next digit
    if (ndig > 0 && v * 10 >= 5) {
        int i = ndig - 1;
        while (i >= 0 && digits[i] == '9') digits[i--] = '0';
        if (i >= 0) {
            digits[i]++;
        } else {
            memmove(digits + 1, digits, ndig - 1);
            digits[0] = '1';
            e++;
        }
    }
    *exp10 = e;
    return ndig;
}

// Decimal exponent of v > 0: v = 0.xxx * 10^e (before rounding).
static int decimal_exponent(xfloat v) {
    int e;
    char d;
    float_digits(v, &d, 0, &e);
    return e;
}

// v in %e form with prec digits after the point.
static int build_e(char *buf, xfloat v, int prec, int alt, int upper) {
    char dig[320];
    int e, n = 0;
    float_digits(v, dig, prec + 1, &e);
    int x = v == 0 ? 0 : e - 1;
    buf[n++] = dig[0];
    if (prec || alt) buf[n++] = '.';
    memcpy(buf + n, dig + 1, prec);
    n += prec;
    buf[n++] = upper ? 'E' : 'e';
    buf[n++] = x < 0 ? '-' : '+';
    if (x < 0) x = -x;
    char tmp[8];
    int k = utoa(tmp + 8, x, 10, 0);
    if (k < 2) buf[n++] = '0';
    memcpy(buf + n, tmp + 8 - k, k);
    return n + k;
}

// v in %f form with prec digits after the point (v < 1e300).
static int build_f(char *buf, xfloat v, int prec, int alt) {
    char dig[680];
    int e = v == 0 ? 1 : decimal_exponent(v);
    int ndig = e + prec, n = 0;
    if (ndig > 0) {
        int e2;
        float_digits(v, dig, ndig, &e2);
        if (e2 > e) dig[ndig++] = '0'; // rounding carried into a new leading digit
        e = e2;
    } else { // every digit is below the precision: rounds to zero
        ndig = 0;
        e = -prec;
    }
    // dig[i] is the digit at 10^(e-1-i)
    if (e <= 0) buf[n++] = '0';
    for (int i = 0; i < e; i++) buf[n++] = i < ndig ? dig[i] : '0';
    if (prec || alt) buf[n++] = '.';
    for (int k = 1; k <= prec; k++) {
        int i = e - 1 + k;
        buf[n++] = i >= 0 && i < ndig ? dig[i] : '0';
    }
    return n;
}

static void emit_float(struct sink *s, xfloat v, char conv, int width, int prec, int flags) {
    char buf[720];
    int upper = conv >= 'A' && conv <= 'Z';
    conv |= 32;
    const char *sign = signbit(v) ? "-" : flags & PLUS ? "+" : flags & SPACE ? " " : "";
    if (v < 0) v = -v;
    if (__builtin_isnan(v) || __builtin_isinf(v)) {
        const char *t = __builtin_isnan(v) ? (upper ? "NAN" : "nan") : (upper ? "INF" : "inf");
        emit_number(s, sign, t, 3, width, -1, flags & ~ZERO);
        return;
    }
    if (prec < 0) prec = 6;
    if (prec > 300) prec = 300;
    int n, alt = flags & ALT;
    if (conv == 'g') {
        if (prec == 0) prec = 1;
        char dig[320];
        int e;
        float_digits(v, dig, prec, &e);
        int x = v == 0 ? 0 : e - 1;
        if (x < -4 || x >= prec) n = build_e(buf, v, prec - 1, alt, upper);
        else n = build_f(buf, v, prec - 1 - x, alt);
        if (!alt && memchr(buf, '.', n)) { // %g drops trailing zeros
            char *ep = memchr(buf, upper ? 'E' : 'e', n);
            int mant = ep ? ep - buf : n, cut = mant;
            while (buf[cut - 1] == '0') cut--;
            if (buf[cut - 1] == '.') cut--;
            memmove(buf + cut, buf + mant, n - mant);
            n -= mant - cut;
        }
    } else if (conv == 'e' || v >= XF(1e300)) {
        n = build_e(buf, v, prec, alt, upper);
    } else {
        n = build_f(buf, v, prec, alt);
    }
    emit_number(s, sign, buf, n, width, -1, flags);
}

static int format(struct sink *s, const char *fmt, va_list ap) {
    for (; *fmt; fmt++) {
        if (*fmt != '%') {
            const char *start = fmt;
            while (fmt[1] && fmt[1] != '%') fmt++;
            out(s, start, fmt - start + 1);
            continue;
        }
        fmt++;
        int flags = 0, width = 0, prec = -1;
        for (;; fmt++) {
            if (*fmt == '-') flags |= LEFT;
            else if (*fmt == '+') flags |= PLUS;
            else if (*fmt == ' ') flags |= SPACE;
            else if (*fmt == '#') flags |= ALT;
            else if (*fmt == '0') flags |= ZERO;
            else break;
        }
        if (*fmt == '*') {
            width = va_arg(ap, int);
            if (width < 0) flags |= LEFT, width = -width;
            fmt++;
        } else {
            while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0');
        }
        if (*fmt == '.') {
            fmt++;
            prec = 0;
            if (*fmt == '*') {
                prec = va_arg(ap, int);
                fmt++;
            } else {
                while (*fmt >= '0' && *fmt <= '9') prec = prec * 10 + (*fmt++ - '0');
            }
        }
        int size = 0; // -2 hh, -1 h, 0 int, 1 long, 2 long long/intmax/size, 3 long double
        for (;; fmt++) {
            if (*fmt == 'h') size = size == -1 ? -2 : -1;
            else if (*fmt == 'l') size++;
            else if (*fmt == 'z' || *fmt == 'j' || *fmt == 't') size = 2;
            else if (*fmt == 'L') size = 3;
            else break;
        }
        char tmp[72], *end = tmp + sizeof(tmp);
        switch (*fmt) {
        case 'd':
        case 'i': {
            intmax_t v = size >= 1 ? va_arg(ap, long) : va_arg(ap, int);
            if (size == -1) v = (short)v;
            if (size == -2) v = (signed char)v;
            uintmax_t mag = v < 0 ? -(uintmax_t)v : (uintmax_t)v;
            int n = prec == 0 && v == 0 ? 0 : utoa(end, mag, 10, 0);
            emit_number(s, v < 0 ? "-" : flags & PLUS ? "+" : flags & SPACE ? " " : "", end - n, n, width, prec,
                        flags);
            break;
        }
        case 'u':
        case 'x':
        case 'X':
        case 'o':
        case 'b': {
            uintmax_t v = size >= 1 ? va_arg(ap, unsigned long) : va_arg(ap, unsigned);
            if (size == -1) v = (unsigned short)v;
            if (size == -2) v = (unsigned char)v;
            int base = *fmt == 'u' ? 10 : *fmt == 'o' ? 8 : *fmt == 'b' ? 2 : 16;
            int n = prec == 0 && v == 0 ? 0 : utoa(end, v, base, *fmt == 'X');
            const char *prefix = "";
            if (flags & ALT && v) prefix = *fmt == 'x' ? "0x" : *fmt == 'X' ? "0X" : "";
            // %#o: the precision grows just enough for the first digit to be 0
            // (unless zero padding already puts one there)
            if (flags & ALT && *fmt == 'o' && (n == 0 || end[-n] != '0') && prec <= n &&
                !(flags & ZERO && !(flags & LEFT) && prec < 0 && width > n))
                prec = n + 1;
            emit_number(s, prefix, end - n, n, width, prec, flags);
            break;
        }
        case 'p': {
            uintptr_t v = (uintptr_t)va_arg(ap, void *);
            int n = utoa(end, v, 16, 0);
            emit_number(s, "0x", end - n, n, width, prec, flags);
            break;
        }
        case 'c': {
            char c = (char)va_arg(ap, int);
            emit_number(s, "", &c, 1, width, -1, flags & LEFT);
            break;
        }
        case 's': {
            const char *str = va_arg(ap, const char *);
            if (!str) str = "(null)";
            int n = prec >= 0 ? (int)strnlen(str, prec) : (int)strlen(str);
            emit_number(s, "", str, n, width, -1, flags & LEFT);
            break;
        }
        case 'f':
        case 'F':
        case 'e':
        case 'E':
        case 'g':
        case 'G': {
            xfloat v = size == 3 ? (xfloat)va_arg(ap, long double) : va_arg(ap, double);
            emit_float(s, v, *fmt, width, prec, flags);
            break;
        }
        case 'n': {
            int *p = va_arg(ap, int *);
            *p = (int)s->total;
            break;
        }
        case '%': out(s, "%", 1); break;
        case 0: return (int)s->total;
        default:
            out(s, "%", 1);
            out(s, fmt, 1);
        }
    }
    return (int)s->total;
}

static void put_string(struct sink *s, const char *p, size_t n) {
    if (s->total < s->size) {
        size_t room = s->size - 1 - s->total;
        memcpy(s->buf + s->total, p, n < room ? n : room);
    }
}

int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap) {
    struct sink s = {put_string, 0, buf, size, 0};
    int n = format(&s, fmt, ap);
    if (size) buf[(size_t)n < size ? (size_t)n : size - 1] = 0;
    return n;
}

int vsprintf(char *buf, const char *fmt, va_list ap) { return vsnprintf(buf, SIZE_MAX / 2, fmt, ap); }

static void put_stream(struct sink *s, const char *p, size_t n) { fwrite(p, 1, n, s->f); }

int vfprintf(FILE *f, const char *fmt, va_list ap) {
    struct sink s = {put_stream, 0, 0, 0, f};
    int n = format(&s, fmt, ap);
    return ferror(f) ? -1 : n;
}

int vdprintf(int fd, const char *fmt, va_list ap) {
    va_list ap2;
    va_copy(ap2, ap);
    char small[512];
    int n = vsnprintf(small, sizeof(small), fmt, ap);
    if (n < (int)sizeof(small)) {
        va_end(ap2);
        return write(fd, small, n);
    }
    char *big = malloc(n + 1);
    if (!big) {
        va_end(ap2);
        return -1;
    }
    vsnprintf(big, n + 1, fmt, ap2);
    va_end(ap2);
    int r = write(fd, big, n);
    free(big);
    return r;
}

int vasprintf(char **outp, const char *fmt, va_list ap) {
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(0, 0, fmt, ap);
    *outp = malloc(n + 1);
    if (!*outp) {
        va_end(ap2);
        return -1;
    }
    vsnprintf(*outp, n + 1, fmt, ap2);
    va_end(ap2);
    return n;
}

int vprintf(const char *fmt, va_list ap) { return vfprintf(stdout, fmt, ap); }

#define VARARGS(call)                                                                                                \
    va_list ap;                                                                                                      \
    va_start(ap, fmt);                                                                                               \
    int r = call;                                                                                                    \
    va_end(ap);                                                                                                      \
    return r

int printf(const char *fmt, ...) { VARARGS(vfprintf(stdout, fmt, ap)); }
int fprintf(FILE *f, const char *fmt, ...) { VARARGS(vfprintf(f, fmt, ap)); }
int dprintf(int fd, const char *fmt, ...) { VARARGS(vdprintf(fd, fmt, ap)); }
int sprintf(char *buf, const char *fmt, ...) { VARARGS(vsprintf(buf, fmt, ap)); }
int snprintf(char *buf, size_t size, const char *fmt, ...) { VARARGS(vsnprintf(buf, size, fmt, ap)); }
int asprintf(char **outp, const char *fmt, ...) { VARARGS(vasprintf(outp, fmt, ap)); }
