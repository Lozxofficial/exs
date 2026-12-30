// <stdlib.h>: number conversion, sorting, random numbers, the environment.
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <strings.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "xfloat.h"

extern const char *__progname;

int abs(int x) { return x < 0 ? -x : x; }
long labs(long x) { return x < 0 ? -x : x; }
long long llabs(long long x) { return x < 0 ? -x : x; }
div_t div(int a, int b) { return (div_t){a / b, a % b}; }
ldiv_t ldiv(long a, long b) { return (ldiv_t){a / b, a % b}; }
lldiv_t lldiv(long long a, long long b) { return (lldiv_t){a / b, a % b}; }

// Parses an unsigned magnitude; *neg reports a leading minus sign.
static unsigned long long parse_ull(const char *s, char **end, int base, int *neg, int *overflow) {
    const char *p = s;
    while (isspace((unsigned char)*p)) p++;
    *neg = 0;
    *overflow = 0;
    if (*p == '-' || *p == '+') *neg = *p++ == '-';
    if ((base == 0 || base == 16) && p[0] == '0' && (p[1] | 32) == 'x' && isxdigit((unsigned char)p[2])) {
        p += 2;
        base = 16;
    } else if (base == 0) {
        base = *p == '0' ? 8 : 10;
    }
    unsigned long long v = 0;
    const char *digits = p;
    for (;; p++) {
        int d;
        if (isdigit((unsigned char)*p)) d = *p - '0';
        else if (isalpha((unsigned char)*p)) d = (*p | 32) - 'a' + 10;
        else break;
        if (d >= base) break;
        if (v > (~0ULL - d) / base) *overflow = 1;
        else v = v * base + d;
    }
    if (end) *end = (char *)(p == digits ? s : p);
    return v;
}

unsigned long long strtoull(const char *s, char **end, int base) {
    int neg, of;
    unsigned long long v = parse_ull(s, end, base, &neg, &of);
    if (of) {
        errno = ERANGE;
        return ~0ULL;
    }
    return neg ? -v : v;
}

unsigned long strtoul(const char *s, char **end, int base) { return strtoull(s, end, base); }

long long strtoll(const char *s, char **end, int base) {
    int neg, of;
    unsigned long long v = parse_ull(s, end, base, &neg, &of);
    if (of || v > (unsigned long long)LLONG_MAX + neg) {
        errno = ERANGE;
        return neg ? LLONG_MIN : LLONG_MAX;
    }
    return neg ? -(long long)v : (long long)v;
}

long strtol(const char *s, char **end, int base) { return strtoll(s, end, base); }
intmax_t strtoimax(const char *s, char **end, int base) { return strtoll(s, end, base); }
uintmax_t strtoumax(const char *s, char **end, int base) { return strtoull(s, end, base); }
int atoi(const char *s) { return (int)strtol(s, 0, 10); }
long atol(const char *s) { return strtol(s, 0, 10); }
long long atoll(const char *s) { return strtoll(s, 0, 10); }

// Decimal (and inf/nan) to floating point, through long double so typical
// inputs round correctly (on ARM through double: see xfloat.h).
xfloat __strtox(const char *s, char **end) {
    const char *p = s;
    while (isspace((unsigned char)*p)) p++;
    int neg = 0;
    if (*p == '-' || *p == '+') neg = *p++ == '-';
    if (!strncasecmp(p, "inf", 3)) {
        p += strncasecmp(p, "infinity", 8) ? 3 : 8;
        if (end) *end = (char *)p;
        return neg ? -XF_INF : XF_INF;
    }
    if (!strncasecmp(p, "nan", 3)) {
        if (end) *end = (char *)p + 3;
        return XF_NAN;
    }
    unsigned long long mant = 0;
    int exp10 = 0, digits = 0, any = 0;
    for (; isdigit((unsigned char)*p); p++, any = 1) {
        if (digits < 19) mant = mant * 10 + (*p - '0'), digits += mant != 0;
        else exp10++;
    }
    if (*p == '.') {
        for (p++; isdigit((unsigned char)*p); p++, any = 1) {
            if (digits < 19) mant = mant * 10 + (*p - '0'), digits += mant != 0, exp10--;
        }
    }
    if (!any) {
        if (end) *end = (char *)s;
        return 0;
    }
    if ((*p | 32) == 'e') {
        const char *q = p + 1;
        int eneg = 0, e = 0;
        if (*q == '-' || *q == '+') eneg = *q++ == '-';
        if (isdigit((unsigned char)*q)) {
            while (isdigit((unsigned char)*q)) {
                if (e < 100000) e = e * 10 + (*q - '0');
                q++;
            }
            exp10 += eneg ? -e : e;
            p = q;
        }
    }
    if (end) *end = (char *)p;
    xfloat v = mant, scale = 1, base = 10;
    int e = exp10 < 0 ? -exp10 : exp10;
    for (; e; e >>= 1, base *= base)
        if (e & 1) scale *= base;
    v = exp10 < 0 ? v / scale : v * scale;
    if (v == XF_INF || (v == 0 && mant)) errno = ERANGE;
    return neg ? -v : v;
}

long double strtold(const char *s, char **end) { return __strtox(s, end); }

// Out of range for the narrower type (but not for long double): ERANGE too.
static void narrow_range(xfloat v, xfloat n) {
    if ((n == XF_INF || n == -XF_INF) && v == v && v != n) errno = ERANGE;
    else if (n == 0 && v != 0) errno = ERANGE;
}

double strtod(const char *s, char **end) {
    xfloat v = __strtox(s, end);
    double d = (double)v;
    narrow_range(v, d);
    return d;
}

float strtof(const char *s, char **end) {
    xfloat v = __strtox(s, end);
    float f = (float)v;
    narrow_range(v, f);
    return f;
}
double atof(const char *s) { return strtod(s, 0); }

// --- sorting and searching ---

static void swap_bytes(char *a, char *b, size_t n) {
    while (n--) {
        char t = *a;
        *a++ = *b;
        *b++ = t;
    }
}

// Quicksort with median-of-three, insertion sort for short runs, and
// recursion on the smaller side only.
void qsort(void *base, size_t n, size_t size, int (*cmp)(const void *, const void *)) {
    char *a = base;
    while (n > 8) {
        char *lo = a, *mid = a + (n / 2) * size, *hi = a + (n - 1) * size;
        if (cmp(mid, lo) < 0) swap_bytes(mid, lo, size);
        if (cmp(hi, mid) < 0) {
            swap_bytes(hi, mid, size);
            if (cmp(mid, lo) < 0) swap_bytes(mid, lo, size);
        }
        swap_bytes(mid, lo, size); // pivot to the front
        size_t i = 1, j = n - 1;
        for (;;) {
            while (i <= j && cmp(a + i * size, a) < 0) i++;
            while (j >= i && cmp(a + j * size, a) > 0) j--;
            if (i >= j) break;
            swap_bytes(a + i * size, a + j * size, size);
            i++, j--;
        }
        swap_bytes(a, a + j * size, size);
        size_t left = j, right = n - j - 1;
        if (left < right) {
            qsort(a, left, size, cmp);
            a += (j + 1) * size;
            n = right;
        } else {
            qsort(a + (j + 1) * size, right, size, cmp);
            n = left;
        }
    }
    for (size_t i = 1; i < n; i++)
        for (size_t k = i; k > 0 && cmp(a + (k - 1) * size, a + k * size) > 0; k--)
            swap_bytes(a + (k - 1) * size, a + k * size, size);
}

void *bsearch(const void *key, const void *base, size_t n, size_t size, int (*cmp)(const void *, const void *)) {
    const char *a = base;
    while (n) {
        const char *mid = a + (n / 2) * size;
        int c = cmp(key, mid);
        if (!c) return (void *)mid;
        if (c > 0) {
            a = mid + size;
            n -= n / 2 + 1;
        } else {
            n /= 2;
        }
    }
    return 0;
}

// --- random numbers (xorshift64*) ---

static unsigned long long rng = 0x9E3779B97F4A7C15ULL;
void srand(unsigned seed) { rng = seed * 0x9E3779B97F4A7C15ULL + 1; }
int rand(void) {
    rng ^= rng >> 12;
    rng ^= rng << 25;
    rng ^= rng >> 27;
    return (int)((rng * 0x2545F4914F6CDD1DULL) >> 33);
}

// --- environment ---

static char **owned_env; // environ once we have copied it to the heap
static size_t env_count, env_cap;

static int env_own(void) {
    if (owned_env && environ == owned_env) return 0;
    size_t n = 0;
    while (environ && environ[n]) n++;
    char **e = malloc((n + 8) * sizeof(char *));
    if (!e) return -1;
    for (size_t i = 0; i < n; i++) e[i] = environ[i];
    e[n] = 0;
    owned_env = environ = e;
    env_count = n;
    env_cap = n + 8;
    return 0;
}

static ssize_t env_find(const char *name, size_t len) {
    for (size_t i = 0; environ && environ[i]; i++)
        if (!strncmp(environ[i], name, len) && environ[i][len] == '=') return i;
    return -1;
}

char *getenv(const char *name) {
    size_t len = strlen(name);
    ssize_t i = env_find(name, len);
    return i < 0 ? 0 : environ[i] + len + 1;
}

int putenv(char *s) {
    char *eq = strchr(s, '=');
    if (!eq || eq == s || env_own() < 0) {
        errno = eq ? ENOMEM : EINVAL;
        return -1;
    }
    ssize_t i = env_find(s, eq - s);
    if (i >= 0) {
        environ[i] = s;
        return 0;
    }
    if (env_count + 1 >= env_cap) {
        char **e = realloc(environ, env_cap * 2 * sizeof(char *));
        if (!e) return -1;
        owned_env = environ = e;
        env_cap *= 2;
    }
    environ[env_count++] = s;
    environ[env_count] = 0;
    return 0;
}

int setenv(const char *name, const char *value, int overwrite) {
    if (!name || !*name || strchr(name, '=')) {
        errno = EINVAL;
        return -1;
    }
    if (!overwrite && getenv(name)) return 0;
    size_t nl = strlen(name), vl = strlen(value);
    char *s = malloc(nl + vl + 2);
    if (!s) return -1;
    memcpy(s, name, nl);
    s[nl] = '=';
    memcpy(s + nl + 1, value, vl + 1);
    return putenv(s); // the old string may be static; it is not freed
}

int unsetenv(const char *name) {
    if (env_own() < 0) return -1;
    size_t len = strlen(name);
    ssize_t i;
    while ((i = env_find(name, len)) >= 0) {
        memmove(&environ[i], &environ[i + 1], (env_count - i) * sizeof(char *));
        env_count--;
    }
    return 0;
}

int clearenv(void) {
    if (env_own() < 0) return -1;
    environ[0] = 0;
    env_count = 0;
    return 0;
}

// --- processes ---

_Noreturn void abort(void) {
    fflush(stderr);
    raise(6); // SIGABRT
    _exit(134); // its handler returned
}

_Noreturn void __assert_fail(const char *expr, const char *file, int line, const char *func) {
    fprintf(stderr, "%s: %s:%d: %s: assertion '%s' failed\n", __progname, file, line, func, expr);
    abort();
}

int system(const char *cmd) {
    if (!cmd) return access("/bin/sh", X_OK) == 0;
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        char *argv[] = {"sh", "-c", (char *)cmd, 0};
        execve("/bin/sh", argv, environ);
        _exit(127);
    }
    int status;
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR) return -1;
    return status;
}

char *realpath(const char *path, char *resolved) {
    char cwd[PATH_MAX], buf[PATH_MAX];
    if (path[0] != '/') {
        if (!getcwd(cwd, sizeof(cwd))) return 0;
        snprintf(buf, sizeof(buf), "%s/%s", cwd, path);
    } else {
        snprintf(buf, sizeof(buf), "%s", path);
    }
    char out[PATH_MAX];
    size_t len = 0;
    for (char *save, *part = strtok_r(buf, "/", &save); part; part = strtok_r(0, "/", &save)) {
        if (!strcmp(part, ".")) continue;
        if (!strcmp(part, "..")) {
            while (len && out[len - 1] != '/') len--;
            if (len) len--;
            continue;
        }
        size_t pl = strlen(part);
        if (len + pl + 2 > sizeof(out)) {
            errno = ENAMETOOLONG;
            return 0;
        }
        out[len++] = '/';
        memcpy(out + len, part, pl);
        len += pl;
    }
    if (!len) out[len++] = '/';
    out[len] = 0;
    struct stat st;
    if (stat(out, &st) < 0) return 0;
    if (!resolved && !(resolved = malloc(len + 1))) return 0;
    memcpy(resolved, out, len + 1);
    return resolved;
}

static int fill_template(char *tmpl) {
    size_t len = strlen(tmpl);
    if (len < 6 || strcmp(tmpl + len - 6, "XXXXXX")) {
        errno = EINVAL;
        return -1;
    }
    static const char chars[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    unsigned long long r = ts.tv_nsec ^ ((unsigned long long)getpid() << 20) ^ (unsigned long long)rand();
    for (int i = 0; i < 6; i++, r /= 36) tmpl[len - 6 + i] = chars[r % 36];
    return 0;
}

int mkstemp(char *tmpl) {
    for (int tries = 0; tries < 100; tries++) {
        if (fill_template(tmpl) < 0) return -1;
        int fd = open(tmpl, O_RDWR | O_CREAT | O_EXCL, 0600);
        if (fd >= 0 || errno != EEXIST) return fd;
    }
    return -1;
}

char *mkdtemp(char *tmpl) {
    for (int tries = 0; tries < 100; tries++) {
        if (fill_template(tmpl) < 0) return 0;
        if (mkdir(tmpl, 0700) == 0) return tmpl;
        if (errno != EEXIST) return 0;
    }
    return 0;
}
