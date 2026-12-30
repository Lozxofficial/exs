// The scanf family, over strings and streams.
#include <ctype.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "xfloat.h"

struct src {
    const char *str; // string source, or
    FILE *f;         // stream source
    int count;       // characters consumed
};

static int get(struct src *s) {
    int c;
    if (s->str) c = *s->str ? (unsigned char)*s->str++ : EOF;
    else c = fgetc(s->f);
    if (c != EOF) s->count++;
    return c;
}

static void unget(struct src *s, int c) {
    if (c == EOF) return;
    s->count--;
    if (s->str) s->str--;
    else ungetc(c, s->f);
}

static int scan(struct src *s, const char *fmt, va_list ap) {
    int assigned = 0, c;
    for (; *fmt; fmt++) {
        if (isspace((unsigned char)*fmt)) {
            while ((c = get(s)) != EOF && isspace(c)) {
            }
            unget(s, c);
            continue;
        }
        if (*fmt != '%' || fmt[1] == '%') {
            if (*fmt == '%') fmt++;
            c = get(s);
            if (c != (unsigned char)*fmt) {
                unget(s, c);
                return c == EOF && !assigned ? EOF : assigned;
            }
            continue;
        }
        fmt++;
        int skip = 0, width = 0, size = 0;
        if (*fmt == '*') skip = 1, fmt++;
        while (isdigit((unsigned char)*fmt)) width = width * 10 + (*fmt++ - '0');
        for (;; fmt++) {
            if (*fmt == 'h') size--;
            else if (*fmt == 'l' || *fmt == 'j' || *fmt == 'z' || *fmt == 't') size++;
            else if (*fmt == 'L') size = 3;
            else break;
        }
        char conv = *fmt;
        if (!conv) break;
        if (conv == 'n') {
            if (!skip) *va_arg(ap, int *) = s->count;
            continue;
        }
        if (conv != 'c' && conv != '[') {
            while ((c = get(s)) != EOF && isspace(c)) {
            }
            unget(s, c);
        }
        if (!width) width = conv == 'c' ? 1 : INT32_MAX;
        char buf[512];
        int n = 0;
        if (conv == 'c' || conv == 's' || conv == '[') {
            char set[256] = {0};
            int invert = 0;
            if (conv == '[') {
                fmt++;
                if (*fmt == '^') invert = 1, fmt++;
                if (*fmt == ']') set[']'] = 1, fmt++;
                for (; *fmt && *fmt != ']'; fmt++) {
                    if (fmt[1] == '-' && fmt[2] && fmt[2] != ']') {
                        for (int x = (unsigned char)fmt[0]; x <= (unsigned char)fmt[2]; x++) set[x] = 1;
                        fmt += 2;
                    } else {
                        set[(unsigned char)*fmt] = 1;
                    }
                }
                if (!*fmt) fmt--;
            }
            char *dst = skip ? 0 : va_arg(ap, char *);
            while (n < width && (c = get(s)) != EOF) {
                if (conv == 's' && isspace(c)) {
                    unget(s, c);
                    break;
                }
                if (conv == '[' && set[c] == invert) {
                    unget(s, c);
                    break;
                }
                if (dst) dst[n] = c;
                n++;
            }
            if (!n) return assigned ? assigned : (c == EOF ? EOF : 0);
            if (dst && conv != 'c') dst[n] = 0;
            if (!skip) assigned++;
            continue;
        }
        // numbers: collect the characters that can belong to one, then convert
        int is_float = strchr("eEfFgGaA", conv) != 0;
        while (n < width && n < (int)sizeof(buf) - 1 && (c = get(s)) != EOF) {
            int ok = isalnum(c) || c == '+' || c == '-' || (is_float && c == '.');
            if (ok && n > 0 && (c == '+' || c == '-') && !(is_float && (buf[n - 1] | 32) == 'e')) ok = 0;
            if (!ok) {
                unget(s, c);
                break;
            }
            buf[n++] = c;
        }
        buf[n] = 0;
        char *end;
        if (is_float) {
            xfloat v = __strtox(buf, &end);
            if (end == buf) return assigned ? assigned : (n == 0 && c == EOF ? EOF : 0);
            if (!skip) {
                if (size == 3) *va_arg(ap, long double *) = v;
                else if (size >= 1) *va_arg(ap, double *) = v;
                else *va_arg(ap, float *) = v;
            }
        } else {
            int base = conv == 'd' || conv == 'u' ? 10 : conv == 'x' || conv == 'X' || conv == 'p' ? 16
                     : conv == 'o' ? 8 : 0;
            unsigned long long v = conv == 'd' || conv == 'i' ? (unsigned long long)strtoll(buf, &end, base)
                                                              : strtoull(buf, &end, base);
            if (end == buf) return assigned ? assigned : (n == 0 && c == EOF ? EOF : 0);
            if (!skip) {
                if (conv == 'p') *va_arg(ap, void **) = (void *)(uintptr_t)v;
                else if (size >= 1) *va_arg(ap, long *) = v;
                else if (size == -1) *va_arg(ap, short *) = v;
                else if (size <= -2) *va_arg(ap, char *) = v;
                else *va_arg(ap, int *) = v;
            }
        }
        // give back characters strto* did not use
        for (char *p = buf + n; p > end;) unget(s, (unsigned char)*--p);
        if (!skip) assigned++;
    }
    return assigned;
}

int vsscanf(const char *str, const char *fmt, va_list ap) {
    struct src s = {str, 0, 0};
    return scan(&s, fmt, ap);
}

int vfscanf(FILE *f, const char *fmt, va_list ap) {
    struct src s = {0, f, 0};
    return scan(&s, fmt, ap);
}

int sscanf(const char *str, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vsscanf(str, fmt, ap);
    va_end(ap);
    return r;
}

int fscanf(FILE *f, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vfscanf(f, fmt, ap);
    va_end(ap);
    return r;
}

int scanf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vfscanf(stdin, fmt, ap);
    va_end(ap);
    return r;
}
