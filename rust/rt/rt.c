// The Rust runtime for exs: program start (main runs on a thread with a
// big stack, like Rust's main thread), panics, I/O helpers and float
// formatting. rustc links programs against this, prelinked with the exs C
// library into rt.elf (see emit.c).
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define USED __attribute__((used))

static void rt_no_entry(void) {
    static const char msg[] = "rt: no Rust entry point\n";
    write(2, msg, sizeof msg - 1);
    exit(101);
}
// Patched by rustc to the program's entry function (initialized so that it
// lives in .data, which has bytes in the file to patch).
USED void (*__rust_entry)(void) = rt_no_entry;

static int rt_argc;
static char **rt_argv;

static void *run_main(void *arg) {
    (void)arg;
    __rust_entry();
    // end the whole process from here: main's pthread_join is never needed
    fflush(stdout);
    fflush(stderr);
    _exit(0);
}

int main(int argc, char **argv) {
    rt_argc = argc;
    rt_argv = argv;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 32 << 20);
    pthread_t t;
    if (pthread_create(&t, &attr, run_main, NULL) != 0) run_main(NULL);
    else pthread_join(t, NULL);
    fflush(stdout);
    return 0;
}

USED int rt_argc_get(void) { return rt_argc; }
USED const char *rt_argv_get(int i) { return i < rt_argc ? rt_argv[i] : ""; }
USED size_t rt_strlen(const char *s) { return strlen(s); }

USED void rt_write(int fd, const char *p, size_t n) {
    if (fd == 1) {
        fwrite(p, 1, n, stdout);
        return;
    }
    fflush(stdout);
    while (n > 0) {
        ssize_t k = write(fd, p, n);
        if (k <= 0) {
            if (k < 0 && errno == EINTR) continue;
            return;
        }
        p += k;
        n -= k;
    }
}

USED void rt_flush(void) { fflush(stdout); }

USED _Noreturn void rt_exit(int code) {
    fflush(stdout);
    exit(code);
}

// stdin, through stdio's buffer: the next byte, or -1
USED int rt_getc(void) {
    fflush(stdout);
    return getchar();
}

USED _Noreturn void rt_panic(const char *msg, size_t len, const char *file, size_t flen, uint32_t line, uint32_t col) {
    fflush(stdout);
    if (file && flen) fprintf(stderr, "\nthread 'main' panicked at %.*s:%u:%u:\n%.*s\n", (int)flen, file, line, col, (int)len, msg);
    else fprintf(stderr, "\nthread 'main' panicked:\n%.*s\n", (int)len, msg);
    fprintf(stderr, "note: run with `RUST_BACKTRACE=1` environment variable to display a backtrace\n");
    fflush(stderr);
    exit(101);
}

// ---------- floats ----------
//
// Exact decimal expansions with a small bignum, so that printing matches
// Rust: the shortest digits that read back as the same float, and exact
// rounding (ties to even) for a given precision.

typedef struct {
    char d[1200];  // digits, most significant first
    int n;         // number of digits
    int dp;        // value = 0.d[0]d[1]... * 10^dp
} Dec;

// big integers as base-1e9 limbs, least significant first
typedef struct {
    uint32_t l[130];
    int n;
} Big;

static void big_set(Big *b, uint64_t v) {
    b->n = 0;
    while (v) {
        b->l[b->n++] = v % 1000000000u;
        v /= 1000000000u;
    }
}

static void big_mul(Big *b, uint32_t m) {
    uint64_t carry = 0;
    for (int i = 0; i < b->n; i++) {
        uint64_t x = (uint64_t)b->l[i] * m + carry;
        b->l[i] = x % 1000000000u;
        carry = x / 1000000000u;
    }
    while (carry) {
        b->l[b->n++] = carry % 1000000000u;
        carry /= 1000000000u;
    }
}

static void big_to_dec(Big *b, Dec *d) {
    char tmp[1300];
    int n = 0;
    for (int i = b->n - 1; i >= 0; i--) {
        if (i == b->n - 1) n += sprintf(tmp + n, "%u", b->l[i]);
        else n += sprintf(tmp + n, "%09u", b->l[i]);
    }
    if (b->n == 0) {
        d->n = 0;
        d->dp = 0;
        return;
    }
    memcpy(d->d, tmp, n);
    d->n = n;
    d->dp = n;
}

// m * 2^e exactly
static void exact(uint64_t m, int e, Dec *d) {
    Big b;
    big_set(&b, m);
    if (e >= 0) {
        for (int i = 0; i < e; i++) big_mul(&b, 2);
        big_to_dec(&b, d);
    } else {
        for (int i = 0; i < -e; i++) big_mul(&b, 5);
        big_to_dec(&b, d);
        d->dp -= -e;
    }
    while (d->n > 0 && d->d[d->n - 1] == '0') d->n--;  // trailing zeros
}

static int digit(const Dec *d, int pos) { return pos >= 0 && pos < d->n ? d->d[pos] - '0' : 0; }

// compare two decimals (both positive)
static int dec_cmp(const Dec *a, const Dec *b) {
    if (a->n == 0 || b->n == 0) return (a->n != 0) - (b->n != 0);
    if (a->dp != b->dp) return a->dp < b->dp ? -1 : 1;
    int n = a->n > b->n ? a->n : b->n;
    for (int i = 0; i < n; i++) {
        int x = digit(a, i), y = digit(b, i);
        if (x != y) return x < y ? -1 : 1;
    }
    return 0;
}

// round d to keep `keep` digits (positions 0..keep-1), ties to even
static void dec_round(Dec *d, int keep) {
    if (keep >= d->n) return;
    if (keep < 0) {
        d->n = 0;
        return;
    }
    int first = digit(d, keep);
    bool rest = false;
    for (int i = keep + 1; i < d->n; i++)
        if (d->d[i] != '0') rest = true;
    bool up = first > 5 || (first == 5 && (rest || (keep > 0 ? (digit(d, keep - 1) & 1) : 0)));
    if (keep == 0) {
        // rounding to nothing: 0 or 1 at the next position up
        if (first > 5 || (first == 5 && rest)) {
            d->d[0] = '1';
            d->n = 1;
            d->dp++;
        } else d->n = 0;
        return;
    }
    d->n = keep;
    if (up) {
        int i = keep - 1;
        while (i >= 0 && d->d[i] == '9') {
            d->d[i] = '0';
            i--;
        }
        if (i < 0) {
            memmove(d->d + 1, d->d, d->n);
            d->d[0] = '1';
            d->n++;
            d->dp++;
        } else d->d[i]++;
    }
    while (d->n > 0 && d->d[d->n - 1] == '0') d->n--;
}

// the shortest digits that round-trip
static void shortest(double v, bool f32, Dec *out) {
    uint64_t m;
    int e;
    bool even;
    uint64_t lowm, highm;
    int le;
    if (f32) {
        float f = (float)v;
        uint32_t bits;
        memcpy(&bits, &f, 4);
        uint32_t frac = bits & 0x7fffff;
        int ex = (bits >> 23) & 0xff;
        if (ex == 0) {
            m = frac;
            e = -149;
        } else {
            m = frac | 0x800000;
            e = ex - 150;
        }
        even = (m & 1) == 0;
        bool lower_closer = frac == 0 && ex > 1;
        highm = 4 * m + 2;
        lowm = lower_closer ? 4 * m - 1 : 4 * m - 2;
        le = e - 2;
    } else {
        uint64_t bits;
        memcpy(&bits, &v, 8);
        uint64_t frac = bits & ((1ULL << 52) - 1);
        int ex = (bits >> 52) & 0x7ff;
        if (ex == 0) {
            m = frac;
            e = -1074;
        } else {
            m = frac | (1ULL << 52);
            e = ex - 1075;
        }
        even = (m & 1) == 0;
        bool lower_closer = frac == 0 && ex > 1;
        highm = 4 * m + 2;
        lowm = lower_closer ? 4 * m - 1 : 4 * m - 2;
        le = e - 2;
    }
    Dec val, lo, hi;
    exact(m, e, &val);
    exact(lowm, le, &lo);
    exact(highm, le, &hi);
    for (int n = 1; n <= 17; n++) {
        Dec c = val;
        dec_round(&c, n);
        int a = dec_cmp(&c, &lo), b = dec_cmp(&c, &hi);
        bool ok = even ? (a >= 0 && b <= 0) : (a > 0 && b < 0);
        if (ok) {
            *out = c;
            return;
        }
    }
    *out = val;
}

static int put(char *o, int k, int cap, char c) {
    if (k < cap) o[k] = c;
    return k + 1;
}

// mode: 0 Display, 1 Debug, 2 fixed with prec, 3 {:e}, 4 {:E}, 5 {:e} with prec
USED size_t rt_fmt_float(double v, int is_f32, int mode, int prec, char *o, size_t cap) {
    int k = 0;
    uint64_t bits;
    memcpy(&bits, &v, 8);
    bool neg = bits >> 63;
    if (v != v) {
        memcpy(o, "NaN", 3);
        return 3;
    }
    if (neg) k = put(o, k, cap, '-');
    if (v == __builtin_inf() || v == -__builtin_inf()) {
        memcpy(o + k, "inf", 3);
        return k + 3;
    }
    if (neg) v = -v;
    Dec d;
    if (mode == 2) {
        // exact value rounded to prec fractional digits
        uint64_t m;
        int e;
        if (is_f32) {
            float f = (float)v;
            uint32_t b32;
            memcpy(&b32, &f, 4);
            int ex = (b32 >> 23) & 0xff;
            m = ex ? ((b32 & 0x7fffff) | 0x800000) : (b32 & 0x7fffff);
            e = ex ? ex - 150 : -149;
        } else {
            memcpy(&bits, &v, 8);
            int ex = (bits >> 52) & 0x7ff;
            m = ex ? ((bits & ((1ULL << 52) - 1)) | (1ULL << 52)) : (bits & ((1ULL << 52) - 1));
            e = ex ? ex - 1075 : -1074;
        }
        if (m == 0) d.n = 0, d.dp = 0;
        else {
            exact(m, e, &d);
            dec_round(&d, d.dp + prec);
        }
        // integer part
        if (d.n == 0 || d.dp <= 0) k = put(o, k, (int)cap, '0');
        else
            for (int i = 0; i < d.dp; i++) k = put(o, k, (int)cap, '0' + digit(&d, i));
        if (prec > 0) {
            k = put(o, k, (int)cap, '.');
            for (int i = 0; i < prec; i++) k = put(o, k, (int)cap, '0' + (d.n ? digit(&d, d.dp + i) : 0));
        }
        return k;
    }
    if (v == 0) {
        d.n = 0;
        d.dp = 1;
    } else shortest(v, is_f32, &d);
    if (mode == 3 || mode == 4 || mode == 5) {
        if (mode == 5) {
            // prec digits after the point
            if (d.n) {
                Dec x;
                uint64_t m;
                int e;
                memcpy(&bits, &v, 8);
                int ex = (bits >> 52) & 0x7ff;
                m = ex ? ((bits & ((1ULL << 52) - 1)) | (1ULL << 52)) : (bits & ((1ULL << 52) - 1));
                e = ex ? ex - 1075 : -1074;
                exact(m, e, &x);
                dec_round(&x, prec + 1);
                d = x;
            }
        }
        if (d.n == 0) {
            k = put(o, k, (int)cap, '0');
            if (mode == 5 && prec > 0) {
                k = put(o, k, (int)cap, '.');
                for (int i = 0; i < prec; i++) k = put(o, k, (int)cap, '0');
            }
            k = put(o, k, (int)cap, mode == 4 ? 'E' : 'e');
            k = put(o, k, (int)cap, '0');
            return k;
        }
        k = put(o, k, (int)cap, d.d[0]);
        int fr = mode == 5 ? prec : d.n - 1;
        if (fr > 0) {
            k = put(o, k, (int)cap, '.');
            for (int i = 1; i <= fr; i++) k = put(o, k, (int)cap, '0' + digit(&d, i));
        }
        k = put(o, k, (int)cap, mode == 4 ? 'E' : 'e');
        char tmp[16];
        int n = sprintf(tmp, "%d", d.dp - 1);
        for (int i = 0; i < n; i++) k = put(o, k, (int)cap, tmp[i]);
        return k;
    }
    // positional
    if (d.n == 0) {
        k = put(o, k, (int)cap, '0');
        if (mode == 1) {
            k = put(o, k, (int)cap, '.');
            k = put(o, k, (int)cap, '0');
        }
        return k;
    }
    if (mode == 1 && (d.dp > 16 || d.dp < -4)) {
        // Debug switches to exponent form for very large/small values
        k = put(o, k, (int)cap, d.d[0]);
        if (d.n > 1) {
            k = put(o, k, (int)cap, '.');
            for (int i = 1; i < d.n; i++) k = put(o, k, (int)cap, d.d[i]);
        }
        k = put(o, k, (int)cap, 'e');
        char tmp[16];
        int n = sprintf(tmp, "%d", d.dp - 1);
        for (int i = 0; i < n; i++) k = put(o, k, (int)cap, tmp[i]);
        return k;
    }
    if (d.dp <= 0) {
        k = put(o, k, (int)cap, '0');
        k = put(o, k, (int)cap, '.');
        for (int i = 0; i < -d.dp; i++) k = put(o, k, (int)cap, '0');
        for (int i = 0; i < d.n; i++) k = put(o, k, (int)cap, d.d[i]);
    } else if (d.dp >= d.n) {
        for (int i = 0; i < d.n; i++) k = put(o, k, (int)cap, d.d[i]);
        for (int i = d.n; i < d.dp; i++) k = put(o, k, (int)cap, '0');
        if (mode == 1) {
            k = put(o, k, (int)cap, '.');
            k = put(o, k, (int)cap, '0');
        }
    } else {
        for (int i = 0; i < d.dp; i++) k = put(o, k, (int)cap, d.d[i]);
        k = put(o, k, (int)cap, '.');
        for (int i = d.dp; i < d.n; i++) k = put(o, k, (int)cap, d.d[i]);
    }
    return k;
}

// "3.25" -> 3.25; *ok = 0 when it isn't a float
USED double rt_parse_float(const char *p, size_t n, int *ok) {
    char buf[512];
    if (n == 0 || n >= sizeof buf) {
        *ok = 0;
        return 0;
    }
    memcpy(buf, p, n);
    buf[n] = 0;
    // Rust accepts: [+-] digits [. digits] [e [+-] digits], inf, NaN
    if (!strcmp(buf, "inf") || !strcmp(buf, "+inf") || !strcmp(buf, "infinity")) {
        *ok = 1;
        return __builtin_inf();
    }
    if (!strcmp(buf, "-inf") || !strcmp(buf, "-infinity")) {
        *ok = 1;
        return -__builtin_inf();
    }
    if (!strcmp(buf, "NaN")) {
        *ok = 1;
        return __builtin_nan("");
    }
    const char *s = buf;
    if (*s == '+' || *s == '-') s++;
    int digits = 0;
    while (*s >= '0' && *s <= '9') s++, digits++;
    if (*s == '.') {
        s++;
        while (*s >= '0' && *s <= '9') s++, digits++;
    }
    if (digits == 0) {
        *ok = 0;
        return 0;
    }
    if (*s == 'e' || *s == 'E') {
        s++;
        if (*s == '+' || *s == '-') s++;
        if (!(*s >= '0' && *s <= '9')) {
            *ok = 0;
            return 0;
        }
        while (*s >= '0' && *s <= '9') s++;
    }
    if (*s) {
        *ok = 0;
        return 0;
    }
    *ok = 1;
    return strtod(buf, NULL);
}

USED uint64_t rt_time_nanos(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000u + ts.tv_nsec;
}

USED uint64_t rt_time_unix_nanos(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (uint64_t)ts.tv_sec * 1000000000u + ts.tv_nsec;
}

USED void rt_sleep_nanos(uint64_t ns) {
    struct timespec ts = {(time_t)(ns / 1000000000u), (long)(ns % 1000000000u)};
    nanosleep(&ts, NULL);
}

// files: read a whole file into a malloc'd buffer
USED char *rt_read_file(const char *path, size_t plen, size_t *len, int *err) {
    char p[4096];
    if (plen >= sizeof p) {
        *err = ENAMETOOLONG;
        return NULL;
    }
    memcpy(p, path, plen);
    p[plen] = 0;
    FILE *f = fopen(p, "rb");
    if (!f) {
        *err = errno;
        return NULL;
    }
    size_t cap = 4096, n = 0;
    char *buf = malloc(cap);
    size_t k;
    while ((k = fread(buf + n, 1, cap - n, f)) > 0) {
        n += k;
        if (n == cap) buf = realloc(buf, cap *= 2);
    }
    fclose(f);
    *len = n;
    *err = 0;
    return buf;
}

USED int rt_write_file(const char *path, size_t plen, const char *data, size_t len, int append) {
    char p[4096];
    if (plen >= sizeof p) return ENAMETOOLONG;
    memcpy(p, path, plen);
    p[plen] = 0;
    FILE *f = fopen(p, append ? "ab" : "wb");
    if (!f) return errno;
    if (len && fwrite(data, 1, len, f) != len) {
        int e = errno;
        fclose(f);
        return e ? e : EIO;
    }
    fclose(f);
    return 0;
}

USED const char *rt_strerror(int e) { return strerror(e); }

USED char *rt_getenv(const char *name, size_t n) {
    char k[512];
    if (n >= sizeof k) return NULL;
    memcpy(k, name, n);
    k[n] = 0;
    return getenv(k);
}

USED uint64_t rt_random_seed(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (uint64_t)ts.tv_nsec * 6364136223846793005ULL ^ (uint64_t)ts.tv_sec ^ (uint64_t)getpid() << 32;
}
