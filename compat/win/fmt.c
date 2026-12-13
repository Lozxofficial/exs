// printf and scanf as msvcrt has them (Windows' long is 32 bits, %I64d,
// %S, wprintf's %s being a wide string, %p as 16 hex digits), on top of exs's
// snprintf for each conversion. Also UTF-16 helpers and path translation.
#include "win.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void ob_putc(struct outbuf *o, char c) { ob_puts(o, &c, 1); }

void ob_puts(struct outbuf *o, const char *s, size_t n) {
    if (o->len + n + 1 > o->cap) {
        size_t cap = o->cap ? o->cap : 128;
        while (o->len + n + 1 > cap) cap *= 2;
        char *b = realloc(o->buf, cap);
        if (!b) return;
        o->buf = b;
        o->cap = cap;
    }
    if (!o->buf) return;
    memcpy(o->buf + o->len, s, n);
    o->len += n;
    o->buf[o->len] = 0;
}

// --- UTF-16 ---

size_t w16len(const wchar16 *s) {
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

static void put_utf8(struct outbuf *o, uint32_t c) {
    char b[4];
    if (c < 0x80) b[0] = c, ob_puts(o, b, 1);
    else if (c < 0x800) b[0] = 0xC0 | c >> 6, b[1] = 0x80 | (c & 63), ob_puts(o, b, 2);
    else if (c < 0x10000)
        b[0] = 0xE0 | c >> 12, b[1] = 0x80 | (c >> 6 & 63), b[2] = 0x80 | (c & 63), ob_puts(o, b, 3);
    else
        b[0] = 0xF0 | c >> 18, b[1] = 0x80 | (c >> 12 & 63), b[2] = 0x80 | (c >> 6 & 63), b[3] = 0x80 | (c & 63),
        ob_puts(o, b, 4);
}

char *w16_to_utf8(const wchar16 *s, long n) {
    struct outbuf o = {0};
    ob_puts(&o, "", 0);
    if (!s) return o.buf;
    size_t len = n < 0 ? w16len(s) : (size_t)n;
    for (size_t i = 0; i < len; i++) {
        uint32_t c = s[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < len && s[i + 1] >= 0xDC00 && s[i + 1] < 0xE000)
            c = 0x10000 + ((c - 0xD800) << 10) + (s[++i] - 0xDC00);
        put_utf8(&o, c);
    }
    return o.buf;
}

wchar16 *utf8_to_w16(const char *s, long n) {
    size_t len = n < 0 ? strlen(s) : (size_t)n;
    wchar16 *w = malloc((len + 1) * 2), *p = w;
    if (!w) return 0;
    const unsigned char *u = (const unsigned char *)s, *e = u + len;
    while (u < e) {
        uint32_t c = *u++;
        int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        if (more) c &= 0x3F >> more;
        while (more-- && u < e && (*u & 0xC0) == 0x80) c = c << 6 | (*u++ & 63);
        if (c >= 0x10000) {
            c -= 0x10000;
            *p++ = 0xD800 + (c >> 10);
            *p++ = 0xDC00 + (c & 0x3FF);
        } else {
            *p++ = c;
        }
    }
    *p = 0;
    return w;
}

// "C:\Users\me\x.txt" -> "/Users/me/x.txt": every drive letter is exs's root
// (as Wine's Z: drive is), and backslashes are slashes.
char *win_path(const char *p) {
    if (((p[0] | 32) >= 'a' && (p[0] | 32) <= 'z') && p[1] == ':') p += 2;
    if (!strncmp(p, "\\\\?\\", 4)) return win_path(p + 4);
    char *r = malloc(strlen(p) + 2), *q = r;
    if (!r) return 0;
    for (; *p; p++) *q++ = *p == '\\' ? '/' : *p;
    *q = 0;
    if (!*r) strcpy(r, ".");
    return r;
}

// --- printf ---

int win_format(struct outbuf *o, const char *fmt, __builtin_ms_va_list ap, int wide) {
    char spec[64], tmp[512];
    for (const char *f = fmt; *f; f++) {
        if (*f != '%') {
            ob_putc(o, *f);
            continue;
        }
        const char *start = f++;
        if (*f == '%') {
            ob_putc(o, '%');
            continue;
        }
        char flags[8];
        int nf = 0;
        while (strchr("-+ #0", *f) && *f && nf < 7) flags[nf++] = *f++;
        flags[nf] = 0;
        int width = -1, prec = -1;
        if (*f == '*') {
            width = __builtin_va_arg(ap, int);
            if (width < 0) {
                if (nf < 7) flags[nf++] = '-', flags[nf] = 0;
                width = -width;
            }
            f++;
        } else if (isdigit((unsigned char)*f)) {
            width = strtol(f, (char **)&f, 10);
        }
        if (*f == '.') {
            f++;
            if (*f == '*') {
                prec = __builtin_va_arg(ap, int);
                f++;
            } else {
                prec = strtol(f, (char **)&f, 10);
            }
        }
        // length: 0 int, 1 short, 2 char, 3 Windows long (32), 4 64 bits, 5 long double (= double on Windows)
        int size = 0, wide_arg = -1;
        for (;;) {
            if (*f == 'h') {
                size = size == 1 ? 2 : 1;
                wide_arg = 0;
                f++;
            } else if (*f == 'l') {
                size = size == 3 ? 4 : 3;
                wide_arg = 1;
                f++;
            } else if (*f == 'w') {
                wide_arg = 1;
                f++;
            } else if (*f == 'L') {
                size = 5;
                f++;
            } else if (f[0] == 'I' && f[1] == '6' && f[2] == '4') {
                size = 4;
                f += 3;
            } else if (f[0] == 'I' && f[1] == '3' && f[2] == '2') {
                size = 0;
                f += 3;
            } else if (*f == 'I' || *f == 'z' || *f == 'j' || *f == 't') {
                size = 4;
                f++;
            } else {
                break;
            }
        }
        char conv = *f;
        if (!conv) {
            ob_puts(o, start, f - start);
            break;
        }
        // the conversion for exs's snprintf, without a length
        int n;
        char wp[32] = "";
        if (width >= 0) snprintf(wp, sizeof(wp), "%d", width);
        if (prec >= 0) snprintf(wp + strlen(wp), sizeof(wp) - strlen(wp), ".%d", prec);
        switch (conv) {
        case 'd':
        case 'i':
        case 'u':
        case 'x':
        case 'X':
        case 'o': {
            long long v;
            int is_signed = conv == 'd' || conv == 'i';
            if (size == 4) v = __builtin_va_arg(ap, long long);
            else {
                int x = __builtin_va_arg(ap, int);
                if (size == 1) v = is_signed ? (long long)(short)x : (long long)(unsigned short)x;
                else if (size == 2) v = is_signed ? (long long)(signed char)x : (long long)(unsigned char)x;
                else v = is_signed ? (long long)x : (long long)(unsigned)x;
            }
            snprintf(spec, sizeof(spec), "%%%s%sll%c", flags, wp, conv);
            n = snprintf(tmp, sizeof(tmp), spec, v);
            ob_puts(o, tmp, n < (int)sizeof(tmp) ? n : (int)sizeof(tmp) - 1);
            break;
        }
        case 'p': {
            void *v = __builtin_va_arg(ap, void *);
            snprintf(tmp, sizeof(tmp), "%016llX", (unsigned long long)(uintptr_t)v);
            snprintf(spec, sizeof(spec), "%%%s%ss", flags, width >= 0 ? wp : "");
            char t2[64];
            n = snprintf(t2, sizeof(t2), spec, tmp);
            ob_puts(o, t2, n);
            break;
        }
        case 'e':
        case 'E':
        case 'f':
        case 'F':
        case 'g':
        case 'G':
        case 'a':
        case 'A': {
            double v = __builtin_va_arg(ap, double);
            snprintf(spec, sizeof(spec), "%%%s%s%c", flags, wp, conv);
            char *big = 0;
            n = snprintf(tmp, sizeof(tmp), spec, v);
            if (n >= (int)sizeof(tmp) && (big = malloc(n + 1))) snprintf(big, n + 1, spec, v);
            ob_puts(o, big ? big : tmp, big ? n : (n < (int)sizeof(tmp) ? n : (int)sizeof(tmp) - 1));
            free(big);
            break;
        }
        case 'c':
        case 'C': {
            int v = __builtin_va_arg(ap, int);
            // %c in printf is a char, in wprintf a wchar_t; %C the other one
            int is_wide = wide_arg >= 0 ? wide_arg : (conv == 'C') ^ wide;
            struct outbuf c = {0};
            if (is_wide) put_utf8(&c, (uint16_t)v);
            else ob_putc(&c, (char)v);
            int pad = width > 0 && (int)c.len < width ? width - (int)c.len : 0;
            int left = strchr(flags, '-') != 0;
            for (int i = 0; !left && i < pad; i++) ob_putc(o, ' ');
            if (c.len) ob_puts(o, c.buf, c.len);
            else if (!is_wide || v == 0) ob_putc(o, 0);
            for (int i = 0; left && i < pad; i++) ob_putc(o, ' ');
            free(c.buf);
            break;
        }
        case 's':
        case 'S':
        case 'Z': {
            void *v = __builtin_va_arg(ap, void *);
            int is_wide = wide_arg >= 0 ? wide_arg : (conv == 'S') ^ wide;
            char *s = 0;
            const char *str;
            if (!v) str = "(null)";
            else if (is_wide) str = s = w16_to_utf8(v, -1);
            else str = v;
            if (!str) str = "";
            // precision counts characters of the source string
            size_t len = strlen(str);
            if (prec >= 0 && (size_t)prec < len) len = prec;
            int pad = width > 0 && (int)len < width ? width - (int)len : 0;
            int left = strchr(flags, '-') != 0;
            for (int i = 0; !left && i < pad; i++) ob_putc(o, ' ');
            ob_puts(o, str, len);
            for (int i = 0; left && i < pad; i++) ob_putc(o, ' ');
            free(s);
            break;
        }
        case 'n': {
            void *v = __builtin_va_arg(ap, void *);
            if (size == 4) *(long long *)v = o->len;
            else if (size == 1) *(short *)v = o->len;
            else *(int *)v = o->len;
            break;
        }
        default: // unknown: printed as it is
            ob_puts(o, start, f - start + 1);
            break;
        }
    }
    if (!o->buf) ob_puts(o, "", 0);
    return (int)o->len;
}

// --- scanf ---

static int sget(struct scan_src *s) { return s->get(s); }
static void sunget(struct scan_src *s, int c) {
    if (c >= 0) s->unget(s, c);
}

static int skip_space(struct scan_src *s) {
    int c;
    while ((c = sget(s)) >= 0 && isspace(c));
    sunget(s, c);
    return c;
}

int win_scan(struct scan_src *src, const char *fmt, __builtin_ms_va_list ap) {
    int assigned = 0, any = 0;
    for (const char *f = fmt; *f; f++) {
        if (isspace((unsigned char)*f)) {
            skip_space(src);
            continue;
        }
        if (*f != '%' || f[1] == '%') {
            if (*f == '%') f++;
            int c = sget(src);
            if (c != (unsigned char)*f) {
                sunget(src, c);
                break;
            }
            continue;
        }
        f++;
        int skip = 0, width = 0, size = 0;
        if (*f == '*') skip = 1, f++;
        while (isdigit((unsigned char)*f)) width = width * 10 + (*f++ - '0');
        for (;;) {
            if (*f == 'h') size = size == 1 ? 2 : 1, f++;
            else if (*f == 'l') size = size == 3 ? 4 : 3, f++;
            else if (*f == 'L') size = 5, f++;
            else if (f[0] == 'I' && f[1] == '6' && f[2] == '4') size = 4, f += 3;
            else if (*f == 'z' || *f == 'j' || *f == 't' || *f == 'I') size = 4, f++;
            else break;
        }
        char conv = *f;
        if (!conv) break;
        if (conv == 'n') {
            if (!skip) *__builtin_va_arg(ap, int *) = any;
            continue;
        }
        if (conv != 'c' && conv != '[' && skip_space(src) < 0) return assigned ? assigned : -1;
        if (!width) width = conv == 'c' ? 1 : 4096;
        char buf[4096];
        int n = 0, c;
        if (conv == 'c') {
            char *out = skip ? 0 : __builtin_va_arg(ap, char *);
            for (; n < width && (c = sget(src)) >= 0; n++)
                if (out) out[n] = c;
            if (n < width) return assigned ? assigned : -1;
            if (out) assigned++;
            any += n;
            continue;
        }
        if (conv == 's' || conv == '[') {
            char set[256] = {0};
            int neg = 0;
            if (conv == '[') {
                f++;
                if (*f == '^') neg = 1, f++;
                if (*f == ']') set[']'] = 1, f++;
                for (; *f && *f != ']'; f++) {
                    if (f[1] == '-' && f[2] && f[2] != ']') {
                        for (int k = (unsigned char)f[0]; k <= (unsigned char)f[2]; k++) set[k] = 1;
                        f += 2;
                    } else {
                        set[(unsigned char)*f] = 1;
                    }
                }
            }
            char *out = skip ? 0 : __builtin_va_arg(ap, char *);
            while (n < width && (c = sget(src)) >= 0) {
                int ok = conv == 's' ? !isspace(c) : set[c] ^ neg;
                if (!ok) {
                    sunget(src, c);
                    break;
                }
                if (out) out[n] = c;
                n++;
            }
            if (!n) break;
            if (out) out[n] = 0, assigned++;
            any += n;
            continue;
        }
        // numbers: gather the characters that can make one, then convert
        int is_float = strchr("eEfFgGaA", conv) != 0;
        while (n < width && n < (int)sizeof(buf) - 1 && (c = sget(src)) >= 0) {
            int ok = isxdigit(c) || c == '-' || c == '+' || (c == 'x' || c == 'X') ||
                     (is_float && (c == '.' || c == 'e' || c == 'E' || c == 'n' || c == 'i' || c == 'a'));
            if (!is_float && conv != 'x' && conv != 'X' && conv != 'i' && conv != 'p' && !isdigit(c) && c != '-' &&
                c != '+')
                ok = 0;
            if ((c == '-' || c == '+') && n && !(is_float && (buf[n - 1] == 'e' || buf[n - 1] == 'E'))) ok = 0;
            if (!ok) {
                sunget(src, c);
                break;
            }
            buf[n++] = c;
        }
        buf[n] = 0;
        char *end;
        if (is_float) {
            double v = strtod(buf, &end);
            if (end == buf) break;
            if (!skip) {
                if (size == 3 || size == 4 || size == 5) *__builtin_va_arg(ap, double *) = v;
                else *__builtin_va_arg(ap, float *) = (float)v;
                assigned++;
            }
        } else {
            int base = conv == 'x' || conv == 'X' || conv == 'p' ? 16 : conv == 'o' ? 8 : conv == 'i' ? 0 : 10;
            long long v = conv == 'u' || base == 16 ? (long long)strtoull(buf, &end, base) : strtoll(buf, &end, base);
            if (end == buf) break;
            // what strtol didn't take goes back (only the last one fits back)
            if (*end && end == buf + n - 1) sunget(src, (unsigned char)*end);
            if (!skip) {
                void *p = __builtin_va_arg(ap, void *);
                if (size == 4 || conv == 'p') *(long long *)p = v;
                else if (size == 1) *(short *)p = v;
                else if (size == 2) *(char *)p = v;
                else *(int *)p = v;
                assigned++;
            }
        }
        any += n;
    }
    return assigned;
}
