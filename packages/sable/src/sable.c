// sable: a statistical data language for exs.
//
// sable runs programs written in the data-step language made popular by the SAS
// System: DATA steps (SET, MERGE, BY, INPUT with DATALINES or INFILE, IF/THEN,
// DO loops, arrays, RETAIN, OUTPUT, PUT) and the common procedures (PRINT, SORT,
// MEANS, FREQ, CONTENTS, IMPORT and EXPORT of CSV files), with %LET macro
// variables and formats. It is an independent implementation written from
// scratch for exs, and is not affiliated with or derived from SAS Institute's
// software. SAS is a registered trademark of SAS Institute Inc.
//
//   sable prog.sas        run a program; the listing goes to stdout, the log to stderr
//   sable -q prog.sas     leave the NOTE: lines out of the log
//   sable                 read the program from stdin
//
// Data sets live in memory in the WORK library. LIBNAME name 'dir' makes a
// library whose data sets are also saved as name.sbd files in that directory,
// so they outlive the program.
#include <ctype.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#define VERSION "1.0"

// ---------------------------------------------------------------- utilities

static int quiet, errors, linesize = 100;
static jmp_buf step_fail; // a syntax or run-time error ends the current step
static int src_line;      // line of the statement being parsed, for messages

static void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) {
        fprintf(stderr, "ERROR: out of memory\n");
        exit(2);
    }
    return p;
}

static void *xrealloc(void *p, size_t n) {
    p = realloc(p, n ? n : 1);
    if (!p) {
        fprintf(stderr, "ERROR: out of memory\n");
        exit(2);
    }
    return p;
}

static char *xstrdup(const char *s) {
    size_t n = strlen(s);
    char *d = xmalloc(n + 1);
    memcpy(d, s, n + 1);
    return d;
}

static char *xstrndup(const char *s, size_t n) {
    char *d = xmalloc(n + 1);
    memcpy(d, s, n);
    d[n] = 0;
    return d;
}

static char *upper_dup(const char *s) {
    char *d = xstrdup(s);
    for (char *p = d; *p; p++) *p = toupper((unsigned char)*p);
    return d;
}

static void note(const char *fmt, ...) {
    if (quiet) return;
    va_list ap;
    va_start(ap, fmt);
    fputs("NOTE: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

static void warn(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fputs("WARNING: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

// Reports an error and abandons the current step.
__attribute__((noreturn)) static void fail(const char *fmt, ...);
static void fail(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "ERROR: ");
    vfprintf(stderr, fmt, ap);
    if (src_line) fprintf(stderr, " (line %d)", src_line);
    fputc('\n', stderr);
    va_end(ap);
    errors++;
    longjmp(step_fail, 1);
}

// Scratch memory for values made while evaluating one statement. It is reset
// before each statement runs, so nothing may keep a pointer into it.
static char *arena;
static size_t arena_used, arena_cap;
static char **arena_big;
static int arena_nbig;

static char *tmp_alloc(size_t n) {
    n = (n + 15) & ~(size_t)15;
    if (n > 65536) {
        arena_big = xrealloc(arena_big, (arena_nbig + 1) * sizeof(char *));
        return arena_big[arena_nbig++] = xmalloc(n);
    }
    if (!arena) arena = xmalloc(arena_cap = 1 << 20);
    if (arena_used + n > arena_cap) { // full: hand out heap memory until the next reset
        arena_big = xrealloc(arena_big, (arena_nbig + 1) * sizeof(char *));
        return arena_big[arena_nbig++] = xmalloc(n);
    }
    char *p = arena + arena_used;
    arena_used += n;
    return p;
}

static void tmp_reset(void) {
    arena_used = 0;
    for (int i = 0; i < arena_nbig; i++) free(arena_big[i]);
    arena_nbig = 0;
}

static char *tmp_strndup(const char *s, size_t n) {
    char *d = tmp_alloc(n + 1);
    memcpy(d, s, n);
    d[n] = 0;
    return d;
}

static char *tmp_printf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char buf[512];
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0) n = 0;
    if (n >= (int)sizeof(buf)) n = sizeof(buf) - 1;
    return tmp_strndup(buf, n);
}

// A growable string.
typedef struct {
    char *s;
    int n, cap;
} Buf;

static void buf_add(Buf *b, const char *s, int n) {
    if (b->n + n + 1 > b->cap) {
        b->cap = (b->n + n + 1) * 2;
        b->s = xrealloc(b->s, b->cap);
    }
    memcpy(b->s + b->n, s, n);
    b->n += n;
    b->s[b->n] = 0;
}

static void buf_str(Buf *b, const char *s) { buf_add(b, s, strlen(s)); }

static void buf_char(Buf *b, char c) { buf_add(b, &c, 1); }

// ---------------------------------------------------------------- values

enum { NUM, CHR };

// A value: a number (missing is NaN) or a string (trailing blanks are never kept).
typedef struct {
    double n;
    const char *s; // non-null for character values
} Val;

#define MISSING (__builtin_nan(""))
#define IS_MISSING(x) (isnan(x))

static Val num_val(double n) { return (Val){n, 0}; }
static Val str_val(const char *s) { return (Val){0, s}; }

static int str_cmp(const char *a, const char *b) { // blanks pad the shorter string
    while (*a || *b) {
        unsigned char ca = *a ? *a : ' ', cb = *b ? *b : ' ';
        if (ca != cb) return ca < cb ? -1 : 1;
        if (*a) a++;
        if (*b) b++;
    }
    return 0;
}

static int num_cmp(double a, double b) { // missing is below every number
    int ma = IS_MISSING(a), mb = IS_MISSING(b);
    if (ma || mb) return ma && mb ? 0 : ma ? -1 : 1;
    return a < b ? -1 : a > b ? 1 : 0;
}

static char *rtrim_tmp(const char *s) {
    int n = strlen(s);
    while (n > 0 && s[n - 1] == ' ') n--;
    return tmp_strndup(s, n);
}

// ---------------------------------------------------------------- dates

// Dates count days from 1 January 1960.
static long days_from_civil(long y, int m, int d) {
    y -= m <= 2;
    long era = (y >= 0 ? y : y - 399) / 400;
    long yoe = y - era * 400;
    long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468 - (-3653); // days since 1970, moved to 1960
}

static void civil_from_days(long z, long *y, int *m, int *d) {
    z += -3653 + 719468;
    long era = (z >= 0 ? z : z - 146096) / 146097;
    long doe = z - era * 146097;
    long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long yy = yoe + era * 400;
    long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    long mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp < 10 ? mp + 3 : mp - 9;
    *y = yy + (*m <= 2);
}

static const char *month_names[] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN",
                                    "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};
static const char *month_long[] = {"January", "February", "March",     "April",   "May",      "June",
                                   "July",    "August",   "September", "October", "November", "December"};
static const char *day_long[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};

static int valid_date(long y, int m, int d) {
    static const int mdays[] = {31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m < 1 || m > 12 || d < 1 || d > mdays[m - 1]) return 0;
    if (m == 2 && d == 29 && !((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) return 0;
    return 1;
}

// Reads 01JAN2020 / 1jan20 style dates. Returns 1 and sets *out.
static int parse_date9(const char *s, double *out) {
    while (*s == ' ') s++;
    int d = 0, nd = 0;
    while (isdigit((unsigned char)*s) && nd < 2) d = d * 10 + (*s++ - '0'), nd++;
    if (!nd) return 0;
    char mon[4] = {0};
    for (int i = 0; i < 3; i++) {
        if (!isalpha((unsigned char)*s)) return 0;
        mon[i] = toupper((unsigned char)*s++);
    }
    int m = 0;
    for (int i = 0; i < 12; i++)
        if (!strcmp(mon, month_names[i])) m = i + 1;
    if (!m) return 0;
    long y = 0;
    int ny = 0;
    while (isdigit((unsigned char)*s)) y = y * 10 + (*s++ - '0'), ny++;
    if (ny == 2) y += y < 40 ? 2000 : 1900; // two-digit years: 1940-2039
    else if (ny != 4) return 0;
    while (*s == ' ') s++;
    if (*s || !valid_date(y, m, d)) return 0;
    *out = days_from_civil(y, m, d);
    return 1;
}

// Reads numbers split by / - or nothing, in the order the letters give (m d y).
static int parse_date_order(const char *s, const char *order, double *out) {
    long part[3] = {0, 0, 0};
    int len[3] = {0, 0, 0};
    while (*s == ' ') s++;
    int compact = 1;
    for (const char *p = s; *p; p++)
        if (!isdigit((unsigned char)*p) && *p != ' ') compact = 0;
    if (compact) { // 20200131 or 01312020
        int n = strlen(s);
        while (n && s[n - 1] == ' ') n--;
        if (n != 8 && n != 6) return 0;
        int pos = 0;
        for (int i = 0; i < 3; i++) {
            int w = order[i] == 'y' ? n - 4 : 2;
            for (int k = 0; k < w; k++) part[i] = part[i] * 10 + (s[pos++] - '0');
            len[i] = w;
        }
    } else {
        for (int i = 0; i < 3; i++) {
            if (!isdigit((unsigned char)*s)) return 0;
            while (isdigit((unsigned char)*s)) part[i] = part[i] * 10 + (*s++ - '0'), len[i]++;
            if (i < 2) {
                if (*s != '/' && *s != '-' && *s != '.' && *s != ' ') return 0;
                s++;
            }
        }
        while (*s == ' ') s++;
        if (*s) return 0;
    }
    long y = 0;
    int m = 0, d = 0;
    for (int i = 0; i < 3; i++) {
        if (order[i] == 'y') {
            y = part[i];
            if (len[i] == 2) y += y < 40 ? 2000 : 1900;
        } else if (order[i] == 'm') m = part[i];
        else d = part[i];
    }
    if (!valid_date(y, m, d)) return 0;
    *out = days_from_civil(y, m, d);
    return 1;
}

// ---------------------------------------------------------------- formats

// A format such as 8.2, $10., DOLLAR12.2, DATE9.; name is uppercase and starts
// with $ for character formats, empty for plain w.d.
typedef struct {
    char name[16];
    int w, d, set;
} Fmt;

// Prints a number as BESTw. does: the most digits that fit in w columns.
static char *fmt_best(double x, int w) {
    if (IS_MISSING(x)) return tmp_strndup(".", 1);
    if (w <= 0) w = 12;
    if (x == 0) return tmp_strndup("0", 1);
    if (x == floor(x) && fabs(x) < 1e15) {
        char *s = tmp_printf("%.0f", x);
        if ((int)strlen(s) <= w) return s;
    }
    for (int prec = w; prec >= 1; prec--) {
        char *s = tmp_printf("%.*g", prec, x);
        if (strchr(s, 'e')) { // write E notation the way the listing does: 1.5E12
            char m[64], *e = strchr(s, 'e');
            int exp = atoi(e + 1);
            *e = 0;
            snprintf(m, sizeof(m), "%sE%s%d", s, exp < 0 ? "-" : "", abs(exp));
            s = tmp_strndup(m, strlen(m));
        }
        if ((int)strlen(s) <= w) {
            if (strchr(s, '.') && !strchr(s, 'E')) { // drop trailing zeros
                int n = strlen(s);
                while (s[n - 1] == '0') s[--n] = 0;
                if (s[n - 1] == '.') s[--n] = 0;
            }
            return s;
        }
    }
    return tmp_strndup("*", 1);
}

static char *with_commas(const char *digits) { // "1234567.50" -> "1,234,567.50"
    const char *dot = strchr(digits, '.');
    int intlen = dot ? dot - digits : (int)strlen(digits);
    int neg = digits[0] == '-';
    Buf b = {0};
    if (neg) buf_char(&b, '-');
    for (int i = neg; i < intlen; i++) {
        buf_char(&b, digits[i]);
        int left = intlen - i - 1;
        if (left > 0 && left % 3 == 0) buf_char(&b, ',');
    }
    if (dot) buf_str(&b, dot);
    char *r = tmp_strndup(b.s ? b.s : "", b.n);
    free(b.s);
    return r;
}

static char *pad_left(char *s, int w) {
    int n = strlen(s);
    if (w <= 0 || n >= w) return s;
    char *r = tmp_alloc(w + 1);
    memset(r, ' ', w - n);
    memcpy(r + w - n, s, n + 1);
    return r;
}

static char *fmt_date(double x, const char *name, int w) {
    if (IS_MISSING(x)) return tmp_strndup(".", 1);
    long y;
    int m, d;
    civil_from_days((long)floor(x), &y, &m, &d);
    if (!strcmp(name, "DATE")) {
        if (w && w < 9) return tmp_printf("%02d%s%02ld", d, month_names[m - 1], y % 100);
        return tmp_printf("%02d%s%04ld", d, month_names[m - 1], y);
    }
    if (!strcmp(name, "MMDDYY")) return w && w < 10 ? tmp_printf("%02d/%02d/%02ld", m, d, y % 100) : tmp_printf("%02d/%02d/%04ld", m, d, y);
    if (!strcmp(name, "DDMMYY")) return w && w < 10 ? tmp_printf("%02d/%02d/%02ld", d, m, y % 100) : tmp_printf("%02d/%02d/%04ld", d, m, y);
    if (!strcmp(name, "YYMMDD")) return w && w < 10 ? tmp_printf("%02ld-%02d-%02d", y % 100, m, d) : tmp_printf("%04ld-%02d-%02d", y, m, d);
    if (!strcmp(name, "MONYY")) return tmp_printf("%s%04ld", month_names[m - 1], y);
    if (!strcmp(name, "YEAR")) return tmp_printf("%ld", y);
    if (!strcmp(name, "WORDDATE")) return tmp_printf("%s %d, %ld", month_long[m - 1], d, y);
    if (!strcmp(name, "WEEKDATE")) {
        long wd = ((long)floor(x) % 7 + 7 + 5) % 7; // 1 Jan 1960 was a Friday
        return tmp_printf("%s, %s %d, %ld", day_long[wd], month_long[m - 1], d, y);
    }
    return fmt_best(x, w);
}

static int is_date_fmt(const char *name) {
    static const char *names[] = {"DATE", "MMDDYY", "DDMMYY", "YYMMDD", "MONYY", "YEAR", "WORDDATE", "WEEKDATE", 0};
    for (int i = 0; names[i]; i++)
        if (!strcmp(name, names[i])) return 1;
    return 0;
}

// Writes a value with a format. Numbers come out right-aligned in the width.
static char *apply_fmt(Val v, const Fmt *f) {
    if (v.s) {
        if (f && f->set && f->name[0] == '$' && f->w > 0) {
            int n = strlen(v.s);
            if (n > f->w) return tmp_strndup(v.s, f->w);
        }
        return (char *)v.s;
    }
    double x = v.n;
    if (!f || !f->set) return fmt_best(x, 12);
    const char *name = f->name;
    int w = f->w, d = f->d;
    if (is_date_fmt(name)) return pad_left(fmt_date(x, name, w), w);
    if (IS_MISSING(x)) return pad_left(tmp_strndup(".", 1), w);
    char *s;
    if (!name[0] || !strcmp(name, "F")) s = tmp_printf("%.*f", d, x);
    else if (!strcmp(name, "BEST")) s = fmt_best(x, w ? w : 12);
    else if (!strcmp(name, "COMMA")) s = with_commas(tmp_printf("%.*f", d, x));
    else if (!strcmp(name, "DOLLAR")) {
        s = with_commas(tmp_printf("%.*f", d, fabs(x)));
        s = tmp_printf("%s$%s", x < 0 ? "-" : "", s);
    } else if (!strcmp(name, "PERCENT")) s = tmp_printf("%.*f%%", d, x * 100);
    else if (!strcmp(name, "Z")) s = tmp_printf("%0*.*f", w, d, x);
    else if (!strcmp(name, "E")) s = tmp_printf("%.*E", w > 7 ? w - 7 : 1, x);
    else if (!strcmp(name, "HEX")) s = tmp_printf("%0*lX", w, (long)x);
    else s = fmt_best(x, w);
    if (w && (int)strlen(s) > w) { // too wide: try BEST, then stars
        s = fmt_best(x, w);
        if ((int)strlen(s) > w) {
            s = tmp_alloc(w + 1);
            memset(s, '*', w);
            s[w] = 0;
        }
    }
    return pad_left(s, w);
}

// Reads a value with an informat ("" for plain numbers). Returns missing on bad input.
static double read_num(const char *s, const Fmt *f) {
    while (*s == ' ') s++;
    if (!*s || !strcmp(s, ".")) return MISSING;
    const char *name = f && f->set ? f->name : "";
    double v;
    if (!strcmp(name, "DATE") || !strcmp(name, "ANYDTDTE")) {
        if (parse_date9(s, &v)) return v;
        if (!strcmp(name, "ANYDTDTE")) {
            if (parse_date_order(s, "ymd", &v) || parse_date_order(s, "mdy", &v)) return v;
        }
        return MISSING;
    }
    if (!strcmp(name, "MMDDYY")) return parse_date_order(s, "mdy", &v) ? v : MISSING;
    if (!strcmp(name, "DDMMYY")) return parse_date_order(s, "dmy", &v) ? v : MISSING;
    if (!strcmp(name, "YYMMDD")) return parse_date_order(s, "ymd", &v) ? v : MISSING;
    char clean[128];
    int n = 0, pct = 0;
    for (; *s && n < 126; s++) {
        if ((!strcmp(name, "COMMA") || !strcmp(name, "DOLLAR")) && (*s == ',' || *s == '$')) continue;
        if (*s == '%' && !strcmp(name, "PERCENT")) {
            pct = 1;
            continue;
        }
        if (*s == '(' || *s == ')') { // (12) is negative in COMMA style
            if (*s == '(') clean[n++] = '-';
            continue;
        }
        clean[n++] = *s;
    }
    while (n > 0 && clean[n - 1] == ' ') n--;
    clean[n] = 0;
    char *end;
    v = strtod(clean, &end);
    if (end == clean || *end) return MISSING;
    if (f && f->set && f->d > 0 && !strchr(clean, '.') && !strchr(clean, 'e') && !strchr(clean, 'E'))
        v /= pow(10, f->d); // 8.2 reads "1234" as 12.34
    if (pct) v /= 100;
    return v;
}

static const char *fmt_text(const Fmt *f) {
    if (!f->set) return "";
    if (f->d) return tmp_printf("%s%d.%d", f->name, f->w, f->d);
    if (f->w) return tmp_printf("%s%d.", f->name, f->w);
    return tmp_printf("%s.", f->name);
}

// ---------------------------------------------------------------- data sets

typedef struct {
    char *name; // as first written; matched without regard to case
    int type, len;
    Fmt fmt;
    char *label;
} Var;

typedef struct {
    char *lib, *name; // uppercase
    int nvars;
    Var *vars;
    int nobs, cap;
    Val *cells; // nobs rows of nvars values; strings are owned by the data set
    char *sorted_by; // "A B" after PROC SORT, for CONTENTS
} Dataset;

typedef struct {
    char *name, *path;
} Lib;

static Dataset **sets;
static int nsets;
static Lib libs[32];
static int nlibs;
static char *last_set; // _LAST_: "LIB.NAME"

static Val *ds_row(Dataset *d, int r) { return d->cells + (size_t)r * d->nvars; }

static int ds_find_var(Dataset *d, const char *name) {
    for (int i = 0; i < d->nvars; i++)
        if (!strcasecmp(d->vars[i].name, name)) return i;
    return -1;
}

static void ds_add_row(Dataset *d, const Val *row) {
    if (d->nobs == d->cap) {
        d->cap = d->cap ? d->cap * 2 : 16;
        d->cells = xrealloc(d->cells, (size_t)d->cap * d->nvars * sizeof(Val));
    }
    Val *dst = ds_row(d, d->nobs++);
    for (int i = 0; i < d->nvars; i++) {
        dst[i] = row[i];
        if (row[i].s) dst[i].s = xstrdup(row[i].s);
        else if (d->vars[i].type == CHR) dst[i].s = xstrdup("");
    }
}

static void ds_free(Dataset *d) {
    if (!d) return;
    for (size_t i = 0; i < (size_t)d->nobs * d->nvars; i++) free((char *)d->cells[i].s);
    for (int i = 0; i < d->nvars; i++) {
        free(d->vars[i].name);
        free(d->vars[i].label);
    }
    free(d->vars);
    free(d->cells);
    free(d->lib);
    free(d->name);
    free(d->sorted_by);
    free(d);
}

static Dataset *ds_new(const char *lib, const char *name) {
    Dataset *d = xmalloc(sizeof(*d));
    memset(d, 0, sizeof(*d));
    d->lib = upper_dup(lib);
    d->name = upper_dup(name);
    return d;
}

static Var *ds_add_var(Dataset *d, const char *name, int type, int len) {
    d->vars = xrealloc(d->vars, (d->nvars + 1) * sizeof(Var));
    Var *v = &d->vars[d->nvars++];
    memset(v, 0, sizeof(*v));
    v->name = xstrdup(name);
    v->type = type;
    v->len = len;
    return v;
}

static Lib *find_lib(const char *name) {
    for (int i = 0; i < nlibs; i++)
        if (!strcasecmp(libs[i].name, name)) return &libs[i];
    return 0;
}

static const char *lib_path(const char *lib) {
    Lib *l = find_lib(lib);
    return l ? l->path : 0;
}

// Saved data sets are text: a header line, one line per variable, then the rows
// with fields split by tabs (\t \n \\ escaped; "." is a missing number).
static void ds_save(Dataset *d) {
    const char *dir = lib_path(d->lib);
    if (!dir) return;
    char path[512], lname[64];
    snprintf(lname, sizeof(lname), "%s", d->name);
    for (char *p = lname; *p; p++) *p = tolower((unsigned char)*p);
    snprintf(path, sizeof(path), "%s/%s.sbd", dir, lname);
    FILE *f = fopen(path, "w");
    if (!f) {
        warn("could not write %s", path);
        return;
    }
    fprintf(f, "SABLE 1 %d %d\n", d->nvars, d->nobs);
    for (int i = 0; i < d->nvars; i++) {
        Var *v = &d->vars[i];
        fprintf(f, "%s\t%c\t%d\t%s\t%s\n", v->name, v->type == CHR ? 'C' : 'N', v->len, fmt_text(&v->fmt),
                v->label ? v->label : "");
    }
    for (int r = 0; r < d->nobs; r++) {
        Val *row = ds_row(d, r);
        for (int i = 0; i < d->nvars; i++) {
            if (i) fputc('\t', f);
            if (row[i].s) {
                for (const char *p = row[i].s; *p; p++) {
                    if (*p == '\t') fputs("\\t", f);
                    else if (*p == '\n') fputs("\\n", f);
                    else if (*p == '\\') fputs("\\\\", f);
                    else fputc(*p, f);
                }
            } else if (IS_MISSING(row[i].n)) fputc('.', f);
            else fprintf(f, "%.17g", row[i].n);
        }
        fputc('\n', f);
    }
    fclose(f);
    tmp_reset();
}

static void parse_fmt_text(const char *s, Fmt *f);

static Dataset *ds_load(const char *lib, const char *name) {
    const char *dir = lib_path(lib);
    if (!dir) return 0;
    char path[512], lname[64];
    snprintf(lname, sizeof(lname), "%s", name);
    for (char *p = lname; *p; p++) *p = tolower((unsigned char)*p);
    snprintf(path, sizeof(path), "%s/%s.sbd", dir, lname);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char *line = 0;
    size_t cap = 0;
    int nv, no;
    if (getline(&line, &cap, f) < 0 || sscanf(line, "SABLE 1 %d %d", &nv, &no) != 2) {
        fclose(f);
        free(line);
        warn("%s is not a sable data set", path);
        return 0;
    }
    Dataset *d = ds_new(lib, name);
    for (int i = 0; i < nv && getline(&line, &cap, f) > 0; i++) {
        line[strcspn(line, "\n")] = 0;
        char *field[5] = {0};
        char *p = line;
        for (int k = 0; k < 5; k++) {
            field[k] = p;
            char *t = p ? strchr(p, '\t') : 0;
            if (t) *t = 0, p = t + 1;
            else p = 0;
        }
        Var *v = ds_add_var(d, field[0], field[1] && field[1][0] == 'C' ? CHR : NUM, field[2] ? atoi(field[2]) : 8);
        if (field[3] && field[3][0]) parse_fmt_text(field[3], &v->fmt);
        if (field[4] && field[4][0]) v->label = xstrdup(field[4]);
    }
    Val *row = xmalloc((nv ? nv : 1) * sizeof(Val));
    for (int r = 0; r < no && getline(&line, &cap, f) > 0; r++) {
        line[strcspn(line, "\n")] = 0;
        char *p = line;
        for (int i = 0; i < nv; i++) {
            char *t = strchr(p, '\t');
            if (t) *t = 0;
            if (d->vars[i].type == CHR) {
                char *o = p, *q = p;
                for (; *q; q++) {
                    if (*q == '\\' && q[1]) {
                        q++;
                        *o++ = *q == 't' ? '\t' : *q == 'n' ? '\n' : *q;
                    } else *o++ = *q;
                }
                *o = 0;
                row[i] = str_val(p);
            } else row[i] = num_val(strcmp(p, ".") ? strtod(p, 0) : MISSING);
            p = t ? t + 1 : p + strlen(p);
        }
        ds_add_row(d, row);
    }
    free(row);
    free(line);
    fclose(f);
    return d;
}

static Dataset *find_set(const char *lib, const char *name) {
    for (int i = 0; i < nsets; i++)
        if (!strcasecmp(sets[i]->lib, lib) && !strcasecmp(sets[i]->name, name)) return sets[i];
    Dataset *d = ds_load(lib, name);
    if (d) {
        sets = xrealloc(sets, (nsets + 1) * sizeof(Dataset *));
        sets[nsets++] = d;
    }
    return d;
}

// Puts a data set in its library, replacing one of the same name.
static void store_set(Dataset *d) {
    for (int i = 0; i < nsets; i++)
        if (!strcasecmp(sets[i]->lib, d->lib) && !strcasecmp(sets[i]->name, d->name)) {
            if (sets[i] != d) ds_free(sets[i]);
            sets[i] = d;
            goto saved;
        }
    sets = xrealloc(sets, (nsets + 1) * sizeof(Dataset *));
    sets[nsets++] = d;
saved:
    ds_save(d);
    free(last_set);
    char buf[128];
    snprintf(buf, sizeof(buf), "%s.%s", d->lib, d->name);
    last_set = xstrdup(buf);
}

static void drop_set(const char *lib, const char *name) {
    for (int i = 0; i < nsets; i++)
        if (!strcasecmp(sets[i]->lib, lib) && !strcasecmp(sets[i]->name, name)) {
            ds_free(sets[i]);
            sets[i] = sets[--nsets];
            break;
        }
    const char *dir = lib_path(lib);
    if (dir) {
        char path[512], lname[64];
        snprintf(lname, sizeof(lname), "%s", name);
        for (char *p = lname; *p; p++) *p = tolower((unsigned char)*p);
        snprintf(path, sizeof(path), "%s/%s.sbd", dir, lname);
        remove(path);
    }
}

// ---------------------------------------------------------------- macro variables

typedef struct {
    char *name, *value;
} MacroVar;

typedef struct {
    char *name;
    int nparams;
    char **params, **defaults; // defaults[i] is null for a positional parameter
    char *body;
} Macro;

static MacroVar *mvars;
static int nmvars;
static Macro *macros;
static int nmacros;

static const char *mvar_get(const char *name) {
    for (int i = nmvars - 1; i >= 0; i--)
        if (!strcasecmp(mvars[i].name, name)) return mvars[i].value;
    return 0;
}

static void mvar_set(const char *name, const char *value) {
    for (int i = 0; i < nmvars; i++)
        if (!strcasecmp(mvars[i].name, name)) {
            free(mvars[i].value);
            mvars[i].value = xstrdup(value);
            return;
        }
    mvars = xrealloc(mvars, (nmvars + 1) * sizeof(MacroVar));
    mvars[nmvars].name = xstrdup(name);
    mvars[nmvars++].value = xstrdup(value);
}

static Macro *find_macro(const char *name) {
    for (int i = 0; i < nmacros; i++)
        if (!strcasecmp(macros[i].name, name)) return &macros[i];
    return 0;
}

static int ident_start(int c) { return isalpha(c) || c == '_'; }
static int ident_char(int c) { return isalnum(c) || c == '_'; }

// Replaces &name (and &name.) in text with macro variable values. Unknown names
// stay as they are, with a warning. The result is malloc'd.
static char *resolve_text(const char *s) {
    Buf b = {0};
    buf_add(&b, "", 0);
    for (int guard = 0; *s; guard++) {
        if (*s == '&' && s[1] == '&') { // && resolves to &
            s++;
            continue;
        }
        if (*s == '&' && ident_start((unsigned char)s[1])) {
            const char *p = s + 1;
            while (ident_char((unsigned char)*p)) p++;
            char name[64];
            snprintf(name, sizeof(name), "%.*s", (int)(p - s - 1), s + 1);
            const char *v = mvar_get(name);
            if (v && guard < 100000) {
                buf_str(&b, v);
                s = *p == '.' ? p + 1 : p;
                continue;
            }
            warn("Apparent symbolic reference %s not resolved.", name);
        }
        buf_char(&b, *s++);
    }
    return b.s;
}

// ---------------------------------------------------------------- lexer

enum { TK_EOF, TK_ID, TK_NUM, TK_STR, TK_OP, TK_MACRO };

// operator codes beyond single characters
enum { OP_POW = 256, OP_LE, OP_GE, OP_NE, OP_CAT, OP_NOT, OP_MAXOP, OP_MINOP };

typedef struct {
    int kind, op;
    char *text; // identifier (as written) or string contents
    double num;
    int start, line;
    int quote; // the quote character of a string
} Token;

static char *src;    // the program; macro calls are spliced into it
static int pos, line_no;
static Token tok;    // the current token

static void lex_error(const char *msg) {
    src_line = line_no;
    fail("%s", msg);
}

static void skip_space(void) {
    for (;;) {
        char c = src[pos];
        if (c == '\n') line_no++, pos++;
        else if (isspace((unsigned char)c)) pos++;
        else if (c == '/' && src[pos + 1] == '*') {
            char *e = strstr(src + pos + 2, "*/");
            int end = e ? (int)(e - src) + 2 : (int)strlen(src);
            for (int i = pos; i < end; i++)
                if (src[i] == '\n') line_no++;
            pos = end;
        } else break;
    }
}

// Puts text into the program at the current position (for macro calls).
static void splice(int at, int end, const char *text) {
    int n = strlen(text), tail = strlen(src + end);
    char *ns = xmalloc(at + n + tail + 1);
    memcpy(ns, src, at);
    memcpy(ns + at, text, n);
    memcpy(ns + at + n, src + end, tail + 1);
    free(src);
    src = ns;
}

static int expand_macro_call(Macro *m, int at, int after_name);

static void next(void) {
again:
    skip_space();
    Token t = {0};
    t.start = pos;
    t.line = line_no;
    char c = src[pos];
    if (!c) {
        t.kind = TK_EOF;
        tok = t;
        return;
    }
    if (c == '&' && ident_start((unsigned char)src[pos + 1])) { // a macro variable
        int p = pos + 1;
        while (ident_char((unsigned char)src[p])) p++;
        char name[64];
        snprintf(name, sizeof(name), "%.*s", p - pos - 1, src + pos + 1);
        const char *v = mvar_get(name);
        if (v) {
            if (src[p] == '.') p++;
            splice(pos, p, v);
            goto again;
        }
        warn("Apparent symbolic reference %s not resolved.", name);
    }
    if (c == '%' && ident_start((unsigned char)src[pos + 1])) {
        int p = pos + 1;
        while (ident_char((unsigned char)src[p])) p++;
        char name[64];
        snprintf(name, sizeof(name), "%.*s", p - pos - 1, src + pos + 1);
        Macro *m = find_macro(name);
        if (m) {
            if (expand_macro_call(m, pos, p)) goto again;
        }
        t.kind = TK_MACRO;
        t.text = xstrdup(name);
        pos = p;
        tok = t;
        return;
    }
    if (ident_start((unsigned char)c)) {
        int p = pos;
        while (ident_char((unsigned char)src[p])) p++;
        // FIRST.x and LAST.x are single names
        if (src[p] == '.' && ident_start((unsigned char)src[p + 1]) &&
            ((p - pos == 5 && !strncasecmp(src + pos, "first", 5)) || (p - pos == 4 && !strncasecmp(src + pos, "last", 4)))) {
            p++;
            while (ident_char((unsigned char)src[p])) p++;
        }
        t.kind = TK_ID;
        t.text = xstrndup(src + pos, p - pos);
        pos = p;
        tok = t;
        return;
    }
    if (isdigit((unsigned char)c) || (c == '.' && isdigit((unsigned char)src[pos + 1]))) {
        char *end;
        t.kind = TK_NUM;
        t.num = strtod(src + pos, &end);
        pos = end - src;
        tok = t;
        return;
    }
    if (c == '\'' || c == '"') {
        Buf b = {0};
        buf_add(&b, "", 0);
        int p = pos + 1;
        for (;;) {
            if (!src[p]) lex_error("unterminated string");
            if (src[p] == c) {
                if (src[p + 1] == c) { // doubled quote
                    buf_char(&b, c);
                    p += 2;
                    continue;
                }
                p++;
                break;
            }
            if (src[p] == '\n') line_no++;
            buf_char(&b, src[p++]);
        }
        t.kind = TK_STR;
        t.quote = c;
        t.text = c == '"' ? resolve_text(b.s) : xstrdup(b.s);
        free(b.s);
        if ((src[p] == 'd' || src[p] == 'D') && !ident_char((unsigned char)src[p + 1])) { // '01JAN2020'd
            double v;
            if (!parse_date9(t.text, &v)) {
                pos = p;
                lex_error("invalid date constant");
            }
            t.kind = TK_NUM;
            t.num = v;
            p++;
        } else if ((src[p] == 'n' || src[p] == 'N') && !ident_char((unsigned char)src[p + 1])) { // 'my var'n
            t.kind = TK_ID;
            p++;
        }
        pos = p;
        tok = t;
        return;
    }
    t.kind = TK_OP;
    char d = src[pos + 1];
    int two = 1;
    if (c == '*' && d == '*') t.op = OP_POW;
    else if (c == '<' && d == '=') t.op = OP_LE;
    else if (c == '>' && d == '=') t.op = OP_GE;
    else if ((c == '^' || c == '~' || c == '!') && d == '=') t.op = OP_NE;
    else if ((c == '|' && d == '|') || (c == '!' && d == '!')) t.op = OP_CAT;
    else if (c == '<' && d == '>') t.op = OP_MAXOP;
    else if (c == '>' && d == '<') t.op = OP_MINOP;
    else if (c == '=' && d == '=') t.op = '=';
    else {
        two = 0;
        t.op = (c == '^' || c == '~') ? OP_NOT : (unsigned char)c;
    }
    pos += two ? 2 : 1;
    tok = t;
}

static int is_op(int op) { return tok.kind == TK_OP && tok.op == op; }
static int is_kw(const char *kw) { return tok.kind == TK_ID && !strcasecmp(tok.text, kw); }

static void syntax(const char *what) {
    src_line = tok.line;
    if (tok.kind == TK_EOF) fail("expected %s, found the end of the program", what);
    if (tok.kind == TK_OP) fail("expected %s, found '%c'", what, tok.op < 256 ? tok.op : '?');
    fail("expected %s, found '%s'", what, tok.text ? tok.text : "?");
}

static void expect_op(int op) {
    if (!is_op(op)) {
        char what[8] = {'\'', (char)op, '\'', 0};
        syntax(op == ';' ? "';'" : what);
    }
    next();
}

static int accept_op(int op) {
    if (is_op(op)) {
        next();
        return 1;
    }
    return 0;
}

static int accept_kw(const char *kw) {
    if (is_kw(kw)) {
        next();
        return 1;
    }
    return 0;
}

static char *expect_id(const char *what) {
    if (tok.kind != TK_ID) syntax(what);
    char *s = tok.text;
    next();
    return s;
}

// Skips the rest of the statement, including its ';'.
static void skip_statement(void) {
    while (tok.kind != TK_EOF && !is_op(';')) next();
    if (is_op(';')) next();
}

// Raw text from just after the current token up to the next ';' (left out of
// lexing so that quotes in comments and %LET values need not balance).
static char *raw_to_semi(int from) {
    int p = from;
    while (src[p] && src[p] != ';') {
        if (src[p] == '\n') line_no++;
        p++;
    }
    char *s = xstrndup(src + from, p - from);
    pos = src[p] ? p + 1 : p;
    return s;
}

static char *trim_dup(const char *s) {
    while (isspace((unsigned char)*s)) s++;
    int n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1])) n--;
    return xstrndup(s, n);
}

// Formats are read from the raw text, since 8.2 or dollar10.2 do not lex as one token.
// Matches [$]name[w].[d] at p. Returns the length or 0.
static int match_fmt(const char *p, Fmt *f) {
    const char *s = p;
    Fmt r = {{0}, 0, 0, 1};
    int n = 0;
    if (*s == '$') r.name[n++] = '$', s++;
    while (isalpha((unsigned char)*s) || *s == '_') {
        if (n < 15) r.name[n++] = toupper((unsigned char)*s);
        s++;
    }
    r.name[n] = 0;
    // names may end in digits (E8601DA) but here the digits are the width
    while (isdigit((unsigned char)*s)) r.w = r.w * 10 + (*s++ - '0');
    if (*s != '.') return 0;
    s++;
    while (isdigit((unsigned char)*s)) r.d = r.d * 10 + (*s++ - '0');
    if (ident_char((unsigned char)*s)) return 0;
    if (f) *f = r;
    return s - p;
}

static void parse_fmt_text(const char *s, Fmt *f) {
    if (!match_fmt(s, f)) memset(f, 0, sizeof(*f));
}

// If a format starts at the current token, reads it into f and moves past it.
static int try_format(Fmt *f) {
    if (tok.kind != TK_ID && tok.kind != TK_NUM && !is_op('$')) return 0;
    int n = match_fmt(src + tok.start, f);
    if (!n) return 0;
    if (!strcmp(f->name, "BEST") && !f->w) f->w = 12;
    pos = tok.start + n;
    next();
    return 1;
}

static void expect_format(Fmt *f) {
    if (!try_format(f)) syntax("a format");
}

// %macro calls: %name or %name(args). Expands parameters in the body at once.
static int expand_macro_call(Macro *m, int at, int after_name) {
    int p = after_name;
    char **args = xmalloc((m->nparams + 1) * sizeof(char *));
    for (int i = 0; i < m->nparams; i++) args[i] = m->defaults[i] ? xstrdup(m->defaults[i]) : xstrdup("");
    int q = p;
    while (isspace((unsigned char)src[q])) q++;
    if (src[q] == '(') {
        p = q + 1;
        int k = 0;
        for (;;) {
            int depth = 0, s = p;
            while (src[p] && !(depth == 0 && (src[p] == ',' || src[p] == ')'))) {
                if (src[p] == '(') depth++;
                if (src[p] == ')') depth--;
                if (src[p] == '\'' || src[p] == '"') {
                    char qc = src[p++];
                    while (src[p] && src[p] != qc) p++;
                }
                if (src[p]) p++;
            }
            char *arg = xstrndup(src + s, p - s), *a = trim_dup(arg);
            free(arg);
            char *eq = strchr(a, '=');
            int done = 0;
            if (eq) { // keyword argument
                char *name = trim_dup(xstrndup(a, eq - a));
                for (int i = 0; i < m->nparams; i++)
                    if (!strcasecmp(m->params[i], name)) {
                        free(args[i]);
                        args[i] = trim_dup(eq + 1);
                        done = 1;
                    }
            }
            if (!done && *a) {
                if (k < m->nparams) {
                    free(args[k]);
                    args[k] = xstrdup(a);
                }
                k++;
            }
            free(a);
            if (src[p] == ',') {
                p++;
                continue;
            }
            if (src[p] == ')') p++;
            break;
        }
    }
    // substitute &param in the body; other references resolve when lexed
    Buf b = {0};
    buf_add(&b, "", 0);
    for (const char *s = m->body; *s;) {
        if (*s == '&' && ident_start((unsigned char)s[1])) {
            const char *e = s + 1;
            while (ident_char((unsigned char)*e)) e++;
            int hit = -1;
            for (int i = 0; i < m->nparams; i++)
                if ((int)strlen(m->params[i]) == e - s - 1 && !strncasecmp(m->params[i], s + 1, e - s - 1)) hit = i;
            if (hit >= 0) {
                buf_str(&b, args[hit]);
                s = *e == '.' ? e + 1 : e;
                continue;
            }
        }
        buf_char(&b, *s++);
    }
    for (int i = 0; i < m->nparams; i++) free(args[i]);
    free(args);
    splice(at, p, b.s);
    free(b.s);
    return 1;
}

// %MACRO name(params); body %MEND;  (the current token is MACRO)
static void define_macro(void) {
    int p = pos;
    while (isspace((unsigned char)src[p])) p++;
    int s = p;
    while (ident_char((unsigned char)src[p])) p++;
    Macro m = {0};
    m.name = xstrndup(src + s, p - s);
    while (isspace((unsigned char)src[p])) p++;
    if (src[p] == '(') {
        p++;
        for (;;) {
            int a = p;
            while (src[p] && src[p] != ',' && src[p] != ')') p++;
            char *part = xstrndup(src + a, p - a), *t = trim_dup(part);
            free(part);
            if (*t) {
                m.params = xrealloc(m.params, (m.nparams + 1) * sizeof(char *));
                m.defaults = xrealloc(m.defaults, (m.nparams + 1) * sizeof(char *));
                char *eq = strchr(t, '=');
                if (eq) {
                    *eq = 0;
                    m.params[m.nparams] = trim_dup(t);
                    m.defaults[m.nparams] = trim_dup(eq + 1);
                } else {
                    m.params[m.nparams] = xstrdup(t);
                    m.defaults[m.nparams] = 0;
                }
                m.nparams++;
            }
            free(t);
            if (src[p] == ',') {
                p++;
                continue;
            }
            if (src[p] == ')') p++;
            break;
        }
    }
    while (src[p] && src[p] != ';') p++;
    if (src[p]) p++;
    int body = p;
    for (;;) {
        if (!src[p]) {
            src_line = line_no;
            fail("%%MACRO %s has no %%MEND", m.name);
        }
        if (src[p] == '%' && !strncasecmp(src + p + 1, "mend", 4) && !ident_char((unsigned char)src[p + 5])) break;
        if (src[p] == '\n') line_no++;
        p++;
    }
    m.body = xstrndup(src + body, p - body);
    while (src[p] && src[p] != ';') p++;
    pos = src[p] ? p + 1 : p;
    macros = xrealloc(macros, (nmacros + 1) * sizeof(Macro));
    macros[nmacros++] = m;
    next();
}

// ---------------------------------------------------------------- forward declarations

struct Expr;
void macro_statement(void);
void global_statement(void);
static double lgamma_approx(double x);
static int sql_mode;
static struct Expr *sql_column(const char *name);
static struct Expr *sql_agg(const char *name);
static struct Expr *sql_case(void);
static Val sql_eval_agg(struct Expr *e);
static Val sql_eval_case(struct Expr *e);

// ---------------------------------------------------------------- the program data vector

typedef struct {
    char *name;
    int type, len;
    Val v;
    int retain;    // keeps its value from one iteration to the next
    int automatic; // _N_, FIRST.x, IN= and END= variables: never written out
    int dropped;   // by DROP/KEEP
    int kept;      // named by KEEP
    Fmt fmt, infmt;
    char *label;
    double init; // RETAIN's first value
    char *init_s;
} PVar;

typedef struct {
    char *name;
    int n, *vars;
} Array;

typedef struct {
    PVar *v;
    int nv;
    Array *arr;
    int narr;
    int borrowed; // values point into a data set (procedures): never freed
} Ctx;

static Ctx *cx;

static int find_var(const char *name) {
    for (int i = 0; i < cx->nv; i++)
        if (!strcasecmp(cx->v[i].name, name)) return i;
    return -1;
}

static int add_var(const char *name, int type, int len) {
    int i = find_var(name);
    if (i >= 0) return i;
    cx->v = xrealloc(cx->v, (cx->nv + 1) * sizeof(PVar));
    PVar *p = &cx->v[cx->nv];
    memset(p, 0, sizeof(*p));
    p->name = xstrdup(name);
    p->type = type;
    p->len = len ? len : 8;
    p->v = type == CHR ? str_val(xstrdup("")) : num_val(MISSING);
    p->init = MISSING;
    return cx->nv++;
}

static Array *find_array(const char *name) {
    for (int i = 0; i < cx->narr; i++)
        if (!strcasecmp(cx->arr[i].name, name)) return &cx->arr[i];
    return 0;
}

static void ctx_free(Ctx *c) {
    if (!c) return;
    for (int i = 0; i < c->nv; i++) {
        if (!c->borrowed) free((char *)c->v[i].v.s);
        free(c->v[i].name);
        free(c->v[i].init_s);
    }
    for (int i = 0; i < c->narr; i++) free(c->arr[i].vars), free(c->arr[i].name);
    free(c->v);
    free(c->arr);
    free(c);
}

// A context whose variables are a data set's, for WHERE clauses and procedures.
static Ctx *ctx_for_set(Dataset *d) {
    Ctx *c = xmalloc(sizeof(Ctx));
    memset(c, 0, sizeof(*c));
    c->borrowed = 1;
    Ctx *save = cx;
    cx = c;
    for (int i = 0; i < d->nvars; i++) {
        int k = add_var(d->vars[i].name, d->vars[i].type, d->vars[i].len);
        if (c->v[k].v.s) free((char *)c->v[k].v.s);
        c->v[k].v = num_val(MISSING);
        c->v[k].fmt = d->vars[i].fmt;
    }
    int n = add_var("_N_", NUM, 8);
    c->v[n].automatic = 1;
    cx = save;
    return c;
}

static void ctx_load_row(Ctx *c, Dataset *d, int r) {
    Val *row = ds_row(d, r);
    for (int i = 0; i < d->nvars; i++) c->v[i].v = row[i];
    c->v[d->nvars].v = num_val(r + 1);
}

static double to_num(Val v) {
    if (!v.s) return v.n;
    return read_num(v.s, 0);
}

static const char *to_str(Val v) {
    if (v.s) return v.s;
    char *s = fmt_best(v.n, 12);
    return s;
}

static void set_var(int i, Val v) {
    PVar *p = &cx->v[i];
    if (p->type == NUM) {
        p->v.n = to_num(v);
        return;
    }
    const char *s = to_str(v);
    int n = strlen(s);
    if (p->len > 0 && n > p->len) n = p->len;
    while (n > 0 && s[n - 1] == ' ') n--;
    char *d = xstrndup(s, n);
    if (!cx->borrowed) free((char *)p->v.s);
    p->v.s = d;
}

// ---------------------------------------------------------------- expressions

enum { E_NUM, E_STR, E_VAR, E_ELEM, E_BIN, E_NEG, E_NOT, E_CALL, E_IN, E_AGG, E_CASE };

typedef struct Expr {
    int kind, op, type, len;
    double num;
    char *str;
    int var;
    Array *arr;
    struct Expr *a, *b;
    struct Expr **args;
    int nargs;
    int fn;
    Fmt fmt;
    Val *lagq; // LAGn queues, one per call in the program
    int lagn, lagk, lagfill;
} Expr;

static Expr *new_expr(int kind) {
    Expr *e = xmalloc(sizeof(Expr));
    memset(e, 0, sizeof(*e));
    e->kind = kind;
    e->type = NUM;
    return e;
}

enum {
    F_ABS, F_SQRT, F_EXP, F_LOG, F_LOG10, F_LOG2, F_INT, F_ROUND, F_CEIL, F_FLOOR, F_MOD, F_SIGN, F_SIN, F_COS,
    F_TAN, F_ATAN, F_ARSIN, F_ARCOS, F_MIN, F_MAX, F_SUM, F_MEAN, F_N, F_NMISS, F_STD, F_VAR, F_RANGE, F_MEDIAN,
    F_MISSING, F_UPCASE, F_LOWCASE, F_PROPCASE, F_SUBSTR, F_TRIM, F_STRIP, F_LEFT, F_RIGHT, F_LENGTH, F_INDEX,
    F_FIND, F_SCAN, F_CAT, F_CATS, F_CATT, F_CATX, F_COMPRESS, F_COMPBL, F_TRANWRD, F_TRANSLATE, F_REVERSE,
    F_REPEAT, F_PUT, F_INPUT, F_COALESCE, F_COALESCEC, F_IFN, F_IFC, F_LAG, F_DIF, F_RANUNI, F_RANNOR, F_RAND,
    F_TODAY, F_MDY, F_YEAR, F_MONTH, F_DAY, F_QTR, F_WEEKDAY, F_DIM, F_INTCK, F_INTNX, F_DATEPART, F_EXIST,
    F_COUNTW, F_CHAR, F_FACT, F_COMB, F_GAMMA, F_ANYDIGIT, F_ANYALPHA, F_SYMGET, F_CEILZ, F_INTZ, F_UNIFORM,
    F_NORMAL
};

static const struct {
    const char *name;
    int fn, min, max, type; // type -1: same as the first argument
} funcs[] = {
    {"ABS", F_ABS, 1, 1, NUM},          {"SQRT", F_SQRT, 1, 1, NUM},        {"EXP", F_EXP, 1, 1, NUM},
    {"LOG", F_LOG, 1, 1, NUM},          {"LOG10", F_LOG10, 1, 1, NUM},      {"LOG2", F_LOG2, 1, 1, NUM},
    {"INT", F_INT, 1, 1, NUM},          {"ROUND", F_ROUND, 1, 2, NUM},      {"CEIL", F_CEIL, 1, 1, NUM},
    {"FLOOR", F_FLOOR, 1, 1, NUM},      {"MOD", F_MOD, 2, 2, NUM},          {"SIGN", F_SIGN, 1, 1, NUM},
    {"SIN", F_SIN, 1, 1, NUM},          {"COS", F_COS, 1, 1, NUM},          {"TAN", F_TAN, 1, 1, NUM},
    {"ATAN", F_ATAN, 1, 1, NUM},        {"ARSIN", F_ARSIN, 1, 1, NUM},      {"ARCOS", F_ARCOS, 1, 1, NUM},
    {"MIN", F_MIN, 1, 999, NUM},        {"MAX", F_MAX, 1, 999, NUM},        {"SUM", F_SUM, 1, 999, NUM},
    {"MEAN", F_MEAN, 1, 999, NUM},      {"N", F_N, 1, 999, NUM},            {"NMISS", F_NMISS, 1, 999, NUM},
    {"STD", F_STD, 1, 999, NUM},        {"VAR", F_VAR, 1, 999, NUM},        {"RANGE", F_RANGE, 1, 999, NUM},
    {"MEDIAN", F_MEDIAN, 1, 999, NUM},  {"MISSING", F_MISSING, 1, 1, NUM},  {"UPCASE", F_UPCASE, 1, 1, CHR},
    {"LOWCASE", F_LOWCASE, 1, 1, CHR},  {"PROPCASE", F_PROPCASE, 1, 1, CHR}, {"SUBSTR", F_SUBSTR, 2, 3, CHR},
    {"TRIM", F_TRIM, 1, 1, CHR},        {"STRIP", F_STRIP, 1, 1, CHR},      {"LEFT", F_LEFT, 1, 1, CHR},
    {"RIGHT", F_RIGHT, 1, 1, CHR},      {"LENGTH", F_LENGTH, 1, 1, NUM},    {"INDEX", F_INDEX, 2, 2, NUM},
    {"FIND", F_FIND, 2, 3, NUM},        {"SCAN", F_SCAN, 2, 3, CHR},        {"CAT", F_CAT, 1, 999, CHR},
    {"CATS", F_CATS, 1, 999, CHR},      {"CATT", F_CATT, 1, 999, CHR},      {"CATX", F_CATX, 2, 999, CHR},
    {"COMPRESS", F_COMPRESS, 1, 2, CHR}, {"COMPBL", F_COMPBL, 1, 1, CHR},   {"TRANWRD", F_TRANWRD, 3, 3, CHR},
    {"TRANSLATE", F_TRANSLATE, 3, 3, CHR}, {"REVERSE", F_REVERSE, 1, 1, CHR}, {"REPEAT", F_REPEAT, 2, 2, CHR},
    {"PUT", F_PUT, 2, 2, CHR},          {"INPUT", F_INPUT, 2, 2, NUM},      {"COALESCE", F_COALESCE, 1, 999, NUM},
    {"COALESCEC", F_COALESCEC, 1, 999, CHR}, {"IFN", F_IFN, 3, 3, NUM},     {"IFC", F_IFC, 3, 3, CHR},
    {"LAG", F_LAG, 1, 1, -1},           {"DIF", F_DIF, 1, 1, NUM},          {"RANUNI", F_RANUNI, 1, 1, NUM},
    {"RANNOR", F_RANNOR, 1, 1, NUM},    {"RAND", F_RAND, 1, 3, NUM},        {"TODAY", F_TODAY, 0, 0, NUM},
    {"DATE", F_TODAY, 0, 0, NUM},       {"MDY", F_MDY, 3, 3, NUM},          {"YEAR", F_YEAR, 1, 1, NUM},
    {"MONTH", F_MONTH, 1, 1, NUM},      {"DAY", F_DAY, 1, 1, NUM},          {"QTR", F_QTR, 1, 1, NUM},
    {"WEEKDAY", F_WEEKDAY, 1, 1, NUM},  {"DIM", F_DIM, 1, 1, NUM},          {"HBOUND", F_DIM, 1, 1, NUM},
    {"INTCK", F_INTCK, 3, 3, NUM},      {"INTNX", F_INTNX, 3, 4, NUM},      {"DATEPART", F_DATEPART, 1, 1, NUM},
    {"EXIST", F_EXIST, 1, 1, NUM},      {"COUNTW", F_COUNTW, 1, 2, NUM},    {"BYTE", F_CHAR, 1, 1, CHR},
    {"FACT", F_FACT, 1, 1, NUM},        {"COMB", F_COMB, 2, 2, NUM},        {"GAMMA", F_GAMMA, 1, 1, NUM},
    {"ANYDIGIT", F_ANYDIGIT, 1, 1, NUM}, {"ANYALPHA", F_ANYALPHA, 1, 1, NUM}, {"SYMGET", F_SYMGET, 1, 1, CHR},
    {"CEILZ", F_CEILZ, 1, 1, NUM},      {"INTZ", F_INTZ, 1, 1, NUM},        {"UNIFORM", F_UNIFORM, 1, 1, NUM},
    {"NORMAL", F_NORMAL, 1, 1, NUM},    {0, 0, 0, 0, 0},
};

static int find_func(const char *name) {
    for (int i = 0; funcs[i].name; i++)
        if (!strcasecmp(funcs[i].name, name)) return i;
    if (!strncasecmp(name, "LAG", 3) && isdigit((unsigned char)name[3])) return -2;
    if (!strncasecmp(name, "DIF", 3) && isdigit((unsigned char)name[3])) return -3;
    return -1;
}

static Expr *parse_expr(void);

static char **var_list(int *count, int create);

static Expr *parse_primary(void) {
    Expr *e;
    if (tok.kind == TK_NUM) {
        e = new_expr(E_NUM);
        e->num = tok.num;
        next();
        return e;
    }
    if (tok.kind == TK_STR) {
        e = new_expr(E_STR);
        e->str = tok.text;
        e->type = CHR;
        e->len = strlen(tok.text);
        if (!e->len) e->len = 1;
        next();
        return e;
    }
    if (is_op('.')) { // a missing number
        next();
        e = new_expr(E_NUM);
        e->num = MISSING;
        return e;
    }
    if (accept_op('(')) {
        e = parse_expr();
        expect_op(')');
        return e;
    }
    if (tok.kind != TK_ID) syntax("an expression");
    char *name = tok.text;
    int line = tok.line;
    next();
    if (sql_mode) {
        if (!strcasecmp(name, "CASE")) return sql_case();
        if (!strcasecmp(name, "CALCULATED")) { // an earlier select item: refer to its expression
            char *alias = expect_id("a column alias");
            extern Expr *sql_calculated(const char *alias);
            return sql_calculated(alias);
        }
        if (is_op('(')) {
            Expr *a = sql_agg(name);
            if (a) return a;
        } else return sql_column(name);
    }
    Array *arr = find_array(name);
    if (arr && (is_op('{') || is_op('[') || is_op('('))) {
        int close = is_op('{') ? '}' : is_op('[') ? ']' : ')';
        next();
        e = new_expr(E_ELEM);
        e->arr = arr;
        e->a = parse_expr();
        expect_op(close);
        e->type = cx->v[arr->vars[0]].type;
        e->len = cx->v[arr->vars[0]].len;
        return e;
    }
    if (is_op('(')) {
        int f = find_func(name);
        if (f == -1) {
            src_line = line;
            fail("%s is not a known function or array", name);
        }
        next();
        e = new_expr(E_CALL);
        if (f == -2 || f == -3) { // LAGn / DIFn
            e->fn = f == -2 ? F_LAG : F_DIF;
            e->lagn = atoi(name + 3);
            if (e->lagn < 1) e->lagn = 1;
            f = find_func(f == -2 ? "LAG" : "DIF");
        } else {
            e->fn = funcs[f].fn;
            e->lagn = 1;
        }
        if (e->fn == F_DIM) { // DIM(array)
            char *an = expect_id("an array name");
            Array *a = find_array(an);
            if (!a) fail("%s is not an array", an);
            e->kind = E_NUM;
            e->num = a->n;
            expect_op(')');
            return e;
        }
        if (accept_kw("OF")) { // SUM(OF x1-x5) or SUM(OF arr{*})
            for (;;) {
                if (tok.kind == TK_ID && find_array(tok.text)) {
                    Array *a = find_array(tok.text);
                    next();
                    int close = is_op('{') ? '}' : is_op('[') ? ']' : is_op('(') ? ')' : 0;
                    if (close) {
                        next();
                        expect_op('*');
                        expect_op(close);
                    }
                    for (int k = 0; k < a->n; k++) {
                        Expr *v = new_expr(E_VAR);
                        v->var = a->vars[k];
                        v->type = cx->v[v->var].type;
                        e->args = xrealloc(e->args, (e->nargs + 1) * sizeof(Expr *));
                        e->args[e->nargs++] = v;
                    }
                    continue;
                }
                if (tok.kind != TK_ID) break;
                int n;
                char **names = var_list(&n, 1);
                for (int k = 0; k < n; k++) {
                    Expr *v = new_expr(E_VAR);
                    v->var = add_var(names[k], NUM, 8);
                    v->type = cx->v[v->var].type;
                    e->args = xrealloc(e->args, (e->nargs + 1) * sizeof(Expr *));
                    e->args[e->nargs++] = v;
                    free(names[k]);
                }
                free(names);
            }
        } else if (!is_op(')')) {
            for (;;) {
                Expr *arg;
                if ((e->fn == F_PUT || e->fn == F_INPUT) && e->nargs == 1) { // the format argument
                    arg = new_expr(E_STR);
                    arg->type = CHR;
                    if (!try_format(&e->fmt)) {
                        if (tok.kind == TK_STR) {
                            parse_fmt_text(tok.text, &e->fmt);
                            next();
                        } else syntax("a format");
                    }
                    arg->str = "";
                } else arg = parse_expr();
                e->args = xrealloc(e->args, (e->nargs + 1) * sizeof(Expr *));
                e->args[e->nargs++] = arg;
                if (!accept_op(',')) break;
            }
        }
        expect_op(')');
        if (e->nargs < funcs[f].min || e->nargs > funcs[f].max) {
            src_line = line;
            fail("wrong number of arguments for %s", name);
        }
        e->type = funcs[f].type;
        if (e->type == -1) e->type = e->nargs ? e->args[0]->type : NUM;
        e->len = 200;
        if (e->type == CHR && e->nargs && (e->fn == F_UPCASE || e->fn == F_LOWCASE || e->fn == F_PROPCASE ||
                                           e->fn == F_SUBSTR || e->fn == F_TRIM || e->fn == F_STRIP ||
                                           e->fn == F_LEFT || e->fn == F_RIGHT || e->fn == F_REVERSE ||
                                           e->fn == F_COMPRESS || e->fn == F_LAG || e->fn == F_SCAN))
            e->len = e->args[0]->len ? e->args[0]->len : 200;
        if (e->fn == F_PUT) e->len = e->fmt.w ? e->fmt.w : 200;
        if (e->fn == F_INPUT && e->fmt.name[0] == '$') e->type = CHR;
        if (e->fn == F_LAG || e->fn == F_DIF) {
            e->lagq = xmalloc(e->lagn * sizeof(Val));
            for (int k = 0; k < e->lagn; k++) e->lagq[k] = e->type == CHR ? str_val(xstrdup("")) : num_val(MISSING);
        }
        return e;
    }
    e = new_expr(E_VAR);
    int v = find_var(name);
    if (v < 0) v = add_var(name, NUM, 8);
    e->var = v;
    e->type = cx->v[v].type;
    e->len = cx->v[v].len;
    return e;
}

static Expr *bin(int op, Expr *a, Expr *b) {
    Expr *e = new_expr(E_BIN);
    e->op = op;
    e->a = a;
    e->b = b;
    if (op == OP_CAT) {
        e->type = CHR;
        e->len = a->len + b->len;
    }
    return e;
}

static Expr *parse_unary(void) {
    if (accept_op('-')) {
        Expr *e = new_expr(E_NEG);
        e->a = parse_unary();
        return e;
    }
    if (accept_op('+')) return parse_unary();
    if (accept_op(OP_NOT) || accept_kw("NOT")) {
        Expr *e = new_expr(E_NOT);
        e->a = parse_unary();
        return e;
    }
    Expr *e = parse_primary();
    if (accept_op(OP_POW)) return bin(OP_POW, e, parse_unary());
    if (!sql_mode && accept_op(OP_MAXOP)) return bin(OP_MAXOP, e, parse_unary());
    if (!sql_mode && accept_op(OP_MINOP)) return bin(OP_MINOP, e, parse_unary());
    return e;
}

static Expr *parse_mul(void) {
    Expr *e = parse_unary();
    for (;;) {
        if (is_op('*') || is_op('/')) {
            int op = tok.op;
            next();
            e = bin(op, e, parse_unary());
        } else return e;
    }
}

static Expr *parse_add(void) {
    Expr *e = parse_mul();
    for (;;) {
        if (is_op('+') || is_op('-')) {
            int op = tok.op;
            next();
            e = bin(op, e, parse_mul());
        } else return e;
    }
}

static Expr *parse_cat(void) {
    Expr *e = parse_add();
    while (accept_op(OP_CAT)) e = bin(OP_CAT, e, parse_add());
    return e;
}

static int cmp_op(void) {
    if (tok.kind == TK_OP) {
        switch (tok.op) {
        case '=': case '<': case '>': case OP_LE: case OP_GE: case OP_NE: return tok.op;
        case OP_MAXOP: return sql_mode ? OP_NE : 0;
        }
        return 0;
    }
    if (is_kw("EQ")) return '=';
    if (is_kw("NE")) return OP_NE;
    if (is_kw("LT")) return '<';
    if (is_kw("LE")) return OP_LE;
    if (is_kw("GT")) return '>';
    if (is_kw("GE")) return OP_GE;
    return 0;
}

static Expr *parse_in(Expr *lhs, int negate) {
    expect_op('(');
    Expr *e = new_expr(E_IN);
    e->a = lhs;
    while (!is_op(')')) {
        Expr *item = parse_add();
        if (accept_op(':')) { // 1:5
            Expr *hi = parse_add();
            Expr *r = new_expr(E_BIN);
            r->op = ':';
            r->a = item;
            r->b = hi;
            item = r;
        }
        e->args = xrealloc(e->args, (e->nargs + 1) * sizeof(Expr *));
        e->args[e->nargs++] = item;
        accept_op(',');
        if (tok.kind == TK_EOF) syntax("')'");
    }
    next();
    if (negate) {
        Expr *n = new_expr(E_NOT);
        n->a = e;
        return n;
    }
    return e;
}

static Expr *parse_cmp(void) {
    Expr *e = parse_cat(), *result = 0, *prev = e;
    for (;;) {
        int op = cmp_op();
        Expr *c;
        if (op) {
            next();
            Expr *rhs = parse_cat();
            c = bin(op, prev, rhs);
            prev = rhs;
        } else if (is_kw("BETWEEN") || ((is_kw("NOT")) && !strncasecmp(src + pos + strspn(src + pos, " \t\n"), "between", 7))) {
            int neg = is_kw("NOT");
            next();
            if (neg) next();
            Expr *lo = parse_cat();
            if (!accept_kw("AND")) syntax("AND");
            Expr *hi = parse_cat();
            c = bin('&', bin(OP_GE, prev, lo), bin(OP_LE, prev, hi));
            if (neg) {
                Expr *n = new_expr(E_NOT);
                n->a = c;
                c = n;
            }
        } else if (is_kw("LIKE") || is_kw("CONTAINS") || is_op('?') ||
                   (is_kw("NOT") && (!strncasecmp(src + pos + strspn(src + pos, " \t\n"), "like", 4) ||
                                     !strncasecmp(src + pos + strspn(src + pos, " \t\n"), "contains", 8)))) {
            int neg = is_kw("NOT");
            if (neg) next();
            int op = is_kw("LIKE") ? 'L' : 'C';
            next();
            c = bin(op, prev, parse_cat());
            if (neg) {
                Expr *n = new_expr(E_NOT);
                n->a = c;
                c = n;
            }
        } else if (is_kw("IS")) { // IS [NOT] NULL / MISSING
            next();
            int neg = accept_kw("NOT");
            if (!accept_kw("NULL") && !accept_kw("MISSING")) syntax("NULL or MISSING");
            c = new_expr(E_CALL);
            c->fn = F_MISSING;
            c->args = xmalloc(sizeof(Expr *));
            c->args[0] = prev;
            c->nargs = 1;
            if (neg) {
                Expr *n = new_expr(E_NOT);
                n->a = c;
                c = n;
            }
        } else if (is_kw("IN")) {
            next();
            c = parse_in(prev, 0);
        } else if (is_kw("NOT") && src[pos] && !strncasecmp(src + pos + strspn(src + pos, " \t\n"), "in", 2)) {
            next();
            next(); // IN
            c = parse_in(prev, 1);
        } else break;
        result = result ? bin('&', result, c) : c; // a < b < c is a < b and b < c
    }
    return result ? result : e;
}

static Expr *parse_and(void) {
    Expr *e = parse_cmp();
    while (is_op('&') || is_kw("AND")) {
        next();
        e = bin('&', e, parse_cmp());
    }
    return e;
}

static Expr *parse_expr(void) {
    Expr *e = parse_and();
    while (is_op('|') || is_kw("OR")) {
        next();
        e = bin('|', e, parse_and());
    }
    return e;
}

// Reads a list of variable names: a b c, x1-x5, a--d, pre:, _ALL_, _NUMERIC_,
// _CHARACTER_. With create, x1-x5 names variables that need not exist yet.
static int vl_single; // INPUT: one name (or one x1-x3 range) at a time

static char **var_list(int *count, int create) {
    char **out = 0;
    int n = 0;
#define PUSH(s)                                                                                                        \
    do {                                                                                                               \
        out = xrealloc(out, (n + 1) * sizeof(char *));                                                                 \
        out[n++] = xstrdup(s);                                                                                         \
    } while (0)
    while (tok.kind == TK_ID) {
        if (match_fmt(src + tok.start, 0)) break; // a format follows the list
        char *name = tok.text;
        next();
        if (!strcasecmp(name, "_ALL_") || !strcasecmp(name, "_NUMERIC_") || !strcasecmp(name, "_CHARACTER_")) {
            for (int i = 0; i < cx->nv; i++) {
                PVar *p = &cx->v[i];
                if (p->automatic) continue;
                if ((name[1] == 'N' || name[1] == 'n') && p->type != NUM) continue;
                if ((name[1] == 'C' || name[1] == 'c') && p->type != CHR) continue;
                PUSH(p->name);
            }
            continue;
        }
        if (is_op(':') && pos == tok.start + 1 && tok.start > 0 && ident_char((unsigned char)src[tok.start - 1])) {
            next(); // pre: every variable starting with pre
            int len = strlen(name);
            for (int i = 0; i < cx->nv; i++)
                if (!cx->v[i].automatic && !strncasecmp(cx->v[i].name, name, len)) PUSH(cx->v[i].name);
            continue;
        }
        if (is_op('-')) {
            next();
            if (accept_op('-')) { // a--d: every variable from a to d
                char *last = expect_id("a variable name");
                int a = find_var(name), b = find_var(last);
                if (a < 0 || b < 0) fail("%s--%s: both variables must exist", name, last);
                for (int i = a; i <= b; i++)
                    if (!cx->v[i].automatic) PUSH(cx->v[i].name);
                continue;
            }
            char *last = expect_id("a variable name");
            int pa = strlen(name), pb = strlen(last);
            while (pa > 0 && isdigit((unsigned char)name[pa - 1])) pa--;
            while (pb > 0 && isdigit((unsigned char)last[pb - 1])) pb--;
            if (pa != pb || strncasecmp(name, last, pa) || !name[pa] || !last[pb]) fail("bad variable range %s-%s", name, last);
            int from = atoi(name + pa), to = atoi(last + pb);
            for (int i = from; from <= to ? i <= to : i >= to; i += from <= to ? 1 : -1) {
                char buf[80];
                snprintf(buf, sizeof(buf), "%.*s%d", pa, name, i);
                PUSH(buf);
            }
            continue;
        }
        PUSH(name);
        if (vl_single) break;
    }
#undef PUSH
    (void)create;
    *count = n;
    return out;
}

// ---------------------------------------------------------------- evaluation

static int step_error; // _ERROR_ for the current iteration
static unsigned long rng_state = 0;

static double rng_uniform(double seed) {
    if (!rng_state) rng_state = seed > 0 ? (unsigned long)seed : (unsigned long)time(0);
    rng_state = rng_state * 6364136223846793005UL + 1442695040888963407UL;
    return ((rng_state >> 11) + 0.5) / 9007199254740992.0;
}

static double rng_normal(double seed) {
    double u = rng_uniform(seed), v = rng_uniform(seed);
    return sqrt(-2 * log(u)) * cos(2 * M_PI * v);
}

static Val eval(Expr *e);

static double eval_num(Expr *e) { return to_num(eval(e)); }
static const char *eval_str(Expr *e) { return to_str(eval(e)); }

static int truth(Val v) {
    double x = to_num(v);
    return !IS_MISSING(x) && x != 0;
}

static int compare_vals(Val a, Val b) {
    if (a.s && b.s) return str_cmp(a.s, b.s);
    if (a.s || b.s) {
        // a number against a string compares as numbers
        return num_cmp(to_num(a), to_num(b));
    }
    return num_cmp(a.n, b.n);
}

static int cmp_result(int op, int c) {
    switch (op) {
    case '=': return c == 0;
    case OP_NE: return c != 0;
    case '<': return c < 0;
    case '>': return c > 0;
    case OP_LE: return c <= 0;
    case OP_GE: return c >= 0;
    }
    return 0;
}

static int cmp_dbl(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

static char *str_upper(const char *s) {
    char *d = tmp_strndup(s, strlen(s));
    for (char *p = d; *p; p++) *p = toupper((unsigned char)*p);
    return d;
}

static const char *scan_word(const char *s, int n, const char *dlm, int *len) {
    // the nth word (negative counts from the end)
    const char *words[1024];
    int lens[1024], count = 0;
    const char *p = s;
    while (*p && count < 1024) {
        while (*p && strchr(dlm, *p)) p++;
        if (!*p) break;
        const char *st = p;
        while (*p && !strchr(dlm, *p)) p++;
        words[count] = st;
        lens[count++] = p - st;
    }
    if (n < 0) n = count + n + 1;
    if (n < 1 || n > count) {
        *len = 0;
        return "";
    }
    *len = lens[n - 1];
    return words[n - 1];
}

static double date_part(double x, int which) {
    if (IS_MISSING(x)) return MISSING;
    long y;
    int m, d;
    civil_from_days((long)floor(x), &y, &m, &d);
    switch (which) {
    case 0: return y;
    case 1: return m;
    case 2: return d;
    case 3: return (m - 1) / 3 + 1;
    }
    return MISSING;
}

static long interval_index(const char *iv, double x) { // months since 1960 etc.
    long y;
    int m, d;
    civil_from_days((long)floor(x), &y, &m, &d);
    if (!strcasecmp(iv, "YEAR")) return y;
    if (!strcasecmp(iv, "QTR")) return y * 4 + (m - 1) / 3;
    if (!strcasecmp(iv, "MONTH")) return y * 12 + m - 1;
    if (!strcasecmp(iv, "WEEK")) return (long)floor((x + 5) / 7); // weeks start on Sunday
    return (long)floor(x); // DAY
}

static Val call(Expr *e) {
    int na = e->nargs;
    Val a[na > 0 ? na : 1];
    if (e->fn != F_IFN && e->fn != F_IFC && e->fn != F_COALESCE && e->fn != F_COALESCEC)
        for (int i = 0; i < na; i++) a[i] = eval(e->args[i]);
#define N(i) to_num(a[i])
#define S(i) to_str(a[i])
    double x = na ? (e->fn == F_IFN || e->fn == F_IFC || e->fn == F_COALESCE || e->fn == F_COALESCEC ? 0 : N(0)) : 0;
    int miss = IS_MISSING(x);
    switch (e->fn) {
    case F_ABS: return num_val(fabs(x));
    case F_SQRT: return num_val(miss || x < 0 ? MISSING : sqrt(x));
    case F_EXP: return num_val(exp(x));
    case F_LOG: return num_val(miss || x <= 0 ? MISSING : log(x));
    case F_LOG10: return num_val(miss || x <= 0 ? MISSING : log10(x));
    case F_LOG2: return num_val(miss || x <= 0 ? MISSING : log2(x));
    case F_INT: case F_INTZ: return num_val(trunc(x));
    case F_ROUND: {
        double unit = na > 1 ? N(1) : 1;
        if (miss || IS_MISSING(unit) || unit == 0) return num_val(miss ? MISSING : x);
        double r = round(x / unit) * unit;
        if (unit < 1) { // tidy binary noise: round(2.675, .01)
            double digits = ceil(-log10(unit));
            double p = pow(10, digits);
            r = round(r * p) / p;
        }
        return num_val(r);
    }
    case F_CEIL: case F_CEILZ: return num_val(ceil(x));
    case F_FLOOR: return num_val(floor(x));
    case F_MOD: {
        double y = N(1);
        if (miss || IS_MISSING(y) || y == 0) return num_val(MISSING);
        return num_val(fmod(x, y));
    }
    case F_SIGN: return num_val(miss ? MISSING : (x > 0) - (x < 0));
    case F_SIN: return num_val(sin(x));
    case F_COS: return num_val(cos(x));
    case F_TAN: return num_val(tan(x));
    case F_ATAN: return num_val(atan(x));
    case F_ARSIN: return num_val(asin(x));
    case F_ARCOS: return num_val(acos(x));
    case F_MIN: case F_MAX: case F_SUM: case F_MEAN: case F_N: case F_NMISS: case F_STD: case F_VAR:
    case F_RANGE: case F_MEDIAN: {
        double vals[na > 0 ? na : 1];
        int n = 0, nmiss = 0;
        for (int i = 0; i < na; i++) {
            double v = N(i);
            if (IS_MISSING(v)) nmiss++;
            else vals[n++] = v;
        }
        if (e->fn == F_N) return num_val(n);
        if (e->fn == F_NMISS) return num_val(nmiss);
        if (!n) return num_val(MISSING);
        double s = 0, lo = vals[0], hi = vals[0];
        for (int i = 0; i < n; i++) {
            s += vals[i];
            if (vals[i] < lo) lo = vals[i];
            if (vals[i] > hi) hi = vals[i];
        }
        switch (e->fn) {
        case F_MIN: return num_val(lo);
        case F_MAX: return num_val(hi);
        case F_SUM: return num_val(s);
        case F_MEAN: return num_val(s / n);
        case F_RANGE: return num_val(hi - lo);
        case F_MEDIAN:
            qsort(vals, n, sizeof(double), cmp_dbl);
            return num_val(n % 2 ? vals[n / 2] : (vals[n / 2 - 1] + vals[n / 2]) / 2);
        default: {
            if (n < 2) return num_val(MISSING);
            double m = s / n, ss = 0;
            for (int i = 0; i < n; i++) ss += (vals[i] - m) * (vals[i] - m);
            return num_val(e->fn == F_VAR ? ss / (n - 1) : sqrt(ss / (n - 1)));
        }
        }
    }
    case F_MISSING: return num_val(a[0].s ? !*rtrim_tmp(a[0].s) : miss);
    case F_UPCASE: return str_val(str_upper(S(0)));
    case F_LOWCASE: {
        char *d = tmp_strndup(S(0), strlen(S(0)));
        for (char *p = d; *p; p++) *p = tolower((unsigned char)*p);
        return str_val(d);
    }
    case F_PROPCASE: {
        char *d = tmp_strndup(S(0), strlen(S(0)));
        int start = 1;
        for (char *p = d; *p; p++) {
            *p = start ? toupper((unsigned char)*p) : tolower((unsigned char)*p);
            start = *p == ' ' || *p == '-' || *p == '/' || *p == '(' || *p == '.';
        }
        return str_val(d);
    }
    case F_SUBSTR: {
        const char *s = S(0);
        int len = strlen(s);
        int p = (int)N(1);
        if (p < 1) p = 1;
        int n = na > 2 ? (int)N(2) : len - p + 1;
        if (p > len) return str_val("");
        if (n < 0) n = 0;
        if (p - 1 + n > len) n = len - p + 1;
        return str_val(tmp_strndup(s + p - 1, n));
    }
    case F_TRIM: return str_val(rtrim_tmp(S(0)));
    case F_STRIP: case F_LEFT: {
        const char *s = S(0);
        while (*s == ' ') s++;
        return str_val(rtrim_tmp(s));
    }
    case F_RIGHT: return str_val(rtrim_tmp(S(0)));
    case F_LENGTH: {
        int n = strlen(rtrim_tmp(S(0)));
        return num_val(n ? n : 1);
    }
    case F_INDEX: case F_FIND: {
        const char *s = S(0), *t = S(1);
        if (!*t) return num_val(0);
        const char *h;
        if (e->fn == F_FIND && na > 2 && strchr(S(2), 'i')) {
            h = strstr(str_upper(s), str_upper(t));
            if (h) h = s + (h - str_upper(s)); // same offset
            if (h) {
                const char *us = str_upper(s), *ut = str_upper(t);
                h = strstr(us, ut);
                return num_val(h ? h - us + 1 : 0);
            }
            return num_val(0);
        }
        h = strstr(s, t);
        return num_val(h ? h - s + 1 : 0);
    }
    case F_SCAN: {
        const char *dlm = na > 2 ? S(2) : " !$%&()*+,-./;<^|";
        int len;
        const char *w = scan_word(S(0), (int)N(1), dlm, &len);
        return str_val(tmp_strndup(w, len));
    }
    case F_COUNTW: {
        const char *dlm = na > 1 ? S(1) : " !$%&()*+,-./;<^|";
        int c = 0;
        for (const char *p = S(0); *p;) {
            while (*p && strchr(dlm, *p)) p++;
            if (!*p) break;
            c++;
            while (*p && !strchr(dlm, *p)) p++;
        }
        return num_val(c);
    }
    case F_CAT: case F_CATS: case F_CATT: case F_CATX: {
        Buf b = {0};
        buf_add(&b, "", 0);
        int first = 1;
        for (int i = e->fn == F_CATX ? 1 : 0; i < na; i++) {
            const char *s = S(i);
            if (e->fn == F_CATS || e->fn == F_CATX)
                while (*s == ' ') s++;
            if (e->fn != F_CAT) s = rtrim_tmp(s);
            if (e->fn == F_CATX && !*s) continue;
            if (e->fn == F_CATX && !first) buf_str(&b, S(0));
            buf_str(&b, s);
            first = 0;
        }
        char *r = tmp_strndup(b.s, b.n);
        free(b.s);
        return str_val(r);
    }
    case F_COMPRESS: {
        const char *s = S(0), *chars = na > 1 ? S(1) : " ";
        char *d = tmp_alloc(strlen(s) + 1), *o = d;
        for (; *s; s++)
            if (!strchr(chars, *s)) *o++ = *s;
        *o = 0;
        return str_val(d);
    }
    case F_COMPBL: {
        const char *s = S(0);
        char *d = tmp_alloc(strlen(s) + 1), *o = d;
        for (; *s; s++)
            if (!(*s == ' ' && o > d && o[-1] == ' ')) *o++ = *s;
        *o = 0;
        return str_val(d);
    }
    case F_TRANWRD: {
        const char *s = S(0), *from = rtrim_tmp(S(1)), *to = rtrim_tmp(S(2));
        int fl = strlen(from);
        if (!fl) return str_val(s);
        Buf b = {0};
        buf_add(&b, "", 0);
        while (*s) {
            if (!strncmp(s, from, fl)) {
                buf_str(&b, to);
                s += fl;
            } else buf_char(&b, *s++);
        }
        char *r = tmp_strndup(b.s, b.n);
        free(b.s);
        return str_val(r);
    }
    case F_TRANSLATE: { // translate(s, to, from)
        const char *s = S(0), *to = S(1), *from = S(2);
        char *d = tmp_strndup(s, strlen(s));
        for (char *p = d; *p; p++) {
            const char *f = strchr(from, *p);
            if (f && *p) {
                int k = f - from;
                *p = k < (int)strlen(to) ? to[k] : ' ';
            }
        }
        return str_val(d);
    }
    case F_REVERSE: {
        const char *s = S(0);
        int n = strlen(s);
        char *d = tmp_alloc(n + 1);
        for (int i = 0; i < n; i++) d[i] = s[n - 1 - i];
        d[n] = 0;
        return str_val(d);
    }
    case F_REPEAT: {
        const char *s = S(0);
        int k = (int)N(1) + 1, n = strlen(s);
        if (k < 1) k = 1;
        if (k > 10000) k = 10000;
        char *d = tmp_alloc(n * k + 1);
        for (int i = 0; i < k; i++) memcpy(d + i * n, s, n);
        d[n * k] = 0;
        return str_val(d);
    }
    case F_PUT: {
        char *s = apply_fmt(a[0], &e->fmt);
        if (!e->fmt.set || e->fmt.name[0] != '$') { // numbers come out right-aligned; keep that
            return str_val(s);
        }
        return str_val(s);
    }
    case F_INPUT: {
        const char *s = S(0);
        if (e->fmt.name[0] == '$') {
            while (*s == ' ') s++;
            int n = strlen(s);
            if (e->fmt.w && n > e->fmt.w) n = e->fmt.w;
            return str_val(tmp_strndup(s, n));
        }
        return num_val(read_num(s, &e->fmt));
    }
    case F_COALESCE:
        for (int i = 0; i < na; i++) {
            double v = eval_num(e->args[i]);
            if (!IS_MISSING(v)) return num_val(v);
        }
        return num_val(MISSING);
    case F_COALESCEC:
        for (int i = 0; i < na; i++) {
            const char *s = eval_str(e->args[i]);
            if (*rtrim_tmp(s)) return str_val(s);
        }
        return str_val("");
    case F_IFN: return num_val(eval_num(truth(eval(e->args[0])) ? e->args[1] : e->args[2]));
    case F_IFC: return str_val(eval_str(truth(eval(e->args[0])) ? e->args[1] : e->args[2]));
    case F_LAG: case F_DIF: {
        // a queue of the values this call saw: LAGn returns the one n calls ago
        Val out = e->lagq[e->lagk];
        Val now = a[0];
        if (out.s) out = str_val(tmp_strndup(out.s, strlen(out.s)));
        free((char *)e->lagq[e->lagk].s);
        e->lagq[e->lagk] = now.s ? str_val(xstrdup(now.s)) : now;
        e->lagk = (e->lagk + 1) % e->lagn;
        if (e->fn == F_DIF) {
            double o = to_num(out), n = to_num(now);
            return num_val(IS_MISSING(o) || IS_MISSING(n) ? MISSING : n - o);
        }
        return out;
    }
    case F_RANUNI: case F_UNIFORM: return num_val(rng_uniform(x));
    case F_RANNOR: case F_NORMAL: return num_val(rng_normal(x));
    case F_RAND: {
        const char *dist = S(0);
        if (!strcasecmp(dist, "NORMAL")) {
            double mu = na > 1 ? N(1) : 0, sd = na > 2 ? N(2) : 1;
            return num_val(mu + sd * rng_normal(0));
        }
        if (!strcasecmp(dist, "INTEGER") && na > 2) { // rand('integer', lo, hi)
            double lo = N(1), hi = N(2);
            return num_val(lo + floor(rng_uniform(0) * (hi - lo + 1)));
        }
        return num_val(rng_uniform(0));
    }
    case F_TODAY: {
        time_t t = time(0);
        struct tm tmv;
        localtime_r(&t, &tmv);
        return num_val(days_from_civil(tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday));
    }
    case F_MDY: {
        double m = N(0), d = N(1), y = N(2);
        if (IS_MISSING(m) || IS_MISSING(d) || IS_MISSING(y)) return num_val(MISSING);
        if (y < 100) y += y < 40 ? 2000 : 1900;
        if (!valid_date((long)y, (int)m, (int)d)) return num_val(MISSING);
        return num_val(days_from_civil((long)y, (int)m, (int)d));
    }
    case F_YEAR: return num_val(date_part(x, 0));
    case F_MONTH: return num_val(date_part(x, 1));
    case F_DAY: return num_val(date_part(x, 2));
    case F_QTR: return num_val(date_part(x, 3));
    case F_WEEKDAY: return num_val(miss ? MISSING : (((long)floor(x) % 7 + 7 + 5) % 7) + 1);
    case F_DATEPART: return num_val(miss ? MISSING : floor(x / 86400));
    case F_INTCK: {
        double d1 = N(1), d2 = N(2);
        if (IS_MISSING(d1) || IS_MISSING(d2)) return num_val(MISSING);
        return num_val(interval_index(S(0), d2) - interval_index(S(0), d1));
    }
    case F_INTNX: {
        const char *iv = S(0);
        double d = N(1), k = N(2);
        if (IS_MISSING(d) || IS_MISSING(k)) return num_val(MISSING);
        const char *align = na > 3 ? S(3) : "B";
        if (!strcasecmp(iv, "DAY")) return num_val(floor(d) + k);
        if (!strcasecmp(iv, "WEEK")) {
            double start = (interval_index("WEEK", d) + (long)k) * 7.0 - 5;
            return num_val(toupper((unsigned char)align[0]) == 'E' ? start + 6 : start);
        }
        long months = !strcasecmp(iv, "YEAR") ? 12 : !strcasecmp(iv, "QTR") ? 3 : 1;
        long idx = interval_index("MONTH", d);
        idx = idx / months * months + (long)k * months;
        long y = idx / 12;
        int m = idx % 12 + 1;
        if (idx < 0 && idx % 12) y--, m = (int)(idx % 12 + 12) + 1;
        double start = days_from_civil(y, m, 1);
        int a0 = toupper((unsigned char)align[0]);
        if (a0 == 'E') { // the last day of the interval
            long ni = idx + months;
            return num_val(days_from_civil(ni / 12, ni % 12 + 1, 1) - 1);
        }
        if (a0 == 'S') { // the same day
            long yy;
            int mm, dd;
            civil_from_days((long)d, &yy, &mm, &dd);
            while (dd > 28 && !valid_date(y + (m - 1) / 12, m, dd)) dd--;
            return num_val(days_from_civil(y, m, dd));
        }
        return num_val(start);
    }
    case F_EXIST: {
        const char *s = S(0);
        const char *dot = strchr(s, '.');
        char lib[64], name[64];
        if (dot) snprintf(lib, sizeof(lib), "%.*s", (int)(dot - s), s), snprintf(name, sizeof(name), "%s", dot + 1);
        else snprintf(lib, sizeof(lib), "WORK"), snprintf(name, sizeof(name), "%s", s);
        return num_val(find_set(lib, rtrim_tmp(name)) != 0);
    }
    case F_CHAR: {
        char *d = tmp_alloc(2);
        d[0] = (char)(int)x;
        d[1] = 0;
        return str_val(d);
    }
    case F_FACT: {
        if (miss || x < 0) return num_val(MISSING);
        double r = 1;
        for (int i = 2; i <= (int)x; i++) r *= i;
        return num_val(r);
    }
    case F_COMB: {
        double n = x, k = N(1);
        if (miss || IS_MISSING(k) || k < 0 || k > n) return num_val(MISSING);
        double r = 1;
        for (int i = 1; i <= (int)k; i++) r = r * (n - k + i) / i;
        return num_val(round(r));
    }
    case F_GAMMA: return num_val(miss ? MISSING : exp(lgamma_approx(x)));
    case F_ANYDIGIT: case F_ANYALPHA: {
        const char *s = S(0);
        for (int i = 0; s[i]; i++)
            if (e->fn == F_ANYDIGIT ? isdigit((unsigned char)s[i]) : isalpha((unsigned char)s[i])) return num_val(i + 1);
        return num_val(0);
    }
    case F_SYMGET: {
        const char *v = mvar_get(rtrim_tmp(S(0)));
        return str_val(v ? v : "");
    }
    }
#undef N
#undef S
    return num_val(MISSING);
}

static int like_match(const char *s, const char *p) {
    for (; *p; p++, s++) {
        if (*p == '%') {
            while (*p == '%') p++;
            if (!*p) return 1;
            for (; *s; s++)
                if (like_match(s, p)) return 1;
            return 0;
        }
        if (!*s || (*p != '_' && *p != *s)) return 0;
    }
    return !*s;
}

static Val eval(Expr *e) {
    switch (e->kind) {
    case E_NUM: return num_val(e->num);
    case E_STR: return str_val(e->str);
    case E_VAR: return cx->v[e->var].v;
    case E_ELEM: {
        double i = eval_num(e->a);
        if (IS_MISSING(i) || i < 1 || i > e->arr->n) fail("Array subscript out of range for array %s", e->arr->name);
        return cx->v[e->arr->vars[(int)i - 1]].v;
    }
    case E_NEG: {
        double x = eval_num(e->a);
        return num_val(IS_MISSING(x) ? x : -x);
    }
    case E_NOT: return num_val(!truth(eval(e->a)));
    case E_CALL: return call(e);
    case E_IN: {
        Val v = eval(e->a);
        for (int i = 0; i < e->nargs; i++) {
            Expr *it = e->args[i];
            if (it->kind == E_BIN && it->op == ':') {
                double x = to_num(v), lo = eval_num(it->a), hi = eval_num(it->b);
                if (!IS_MISSING(x) && x >= lo && x <= hi && x == floor(x)) return num_val(1);
            } else if (compare_vals(v, eval(it)) == 0) return num_val(1);
        }
        return num_val(0);
    }
    case E_BIN: break;
    case E_AGG: return sql_eval_agg(e);
    case E_CASE: return sql_eval_case(e);
    }
    int op = e->op;
    if (op == 'L' || op == 'C') { // LIKE ('%' any run, '_' one character) and CONTAINS
        const char *a = rtrim_tmp(eval_str(e->a)), *p = rtrim_tmp(eval_str(e->b));
        if (op == 'C') return num_val(strstr(a, p) != 0);
        return num_val(like_match(a, p));
    }
    if (op == '&') return num_val(truth(eval(e->a)) && truth(eval(e->b)));
    if (op == '|') return num_val(truth(eval(e->a)) || truth(eval(e->b)));
    if (op == OP_CAT) {
        const char *a = eval_str(e->a), *b = eval_str(e->b);
        int na = strlen(a), nb = strlen(b);
        char *d = tmp_alloc(na + nb + 1);
        memcpy(d, a, na);
        memcpy(d + na, b, nb + 1);
        return str_val(d);
    }
    Val a = eval(e->a), b = eval(e->b);
    if (op == '=' || op == OP_NE || op == '<' || op == '>' || op == OP_LE || op == OP_GE)
        return num_val(cmp_result(op, compare_vals(a, b)));
    double x = to_num(a), y = to_num(b);
    if (op == OP_MAXOP || op == OP_MINOP) {
        if (IS_MISSING(x)) return num_val(y);
        if (IS_MISSING(y)) return num_val(x);
        return num_val(op == OP_MAXOP ? (x > y ? x : y) : (x < y ? x : y));
    }
    if (IS_MISSING(x) || IS_MISSING(y)) return num_val(MISSING);
    switch (op) {
    case '+': return num_val(x + y);
    case '-': return num_val(x - y);
    case '*': return num_val(x * y);
    case '/':
        if (y == 0) {
            step_error = 1;
            return num_val(MISSING);
        }
        return num_val(x / y);
    case OP_POW: return num_val(pow(x, y));
    }
    return num_val(MISSING);
}

// ---------------------------------------------------------------- data set references

typedef struct {
    char *lib, *name;
    char **keep, **drop, **ren_from, **ren_to;
    int nkeep, ndrop, nren;
    Expr *where;
    Ctx *wctx;
    int obs, firstobs;
    char *in_name;
    char *label;
} DsRef;

static void parse_ds_options(DsRef *r, Dataset *src_set) {
    while (!is_op(')')) {
        char *opt = expect_id("a data set option");
        expect_op('=');
        if (!strcasecmp(opt, "KEEP")) r->keep = var_list(&r->nkeep, 1);
        else if (!strcasecmp(opt, "DROP")) r->drop = var_list(&r->ndrop, 1);
        else if (!strcasecmp(opt, "RENAME")) {
            expect_op('(');
            while (tok.kind == TK_ID) {
                r->ren_from = xrealloc(r->ren_from, (r->nren + 1) * sizeof(char *));
                r->ren_to = xrealloc(r->ren_to, (r->nren + 1) * sizeof(char *));
                r->ren_from[r->nren] = expect_id("a variable");
                expect_op('=');
                r->ren_to[r->nren++] = expect_id("a new name");
            }
            expect_op(')');
        } else if (!strcasecmp(opt, "WHERE")) {
            if (!src_set) fail("WHERE= is for input data sets");
            expect_op('(');
            Ctx *save = cx;
            r->wctx = ctx_for_set(src_set);
            cx = r->wctx;
            r->where = parse_expr();
            cx = save;
            expect_op(')');
        } else if (!strcasecmp(opt, "OBS")) {
            if (is_kw("MAX")) {
                next();
                r->obs = 0;
            } else {
                if (tok.kind != TK_NUM) syntax("a number");
                r->obs = (int)tok.num;
                next();
            }
        } else if (!strcasecmp(opt, "FIRSTOBS")) {
            if (tok.kind != TK_NUM) syntax("a number");
            r->firstobs = (int)tok.num;
            next();
        } else if (!strcasecmp(opt, "IN")) r->in_name = expect_id("a variable name");
        else if (!strcasecmp(opt, "LABEL")) {
            if (tok.kind != TK_STR) syntax("a label");
            r->label = tok.text;
            next();
        } else {
            warn("data set option %s is not supported and was ignored", opt);
            while (!is_op(')') && tok.kind != TK_EOF && !(tok.kind == TK_ID && src[pos + strspn(src + pos, " \t\n")] == '='))
                next();
        }
    }
    next();
}

// lib.name or name, then (options). input: the data set must exist.
static DsRef *parse_dsref(int input) {
    DsRef *r = xmalloc(sizeof(DsRef));
    memset(r, 0, sizeof(*r));
    char *a = expect_id("a data set name");
    if (accept_op('.')) {
        r->lib = a;
        r->name = expect_id("a data set name");
    } else {
        r->lib = "WORK";
        r->name = a;
    }
    if (!strcasecmp(r->lib, "WORK") || find_lib(r->lib)) {
    } else fail("libref %s is not assigned", r->lib);
    if (!strcasecmp(r->name, "_LAST_") && last_set) {
        char *dot = strchr(last_set, '.');
        r->lib = xstrndup(last_set, dot - last_set);
        r->name = xstrdup(dot + 1);
    }
    Dataset *d = 0;
    if (input) {
        d = find_set(r->lib, r->name);
        if (!d) fail("File %s.%s.DATA does not exist", upper_dup(r->lib), upper_dup(r->name));
    }
    if (accept_op('(')) parse_ds_options(r, d);
    return r;
}

static Dataset *dsref_set(DsRef *r) { return find_set(r->lib, r->name); }

static int name_in(char **list, int n, const char *name) {
    for (int i = 0; i < n; i++)
        if (!strcasecmp(list[i], name)) return 1;
    return 0;
}

static const char *renamed(DsRef *r, const char *name) {
    for (int i = 0; i < r->nren; i++)
        if (!strcasecmp(r->ren_from[i], name)) return r->ren_to[i];
    return name;
}

// The data set name to use when none is given: _LAST_.
static DsRef *default_input(void) {
    if (!last_set) fail("there is no data set to use: give DATA=");
    DsRef *r = xmalloc(sizeof(DsRef));
    memset(r, 0, sizeof(*r));
    char *dot = strchr(last_set, '.');
    r->lib = xstrndup(last_set, dot - last_set);
    r->name = xstrdup(dot + 1);
    if (!find_set(r->lib, r->name)) fail("File %s does not exist", last_set);
    return r;
}

// Is row r of the referenced data set selected by its FIRSTOBS=, OBS= and WHERE=?
static int row_selected(DsRef *ref, Dataset *d, int r) {
    if (ref->firstobs && r + 1 < ref->firstobs) return 0;
    if (ref->obs && r + 1 > ref->obs) return 0;
    if (ref->where) {
        Ctx *save = cx;
        cx = ref->wctx;
        ctx_load_row(cx, d, r);
        int ok = truth(eval(ref->where));
        cx = save;
        return ok;
    }
    return 1;
}

// A data set reduced to the selected rows and kept/renamed variables, for procedures.
static Dataset *dsref_view(DsRef *ref) {
    Dataset *d = dsref_set(ref);
    if (!d) fail("File %s.%s does not exist", ref->lib, ref->name);
    if (!ref->where && !ref->firstobs && !ref->obs && !ref->nkeep && !ref->ndrop && !ref->nren) return d;
    Dataset *v = ds_new(d->lib, d->name);
    int *map = xmalloc((d->nvars + 1) * sizeof(int)), n = 0;
    for (int i = 0; i < d->nvars; i++) {
        const char *nm = d->vars[i].name;
        if (ref->nkeep && !name_in(ref->keep, ref->nkeep, nm)) continue;
        if (name_in(ref->drop, ref->ndrop, nm)) continue;
        Var *nv = ds_add_var(v, renamed(ref, nm), d->vars[i].type, d->vars[i].len);
        nv->fmt = d->vars[i].fmt;
        if (d->vars[i].label) nv->label = xstrdup(d->vars[i].label);
        map[n++] = i;
    }
    Val *row = xmalloc((n + 1) * sizeof(Val));
    for (int r = 0; r < d->nobs; r++) {
        if (!row_selected(ref, d, r)) continue;
        Val *src_row = ds_row(d, r);
        for (int k = 0; k < n; k++) row[k] = src_row[map[k]];
        ds_add_row(v, row);
    }
    free(row);
    free(map);
    return v;
}

// ---------------------------------------------------------------- DATA step statements

enum {
    S_ASSIGN, S_SUM, S_IF, S_SUBIF, S_DO, S_DOLOOP, S_SELECT, S_OUTPUT, S_DELETE, S_STOP, S_RETURN, S_LEAVE,
    S_CONTINUE, S_READ, S_INPUT, S_PUT, S_FILE, S_SYMPUT, S_CALLMISSING, S_ABORT, S_STREAMINIT, S_INFILE
};

// what a statement tells the loop around it
enum { C_NEXT, C_DELETE, C_RETURN, C_STOP, C_EOF, C_LEAVE, C_CONTINUE };

typedef struct Stmt Stmt;

typedef struct {
    Expr **vals; // values or conditions
    int nvals;
    Stmt *body;
} When;

typedef struct {
    Expr **from, **to, **by; // DO i = a TO b BY c, d, e TO f
    int nranges;
} DoSpec;

struct Stmt {
    int kind, line;
    Expr *lhs, *e, *e2;
    int var, until;
    Stmt *body, *els, *next;
    When *whens;
    int nwhens;
    Stmt *otherwise;
    DoSpec *dospec;
    void *x;
    int *outs, nouts;
};

// SET and MERGE
typedef struct {
    DsRef *ref;
    Dataset *ds;
    int *map;   // data set column -> PDV variable, or -1
    int *bycol; // BY variables' columns
    int in_var;
    int row; // the next row to look at
    int *grows, ngrows, gcap; // MERGE: the rows of the current BY group
} Input;

typedef struct {
    int merge, nin;
    Input *in;
    int end_var;
    int cur;                // SET: the input the last row came from
    int prev_in, prev_row;  // the last row read, for FIRST.
    int gk, gmax;           // MERGE: position in the BY group
    int started, done;
    int *own_vars, nown;    // variables that come from these data sets
} Reader;

typedef struct {
    char **lines;
    int nlines, cur; // cur: the line being read
    int col, held;   // held: 1 for @, 2 for @@
    char *dlm;
    int dsd, missover, truncover, firstobs, started;
    int eof_var;
} InSource;

typedef struct {
    int var, chr;
    Fmt fmt;
    int has_fmt, colon;
    int col1, col2; // column input
    int at, plus;   // @n and +n pointer controls (var < 0)
    Expr *at_expr;
    int slash;
} InItem;

typedef struct {
    InItem *items;
    int n, hold;
} InputSpec;

enum { P_VAL, P_NAMED, P_LIT, P_ALL, P_AT, P_PLUS, P_SLASH, P_PAGE };

typedef struct {
    int kind;
    Expr *e;
    char *name;
    Fmt fmt;
    int has_fmt;
    char *lit;
    int n;
} PutItem;

typedef struct {
    PutItem *items;
    int n, hold;
} PutSpec;

typedef struct {
    DsRef *ref;
    int *cols, ncols; // PDV variables written
    Dataset *ds;
} Out;

typedef struct {
    Ctx *ctx;
    Stmt *body;
    Out outs[16];
    int nout, explicit_output, has_reader, null_out;
    char **keep, **drop, **ren_from, **ren_to;
    int nkeep, ndrop, nren;
    char *by[16];
    int nby, by_desc[16], first_var[16], last_var[16];
    Reader *readers[16];
    int nreaders;
    InSource *insrc;
    FILE *put_out;
    char *put_path;
    int read_this_iter;
    char *file_path;
} Step;

static Step *st; // the step being compiled or run

static Stmt *new_stmt(int kind) {
    Stmt *s = xmalloc(sizeof(Stmt));
    memset(s, 0, sizeof(*s));
    s->kind = kind;
    s->line = tok.line;
    return s;
}

static Stmt *parse_stmt(void);

// Reads statements up to END; (DO groups).
static Stmt *parse_block(void) {
    Stmt *head = 0, **tail = &head;
    for (;;) {
        if (tok.kind == TK_EOF) syntax("END");
        if (is_kw("END")) {
            next();
            expect_op(';');
            return head;
        }
        Stmt *s = parse_stmt();
        if (s) {
            *tail = s;
            while (s->next) s = s->next;
            tail = &s->next;
        }
    }
}

static int peek_char(void) { // the next non-blank character after the current token
    int p = pos;
    while (isspace((unsigned char)src[p])) p++;
    return src[p];
}

static int peek_char2(void) {
    int p = pos;
    while (isspace((unsigned char)src[p])) p++;
    return src[p] ? src[p + 1] : 0;
}

static void add_reader_vars(Reader *rd) {
    for (int i = 0; i < rd->nin; i++) {
        Input *in = &rd->in[i];
        Dataset *d = in->ds;
        in->map = xmalloc((d->nvars + 1) * sizeof(int));
        for (int j = 0; j < d->nvars; j++) {
            const char *nm = d->vars[j].name;
            if ((in->ref->nkeep && !name_in(in->ref->keep, in->ref->nkeep, nm)) || name_in(in->ref->drop, in->ref->ndrop, nm)) {
                in->map[j] = -1;
                continue;
            }
            const char *to = renamed(in->ref, nm);
            int v = find_var(to);
            if (v < 0) {
                v = add_var(to, d->vars[j].type, d->vars[j].len);
                cx->v[v].fmt = d->vars[j].fmt;
                if (d->vars[j].label) cx->v[v].label = xstrdup(d->vars[j].label);
            } else if (cx->v[v].type == CHR && d->vars[j].len > cx->v[v].len) {
                // keep the first length, as the compiler does
            }
            cx->v[v].retain = 1;
            in->map[j] = v;
            rd->own_vars = xrealloc(rd->own_vars, (rd->nown + 1) * sizeof(int));
            rd->own_vars[rd->nown++] = v;
        }
        in->in_var = -1;
        if (in->ref->in_name) {
            in->in_var = add_var(in->ref->in_name, NUM, 8);
            cx->v[in->in_var].automatic = 1;
            cx->v[in->in_var].v.n = 0;
            cx->v[in->in_var].retain = 1;
        }
    }
}

static Stmt *parse_set(int merge) {
    Stmt *s = new_stmt(S_READ);
    Reader *rd = xmalloc(sizeof(Reader));
    memset(rd, 0, sizeof(*rd));
    rd->merge = merge;
    rd->end_var = -1;
    while (tok.kind == TK_ID) {
        if ((is_kw("END") || is_kw("NOBS") || is_kw("POINT")) && peek_char() == '=') {
            char *opt = tok.text;
            next();
            next();
            char *v = expect_id("a variable name");
            int k = add_var(v, NUM, 8);
            cx->v[k].automatic = 1;
            cx->v[k].retain = 1;
            if (!strcasecmp(opt, "END")) {
                rd->end_var = k;
                cx->v[k].v.n = 0;
            } else if (!strcasecmp(opt, "NOBS")) {
                // filled in below
                cx->v[k].init = -1;
                cx->v[k].v.n = -1;
                rd->done = -(k + 2); // remember the NOBS variable
            } else fail("POINT= is not supported");
            continue;
        }
        DsRef *ref = parse_dsref(1);
        rd->in = xrealloc(rd->in, (rd->nin + 1) * sizeof(Input));
        Input *in = &rd->in[rd->nin++];
        memset(in, 0, sizeof(*in));
        in->ref = ref;
        in->ds = dsref_set(ref);
    }
    expect_op(';');
    if (!rd->nin) fail("%s needs a data set", merge ? "MERGE" : "SET");
    add_reader_vars(rd);
    if (rd->done < -1) { // NOBS=
        int k = -rd->done - 2, total = 0;
        for (int i = 0; i < rd->nin; i++) total += rd->in[i].ds->nobs;
        cx->v[k].v.n = total;
        cx->v[k].init = total;
        rd->done = 0;
    }
    s->x = rd;
    st->readers[st->nreaders++] = rd;
    st->has_reader = 1;
    return s;
}

static void parse_by(void) {
    st->nby = 0;
    while (tok.kind == TK_ID && st->nby < 16) {
        int desc = 0;
        if (is_kw("DESCENDING")) {
            desc = 1;
            next();
        }
        if (is_kw("NOTSORTED")) {
            next();
            continue;
        }
        char *name = expect_id("a BY variable");
        st->by[st->nby] = name;
        st->by_desc[st->nby] = desc;
        char buf[80];
        snprintf(buf, sizeof(buf), "FIRST.%s", name);
        int f = add_var(buf, NUM, 8);
        snprintf(buf, sizeof(buf), "LAST.%s", name);
        int l = add_var(buf, NUM, 8);
        cx->v[f].automatic = cx->v[l].automatic = 1;
        cx->v[f].retain = cx->v[l].retain = 1;
        st->first_var[st->nby] = f;
        st->last_var[st->nby] = l;
        st->nby++;
    }
    expect_op(';');
}

static void apply_infile_options(InSource *in) {
    while (tok.kind == TK_ID) {
        char *opt = tok.text;
        next();
        if (!strcasecmp(opt, "DLM") || !strcasecmp(opt, "DELIMITER")) {
            expect_op('=');
            if (tok.kind != TK_STR) syntax("a delimiter string");
            in->dlm = tok.text;
            next();
        } else if (!strcasecmp(opt, "DSD")) {
            in->dsd = 1;
            if (!in->dlm) in->dlm = ",";
        } else if (!strcasecmp(opt, "MISSOVER")) in->missover = 1;
        else if (!strcasecmp(opt, "TRUNCOVER")) in->truncover = 1;
        else if (!strcasecmp(opt, "FLOWOVER")) in->missover = in->truncover = 0;
        else if (!strcasecmp(opt, "FIRSTOBS")) {
            expect_op('=');
            if (tok.kind != TK_NUM) syntax("a number");
            in->firstobs = (int)tok.num;
            next();
        } else if (!strcasecmp(opt, "END") || !strcasecmp(opt, "EOF")) {
            expect_op('=');
            int k = add_var(expect_id("a variable"), NUM, 8);
            cx->v[k].automatic = cx->v[k].retain = 1;
            cx->v[k].v.n = 0;
            in->eof_var = k + 1;
        } else if (accept_op('=')) {
            warn("INFILE option %s was ignored", opt);
            next();
        }
    }
}

static InSource *new_insrc(void) {
    InSource *in = xmalloc(sizeof(InSource));
    memset(in, 0, sizeof(*in));
    in->cur = -1;
    return in;
}

static void read_file_lines(InSource *in, const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) fail("Physical file does not exist: %s", path);
    char *line = 0;
    size_t cap = 0;
    ssize_t n;
    while ((n = getline(&line, &cap, f)) >= 0) {
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
        in->lines = xrealloc(in->lines, (in->nlines + 1) * sizeof(char *));
        in->lines[in->nlines++] = xstrdup(line);
    }
    free(line);
    fclose(f);
}

static Stmt *parse_infile(void) {
    InSource *in = st->insrc ? st->insrc : new_insrc();
    st->insrc = in;
    if (tok.kind == TK_STR) {
        st->file_path = tok.text;
        next();
    } else if (tok.kind == TK_ID && (is_kw("DATALINES") || is_kw("CARDS") || is_kw("DATALINES4") || is_kw("CARDS4"))) {
        next();
    } else if (tok.kind == TK_ID) {
        char *ref = tok.text; // a FILENAME fileref
        const char *path = mvar_get(tmp_printf("__fileref_%s", ref));
        if (!path) fail("fileref %s is not assigned", ref);
        st->file_path = xstrdup(path);
        next();
    }
    apply_infile_options(in);
    expect_op(';');
    Stmt *s = new_stmt(S_INFILE);
    return s;
}

static int is_informat_here(void) { return (tok.kind == TK_ID || tok.kind == TK_NUM || is_op('$')) && match_fmt(src + tok.start, 0); }

static Stmt *parse_input(void) {
    Stmt *s = new_stmt(S_INPUT);
    InputSpec *sp = xmalloc(sizeof(InputSpec));
    memset(sp, 0, sizeof(*sp));
    st->has_reader = 1;
    if (!st->insrc) st->insrc = new_insrc();
    while (!is_op(';')) {
        InItem it = {0};
        it.var = -1;
        if (is_op('@')) {
            next();
            if (is_op('@')) {
                next();
                sp->hold = 2;
                continue;
            }
            if (is_op(';')) {
                sp->hold = 1;
                continue;
            }
            if (tok.kind == TK_NUM) {
                it.at = (int)tok.num;
                next();
            } else if (accept_op('(')) {
                it.at_expr = parse_expr();
                expect_op(')');
            } else it.at_expr = parse_primary();
            if (!it.at && !it.at_expr) it.at = 1;
        } else if (is_op('+')) {
            next();
            if (tok.kind != TK_NUM) syntax("a number");
            it.plus = (int)tok.num;
            next();
        } else if (is_op('/')) {
            next();
            it.slash = 1;
        } else if (tok.kind == TK_ID) {
            int n;
            char **names;
            vl_single = 1;
            names = var_list(&n, 1);
            vl_single = 0;
            int chr = 0, colon = 0, has_fmt = 0, c1 = 0, c2 = 0;
            Fmt f = {{0}, 0, 0, 0};
            if (is_op(':') || is_op('&')) {
                colon = 1;
                next();
            }
            if (is_informat_here()) {
                expect_format(&f);
                has_fmt = 1;
                if (f.name[0] == '$') chr = 1;
            } else if (accept_op('$')) {
                chr = 1;
                if (is_informat_here()) {
                    expect_format(&f);
                    has_fmt = 1;
                    f.name[0] = '$';
                }
            }
            if (!has_fmt && tok.kind == TK_NUM) { // column input: 1-10 or 5
                c1 = (int)tok.num;
                next();
                c2 = c1;
                if (accept_op('-')) {
                    if (tok.kind != TK_NUM) syntax("a column number");
                    c2 = (int)tok.num;
                    next();
                }
            }
            for (int i = 0; i < n; i++) {
                InItem v = {0};
                int k = find_var(names[i]);
                if (k < 0) {
                    int len = chr ? (has_fmt && f.w ? f.w : c1 ? c2 - c1 + 1 : 8) : 8;
                    k = add_var(names[i], chr ? CHR : NUM, len);
                }
                v.var = k;
                v.chr = cx->v[k].type == CHR;
                v.fmt = f;
                v.has_fmt = has_fmt;
                if (!has_fmt && cx->v[k].infmt.set) {
                    v.fmt = cx->v[k].infmt;
                    v.has_fmt = 1;
                    colon = 1;
                }
                v.colon = colon;
                v.col1 = c1;
                v.col2 = c2;
                sp->items = xrealloc(sp->items, (sp->n + 1) * sizeof(InItem));
                sp->items[sp->n++] = v;
            }
            continue;
        } else syntax("an INPUT item");
        sp->items = xrealloc(sp->items, (sp->n + 1) * sizeof(InItem));
        sp->items[sp->n++] = it;
    }
    next();
    s->x = sp;
    return s;
}

// DATALINES; then lines up to one holding a ';' (or ;;;; for DATALINES4).
static void read_datalines(int four) {
    // the current token is the ';' after DATALINES: data start on the next line
    int p = pos;
    while (src[p] && src[p] != '\n') p++;
    if (src[p]) p++, line_no++;
    InSource *in = st->insrc ? st->insrc : (st->insrc = new_insrc());
    for (;;) {
        if (!src[p]) break;
        int e = p;
        while (src[e] && src[e] != '\n') e++;
        char *ln = xstrndup(src + p, e - p);
        int k = strlen(ln);
        while (k > 0 && ln[k - 1] == '\r') ln[--k] = 0;
        int end = four ? strstr(ln, ";;;;") != 0 : strchr(ln, ';') != 0;
        p = src[e] ? e + 1 : e;
        line_no++;
        if (end) {
            free(ln);
            break;
        }
        in->lines = xrealloc(in->lines, (in->nlines + 1) * sizeof(char *));
        in->lines[in->nlines++] = ln;
    }
    pos = p;
    next();
}

static Stmt *parse_put(void) {
    Stmt *s = new_stmt(S_PUT);
    PutSpec *sp = xmalloc(sizeof(PutSpec));
    memset(sp, 0, sizeof(*sp));
    while (!is_op(';')) {
        PutItem it = {0};
        if (tok.kind == TK_STR) {
            it.kind = P_LIT;
            it.lit = tok.text;
            next();
        } else if (is_op('@')) {
            next();
            if (is_op(';')) {
                sp->hold = 1;
                continue;
            }
            if (tok.kind != TK_NUM) syntax("a column number");
            it.kind = P_AT;
            it.n = (int)tok.num;
            next();
        } else if (is_op('+')) {
            next();
            if (tok.kind != TK_NUM) syntax("a number");
            it.kind = P_PLUS;
            it.n = (int)tok.num;
            next();
        } else if (is_op('/')) {
            next();
            it.kind = P_SLASH;
        } else if (is_op('_') || is_kw("_PAGE_")) {
            next();
            it.kind = P_PAGE;
        } else if (is_kw("_ALL_")) {
            next();
            it.kind = P_ALL;
        } else if (tok.kind == TK_ID || is_op('(')) {
            it.kind = P_VAL;
            if (tok.kind == TK_ID) it.name = tok.text;
            Expr *e;
            if (tok.kind == TK_ID && !find_array(tok.text)) {
                e = new_expr(E_VAR);
                int v = find_var(tok.text);
                if (v < 0) v = add_var(tok.text, NUM, 8);
                e->var = v;
                e->type = cx->v[v].type;
                next();
            } else e = parse_primary();
            it.e = e;
            if (accept_op('=')) it.kind = P_NAMED;
            if (try_format(&it.fmt)) it.has_fmt = 1;
        } else syntax("a PUT item");
        sp->items = xrealloc(sp->items, (sp->n + 1) * sizeof(PutItem));
        sp->items[sp->n++] = it;
    }
    next();
    s->x = sp;
    return s;
}

static Stmt *parse_do(void) {
    // DO; DO WHILE(c); DO UNTIL(c); DO i = a TO b BY c [WHILE|UNTIL (c)]; DO i = v1, v2
    if (accept_op(';')) {
        Stmt *s = new_stmt(S_DO);
        s->body = parse_block();
        return s;
    }
    Stmt *s = new_stmt(S_DOLOOP);
    s->var = -1;
    if (tok.kind == TK_ID && !is_kw("WHILE") && !is_kw("UNTIL")) {
        char *name = expect_id("a loop variable");
        Expr *lhs = 0;
        Array *arr = find_array(name);
        if (arr && (is_op('{') || is_op('['))) fail("an array element cannot be a DO loop index");
        expect_op('=');
        DoSpec *d = xmalloc(sizeof(DoSpec));
        memset(d, 0, sizeof(*d));
        int type = NUM;
        for (;;) {
            Expr *from = parse_expr(), *to = 0, *by = 0;
            if (from->type == CHR) type = CHR;
            if (accept_kw("TO")) {
                to = parse_expr();
                if (accept_kw("BY")) by = parse_expr();
            }
            d->from = xrealloc(d->from, (d->nranges + 1) * sizeof(Expr *));
            d->to = xrealloc(d->to, (d->nranges + 1) * sizeof(Expr *));
            d->by = xrealloc(d->by, (d->nranges + 1) * sizeof(Expr *));
            d->from[d->nranges] = from;
            d->to[d->nranges] = to;
            d->by[d->nranges++] = by;
            if (!accept_op(',')) break;
        }
        s->var = find_var(name);
        if (s->var < 0) s->var = add_var(name, type, type == CHR ? 200 : 8);
        s->dospec = d;
        (void)lhs;
    }
    if (is_kw("WHILE") || is_kw("UNTIL")) {
        s->until = is_kw("UNTIL");
        next();
        expect_op('(');
        s->e = parse_expr();
        expect_op(')');
    }
    expect_op(';');
    s->body = parse_block();
    return s;
}

static Stmt *parse_select(void) {
    Stmt *s = new_stmt(S_SELECT);
    if (accept_op('(')) {
        s->e = parse_expr();
        expect_op(')');
    }
    expect_op(';');
    for (;;) {
        if (accept_kw("END")) {
            expect_op(';');
            return s;
        }
        if (accept_kw("WHEN")) {
            expect_op('(');
            When w = {0};
            for (;;) {
                w.vals = xrealloc(w.vals, (w.nvals + 1) * sizeof(Expr *));
                w.vals[w.nvals++] = parse_expr();
                if (!accept_op(',')) break;
            }
            expect_op(')');
            w.body = parse_stmt();
            s->whens = xrealloc(s->whens, (s->nwhens + 1) * sizeof(When));
            s->whens[s->nwhens++] = w;
            continue;
        }
        if (accept_kw("OTHERWISE")) {
            s->otherwise = parse_stmt();
            if (!s->otherwise) s->otherwise = new_stmt(S_DO); // OTHERWISE;
            continue;
        }
        syntax("WHEN, OTHERWISE or END");
    }
}

static int out_index(const char *name) {
    for (int i = 0; i < st->nout; i++)
        if (!strcasecmp(st->outs[i].ref->name, name)) return i;
    return -1;
}

static void parse_formats(int informat) {
    while (tok.kind == TK_ID) {
        int n;
        char **names = var_list(&n, 1);
        Fmt f = {{0}, 0, 0, 0};
        try_format(&f);
        for (int i = 0; i < n; i++) {
            int k = find_var(names[i]);
            if (k < 0) k = add_var(names[i], f.name[0] == '$' ? CHR : NUM, f.name[0] == '$' && f.w ? f.w : 8);
            if (informat) cx->v[k].infmt = f;
            else cx->v[k].fmt = f;
        }
    }
    expect_op(';');
}

static Stmt *parse_stmt(void) {
    src_line = tok.line;
    if (accept_op(';')) return 0;
    if (is_op('*')) { // a comment statement
        raw_to_semi(pos);
        next();
        return 0;
    }
    if (tok.kind == TK_MACRO) {
        extern void macro_statement(void);
        macro_statement();
        return 0;
    }
    if (tok.kind != TK_ID) syntax("a statement");
    char *kw = tok.text;
    int c = peek_char(), c2 = peek_char2();
    Array *arr = find_array(kw);
    if ((c == '=' && c2 != '=') || (arr && (c == '{' || c == '[' || c == '('))) { // assignment
        Stmt *s = new_stmt(S_ASSIGN);
        next();
        if (arr && !is_op('=')) {
            int close = is_op('{') ? '}' : is_op('[') ? ']' : ')';
            next();
            Expr *el = new_expr(E_ELEM);
            el->arr = arr;
            el->a = parse_expr();
            expect_op(close);
            s->lhs = el;
            s->var = -1;
            expect_op('=');
            s->e = parse_expr();
        } else {
            expect_op('=');
            s->e = parse_expr();
            int v = find_var(kw);
            if (v < 0) {
                v = add_var(kw, s->e->type, s->e->type == CHR ? (s->e->len ? s->e->len : 8) : 8);
            }
            s->var = v;
        }
        expect_op(';');
        return s;
    }
    if (c == '+' && !is_kw("PUT") && !is_kw("INPUT")) { // sum statement: x + expr;
        Stmt *s = new_stmt(S_SUM);
        next();
        next();
        s->e = parse_expr();
        s->var = add_var(kw, NUM, 8);
        if (!cx->v[s->var].retain) {
            cx->v[s->var].retain = 1;
            cx->v[s->var].init = 0;
            cx->v[s->var].v.n = 0;
        }
        expect_op(';');
        return s;
    }
    next();
    if (!strcasecmp(kw, "SET")) return parse_set(0);
    if (!strcasecmp(kw, "MERGE")) return parse_set(1);
    if (!strcasecmp(kw, "BY")) {
        parse_by();
        return 0;
    }
    if (!strcasecmp(kw, "IF")) {
        Expr *cond = parse_expr();
        if (accept_op(';')) {
            Stmt *s = new_stmt(S_SUBIF);
            s->e = cond;
            return s;
        }
        if (!accept_kw("THEN")) syntax("THEN");
        Stmt *s = new_stmt(S_IF);
        s->e = cond;
        s->body = parse_stmt();
        if (accept_kw("ELSE")) s->els = parse_stmt();
        return s;
    }
    if (!strcasecmp(kw, "DO")) return parse_do();
    if (!strcasecmp(kw, "SELECT")) return parse_select();
    if (!strcasecmp(kw, "OUTPUT")) {
        Stmt *s = new_stmt(S_OUTPUT);
        st->explicit_output = 1;
        while (tok.kind == TK_ID) {
            char *name = expect_id("a data set");
            if (accept_op('.')) name = expect_id("a data set");
            int k = out_index(name);
            if (k < 0) fail("%s is not named on the DATA statement", name);
            s->outs = xrealloc(s->outs, (s->nouts + 1) * sizeof(int));
            s->outs[s->nouts++] = k;
        }
        expect_op(';');
        return s;
    }
    if (!strcasecmp(kw, "DELETE")) return expect_op(';'), new_stmt(S_DELETE);
    if (!strcasecmp(kw, "STOP")) return expect_op(';'), new_stmt(S_STOP);
    if (!strcasecmp(kw, "RETURN")) return expect_op(';'), new_stmt(S_RETURN);
    if (!strcasecmp(kw, "LEAVE")) return expect_op(';'), new_stmt(S_LEAVE);
    if (!strcasecmp(kw, "CONTINUE")) return expect_op(';'), new_stmt(S_CONTINUE);
    if (!strcasecmp(kw, "ABORT")) {
        skip_statement();
        return new_stmt(S_ABORT);
    }
    if (!strcasecmp(kw, "INPUT")) return parse_input();
    if (!strcasecmp(kw, "INFILE")) return parse_infile();
    if (!strcasecmp(kw, "DATALINES") || !strcasecmp(kw, "CARDS") || !strcasecmp(kw, "LINES") ||
        !strcasecmp(kw, "DATALINES4") || !strcasecmp(kw, "CARDS4") || !strcasecmp(kw, "LINES4")) {
        if (!is_op(';')) syntax("';'");
        read_datalines(kw[strlen(kw) - 1] == '4');
        st->has_reader = 1;
        return 0;
    }
    if (!strcasecmp(kw, "PUT")) return parse_put();
    if (!strcasecmp(kw, "FILE")) {
        Stmt *s = new_stmt(S_FILE);
        if (tok.kind == TK_STR) s->x = tok.text;
        else if (is_kw("PRINT")) s->x = "PRINT";
        else if (is_kw("LOG")) s->x = "LOG";
        else syntax("a file name, PRINT or LOG");
        next();
        while (!is_op(';') && tok.kind != TK_EOF) next(); // options
        next();
        return s;
    }
    if (!strcasecmp(kw, "KEEP") || !strcasecmp(kw, "DROP")) {
        int n;
        char **names = var_list(&n, 1);
        expect_op(';');
        char ***list = kw[0] == 'K' || kw[0] == 'k' ? &st->keep : &st->drop;
        int *count = kw[0] == 'K' || kw[0] == 'k' ? &st->nkeep : &st->ndrop;
        *list = xrealloc(*list, (*count + n + 1) * sizeof(char *));
        for (int i = 0; i < n; i++) (*list)[(*count)++] = names[i];
        free(names);
        return 0;
    }
    if (!strcasecmp(kw, "RENAME")) {
        while (tok.kind == TK_ID) {
            st->ren_from = xrealloc(st->ren_from, (st->nren + 1) * sizeof(char *));
            st->ren_to = xrealloc(st->ren_to, (st->nren + 1) * sizeof(char *));
            st->ren_from[st->nren] = expect_id("a variable");
            expect_op('=');
            st->ren_to[st->nren++] = expect_id("a new name");
        }
        expect_op(';');
        return 0;
    }
    if (!strcasecmp(kw, "RETAIN")) {
        while (tok.kind == TK_ID) {
            int n;
            char **names = var_list(&n, 1);
            Val init = num_val(MISSING);
            int has = 0;
            if (tok.kind == TK_NUM || tok.kind == TK_STR || is_op('-') || is_op('.') || is_op('(')) {
                int paren = accept_op('(');
                int neg = accept_op('-');
                if (tok.kind == TK_NUM) init = num_val(neg ? -tok.num : tok.num);
                else if (tok.kind == TK_STR) init = str_val(tok.text);
                next();
                if (paren) expect_op(')');
                has = 1;
            }
            for (int i = 0; i < n; i++) {
                int k = find_var(names[i]);
                if (k < 0) k = add_var(names[i], init.s ? CHR : NUM, init.s ? (int)strlen(init.s) : 8);
                PVar *p = &cx->v[k];
                p->retain = 1;
                if (has) {
                    if (init.s) {
                        p->init_s = xstrdup(init.s);
                        set_var(k, init);
                    } else {
                        p->init = init.n;
                        if (p->type == NUM) p->v.n = init.n;
                    }
                }
            }
        }
        expect_op(';');
        return 0;
    }
    if (!strcasecmp(kw, "LENGTH")) {
        while (tok.kind == TK_ID) {
            int n;
            char **names = var_list(&n, 1);
            int chr = accept_op('$');
            if (tok.kind != TK_NUM) syntax("a length");
            int len = (int)tok.num;
            next();
            for (int i = 0; i < n; i++) {
                int k = find_var(names[i]);
                if (k < 0) k = add_var(names[i], chr ? CHR : NUM, len);
                else cx->v[k].len = len;
            }
        }
        expect_op(';');
        return 0;
    }
    if (!strcasecmp(kw, "FORMAT")) {
        parse_formats(0);
        return 0;
    }
    if (!strcasecmp(kw, "INFORMAT")) {
        parse_formats(1);
        return 0;
    }
    if (!strcasecmp(kw, "LABEL")) {
        while (tok.kind == TK_ID) {
            char *name = expect_id("a variable");
            expect_op('=');
            if (tok.kind != TK_STR) syntax("a label in quotes");
            int k = find_var(name);
            if (k < 0) k = add_var(name, NUM, 8);
            cx->v[k].label = tok.text;
            next();
        }
        expect_op(';');
        return 0;
    }
    if (!strcasecmp(kw, "ATTRIB")) {
        while (tok.kind == TK_ID) {
            int n;
            char **names = var_list(&n, 1);
            for (;;) {
                if (accept_kw("LENGTH")) {
                    accept_op('=');
                    int chr = accept_op('$');
                    int len = (int)tok.num;
                    next();
                    for (int i = 0; i < n; i++) {
                        int k = find_var(names[i]);
                        if (k < 0) k = add_var(names[i], chr ? CHR : NUM, len);
                        cx->v[k].len = len;
                    }
                } else if (accept_kw("FORMAT") || accept_kw("INFORMAT")) {
                    accept_op('=');
                    Fmt f;
                    expect_format(&f);
                    for (int i = 0; i < n; i++) cx->v[add_var(names[i], f.name[0] == '$' ? CHR : NUM, 8)].fmt = f;
                } else if (accept_kw("LABEL")) {
                    accept_op('=');
                    for (int i = 0; i < n; i++) cx->v[add_var(names[i], NUM, 8)].label = tok.text;
                    next();
                } else break;
            }
        }
        expect_op(';');
        return 0;
    }
    if (!strcasecmp(kw, "ARRAY")) {
        char *name = expect_id("an array name");
        int close = is_op('{') ? '}' : is_op('[') ? ']' : is_op('(') ? ')' : 0;
        int dim = -1;
        if (close) {
            next();
            if (accept_op('*')) dim = -1;
            else {
                if (tok.kind != TK_NUM) syntax("an array size");
                dim = (int)tok.num;
                next();
            }
            expect_op(close);
        }
        int chr = accept_op('$');
        int len = chr ? 8 : 8;
        if (tok.kind == TK_NUM) {
            len = (int)tok.num;
            next();
        }
        Array a = {0};
        a.name = xstrdup(name);
        int temporary = 0, n = 0;
        char **names = 0;
        if (accept_kw("_TEMPORARY_")) temporary = 1;
        else names = var_list(&n, 1);
        if (!n && !temporary) { // array x{3}: x1 x2 x3
            if (dim < 0) fail("array %s needs a size or variables", name);
            names = xmalloc(dim * sizeof(char *));
            for (int i = 0; i < dim; i++) names[i] = xstrdup(tmp_printf("%s%d", name, i + 1));
            n = dim;
        }
        if (temporary) {
            if (dim < 0) fail("a _TEMPORARY_ array needs a size");
            names = xmalloc(dim * sizeof(char *));
            for (int i = 0; i < dim; i++) names[i] = xstrdup(tmp_printf("_%s_tmp%d", name, i + 1));
            n = dim;
        }
        if (dim >= 0 && dim != n) fail("array %s has %d variables but size %d", name, n, dim);
        a.n = n;
        a.vars = xmalloc((n + 1) * sizeof(int));
        for (int i = 0; i < n; i++) {
            int k = find_var(names[i]);
            if (k < 0) k = add_var(names[i], chr ? CHR : NUM, len);
            if (temporary) cx->v[k].automatic = cx->v[k].retain = 1;
            a.vars[i] = k;
        }
        if (accept_op('(')) { // initial values: retained
            int i = 0;
            while (!is_op(')') && tok.kind != TK_EOF) {
                int neg = accept_op('-');
                if (i < n) {
                    PVar *p = &cx->v[a.vars[i]];
                    p->retain = 1;
                    if (tok.kind == TK_STR) {
                        p->init_s = xstrdup(tok.text);
                        set_var(a.vars[i], str_val(tok.text));
                    } else if (tok.kind == TK_NUM) {
                        p->init = neg ? -tok.num : tok.num;
                        p->v.n = p->init;
                    }
                }
                i++;
                next();
                accept_op(',');
            }
            next();
        }
        cx->arr = xrealloc(cx->arr, (cx->narr + 1) * sizeof(Array));
        cx->arr[cx->narr++] = a;
        expect_op(';');
        return 0;
    }
    if (!strcasecmp(kw, "WHERE")) { // applies to every input data set
        int start = tok.start, line = tok.line;
        int any = 0;
        for (int r = 0; r < st->nreaders; r++)
            for (int i = 0; i < st->readers[r]->nin; i++) {
                Input *in = &st->readers[r]->in[i];
                pos = start;
                line_no = line;
                next();
                Ctx *save = cx;
                Ctx *w = ctx_for_set(in->ds);
                cx = w;
                Expr *e = parse_expr();
                cx = save;
                if (in->ref->where) { // both WHERE= and WHERE: need both
                    Expr *both = bin('&', in->ref->where, e);
                    in->ref->where = both;
                    // the two parts were compiled against different contexts: recompile not needed since
                    // both contexts load the same row
                    ctx_free(w);
                    e = both;
                    (void)e;
                } else {
                    in->ref->where = e;
                    in->ref->wctx = w;
                }
                any = 1;
            }
        if (!any) fail("WHERE needs a SET or MERGE statement before it");
        expect_op(';');
        return 0;
    }
    if (!strcasecmp(kw, "CALL")) {
        char *routine = expect_id("a CALL routine");
        expect_op('(');
        Stmt *s;
        if (!strcasecmp(routine, "SYMPUT") || !strcasecmp(routine, "SYMPUTX")) {
            s = new_stmt(S_SYMPUT);
            s->until = !strcasecmp(routine, "SYMPUTX");
            s->lhs = parse_expr();
            expect_op(',');
            s->e = parse_expr();
            if (accept_op(',')) parse_expr();
        } else if (!strcasecmp(routine, "MISSING")) {
            s = new_stmt(S_CALLMISSING);
            Expr *list = new_expr(E_CALL);
            for (;;) {
                Expr *e = parse_primary();
                list->args = xrealloc(list->args, (list->nargs + 1) * sizeof(Expr *));
                list->args[list->nargs++] = e;
                if (!accept_op(',')) break;
            }
            s->e = list;
        } else if (!strcasecmp(routine, "STREAMINIT")) {
            s = new_stmt(S_STREAMINIT);
            s->e = parse_expr();
        } else fail("CALL %s is not supported", routine);
        expect_op(')');
        expect_op(';');
        return s;
    }
    if (!strcasecmp(kw, "END")) fail("END without DO or SELECT");
    if (!strcasecmp(kw, "ELSE")) fail("ELSE without IF");
    fail("Statement %s is not valid or is used out of order", kw);
    return 0;
}

// ---------------------------------------------------------------- running a DATA step

static void reset_var(int k) {
    PVar *p = &cx->v[k];
    if (p->type == CHR) set_var(k, str_val(p->init_s ? p->init_s : ""));
    else p->v.n = p->init;
}

static void load_row(Input *in, int r) {
    Val *row = ds_row(in->ds, r);
    for (int j = 0; j < in->ds->nvars; j++)
        if (in->map[j] >= 0) set_var(in->map[j], row[j]);
}

static int by_cmp(Reader *rd, int ia, int ra, int ib, int rb, int *level) {
    // compares the BY values of two rows; *level is the first BY variable that differs
    for (int k = 0; k < st->nby; k++) {
        Input *a = &rd->in[ia], *b = &rd->in[ib];
        Val va = ds_row(a->ds, ra)[a->bycol[k]], vb = ds_row(b->ds, rb)[b->bycol[k]];
        int c = compare_vals(va, vb);
        if (c) {
            if (level) *level = k;
            return st->by_desc[k] ? -c : c;
        }
    }
    if (level) *level = st->nby;
    return 0;
}

static int next_valid(Input *in, int from) {
    for (int r = from; r < in->ds->nobs; r++)
        if (row_selected(in->ref, in->ds, r)) return r;
    return -1;
}

// The next row a SET would read, without reading it.
static int set_pick(Reader *rd, int *which, int *row) {
    if (st->nby && rd->nin > 1) { // interleave
        int best = -1, brow = -1;
        for (int i = 0; i < rd->nin; i++) {
            int r = next_valid(&rd->in[i], rd->in[i].row);
            if (r < 0) continue;
            if (best < 0 || by_cmp(rd, i, r, best, brow, 0) < 0) best = i, brow = r;
        }
        *which = best;
        *row = brow;
        return best >= 0;
    }
    for (int i = rd->cur; i < rd->nin; i++) {
        int r = next_valid(&rd->in[i], rd->in[i].row);
        if (r >= 0) {
            *which = i;
            *row = r;
            return 1;
        }
    }
    return 0;
}

static void set_by_flags(int first_level, int last_level) {
    // FIRST.x is 1 when a BY variable at x's level or before changed
    for (int k = 0; k < st->nby; k++) {
        cx->v[st->first_var[k]].v.n = first_level <= k;
        cx->v[st->last_var[k]].v.n = last_level <= k;
    }
}

static void prepare_reader(Reader *rd) {
    if (rd->started) return;
    rd->started = 1;
    rd->prev_in = -1;
    for (int i = 0; i < rd->nin; i++) {
        Input *in = &rd->in[i];
        in->bycol = xmalloc((st->nby + 1) * sizeof(int));
        for (int k = 0; k < st->nby; k++) {
            in->bycol[k] = ds_find_var(in->ds, st->by[k]);
            if (in->bycol[k] < 0) fail("BY variable %s is not on input data set %s.%s", st->by[k], in->ds->lib, in->ds->name);
        }
        if (st->nby) { // check the order
            int prev = -1;
            for (int r = next_valid(in, 0); r >= 0; r = next_valid(in, r + 1)) {
                if (prev >= 0 && by_cmp(rd, i, prev, i, r, 0) > 0)
                    fail("Data set %s.%s is not sorted in ascending sequence by the BY variables", in->ds->lib, in->ds->name);
                prev = r;
            }
        }
    }
}

static int do_set(Reader *rd) {
    prepare_reader(rd);
    int which, row;
    if (!set_pick(rd, &which, &row)) return C_EOF;
    if (which != rd->cur || rd->prev_in < 0) {
        if (rd->nin > 1 && which != rd->prev_in)
            for (int i = 0; i < rd->nown; i++) reset_var(rd->own_vars[i]);
    }
    rd->cur = st->nby && rd->nin > 1 ? 0 : which;
    rd->in[which].row = row + 1;
    load_row(&rd->in[which], row);
    for (int i = 0; i < rd->nin; i++)
        if (rd->in[i].in_var >= 0) cx->v[rd->in[i].in_var].v.n = i == which;
    if (st->nby) {
        int first = 0, last = 0;
        if (rd->prev_in < 0) first = 0;
        else by_cmp(rd, rd->prev_in, rd->prev_row, which, row, &first);
        int nw, nr;
        if (set_pick(rd, &nw, &nr)) by_cmp(rd, which, row, nw, nr, &last);
        else last = 0;
        set_by_flags(first, last);
    }
    rd->prev_in = which;
    rd->prev_row = row;
    if (rd->end_var >= 0) {
        int nw, nr;
        cx->v[rd->end_var].v.n = !set_pick(rd, &nw, &nr);
    }
    return C_NEXT;
}

// MERGE: the smallest BY value among the inputs' next rows.
static int merge_min(Reader *rd, int *which, int *row) {
    int best = -1, brow = -1;
    for (int i = 0; i < rd->nin; i++) {
        int r = next_valid(&rd->in[i], rd->in[i].row);
        if (r < 0) continue;
        if (best < 0 || by_cmp(rd, i, r, best, brow, 0) < 0) best = i, brow = r;
    }
    *which = best;
    *row = brow;
    return best >= 0;
}

static int do_merge(Reader *rd) {
    prepare_reader(rd);
    if (!st->nby) { // one-to-one
        int any = 0;
        for (int i = 0; i < rd->nin; i++) {
            Input *in = &rd->in[i];
            int r = next_valid(in, in->row);
            if (r >= 0) {
                load_row(in, r);
                in->row = r + 1;
                any = 1;
            } else {
                for (int j = 0; j < in->ds->nvars; j++)
                    if (in->map[j] >= 0) reset_var(in->map[j]);
            }
            if (in->in_var >= 0) cx->v[in->in_var].v.n = r >= 0;
        }
        if (!any) return C_EOF;
        if (rd->end_var >= 0) {
            int more = 0;
            for (int i = 0; i < rd->nin; i++) more |= next_valid(&rd->in[i], rd->in[i].row) >= 0;
            cx->v[rd->end_var].v.n = !more;
        }
        return C_NEXT;
    }
    int first = st->nby;
    if (rd->gk >= rd->gmax) { // the next BY group
        int mw, mr;
        if (!merge_min(rd, &mw, &mr)) return C_EOF;
        if (rd->prev_in < 0) first = 0;
        else by_cmp(rd, rd->prev_in, rd->prev_row, mw, mr, &first);
        rd->gmax = 0;
        for (int i = 0; i < rd->nin; i++) {
            Input *in = &rd->in[i];
            in->ngrows = 0;
            for (int r = next_valid(in, in->row); r >= 0; r = next_valid(in, r + 1)) {
                if (by_cmp(rd, i, r, mw, mr, 0) != 0) break;
                if (in->ngrows == in->gcap) {
                    in->gcap = in->gcap ? in->gcap * 2 : 8;
                    in->grows = xrealloc(in->grows, in->gcap * sizeof(int));
                }
                in->grows[in->ngrows++] = r;
                in->row = r + 1;
            }
            if (in->ngrows > rd->gmax) rd->gmax = in->ngrows;
        }
        for (int i = 0; i < rd->nown; i++) reset_var(rd->own_vars[i]);
        rd->gk = 0;
        rd->prev_in = mw;
        rd->prev_row = mr;
    }
    for (int i = 0; i < rd->nin; i++) {
        Input *in = &rd->in[i];
        if (rd->gk < in->ngrows) load_row(in, in->grows[rd->gk]);
        if (in->in_var >= 0) cx->v[in->in_var].v.n = in->ngrows > 0;
    }
    rd->gk++;
    int last = st->nby;
    if (rd->gk >= rd->gmax) {
        int nw, nr;
        if (merge_min(rd, &nw, &nr)) by_cmp(rd, rd->prev_in, rd->prev_row, nw, nr, &last);
        else last = 0;
    }
    set_by_flags(rd->gk == 1 ? first : st->nby, last);
    if (rd->end_var >= 0) {
        int nw, nr;
        cx->v[rd->end_var].v.n = rd->gk >= rd->gmax && !merge_min(rd, &nw, &nr);
    }
    return C_NEXT;
}

// ---- INPUT

static int in_is_dlm(InSource *in, char c) { return in->dlm ? strchr(in->dlm, c) != 0 && c : c == ' ' || c == '\t'; }

static int input_next_line(InSource *in) {
    if (!in->started) {
        in->started = 1;
        if (st->file_path && !in->nlines) read_file_lines(in, st->file_path);
        if (in->firstobs > 1) in->cur = in->firstobs - 2;
    }
    if (in->cur + 1 >= in->nlines) {
        in->cur = in->nlines;
        return 0;
    }
    in->cur++;
    in->col = 0;
    return 1;
}

static const char *in_line(InSource *in) { return in->cur >= 0 && in->cur < in->nlines ? in->lines[in->cur] : ""; }

// Reads the next list-input field. Returns 0 at the end of the line.
static int read_field(InSource *in, Buf *out) {
    const char *ln = in_line(in);
    int n = strlen(ln);
    out->n = 0;
    buf_add(out, "", 0);
    if (in->dsd) {
        if (in->col > n) return 0;
        if (in->col == n) {
            in->col++;
            return n > 0 && in_is_dlm(in, ln[n - 1]);
        }
        int c = in->col;
        if (ln[c] == '"') {
            c++;
            while (c < n) {
                if (ln[c] == '"' && ln[c + 1] == '"') buf_char(out, '"'), c += 2;
                else if (ln[c] == '"') {
                    c++;
                    break;
                } else buf_char(out, ln[c++]);
            }
            while (c < n && !in_is_dlm(in, ln[c])) c++;
        } else
            while (c < n && !in_is_dlm(in, ln[c])) buf_char(out, ln[c++]);
        in->col = c + 1; // past the delimiter
        return 1;
    }
    int c = in->col;
    while (c < n && in_is_dlm(in, ln[c])) c++;
    if (c >= n) {
        in->col = n;
        return 0;
    }
    while (c < n && !in_is_dlm(in, ln[c])) buf_char(out, ln[c++]);
    in->col = c;
    return 1;
}

static void store_input(InItem *it, const char *text) {
    PVar *p = &cx->v[it->var];
    if (p->type == CHR) {
        const char *s = text;
        while (*s == ' ' && !it->col1) s++;
        set_var(it->var, str_val(s));
    } else {
        double v = read_num(text, it->has_fmt ? &it->fmt : 0);
        if (IS_MISSING(v) && *text && strcmp(rtrim_tmp(text), ".") && *rtrim_tmp(text)) {
            fprintf(stderr, "NOTE: Invalid data for %s in line %d.\n", p->name, st->insrc->cur + 1);
            step_error = 1;
        }
        p->v.n = v;
    }
}

static int do_input(InputSpec *sp) {
    InSource *in = st->insrc;
    if (!in) fail("INPUT has no data: add DATALINES or INFILE");
    if (in->held == 2) { // @@: stay on the line while it has more data
        const char *ln = in_line(in);
        int c = in->col;
        while (ln[c] && (in_is_dlm(in, ln[c]) || ln[c] == ' ')) c++;
        if (!ln[c]) in->held = 0;
    }
    if (!in->held) {
        if (!input_next_line(in)) return C_EOF;
    }
    in->held = 0;
    Buf b = {0};
    for (int i = 0; i < sp->n; i++) {
        InItem *it = &sp->items[i];
        if (it->var < 0) {
            if (it->slash) {
                if (!input_next_line(in)) return free(b.s), C_EOF;
            } else if (it->plus) in->col += it->plus;
            else in->col = (it->at_expr ? (int)eval_num(it->at_expr) : it->at) - 1;
            if (in->col < 0) in->col = 0;
            continue;
        }
        const char *ln = in_line(in);
        int n = strlen(ln);
        if (it->col1) { // column input
            int a = it->col1 - 1, e = it->col2;
            if (a > n) a = n;
            if (e > n) e = n;
            store_input(it, tmp_strndup(ln + a, e > a ? e - a : 0));
            in->col = it->col2;
            continue;
        }
        if (it->has_fmt && !it->colon) { // formatted input: w columns
            int w = it->fmt.w ? it->fmt.w : 8;
            int a = in->col < n ? in->col : n, e = a + w > n ? n : a + w;
            store_input(it, tmp_strndup(ln + a, e - a));
            in->col = a + w;
            continue;
        }
        int got = read_field(in, &b);
        while (!got) {
            if (in->missover || in->truncover) break;
            if (!input_next_line(in)) {
                free(b.s);
                return C_EOF;
            }
            got = read_field(in, &b);
        }
        if (!got) {
            reset_var(it->var);
            if (cx->v[it->var].type == NUM) cx->v[it->var].v.n = MISSING;
            continue;
        }
        if (it->has_fmt && it->fmt.name[0] == '$' && it->fmt.w && b.n > it->fmt.w) b.s[it->fmt.w] = 0;
        store_input(it, b.s);
    }
    free(b.s);
    if (sp->hold) in->held = sp->hold;
    if (in->eof_var) cx->v[in->eof_var - 1].v.n = in->cur + 1 >= in->nlines;
    return C_NEXT;
}

// ---- PUT

static void put_value(Buf *b, PutItem *it) {
    Val v = eval(it->e);
    const char *s = apply_fmt(v, it->has_fmt ? &it->fmt : 0);
    if (!it->has_fmt && !v.s) s = fmt_best(v.n, 12);
    if (it->kind == P_NAMED) {
        while (*s == ' ') s++;
        buf_str(b, it->name ? it->name : "?");
        buf_char(b, '=');
    }
    buf_str(b, s);
    if (!it->has_fmt || it->kind == P_NAMED) buf_char(b, ' ');
}

static void do_put(PutSpec *sp) {
    Buf b = {0};
    buf_add(&b, "", 0);
    for (int i = 0; i < sp->n; i++) {
        PutItem *it = &sp->items[i];
        switch (it->kind) {
        case P_LIT:
            buf_str(&b, it->lit);
            break;
        case P_VAL: case P_NAMED: put_value(&b, it); break;
        case P_ALL:
            for (int k = 0; k < cx->nv; k++) {
                PVar *p = &cx->v[k];
                if (p->automatic && strcasecmp(p->name, "_N_") && strcasecmp(p->name, "_ERROR_")) continue;
                if (!strncmp(p->name, "_", 1) && strstr(p->name, "_tmp")) continue;
                const char *s = p->type == CHR ? p->v.s : fmt_best(p->v.n, 12);
                buf_str(&b, tmp_printf("%s=%s ", p->name, apply_fmt(p->type == CHR ? str_val(s) : p->v, &p->fmt)));
            }
            break;
        case P_AT:
            while (b.n < it->n - 1) buf_char(&b, ' ');
            if (b.n > it->n - 1 && it->n > 0) b.n = it->n - 1, b.s[b.n] = 0;
            break;
        case P_PLUS:
            for (int k = 0; k < it->n; k++) buf_char(&b, ' ');
            break;
        case P_SLASH:
            while (b.n && b.s[b.n - 1] == ' ') b.s[--b.n] = 0;
            buf_char(&b, '\n');
            break;
        case P_PAGE: break;
        }
    }
    while (b.n && b.s[b.n - 1] == ' ') b.s[--b.n] = 0;
    FILE *f = st->put_out ? st->put_out : stderr;
    fprintf(f, "%s\n", b.s);
    free(b.s);
}

// ---- statements

static int exec_list(Stmt *s);

static void do_output(Stmt *s);

static int exec(Stmt *s) {
    tmp_reset();
    src_line = s->line;
    switch (s->kind) {
    case S_ASSIGN:
        if (s->lhs) {
            Expr *el = s->lhs;
            double i = eval_num(el->a);
            if (IS_MISSING(i) || i < 1 || i > el->arr->n) fail("Array subscript out of range for array %s", el->arr->name);
            set_var(el->arr->vars[(int)i - 1], eval(s->e));
        } else set_var(s->var, eval(s->e));
        return C_NEXT;
    case S_SUM: {
        double x = eval_num(s->e), cur = cx->v[s->var].v.n;
        if (IS_MISSING(cur)) cur = 0;
        if (!IS_MISSING(x)) cur += x;
        cx->v[s->var].v.n = cur;
        return C_NEXT;
    }
    case S_IF:
        if (truth(eval(s->e))) return s->body ? exec(s->body) : C_NEXT;
        return s->els ? exec(s->els) : C_NEXT;
    case S_SUBIF: return truth(eval(s->e)) ? C_NEXT : C_DELETE;
    case S_DO: return exec_list(s->body);
    case S_DOLOOP: {
        DoSpec *d = s->dospec;
        if (!d) { // DO WHILE / DO UNTIL
            for (;;) {
                tmp_reset();
                if (!s->until && !truth(eval(s->e))) break;
                int r = exec_list(s->body);
                if (r == C_LEAVE) break;
                if (r != C_NEXT && r != C_CONTINUE) return r;
                tmp_reset();
                if (s->until && truth(eval(s->e))) break;
            }
            return C_NEXT;
        }
        for (int k = 0; k < d->nranges; k++) {
            tmp_reset();
            Val from = eval(d->from[k]);
            if (!d->to[k]) { // a single value in a list
                set_var(s->var, from);
                if (s->e && !s->until && !truth(eval(s->e))) return C_NEXT;
                int r = exec_list(s->body);
                if (r == C_LEAVE) return C_NEXT;
                if (r != C_NEXT && r != C_CONTINUE) return r;
                if (s->e && s->until && truth(eval(s->e))) return C_NEXT;
                continue;
            }
            double i = to_num(from), to = eval_num(d->to[k]), by = d->by[k] ? eval_num(d->by[k]) : 1;
            if (IS_MISSING(i) || IS_MISSING(to) || IS_MISSING(by) || by == 0) fail("invalid DO loop control");
            cx->v[s->var].v.n = i;
            for (;;) {
                i = cx->v[s->var].v.n;
                if (by > 0 ? i > to : i < to) break;
                tmp_reset();
                if (s->e && !s->until && !truth(eval(s->e))) break;
                int r = exec_list(s->body);
                if (r == C_LEAVE) break;
                if (r != C_NEXT && r != C_CONTINUE) return r;
                tmp_reset();
                if (s->e && s->until && truth(eval(s->e))) {
                    cx->v[s->var].v.n += by;
                    break;
                }
                cx->v[s->var].v.n += by;
            }
        }
        return C_NEXT;
    }
    case S_SELECT: {
        Val sel = s->e ? eval(s->e) : num_val(0);
        if (sel.s) sel.s = xstrdup(sel.s);
        Stmt *chosen = 0;
        int matched = 0;
        for (int i = 0; i < s->nwhens && !matched; i++)
            for (int k = 0; k < s->whens[i].nvals && !matched; k++) {
                Val w = eval(s->whens[i].vals[k]);
                if (s->e ? compare_vals(sel, w) == 0 : truth(w)) {
                    matched = 1;
                    chosen = s->whens[i].body;
                }
            }
        free((char *)sel.s);
        if (matched) return chosen ? exec(chosen) : C_NEXT;
        if (s->otherwise) return exec(s->otherwise);
        fail("no WHEN matched in SELECT and there is no OTHERWISE");
        return C_NEXT;
    }
    case S_OUTPUT: do_output(s); return C_NEXT;
    case S_DELETE: return C_DELETE;
    case S_STOP: return C_STOP;
    case S_RETURN: return C_RETURN;
    case S_LEAVE: return C_LEAVE;
    case S_CONTINUE: return C_CONTINUE;
    case S_ABORT: fail("ABORT statement");
    case S_READ: {
        st->read_this_iter = 1;
        Reader *rd = s->x;
        return rd->merge ? do_merge(rd) : do_set(rd);
    }
    case S_INPUT: st->read_this_iter = 1; return do_input(s->x);
    case S_INFILE: return C_NEXT;
    case S_PUT: do_put(s->x); return C_NEXT;
    case S_FILE: {
        const char *what = s->x;
        if (!strcmp(what, "PRINT")) st->put_out = stdout;
        else if (!strcmp(what, "LOG")) st->put_out = stderr;
        else {
            if (st->put_path && !strcmp(st->put_path, what)) {
            } else {
                if (st->put_out && st->put_out != stdout && st->put_out != stderr) fclose(st->put_out);
                st->put_out = fopen(what, "w");
                if (!st->put_out) fail("cannot write %s", what);
                st->put_path = (char *)what;
            }
        }
        return C_NEXT;
    }
    case S_SYMPUT: {
        const char *name = rtrim_tmp(eval_str(s->lhs));
        Val v = eval(s->e);
        const char *text = v.s ? v.s : fmt_best(v.n, 12);
        if (s->until) { // SYMPUTX strips blanks
            while (*text == ' ') text++;
            text = rtrim_tmp(text);
            while (*name == ' ') name++;
        } else if (!v.s) text = pad_left((char *)text, 12);
        mvar_set(name, text);
        return C_NEXT;
    }
    case S_CALLMISSING:
        for (int i = 0; i < s->e->nargs; i++) {
            Expr *a = s->e->args[i];
            if (a->kind == E_VAR) set_var(a->var, cx->v[a->var].type == CHR ? str_val("") : num_val(MISSING));
        }
        return C_NEXT;
    case S_STREAMINIT: rng_state = (unsigned long)eval_num(s->e); return C_NEXT;
    }
    return C_NEXT;
}

static int exec_list(Stmt *s) {
    for (; s; s = s->next) {
        int r = exec(s);
        if (r != C_NEXT) return r;
    }
    return C_NEXT;
}

static void do_output(Stmt *s) {
    Val row[4096];
    for (int o = 0; o < st->nout; o++) {
        if (s && s->nouts) {
            int hit = 0;
            for (int k = 0; k < s->nouts; k++) hit |= s->outs[k] == o;
            if (!hit) continue;
        }
        Out *out = &st->outs[o];
        for (int k = 0; k < out->ncols; k++) row[k] = cx->v[out->cols[k]].v;
        ds_add_row(out->ds, row);
    }
}

// Works out which variables each output data set gets.
static void plan_outputs(void) {
    for (int o = 0; o < st->nout; o++) {
        Out *out = &st->outs[o];
        DsRef *ref = out->ref;
        out->ds = ds_new(ref->lib, ref->name);
        out->cols = xmalloc((cx->nv + 1) * sizeof(int));
        for (int k = 0; k < cx->nv; k++) {
            PVar *p = &cx->v[k];
            if (p->automatic || !strcasecmp(p->name, "_N_") || !strcasecmp(p->name, "_ERROR_")) continue;
            if (st->nkeep && !name_in(st->keep, st->nkeep, p->name)) continue;
            if (name_in(st->drop, st->ndrop, p->name)) continue;
            if (ref->nkeep && !name_in(ref->keep, ref->nkeep, p->name)) continue;
            if (name_in(ref->drop, ref->ndrop, p->name)) continue;
            const char *nm = p->name;
            for (int i = 0; i < st->nren; i++)
                if (!strcasecmp(st->ren_from[i], nm)) nm = st->ren_to[i];
            nm = renamed(ref, nm);
            if (out->ncols >= 4096) fail("too many variables");
            Var *v = ds_add_var(out->ds, nm, p->type, p->len);
            v->fmt = p->fmt;
            if (p->label) v->label = xstrdup(p->label);
            out->cols[out->ncols++] = k;
        }
        if (ref->label) {
        }
    }
}

static void run_step(void) {
    int n_var = add_var("_N_", NUM, 8), err_var = add_var("_ERROR_", NUM, 8);
    cx->v[n_var].automatic = cx->v[err_var].automatic = 1;
    plan_outputs();
    if (st->insrc && !st->file_path && !st->insrc->nlines && !st->has_reader) {
    }
    int iterations = 0, stopped_loop = 0;
    for (long n = 1;; n++) {
        cx->v[n_var].v.n = n;
        step_error = 0;
        if (n > 1)
            for (int k = 0; k < cx->nv; k++) {
                PVar *p = &cx->v[k];
                if (!p->retain && !p->automatic) {
                    if (p->type == CHR) set_var(k, str_val(""));
                    else p->v.n = MISSING;
                }
            }
        st->read_this_iter = 0;
        int r = exec_list(st->body);
        cx->v[err_var].v.n = step_error;
        if (r == C_EOF || r == C_STOP) break;
        iterations++;
        if (r != C_DELETE && !st->explicit_output) do_output(0);
        if (st->insrc && st->insrc->held == 1) st->insrc->held = 0;
        if (!st->has_reader) break;
        if (!st->read_this_iter) {
            stopped_loop = 1;
            break;
        }
    }
    if (stopped_loop) note("DATA STEP stopped due to looping.");
    (void)iterations;
}

// ---------------------------------------------------------------- the DATA statement

static int data_counter;

static void free_step(Step *s) {
    if (!s) return;
    if (s->put_out && s->put_out != stdout && s->put_out != stderr) fclose(s->put_out);
    ctx_free(s->ctx);
    free(s);
}

static int at_step_boundary(void) {
    return tok.kind == TK_EOF || is_kw("DATA") || is_kw("PROC") || is_kw("RUN") || is_kw("QUIT") || is_kw("ENDSAS");
}

static void data_step(void) {
    Step *s = xmalloc(sizeof(Step));
    memset(s, 0, sizeof(*s));
    st = s;
    s->ctx = xmalloc(sizeof(Ctx));
    memset(s->ctx, 0, sizeof(Ctx));
    cx = s->ctx;
    int step_line = tok.line;
    // DATA a b(keep=x) lib.c;
    while (tok.kind == TK_ID) {
        if (is_kw("_NULL_")) {
            next();
            s->null_out = 1;
            continue;
        }
        if (s->nout >= 16) fail("too many output data sets");
        s->outs[s->nout++].ref = parse_dsref(0);
    }
    expect_op(';');
    if (!s->nout && !s->null_out) {
        DsRef *r = xmalloc(sizeof(DsRef));
        memset(r, 0, sizeof(*r));
        r->lib = "WORK";
        r->name = xstrdup(tmp_printf("DATA%d", ++data_counter));
        s->outs[s->nout++].ref = r;
    }
    Stmt *head = 0, **tail = &head;
    while (!at_step_boundary()) {
        Stmt *x = parse_stmt();
        if (x) {
            *tail = x;
            while (x->next) x = x->next;
            tail = &x->next;
        }
    }
    int cancel = 0;
    if (accept_kw("RUN")) {
        if (accept_kw("CANCEL")) cancel = 1;
        expect_op(';');
    }
    s->body = head;
    if (cancel) {
        note("Data step not executed at user's request.");
        free_step(s);
        st = 0;
        return;
    }
    src_line = 0;
    run_step();
    for (int o = 0; o < s->nout; o++) {
        Dataset *d = s->outs[o].ds;
        note("The data set %s.%s has %d observations and %d variables.", d->lib, d->name, d->nobs, d->nvars);
        store_set(d);
    }
    (void)step_line;
    free_step(s);
    st = 0;
    cx = 0;
}

// ---------------------------------------------------------------- listing output

static char *titles[10], *footnotes[10];

static void print_titles(void) {
    int any = 0;
    for (int i = 0; i < 10; i++)
        if (titles[i]) {
            int n = strlen(titles[i]), pad = n < linesize ? (linesize - n) / 2 : 0;
            if (pad > 30) pad = 30; // keep titles near the tables
            printf("%*s%s\n", pad, "", titles[i]);
            any = 1;
        }
    if (any) putchar('\n');
}

static void print_footnotes(void) {
    for (int i = 0; i < 10; i++)
        if (footnotes[i]) printf("\n%s", footnotes[i]);
    for (int i = 0; i < 10; i++)
        if (footnotes[i]) {
            putchar('\n');
            break;
        }
}

static void proc_heading(const char *name) {
    print_titles();
    printf("The %s Procedure\n\n", name);
}

typedef struct {
    int ncols, nrows;
    char **head;
    int *right;
    char **cells; // nrows * ncols, malloc'd
    int *rule_after; // draw a line under these rows (-1 = under the header)
    int nrules;
    int gap;
} Table;

static Table *table_new(int ncols) {
    Table *t = xmalloc(sizeof(Table));
    memset(t, 0, sizeof(*t));
    t->ncols = ncols;
    t->head = xmalloc(ncols * sizeof(char *));
    t->right = xmalloc(ncols * sizeof(int));
    memset(t->right, 0, ncols * sizeof(int));
    for (int i = 0; i < ncols; i++) t->head[i] = xstrdup("");
    t->gap = 3;
    return t;
}

static void table_head(Table *t, int c, const char *h, int right) {
    free(t->head[c]);
    t->head[c] = xstrdup(h);
    t->right[c] = right;
}

static void table_row(Table *t) {
    t->cells = xrealloc(t->cells, (size_t)(t->nrows + 1) * t->ncols * sizeof(char *));
    for (int i = 0; i < t->ncols; i++) t->cells[(size_t)t->nrows * t->ncols + i] = xstrdup("");
    t->nrows++;
}

static void table_set(Table *t, int c, const char *s) {
    char **cell = &t->cells[(size_t)(t->nrows - 1) * t->ncols + c];
    free(*cell);
    while (*s == ' ' && t->right[c]) s++;
    *cell = xstrdup(s);
}

static void table_rule(Table *t) {
    t->rule_after = xrealloc(t->rule_after, (t->nrules + 1) * sizeof(int));
    t->rule_after[t->nrules++] = t->nrows - 1;
}

static void table_print(Table *t, int rule_under_head) {
    int *w = xmalloc(t->ncols * sizeof(int)), total = 0;
    for (int c = 0; c < t->ncols; c++) {
        w[c] = strlen(t->head[c]);
        for (int r = 0; r < t->nrows; r++) {
            int n = strlen(t->cells[(size_t)r * t->ncols + c]);
            if (n > w[c]) w[c] = n;
        }
        total += w[c] + (c ? t->gap : 0);
    }
    Buf b = {0};
    for (int c = 0; c < t->ncols; c++) {
        if (c) printf("%*s", t->gap, "");
        if (t->right[c]) printf("%*s", w[c], t->head[c]);
        else printf("%-*s", c == t->ncols - 1 ? 0 : w[c], t->head[c]);
    }
    putchar('\n');
    if (rule_under_head) {
        for (int i = 0; i < total; i++) putchar('-');
        putchar('\n');
    }
    for (int r = 0; r < t->nrows; r++) {
        b.n = 0;
        buf_add(&b, "", 0);
        for (int c = 0; c < t->ncols; c++) {
            const char *s = t->cells[(size_t)r * t->ncols + c];
            if (c) buf_str(&b, tmp_printf("%*s", t->gap, ""));
            if (t->right[c]) buf_str(&b, tmp_printf("%*s", w[c], s));
            else buf_str(&b, tmp_printf("%-*s", w[c], s));
        }
        while (b.n && b.s[b.n - 1] == ' ') b.s[--b.n] = 0;
        printf("%s\n", b.s);
        tmp_reset();
        for (int k = 0; k < t->nrules; k++)
            if (t->rule_after[k] == r) {
                for (int i = 0; i < total; i++) putchar('-');
                putchar('\n');
            }
    }
    free(b.s);
    free(w);
    for (size_t i = 0; i < (size_t)t->nrows * t->ncols; i++) free(t->cells[i]);
    for (int c = 0; c < t->ncols; c++) free(t->head[c]);
    free(t->cells);
    free(t->head);
    free(t->right);
    free(t->rule_after);
    free(t);
}

// ---------------------------------------------------------------- procedure options

typedef struct {
    char *key, *sval;
    double nval;
    DsRef *ds;
    int has_val;
} Opt;

typedef struct {
    Opt *o;
    int n;
} Opts;

static void parse_opts(Opts *o, int stop_at_slash) {
    while (!is_op(';') && tok.kind != TK_EOF) {
        if (stop_at_slash && is_op('/')) break;
        if (tok.kind != TK_ID) syntax("an option");
        Opt x = {0};
        x.key = tok.text;
        next();
        if (accept_op('=')) {
            x.has_val = 1;
            if (!strcasecmp(x.key, "DATA") || !strcasecmp(x.key, "OUT")) x.ds = parse_dsref(!strcasecmp(x.key, "DATA"));
            else if (tok.kind == TK_NUM) {
                x.nval = tok.num;
                x.sval = xstrdup(tmp_printf("%g", tok.num));
                next();
            } else if (tok.kind == TK_STR || tok.kind == TK_ID) {
                x.sval = tok.text;
                next();
                if (tok.kind == TK_OP && tok.op == '.' && tok.start == pos - 1) { // lib.name for OUT= etc.
                    next();
                    if (tok.kind == TK_ID) {
                        x.sval = xstrdup(tmp_printf("%s.%s", x.sval, tok.text));
                        next();
                    }
                }
            } else syntax("an option value");
        }
        o->o = xrealloc(o->o, (o->n + 1) * sizeof(Opt));
        o->o[o->n++] = x;
    }
}

static Opt *opt_get(Opts *o, const char *key) {
    for (int i = 0; i < o->n; i++)
        if (!strcasecmp(o->o[i].key, key)) return &o->o[i];
    return 0;
}

static int opt_flag(Opts *o, const char *key) { return opt_get(o, key) != 0; }

static DsRef *opt_data(Opts *o) {
    Opt *d = opt_get(o, "DATA");
    return d && d->ds ? d->ds : default_input();
}

static DsRef *make_ref(const char *text) {
    DsRef *r = xmalloc(sizeof(DsRef));
    memset(r, 0, sizeof(*r));
    const char *dot = strchr(text, '.');
    if (dot) {
        r->lib = xstrndup(text, dot - text);
        r->name = xstrdup(dot + 1);
    } else {
        r->lib = "WORK";
        r->name = xstrdup(text);
    }
    return r;
}

// Reads statements of a procedure until RUN, QUIT or another step; handler
// gets each statement's keyword and must consume the statement.
typedef void (*StmtFn)(const char *kw, void *state);

static void proc_statements(StmtFn fn, void *state) {
    for (;;) {
        src_line = tok.line;
        if (tok.kind == TK_EOF || is_kw("DATA") || is_kw("PROC")) return;
        if (is_kw("RUN") || is_kw("QUIT")) {
            next();
            accept_op(';');
            return;
        }
        if (accept_op(';')) continue;
        if (is_op('*')) {
            raw_to_semi(pos);
            next();
            continue;
        }
        if (tok.kind == TK_MACRO) {
            extern void macro_statement(void);
            macro_statement();
            continue;
        }
        if (is_kw("TITLE") || is_kw("TITLE1") || is_kw("TITLE2") || is_kw("TITLE3") || is_kw("FOOTNOTE") ||
            is_kw("OPTIONS") || is_kw("LIBNAME") || is_kw("ODS") || is_kw("FILENAME")) {
            extern void global_statement(void);
            global_statement();
            continue;
        }
        if (tok.kind != TK_ID) syntax("a statement");
        char *kw = tok.text;
        next();
        fn(kw, state);
    }
}

// The variables named in a procedure's VAR (etc.) statement, resolved in d.
static int *resolve_vars(Dataset *d, char **names, int n, int *out_n) {
    int *cols = xmalloc((n + 1) * sizeof(int)), k = 0;
    for (int i = 0; i < n; i++) {
        int c = ds_find_var(d, names[i]);
        if (c < 0) fail("Variable %s not found", names[i]);
        cols[k++] = c;
    }
    *out_n = k;
    return cols;
}

static char **ds_var_list(Dataset *d, int *n) { // a VAR-style list against a data set
    Ctx *save = cx;
    Ctx *c = ctx_for_set(d);
    cx = c;
    char **names = var_list(n, 0);
    cx = save;
    ctx_free(c);
    return names;
}

static const char *cell_text(Dataset *d, int r, int c, const Fmt *override) {
    Val v = ds_row(d, r)[c];
    const Fmt *f = override && override->set ? override : &d->vars[c].fmt;
    char *s = apply_fmt(v, f);
    return s;
}

// The formats a procedure's FORMAT statement gives, by column.
typedef struct {
    Fmt *f;
    int n;
} FmtMap;

static void parse_proc_format(Dataset *d, FmtMap *fm) {
    if (!fm->f) {
        fm->n = d->nvars;
        fm->f = xmalloc((d->nvars + 1) * sizeof(Fmt));
        memset(fm->f, 0, (d->nvars + 1) * sizeof(Fmt));
    }
    while (tok.kind == TK_ID) {
        int n;
        char **names = ds_var_list(d, &n);
        Fmt f = {{0}, 0, 0, 0};
        try_format(&f);
        for (int i = 0; i < n; i++) {
            int c = ds_find_var(d, names[i]);
            if (c >= 0) fm->f[c] = f;
        }
    }
    expect_op(';');
}

static Fmt *fmt_of(FmtMap *fm, int c) { return fm->f && fm->f[c].set ? &fm->f[c] : 0; }

// Sorts row numbers by columns (stable).
static Dataset *sort_set;
static int *sort_cols, *sort_desc, sort_ncols;

static int row_cmp(int a, int b) {
    Val *ra = ds_row(sort_set, a), *rb = ds_row(sort_set, b);
    for (int k = 0; k < sort_ncols; k++) {
        int c = compare_vals(ra[sort_cols[k]], rb[sort_cols[k]]);
        if (c) return sort_desc && sort_desc[k] ? -c : c;
    }
    return 0;
}

static void merge_sort(int *a, int *tmp, int n) {
    if (n < 2) return;
    int h = n / 2;
    merge_sort(a, tmp, h);
    merge_sort(a + h, tmp, n - h);
    int i = 0, j = h, k = 0;
    while (i < h && j < n) tmp[k++] = row_cmp(a[j], a[i]) < 0 ? a[j++] : a[i++];
    while (i < h) tmp[k++] = a[i++];
    while (j < n) tmp[k++] = a[j++];
    memcpy(a, tmp, n * sizeof(int));
}

static int *sorted_rows(Dataset *d, int *cols, int *desc, int ncols) {
    int *rows = xmalloc((d->nobs + 1) * sizeof(int)), *tmp = xmalloc((d->nobs + 1) * sizeof(int));
    for (int i = 0; i < d->nobs; i++) rows[i] = i;
    sort_set = d;
    sort_cols = cols;
    sort_desc = desc;
    sort_ncols = ncols;
    merge_sort(rows, tmp, d->nobs);
    free(tmp);
    return rows;
}

typedef struct {
    char **names;
    int n, desc[64];
} ByList;

static void parse_by_list(ByList *b) {
    b->n = 0;
    while (tok.kind == TK_ID) {
        int d = accept_kw("DESCENDING");
        if (accept_kw("NOTSORTED")) continue;
        b->names = xrealloc(b->names, (b->n + 1) * sizeof(char *));
        b->desc[b->n] = d;
        b->names[b->n++] = expect_id("a BY variable");
        if (b->n >= 64) break;
    }
    expect_op(';');
}

// A WHERE statement inside a procedure: keeps only the matching rows.
static Dataset *apply_where(Dataset *d) {
    Ctx *save = cx;
    Ctx *c = ctx_for_set(d);
    cx = c;
    Expr *e = parse_expr();
    expect_op(';');
    Dataset *v = ds_new(d->lib, d->name);
    for (int i = 0; i < d->nvars; i++) {
        Var *nv = ds_add_var(v, d->vars[i].name, d->vars[i].type, d->vars[i].len);
        nv->fmt = d->vars[i].fmt;
        if (d->vars[i].label) nv->label = xstrdup(d->vars[i].label);
    }
    for (int r = 0; r < d->nobs; r++) {
        ctx_load_row(c, d, r);
        tmp_reset();
        if (truth(eval(e))) ds_add_row(v, ds_row(d, r));
    }
    cx = save;
    ctx_free(c);
    return v;
}

static const char *by_line(Dataset *d, int r, int *cols, int n, FmtMap *fm) {
    Buf b = {0};
    buf_add(&b, "", 0);
    for (int k = 0; k < n; k++) {
        const char *s = cell_text(d, r, cols[k], fm ? fmt_of(fm, cols[k]) : 0);
        while (*s == ' ') s++;
        buf_str(&b, tmp_printf("%s%s=%s", k ? " " : "", d->vars[cols[k]].name, s));
    }
    char *r2 = tmp_strndup(b.s, b.n);
    free(b.s);
    return r2;
}

static void print_by_banner(const char *text) {
    int n = strlen(text) + 2, fill = 60 - n;
    if (fill < 6) fill = 6;
    for (int i = 0; i < fill / 2; i++) putchar('-');
    printf(" %s ", text);
    for (int i = 0; i < fill - fill / 2; i++) putchar('-');
    printf("\n\n");
}

// Splits sorted rows into BY groups: calls back with each group's rows.
static int same_group(Dataset *d, int a, int b, int *cols, int n) {
    for (int k = 0; k < n; k++)
        if (compare_vals(ds_row(d, a)[cols[k]], ds_row(d, b)[cols[k]])) return 0;
    return 1;
}

static void check_sorted(Dataset *d, int *cols, int *desc, int n) {
    sort_set = d;
    sort_cols = cols;
    sort_desc = desc;
    sort_ncols = n;
    for (int r = 1; r < d->nobs; r++)
        if (row_cmp(r - 1, r) > 0) fail("Data set %s.%s is not sorted by the BY variables", d->lib, d->name);
}

// ---------------------------------------------------------------- PROC PRINT

typedef struct {
    Dataset *d;
    char **var;
    int nvar;
    char **sum;
    int nsum;
    ByList by;
    FmtMap fm;
    int labels_set;
} PrintState;

static void print_stmt(const char *kw, void *p) {
    PrintState *s = p;
    if (!strcasecmp(kw, "VAR")) {
        s->var = ds_var_list(s->d, &s->nvar);
        expect_op(';');
    } else if (!strcasecmp(kw, "SUM")) {
        s->sum = ds_var_list(s->d, &s->nsum);
        expect_op(';');
    } else if (!strcasecmp(kw, "BY")) parse_by_list(&s->by);
    else if (!strcasecmp(kw, "ID")) {
        int n;
        char **names = ds_var_list(s->d, &n);
        (void)names;
        expect_op(';');
    } else if (!strcasecmp(kw, "WHERE")) s->d = apply_where(s->d);
    else if (!strcasecmp(kw, "FORMAT")) parse_proc_format(s->d, &s->fm);
    else if (!strcasecmp(kw, "LABEL")) {
        while (tok.kind == TK_ID) {
            char *name = expect_id("a variable");
            expect_op('=');
            int c = ds_find_var(s->d, name);
            if (c >= 0 && tok.kind == TK_STR) s->d->vars[c].label = xstrdup(tok.text);
            next();
        }
        expect_op(';');
    } else {
        warn("PROC PRINT statement %s was ignored", kw);
        skip_statement();
    }
}

static void proc_print(Opts *o) {
    PrintState s = {0};
    DsRef *ref = opt_data(o);
    s.d = dsref_view(ref);
    Dataset *orig = s.d;
    // labels set inside PROC PRINT belong to this listing only: work on a copy
    if (s.d == dsref_set(ref)) {
        s.d = ds_new(orig->lib, orig->name);
        for (int i = 0; i < orig->nvars; i++) {
            Var *v = ds_add_var(s.d, orig->vars[i].name, orig->vars[i].type, orig->vars[i].len);
            v->fmt = orig->vars[i].fmt;
            if (orig->vars[i].label) v->label = xstrdup(orig->vars[i].label);
        }
        // share the rows: they are only read
        s.d->cells = orig->cells;
        s.d->nobs = orig->nobs;
        s.d->cap = -1;
    }
    proc_statements(print_stmt, &s);
    Dataset *d = s.d;
    int noobs = opt_flag(o, "NOOBS"), label = opt_flag(o, "LABEL") || opt_flag(o, "SPLIT");
    int obs_limit = 0;
    Opt *ob = opt_get(o, "OBS");
    if (ob && ob->has_val) obs_limit = (int)ob->nval;
    int ncols;
    int *cols;
    if (s.nvar) cols = resolve_vars(d, s.var, s.nvar, &ncols);
    else {
        ncols = d->nvars;
        cols = xmalloc((ncols + 1) * sizeof(int));
        for (int i = 0; i < ncols; i++) cols[i] = i;
    }
    int nby;
    int *bycols = resolve_vars(d, s.by.names, s.by.n, &nby);
    if (nby) check_sorted(d, bycols, s.by.desc, nby);
    // leave BY variables out of the columns
    int k = 0;
    for (int i = 0; i < ncols; i++) {
        int isby = 0;
        for (int j = 0; j < nby; j++) isby |= bycols[j] == cols[i];
        if (!isby) cols[k++] = cols[i];
    }
    ncols = k;
    int nsum;
    int *sumcols = resolve_vars(d, s.sum, s.nsum, &nsum);
    print_titles();
    int start = 0;
    while (start < d->nobs || (start == 0 && d->nobs == 0)) {
        int end = start + 1;
        if (nby)
            while (end < d->nobs && same_group(d, start, end, bycols, nby)) end++;
        else end = d->nobs;
        if (obs_limit && end > obs_limit) end = obs_limit;
        if (nby && d->nobs) print_by_banner(by_line(d, start, bycols, nby, &s.fm));
        Table *t = table_new(ncols + !noobs);
        if (!noobs) table_head(t, 0, "Obs", 1);
        for (int c = 0; c < ncols; c++) {
            Var *v = &d->vars[cols[c]];
            table_head(t, c + !noobs, label && v->label ? v->label : v->name, v->type == NUM);
        }
        double *sums = xmalloc((ncols + 1) * sizeof(double));
        for (int c = 0; c < ncols; c++) sums[c] = 0;
        for (int r = start; r < end; r++) {
            table_row(t);
            if (!noobs) table_set(t, 0, tmp_printf("%d", r + 1));
            for (int c = 0; c < ncols; c++) {
                table_set(t, c + !noobs, cell_text(d, r, cols[c], fmt_of(&s.fm, cols[c])));
                double x = ds_row(d, r)[cols[c]].n;
                if (d->vars[cols[c]].type == NUM && !IS_MISSING(x)) sums[c] += x;
            }
            tmp_reset();
        }
        if (nsum) {
            table_rule(t);
            table_row(t);
            for (int c = 0; c < ncols; c++) {
                int want = 0;
                for (int j = 0; j < nsum; j++) want |= sumcols[j] == cols[c];
                if (want) table_set(t, c + !noobs, apply_fmt(num_val(sums[c]), fmt_of(&s.fm, cols[c]) ? fmt_of(&s.fm, cols[c]) : &d->vars[cols[c]].fmt));
            }
        }
        free(sums);
        table_print(t, 0);
        putchar('\n');
        if (d->nobs == 0 || end >= d->nobs || (obs_limit && end >= obs_limit)) break;
        start = end;
    }
    print_footnotes();
    note("There were %d observations read from the data set %s.%s.", obs_limit && obs_limit < d->nobs ? obs_limit : d->nobs, d->lib, d->name);
    free(cols);
}

// ---------------------------------------------------------------- PROC SORT

typedef struct {
    ByList by;
    Dataset *d;
} SortState;

static void sort_stmt(const char *kw, void *p) {
    SortState *s = p;
    if (!strcasecmp(kw, "BY")) parse_by_list(&s->by);
    else if (!strcasecmp(kw, "WHERE")) s->d = apply_where(s->d);
    else {
        warn("PROC SORT statement %s was ignored", kw);
        skip_statement();
    }
}

static void proc_sort(Opts *o) {
    SortState s = {0};
    DsRef *ref = opt_data(o);
    s.d = dsref_view(ref);
    proc_statements(sort_stmt, &s);
    if (!s.by.n) fail("PROC SORT needs a BY statement");
    Dataset *d = s.d;
    int n;
    int *cols = resolve_vars(d, s.by.names, s.by.n, &n);
    int *rows = sorted_rows(d, cols, s.by.desc, n);
    Opt *out = opt_get(o, "OUT");
    DsRef *oref = out && out->ds ? out->ds : ref;
    Dataset *res = ds_new(oref->lib, oref->name);
    for (int i = 0; i < d->nvars; i++) {
        Var *v = ds_add_var(res, d->vars[i].name, d->vars[i].type, d->vars[i].len);
        v->fmt = d->vars[i].fmt;
        if (d->vars[i].label) v->label = xstrdup(d->vars[i].label);
    }
    int nodupkey = opt_flag(o, "NODUPKEY"), nodup = opt_flag(o, "NODUP") || opt_flag(o, "NODUPRECS");
    int dropped = 0;
    int *allcols = xmalloc((d->nvars + 1) * sizeof(int));
    for (int i = 0; i < d->nvars; i++) allcols[i] = i;
    for (int i = 0; i < d->nobs; i++) {
        if (i > 0 && nodupkey && same_group(d, rows[i - 1], rows[i], cols, n)) {
            dropped++;
            continue;
        }
        if (i > 0 && nodup && same_group(d, rows[i - 1], rows[i], allcols, d->nvars)) {
            dropped++;
            continue;
        }
        ds_add_row(res, ds_row(d, rows[i]));
    }
    Buf b = {0};
    buf_add(&b, "", 0);
    for (int k = 0; k < n; k++) {
        if (k) buf_char(&b, ' ');
        if (s.by.desc[k]) buf_str(&b, "DESCENDING ");
        buf_str(&b, d->vars[cols[k]].name);
    }
    res->sorted_by = b.s;
    if (dropped) note("%d observations with duplicate key values were deleted.", dropped);
    note("The data set %s.%s has %d observations and %d variables.", res->lib, res->name, res->nobs, res->nvars);
    store_set(res);
    free(rows);
    free(cols);
    free(allcols);
}

// ---------------------------------------------------------------- statistics

enum { ST_N, ST_NMISS, ST_MEAN, ST_STD, ST_MIN, ST_MAX, ST_SUM, ST_VAR, ST_RANGE, ST_MEDIAN, ST_Q1, ST_Q3,
       ST_STDERR, ST_CV, ST_USS, ST_CSS, ST_P10, ST_P90, ST_MODE, ST_COUNT };

static const char *stat_names[] = {"N",   "NMISS",  "MEAN", "STD", "MIN", "MAX", "SUM", "VAR", "RANGE", "MEDIAN",
                                   "Q1",  "Q3",     "STDERR", "CV", "USS", "CSS", "P10", "P90", "MODE"};
static const char *stat_heads[] = {"N",    "N Miss",  "Mean",    "Std Dev",   "Minimum", "Maximum", "Sum",
                                   "Variance", "Range", "Median", "Lower Quartile", "Upper Quartile",
                                   "Std Error", "Coeff of Variation", "Uncorrected SS", "Corrected SS",
                                   "10th Pctl", "90th Pctl", "Mode"};

static int find_stat(const char *name) {
    if (!strcasecmp(name, "STDDEV")) return ST_STD;
    if (!strcasecmp(name, "P50")) return ST_MEDIAN;
    if (!strcasecmp(name, "P25")) return ST_Q1;
    if (!strcasecmp(name, "P75")) return ST_Q3;
    for (int i = 0; i < ST_COUNT; i++)
        if (!strcasecmp(name, stat_names[i])) return i;
    return -1;
}

static double pctl(double *v, int n, double p) { // the default definition: average at an exact boundary
    if (!n) return MISSING;
    double np = n * p;
    int j = (int)floor(np);
    double g = np - j;
    if (g > 1e-9) return v[j < n ? j : n - 1];
    if (j == 0) return v[0];
    if (j >= n) return v[n - 1];
    return (v[j - 1] + v[j]) / 2;
}

static void compute_stats(double *vals, int n, int nmiss, double *out) {
    for (int i = 0; i < ST_COUNT; i++) out[i] = MISSING;
    out[ST_N] = n;
    out[ST_NMISS] = nmiss;
    if (!n) return;
    double s = 0, uss = 0, lo = vals[0], hi = vals[0];
    for (int i = 0; i < n; i++) {
        s += vals[i];
        uss += vals[i] * vals[i];
        if (vals[i] < lo) lo = vals[i];
        if (vals[i] > hi) hi = vals[i];
    }
    double m = s / n, css = 0;
    for (int i = 0; i < n; i++) css += (vals[i] - m) * (vals[i] - m);
    out[ST_MEAN] = m;
    out[ST_SUM] = s;
    out[ST_MIN] = lo;
    out[ST_MAX] = hi;
    out[ST_RANGE] = hi - lo;
    out[ST_USS] = uss;
    out[ST_CSS] = css;
    if (n > 1) {
        out[ST_VAR] = css / (n - 1);
        out[ST_STD] = sqrt(out[ST_VAR]);
        out[ST_STDERR] = out[ST_STD] / sqrt(n);
        if (m != 0) out[ST_CV] = 100 * out[ST_STD] / m;
    }
    double *v = xmalloc(n * sizeof(double));
    memcpy(v, vals, n * sizeof(double));
    qsort(v, n, sizeof(double), cmp_dbl);
    out[ST_MEDIAN] = pctl(v, n, 0.5);
    out[ST_Q1] = pctl(v, n, 0.25);
    out[ST_Q3] = pctl(v, n, 0.75);
    out[ST_P10] = pctl(v, n, 0.10);
    out[ST_P90] = pctl(v, n, 0.90);
    int best = 0, run = 1, bestrun = 0;
    for (int i = 1; i <= n; i++) {
        if (i < n && v[i] == v[i - 1]) run++;
        else {
            if (run > bestrun) bestrun = run, best = i - 1;
            run = 1;
        }
    }
    if (bestrun > 1 || n == 1) out[ST_MODE] = v[best];
    free(v);
}

static char *stat_text(int stat, double x, int maxdec) {
    if (IS_MISSING(x)) return tmp_strndup(".", 1);
    if (stat == ST_N || stat == ST_NMISS) return tmp_printf("%.0f", x);
    if (maxdec >= 0) return tmp_printf("%.*f", maxdec, x);
    // about seven significant digits, as the listing shows them
    double ax = fabs(x);
    int dec = ax >= 1e7 ? 0 : ax >= 1 ? 7 - (int)floor(log10(ax)) - 1 : 7;
    if (dec < 0) dec = 0;
    if (dec > 7) dec = 7;
    return tmp_printf("%.*f", dec, x);
}

// ---------------------------------------------------------------- PROC MEANS / SUMMARY

typedef struct {
    int stat;
    char **vars; // the analysis variables, or null for all
    int nvars;
    char **names; // output names
    int nnames;
} OutStat;

typedef struct {
    Dataset *d;
    char **var, **cls;
    int nvar, ncls;
    ByList by;
    DsRef *out;
    OutStat *os;
    int nos, autoname, has_out;
    int nway;
} MeansState;

static void means_stmt(const char *kw, void *p) {
    MeansState *s = p;
    if (!strcasecmp(kw, "VAR")) s->var = ds_var_list(s->d, &s->nvar), expect_op(';');
    else if (!strcasecmp(kw, "CLASS")) {
        s->cls = ds_var_list(s->d, &s->ncls);
        if (accept_op('/')) while (!is_op(';')) next();
        expect_op(';');
    } else if (!strcasecmp(kw, "BY")) parse_by_list(&s->by);
    else if (!strcasecmp(kw, "WHERE")) s->d = apply_where(s->d);
    else if (!strcasecmp(kw, "WEIGHT") || !strcasecmp(kw, "FREQ")) {
        warn("%s is not supported in PROC MEANS and was ignored", kw);
        skip_statement();
    } else if (!strcasecmp(kw, "OUTPUT")) {
        s->has_out = 1;
        while (!is_op(';') && tok.kind != TK_EOF) {
            if (accept_op('/')) {
                while (tok.kind == TK_ID) {
                    if (is_kw("AUTONAME")) s->autoname = 1;
                    next();
                }
                continue;
            }
            char *key = expect_id("OUT= or a statistic");
            if (!strcasecmp(key, "OUT")) {
                expect_op('=');
                s->out = parse_dsref(0);
                continue;
            }
            int stat = find_stat(key);
            if (stat < 0) fail("%s is not a statistic", key);
            OutStat os = {0};
            os.stat = stat;
            if (accept_op('(')) {
                Ctx *save = cx;
                Ctx *c = ctx_for_set(s->d);
                cx = c;
                os.vars = var_list(&os.nvars, 0);
                cx = save;
                expect_op(')');
            }
            if (accept_op('=')) {
                while (tok.kind == TK_ID && peek_char() != '=' && peek_char() != '(' && find_stat(tok.text) < 0 &&
                       !is_kw("OUT")) {
                    os.names = xrealloc(os.names, (os.nnames + 1) * sizeof(char *));
                    os.names[os.nnames++] = tok.text;
                    next();
                }
                // a name that is also a statistic: allowed when followed by more names
                while (tok.kind == TK_ID && peek_char() != '=' && peek_char() != '(' && !is_kw("OUT")) {
                    os.names = xrealloc(os.names, (os.nnames + 1) * sizeof(char *));
                    os.names[os.nnames++] = tok.text;
                    next();
                }
            }
            s->os = xrealloc(s->os, (s->nos + 1) * sizeof(OutStat));
            s->os[s->nos++] = os;
        }
        expect_op(';');
    } else {
        warn("PROC MEANS statement %s was ignored", kw);
        skip_statement();
    }
}

// rows of a group, gathered from sorted row numbers
typedef struct {
    int *rows, n;
} Group;

static void means_output_set(MeansState *s, Dataset *d, int *vcols, int nv, int *ccols, int nc, int *bycols, int nby) {
    DsRef *oref = s->out;
    Dataset *res = ds_new(oref->lib, oref->name);
    for (int k = 0; k < nby; k++) ds_add_var(res, d->vars[bycols[k]].name, d->vars[bycols[k]].type, d->vars[bycols[k]].len)->fmt = d->vars[bycols[k]].fmt;
    for (int k = 0; k < nc; k++) ds_add_var(res, d->vars[ccols[k]].name, d->vars[ccols[k]].type, d->vars[ccols[k]].len)->fmt = d->vars[ccols[k]].fmt;
    ds_add_var(res, "_TYPE_", NUM, 8);
    ds_add_var(res, "_FREQ_", NUM, 8);
    // output columns: (stat, analysis column)
    int ncol = 0, *col_stat = 0, *col_var = 0;
    int stat_rows = !s->nos; // no statistics named: one row per statistic with _STAT_
    if (stat_rows) {
        ds_add_var(res, "_STAT_", CHR, 8);
        for (int i = 0; i < nv; i++) {
            Var *v = ds_add_var(res, d->vars[vcols[i]].name, NUM, 8);
            v->fmt = d->vars[vcols[i]].fmt;
        }
    } else {
        for (int k = 0; k < s->nos; k++) {
            OutStat *os = &s->os[k];
            int *vc, nvc;
            if (os->nvars) vc = resolve_vars(d, os->vars, os->nvars, &nvc);
            else vc = vcols, nvc = nv;
            for (int i = 0; i < nvc; i++) {
                const char *name;
                if (i < os->nnames) name = os->names[i];
                else if (s->autoname || os->nnames) name = tmp_printf("%s_%s", d->vars[vc[i]].name, stat_names[os->stat]);
                else name = d->vars[vc[i]].name;
                if (ds_find_var(res, name) >= 0) continue;
                ds_add_var(res, name, NUM, 8);
                col_stat = xrealloc(col_stat, (ncol + 1) * sizeof(int));
                col_var = xrealloc(col_var, (ncol + 1) * sizeof(int));
                col_stat[ncol] = os->stat;
                col_var[ncol++] = vc[i];
            }
        }
    }
    int nway = nc;
    Val *row = xmalloc((res->nvars + 1) * sizeof(Val));
    double *vals = xmalloc((d->nobs + 1) * sizeof(double));
    double stats[ST_COUNT];
    // BY groups, then the class combinations by _TYPE_ (each bit a class variable)
    int *all = xmalloc((d->nobs + 1) * sizeof(int));
    int nall = 0;
    for (int r = 0; r < d->nobs; r++) all[nall++] = r;
    int bstart = 0;
    while (bstart < nall || (bstart == 0 && nall == 0)) {
        int bend = bstart + 1;
        while (bend < nall && nby && same_group(d, all[bstart], all[bend], bycols, nby)) bend++;
        if (!nby) bend = nall;
        int maxtype = (1 << nway) - 1;
        int nwayonly = s->nway;
        for (int type = nwayonly ? maxtype : 0; type <= maxtype; type++) {
            int gcols[64], gn = 0;
            for (int k = 0; k < nc; k++)
                if (type & (1 << (nc - 1 - k))) gcols[gn++] = ccols[k];
            // sort this BY group's rows by the class variables in the type
            Dataset tmpd = *d;
            int *rows = xmalloc((bend - bstart + 1) * sizeof(int)), *tmpr = xmalloc((bend - bstart + 1) * sizeof(int));
            for (int i = bstart; i < bend; i++) rows[i - bstart] = all[i];
            sort_set = &tmpd;
            sort_cols = gcols;
            sort_desc = 0;
            sort_ncols = gn;
            merge_sort(rows, tmpr, bend - bstart);
            int n = bend - bstart;
            for (int g = 0; g < n || (g == 0 && n == 0 && type == 0);) {
                int ge = g + 1;
                while (ge < n && same_group(d, rows[g], rows[ge], gcols, gn)) ge++;
                if (n == 0) ge = 0;
                int ref = n ? rows[g] : -1;
                int base = 0;
                for (int k = 0; k < nby; k++) row[base++] = ref >= 0 ? ds_row(d, ref)[bycols[k]] : num_val(MISSING);
                for (int k = 0; k < nc; k++) {
                    int in_type = type & (1 << (nc - 1 - k));
                    if (in_type && ref >= 0) row[base + k] = ds_row(d, ref)[ccols[k]];
                    else row[base + k] = d->vars[ccols[k]].type == CHR ? str_val("") : num_val(MISSING);
                }
                base += nc;
                row[base++] = num_val(type);
                row[base++] = num_val(ge - g);
                if (stat_rows) {
                    static const int which[] = {ST_N, ST_MIN, ST_MAX, ST_MEAN, ST_STD};
                    double all_stats[64][ST_COUNT];
                    for (int i = 0; i < nv && i < 64; i++) {
                        int cnt = 0, miss = 0;
                        for (int r = g; r < ge; r++) {
                            double x = ds_row(d, rows[r])[vcols[i]].n;
                            if (IS_MISSING(x)) miss++;
                            else vals[cnt++] = x;
                        }
                        compute_stats(vals, cnt, miss, all_stats[i]);
                    }
                    for (int w = 0; w < 5; w++) {
                        row[base] = str_val(stat_names[which[w]]);
                        for (int i = 0; i < nv && i < 64; i++) row[base + 1 + i] = num_val(all_stats[i][which[w]]);
                        ds_add_row(res, row);
                    }
                } else {
                    for (int c = 0; c < ncol; c++) {
                        int cnt = 0, miss = 0;
                        for (int r = g; r < ge; r++) {
                            double x = ds_row(d, rows[r])[col_var[c]].n;
                            if (IS_MISSING(x)) miss++;
                            else vals[cnt++] = x;
                        }
                        compute_stats(vals, cnt, miss, stats);
                        row[base + c] = num_val(stats[col_stat[c]]);
                    }
                    ds_add_row(res, row);
                }
                if (n == 0) break;
                g = ge;
            }
            free(rows);
            free(tmpr);
        }
        if (bend >= nall) break;
        bstart = bend;
    }
    note("The data set %s.%s has %d observations and %d variables.", res->lib, res->name, res->nobs, res->nvars);
    store_set(res);
    free(row);
    free(vals);
    free(all);
}

static void proc_means(Opts *o, int summary) {
    MeansState s = {0};
    s.d = dsref_view(opt_data(o));
    s.nway = opt_flag(o, "NWAY");
    proc_statements(means_stmt, &s);
    Dataset *d = s.d;
    int nc, nby;
    int *ccols = resolve_vars(d, s.cls, s.ncls, &nc);
    int *bycols = resolve_vars(d, s.by.names, s.by.n, &nby);
    int nv, *vcols;
    if (s.nvar) {
        vcols = resolve_vars(d, s.var, s.nvar, &nv);
        for (int i = 0; i < nv; i++)
            if (d->vars[vcols[i]].type != NUM) fail("Variable %s in list does not match type prescribed for this list", d->vars[vcols[i]].name);
    } else {
        vcols = xmalloc((d->nvars + 1) * sizeof(int));
        nv = 0;
        for (int i = 0; i < d->nvars; i++) {
            if (d->vars[i].type != NUM) continue;
            int skip = 0;
            for (int k = 0; k < nc; k++) skip |= ccols[k] == i;
            for (int k = 0; k < nby; k++) skip |= bycols[k] == i;
            if (!skip) vcols[nv++] = i;
        }
    }
    if (nby) check_sorted(d, bycols, s.by.desc, nby);
    // which statistics to print
    int stats[ST_COUNT], ns = 0;
    for (int i = 0; i < o->n; i++) {
        int k = find_stat(o->o[i].key);
        if (k >= 0 && !o->o[i].has_val) stats[ns++] = k;
    }
    if (!ns) {
        int def[] = {ST_N, ST_MEAN, ST_STD, ST_MIN, ST_MAX};
        for (int i = 0; i < 5; i++) stats[ns++] = def[i];
    }
    int maxdec = -1;
    Opt *md = opt_get(o, "MAXDEC");
    if (md) maxdec = (int)md->nval;
    int noprint = opt_flag(o, "NOPRINT") || summary;
    if (s.has_out && s.out) means_output_set(&s, d, vcols, nv, ccols, nc, bycols, nby);
    if (noprint && !(summary && opt_flag(o, "PRINT"))) return;
    proc_heading("MEANS");
    double *vals = xmalloc((d->nobs + 1) * sizeof(double));
    int bstart = 0;
    while (bstart < d->nobs || (bstart == 0 && d->nobs == 0)) {
        int bend = bstart + 1;
        while (bend < d->nobs && nby && same_group(d, bstart, bend, bycols, nby)) bend++;
        if (!nby) bend = d->nobs;
        if (nby && d->nobs) print_by_banner(by_line(d, bstart, bycols, nby, 0));
        int n = bend - bstart;
        int *rows = xmalloc((n + 1) * sizeof(int)), *tmpr = xmalloc((n + 1) * sizeof(int));
        for (int i = 0; i < n; i++) rows[i] = bstart + i;
        sort_set = d;
        sort_cols = ccols;
        sort_desc = 0;
        sort_ncols = nc;
        merge_sort(rows, tmpr, n);
        Table *t = table_new(nc + (nc ? 1 : 0) + (nv > 1 || nc ? 1 : 0) + ns);
        int c0 = 0;
        for (int k = 0; k < nc; k++) table_head(t, c0++, d->vars[ccols[k]].name, d->vars[ccols[k]].type == NUM);
        if (nc) table_head(t, c0++, "N Obs", 1);
        int show_var = nv > 1 || nc;
        if (show_var) table_head(t, c0++, "Variable", 0);
        for (int k = 0; k < ns; k++) table_head(t, c0 + k, stat_heads[stats[k]], 1);
        if (!show_var && nv == 1) printf("Analysis Variable : %s%s%s\n\n", d->vars[vcols[0]].name, d->vars[vcols[0]].label ? " " : "", d->vars[vcols[0]].label ? d->vars[vcols[0]].label : "");
        for (int g = 0; g < n;) {
            int ge = g + 1;
            while (ge < n && same_group(d, rows[g], rows[ge], ccols, nc)) ge++;
            for (int i = 0; i < nv; i++) {
                table_row(t);
                int c = 0;
                for (int k = 0; k < nc; k++, c++)
                    if (i == 0) table_set(t, c, cell_text(d, rows[g], ccols[k], 0));
                if (nc) {
                    if (i == 0) table_set(t, c, tmp_printf("%d", ge - g));
                    c++;
                }
                if (show_var) table_set(t, c++, d->vars[vcols[i]].name);
                int cnt = 0, miss = 0;
                for (int r = g; r < ge; r++) {
                    double x = ds_row(d, rows[r])[vcols[i]].n;
                    if (IS_MISSING(x)) miss++;
                    else vals[cnt++] = x;
                }
                double out[ST_COUNT];
                compute_stats(vals, cnt, miss, out);
                for (int k = 0; k < ns; k++) table_set(t, c + k, stat_text(stats[k], out[stats[k]], maxdec));
                tmp_reset();
            }
            g = ge;
        }
        table_print(t, 1);
        putchar('\n');
        free(rows);
        free(tmpr);
        if (bend >= d->nobs) break;
        bstart = bend;
    }
    free(vals);
    print_footnotes();
}

// ---------------------------------------------------------------- PROC FREQ

typedef struct {
    char **vars;
    int n;
} TableReq;

typedef struct {
    Dataset *d;
    TableReq *req;
    int nreq;
    int nocum, nopercent, norow, nocol, missing, list, chisq;
    char *weight;
    DsRef *out;
    ByList by;
} FreqState;

static void freq_stmt(const char *kw, void *p) {
    FreqState *s = p;
    if (!strcasecmp(kw, "TABLES") || !strcasecmp(kw, "TABLE")) {
        Ctx *save = cx;
        Ctx *c = ctx_for_set(s->d);
        cx = c;
        while (tok.kind == TK_ID || is_op('(')) {
            // a, a*b, (a b)*c
            char **left = 0;
            int nl = 0;
            if (accept_op('(')) {
                left = var_list(&nl, 0);
                expect_op(')');
            } else {
                left = xmalloc(sizeof(char *));
                left[0] = expect_id("a variable");
                nl = 1;
            }
            TableReq cur[64];
            int nc = 0;
            for (int i = 0; i < nl && nc < 64; i++) {
                cur[nc].vars = xmalloc(8 * sizeof(char *));
                cur[nc].vars[0] = left[i];
                cur[nc++].n = 1;
            }
            while (accept_op('*')) {
                char **right;
                int nr;
                if (accept_op('(')) {
                    right = var_list(&nr, 0);
                    expect_op(')');
                } else {
                    right = xmalloc(sizeof(char *));
                    right[0] = expect_id("a variable");
                    nr = 1;
                }
                TableReq next_req[64];
                int nn = 0;
                for (int i = 0; i < nc; i++)
                    for (int j = 0; j < nr && nn < 64; j++) {
                        next_req[nn].vars = xmalloc(8 * sizeof(char *));
                        memcpy(next_req[nn].vars, cur[i].vars, cur[i].n * sizeof(char *));
                        next_req[nn].n = cur[i].n;
                        if (next_req[nn].n < 8) next_req[nn].vars[next_req[nn].n++] = right[j];
                        nn++;
                    }
                memcpy(cur, next_req, nn * sizeof(TableReq));
                nc = nn;
            }
            for (int i = 0; i < nc; i++) {
                s->req = xrealloc(s->req, (s->nreq + 1) * sizeof(TableReq));
                s->req[s->nreq++] = cur[i];
            }
        }
        cx = save;
        ctx_free(c);
        if (accept_op('/')) {
            while (tok.kind == TK_ID) {
                if (is_kw("NOCUM")) s->nocum = 1;
                else if (is_kw("NOPERCENT")) s->nopercent = 1;
                else if (is_kw("NOROW")) s->norow = 1;
                else if (is_kw("NOCOL")) s->nocol = 1;
                else if (is_kw("MISSING")) s->missing = 1;
                else if (is_kw("LIST")) s->list = 1;
                else if (is_kw("CHISQ")) s->chisq = 1;
                else if (is_kw("NOFREQ")) {
                } else if (is_kw("OUT")) {
                    next();
                    expect_op('=');
                    s->out = parse_dsref(0);
                    continue;
                }
                next();
            }
        }
        expect_op(';');
    } else if (!strcasecmp(kw, "WEIGHT")) {
        s->weight = expect_id("a variable");
        expect_op(';');
    } else if (!strcasecmp(kw, "WHERE")) s->d = apply_where(s->d);
    else if (!strcasecmp(kw, "BY")) parse_by_list(&s->by);
    else {
        warn("PROC FREQ statement %s was ignored", kw);
        skip_statement();
    }
}

// The distinct values of some columns, in sorted order, with counts.
typedef struct {
    int *rep; // a row holding the value
    double *count;
    int n;
} Levels;

static int row_is_missing(Dataset *d, int r, int *cols, int n) {
    for (int k = 0; k < n; k++) {
        Val v = ds_row(d, r)[cols[k]];
        if (v.s ? !*v.s : IS_MISSING(v.n)) return 1;
    }
    return 0;
}

static Levels levels_of(Dataset *d, int *rows, int n, int *cols, int ncols, int wcol, int keep_missing) {
    Levels L = {0};
    int *r2 = xmalloc((n + 1) * sizeof(int)), *tmp = xmalloc((n + 1) * sizeof(int));
    memcpy(r2, rows, n * sizeof(int));
    sort_set = d;
    sort_cols = cols;
    sort_desc = 0;
    sort_ncols = ncols;
    merge_sort(r2, tmp, n);
    L.rep = xmalloc((n + 1) * sizeof(int));
    L.count = xmalloc((n + 1) * sizeof(double));
    for (int i = 0; i < n; i++) {
        if (!keep_missing && row_is_missing(d, r2[i], cols, ncols)) continue;
        double w = wcol >= 0 ? ds_row(d, r2[i])[wcol].n : 1;
        if (IS_MISSING(w)) w = 0;
        if (L.n && same_group(d, L.rep[L.n - 1], r2[i], cols, ncols)) L.count[L.n - 1] += w;
        else {
            L.rep[L.n] = r2[i];
            L.count[L.n++] = w;
        }
    }
    free(r2);
    free(tmp);
    return L;
}

static double chi2_sf(double x, double k); // upper tail of the chi-square distribution

static void freq_one_way(FreqState *s, Dataset *d, int *rows, int n, int col, int wcol) {
    Levels L = levels_of(d, rows, n, &col, 1, wcol, s->missing);
    double total = 0;
    int nmiss = 0;
    for (int i = 0; i < L.n; i++) total += L.count[i];
    if (!s->missing)
        for (int i = 0; i < n; i++)
            if (row_is_missing(d, rows[i], &col, 1)) nmiss++;
    Var *v = &d->vars[col];
    if (v->label) printf("%s\n\n", v->label);
    Table *t = table_new(2 + (s->nopercent ? 0 : 1) + (s->nocum ? 0 : s->nopercent ? 1 : 2));
    table_head(t, 0, v->name, 0);
    table_head(t, 1, "Frequency", 1);
    int c = 2;
    if (!s->nopercent) table_head(t, c++, "Percent", 1);
    if (!s->nocum) {
        table_head(t, c++, "Cumulative Frequency", 1);
        if (!s->nopercent) table_head(t, c++, "Cumulative Percent", 1);
    }
    double cum = 0;
    for (int i = 0; i < L.n; i++) {
        cum += L.count[i];
        table_row(t);
        table_set(t, 0, cell_text(d, L.rep[i], col, 0));
        table_set(t, 1, fmt_best(L.count[i], 12));
        c = 2;
        if (!s->nopercent) table_set(t, c++, tmp_printf("%.2f", 100 * L.count[i] / total));
        if (!s->nocum) {
            table_set(t, c++, fmt_best(cum, 12));
            if (!s->nopercent) table_set(t, c++, tmp_printf("%.2f", 100 * cum / total));
        }
        tmp_reset();
    }
    table_print(t, 1);
    if (nmiss) printf("\nFrequency Missing = %d\n", nmiss);
    putchar('\n');
    if (s->out) {
        Dataset *res = ds_new(s->out->lib, s->out->name);
        ds_add_var(res, v->name, v->type, v->len)->fmt = v->fmt;
        ds_add_var(res, "COUNT", NUM, 8);
        ds_add_var(res, "PERCENT", NUM, 8);
        Val row[3];
        for (int i = 0; i < L.n; i++) {
            row[0] = ds_row(d, L.rep[i])[col];
            row[1] = num_val(L.count[i]);
            row[2] = num_val(100 * L.count[i] / total);
            ds_add_row(res, row);
        }
        store_set(res);
    }
    free(L.rep);
    free(L.count);
}

static void freq_n_way(FreqState *s, Dataset *d, int *rows, int n, int *cols, int ncols, int wcol) {
    if (s->list || ncols > 2) { // one line per combination
        Levels L = levels_of(d, rows, n, cols, ncols, wcol, s->missing);
        double total = 0;
        for (int i = 0; i < L.n; i++) total += L.count[i];
        Table *t = table_new(ncols + 1 + (s->nopercent ? 0 : 1) + (s->nocum ? 0 : s->nopercent ? 1 : 2));
        for (int k = 0; k < ncols; k++) table_head(t, k, d->vars[cols[k]].name, 0);
        int c = ncols;
        table_head(t, c++, "Frequency", 1);
        if (!s->nopercent) table_head(t, c++, "Percent", 1);
        if (!s->nocum) {
            table_head(t, c++, "Cumulative Frequency", 1);
            if (!s->nopercent) table_head(t, c++, "Cumulative Percent", 1);
        }
        double cum = 0;
        for (int i = 0; i < L.n; i++) {
            cum += L.count[i];
            table_row(t);
            for (int k = 0; k < ncols; k++) table_set(t, k, cell_text(d, L.rep[i], cols[k], 0));
            c = ncols;
            table_set(t, c++, fmt_best(L.count[i], 12));
            if (!s->nopercent) table_set(t, c++, tmp_printf("%.2f", 100 * L.count[i] / total));
            if (!s->nocum) {
                table_set(t, c++, fmt_best(cum, 12));
                if (!s->nopercent) table_set(t, c++, tmp_printf("%.2f", 100 * cum / total));
            }
            tmp_reset();
        }
        table_print(t, 1);
        putchar('\n');
        return;
    }
    // a two-way table: rows are the first variable's values, columns the second's
    Levels R = levels_of(d, rows, n, &cols[0], 1, -1, s->missing);
    Levels C = levels_of(d, rows, n, &cols[1], 1, -1, s->missing);
    double *cell = xmalloc((R.n * C.n + 1) * sizeof(double)), total = 0;
    memset(cell, 0, (R.n * C.n + 1) * sizeof(double));
    double *rt = xmalloc((R.n + 1) * sizeof(double)), *ct = xmalloc((C.n + 1) * sizeof(double));
    memset(rt, 0, (R.n + 1) * sizeof(double));
    memset(ct, 0, (C.n + 1) * sizeof(double));
    int nmiss = 0;
    for (int i = 0; i < n; i++) {
        int r = rows[i];
        if (!s->missing && row_is_missing(d, r, cols, 2)) {
            nmiss++;
            continue;
        }
        int ri = -1, ci = -1;
        for (int k = 0; k < R.n; k++)
            if (!compare_vals(ds_row(d, r)[cols[0]], ds_row(d, R.rep[k])[cols[0]])) ri = k;
        for (int k = 0; k < C.n; k++)
            if (!compare_vals(ds_row(d, r)[cols[1]], ds_row(d, C.rep[k])[cols[1]])) ci = k;
        if (ri < 0 || ci < 0) continue;
        double w = wcol >= 0 ? ds_row(d, r)[wcol].n : 1;
        if (IS_MISSING(w)) w = 0;
        cell[ri * C.n + ci] += w;
        rt[ri] += w;
        ct[ci] += w;
        total += w;
    }
    Var *rv = &d->vars[cols[0]], *cv = &d->vars[cols[1]];
    printf("Table of %s by %s\n\n", rv->name, cv->name);
    // cell width
    int w = 8;
    int lw = strlen(rv->name);
    if (lw < 10) lw = 10;
    for (int k = 0; k < R.n; k++) {
        int l = strlen(cell_text(d, R.rep[k], cols[0], 0));
        if (l > lw) lw = l;
    }
    for (int k = 0; k < C.n; k++) {
        const char *t = cell_text(d, C.rep[k], cols[1], 0);
        while (*t == ' ') t++;
        if ((int)strlen(t) > w) w = strlen(t);
    }
    if (total >= 1e7) w = 12;
    const char *labels[4];
    int nl = 0;
    labels[nl++] = "Frequency";
    if (!s->nopercent) labels[nl++] = "Percent";
    if (!s->norow) labels[nl++] = "Row Pct";
    if (!s->nocol) labels[nl++] = "Col Pct";
    for (int i = 0; i < nl; i++) {
        if ((int)strlen(labels[i]) > lw) lw = strlen(labels[i]);
    }
    printf("%-*s %s\n\n", lw, rv->name, cv->name);
    for (int i = 0; i < nl; i++) {
        printf("%-*s|", lw, labels[i]);
        if (i == nl - 1) {
            for (int k = 0; k < C.n; k++) {
                const char *t = cell_text(d, C.rep[k], cols[1], 0);
                while (*t == ' ') t++;
                printf("%*s|", w, t);
            }
            printf("%*s", w, "Total");
        }
        putchar('\n');
    }
#define RULE()                                                                                                         \
    do {                                                                                                               \
        for (int q = 0; q < lw; q++) putchar('-');                                                                     \
        putchar('+');                                                                                                  \
        for (int k = 0; k < C.n; k++) {                                                                                \
            for (int q = 0; q < w; q++) putchar('-');                                                                  \
            putchar('+');                                                                                              \
        }                                                                                                              \
        putchar('\n');                                                                                                 \
    } while (0)
    RULE();
    for (int ri = 0; ri < R.n; ri++) {
        for (int line = 0; line < nl; line++) {
            const char *lab = line == 0 ? cell_text(d, R.rep[ri], cols[0], 0) : "";
            while (*lab == ' ') lab++;
            printf("%-*s|", lw, lab);
            for (int ci = 0; ci < C.n; ci++) {
                double x = cell[ri * C.n + ci];
                const char *txt;
                if (!strcmp(labels[line], "Frequency")) txt = fmt_best(x, w);
                else if (!strcmp(labels[line], "Percent")) txt = tmp_printf("%.2f", 100 * x / total);
                else if (!strcmp(labels[line], "Row Pct")) txt = rt[ri] ? tmp_printf("%.2f", 100 * x / rt[ri]) : ".";
                else txt = ct[ci] ? tmp_printf("%.2f", 100 * x / ct[ci]) : ".";
                printf("%*s|", w, txt);
            }
            if (line == 0) printf("%*s", w, fmt_best(rt[ri], w));
            else if (line == 1 && !s->nopercent) printf("%*.2f", w, 100 * rt[ri] / total);
            putchar('\n');
            tmp_reset();
        }
        RULE();
    }
    printf("%-*s ", lw, "Total");
    for (int ci = 0; ci < C.n; ci++) printf("%*s ", w, fmt_best(ct[ci], w));
    printf("%*s\n", w, fmt_best(total, w));
    if (!s->nopercent) {
        printf("%-*s ", lw, "");
        for (int ci = 0; ci < C.n; ci++) printf("%*.2f ", w, 100 * ct[ci] / total);
        printf("%*.2f\n", w, 100.0);
    }
#undef RULE
    if (nmiss) printf("\nFrequency Missing = %d\n", nmiss);
    putchar('\n');
    if (s->chisq && R.n > 1 && C.n > 1) {
        double chi = 0;
        for (int ri = 0; ri < R.n; ri++)
            for (int ci = 0; ci < C.n; ci++) {
                double e = rt[ri] * ct[ci] / total;
                if (e > 0) chi += (cell[ri * C.n + ci] - e) * (cell[ri * C.n + ci] - e) / e;
            }
        int df = (R.n - 1) * (C.n - 1);
        printf("Statistics for Table of %s by %s\n\n", rv->name, cv->name);
        printf("Statistic      DF       Value      Prob\n");
        printf("------------------------------------------\n");
        printf("Chi-Square  %5d  %10.4f  %8.4f\n\n", df, chi, chi2_sf(chi, df));
    }
    free(cell);
    free(rt);
    free(ct);
}

static void proc_freq(Opts *o) {
    FreqState s = {0};
    s.d = dsref_view(opt_data(o));
    proc_statements(freq_stmt, &s);
    Dataset *d = s.d;
    if (opt_flag(o, "NOPRINT") && !s.out) return;
    int wcol = -1;
    if (s.weight) {
        wcol = ds_find_var(d, s.weight);
        if (wcol < 0) fail("Variable %s not found", s.weight);
    }
    if (!s.nreq) { // every variable, one way
        for (int i = 0; i < d->nvars; i++) {
            s.req = xrealloc(s.req, (s.nreq + 1) * sizeof(TableReq));
            s.req[s.nreq].vars = xmalloc(sizeof(char *));
            s.req[s.nreq].vars[0] = d->vars[i].name;
            s.req[s.nreq++].n = 1;
        }
    }
    int nby;
    int *bycols = resolve_vars(d, s.by.names, s.by.n, &nby);
    if (nby) check_sorted(d, bycols, s.by.desc, nby);
    proc_heading("FREQ");
    int bstart = 0;
    while (bstart < d->nobs || (bstart == 0 && d->nobs == 0)) {
        int bend = bstart + 1;
        while (bend < d->nobs && nby && same_group(d, bstart, bend, bycols, nby)) bend++;
        if (!nby) bend = d->nobs;
        if (nby && d->nobs) print_by_banner(by_line(d, bstart, bycols, nby, 0));
        int n = bend - bstart;
        int *rows = xmalloc((n + 1) * sizeof(int));
        for (int i = 0; i < n; i++) rows[i] = bstart + i;
        for (int q = 0; q < s.nreq; q++) {
            int nc;
            int *cols = resolve_vars(d, s.req[q].vars, s.req[q].n, &nc);
            if (nc == 1) freq_one_way(&s, d, rows, n, cols[0], wcol);
            else freq_n_way(&s, d, rows, n, cols, nc, wcol);
            free(cols);
        }
        free(rows);
        if (bend >= d->nobs) break;
        bstart = bend;
    }
    print_footnotes();
}

// the regularized upper incomplete gamma function, for chi-square p-values
static double lgamma_approx(double x) { // Lanczos
    static const double g[] = {676.5203681218851,   -1259.1392167224028,  771.32342877765313,
                               -176.61502916214059, 12.507343278686905,   -0.13857109526572012,
                               9.9843695780195716e-6, 1.5056327351493116e-7};
    if (x < 0.5) return log(M_PI / fabs(sin(M_PI * x))) - lgamma_approx(1 - x);
    x -= 1;
    double a = 0.99999999999980993, t = x + 7.5;
    for (int i = 0; i < 8; i++) a += g[i] / (x + i + 1);
    return 0.5 * log(2 * M_PI) + (x + 0.5) * log(t) - t + log(a);
}

static double gamma_q(double a, double x) {
    if (x <= 0) return 1;
    if (x < a + 1) { // series for P
        double sum = 1 / a, term = sum;
        for (int n = 1; n < 500; n++) {
            term *= x / (a + n);
            sum += term;
            if (fabs(term) < fabs(sum) * 1e-15) break;
        }
        return 1 - sum * exp(-x + a * log(x) - lgamma_approx(a));
    }
    double b = x + 1 - a, c = 1e300, dd = 1 / b, h = dd; // continued fraction for Q
    for (int i = 1; i < 500; i++) {
        double an = -i * (i - a);
        b += 2;
        dd = an * dd + b;
        if (fabs(dd) < 1e-300) dd = 1e-300;
        c = b + an / c;
        if (fabs(c) < 1e-300) c = 1e-300;
        dd = 1 / dd;
        double del = dd * c;
        h *= del;
        if (fabs(del - 1) < 1e-15) break;
    }
    return exp(-x + a * log(x) - lgamma_approx(a)) * h;
}

static double chi2_sf(double x, double k) { return gamma_q(k / 2, x / 2); }

// ---------------------------------------------------------------- PROC CONTENTS and DATASETS

static void skip_stmt_fn(const char *kw, void *p) {
    (void)p;
    warn("statement %s was ignored", kw);
    skip_statement();
}

static void contents_of(Dataset *d, int varnum) {
    printf("Data Set Name   %s.%s\n", d->lib, d->name);
    printf("Observations    %d\n", d->nobs);
    printf("Variables       %d\n", d->nvars);
    if (d->sorted_by) printf("Sorted by       %s\n", d->sorted_by);
    printf("\n%s\n\n", varnum ? "Variables in Creation Order" : "Alphabetic List of Variables and Attributes");
    int *order = xmalloc((d->nvars + 1) * sizeof(int));
    for (int i = 0; i < d->nvars; i++) order[i] = i;
    if (!varnum)
        for (int i = 1; i < d->nvars; i++) // insertion sort by name
            for (int j = i; j > 0 && strcasecmp(d->vars[order[j - 1]].name, d->vars[order[j]].name) > 0; j--) {
                int t = order[j];
                order[j] = order[j - 1];
                order[j - 1] = t;
            }
    int any_fmt = 0, any_label = 0;
    for (int i = 0; i < d->nvars; i++) {
        any_fmt |= d->vars[i].fmt.set;
        any_label |= d->vars[i].label != 0;
    }
    Table *t = table_new(4 + any_fmt + any_label);
    table_head(t, 0, "#", 1);
    table_head(t, 1, "Variable", 0);
    table_head(t, 2, "Type", 0);
    table_head(t, 3, "Len", 1);
    if (any_fmt) table_head(t, 4, "Format", 0);
    if (any_label) table_head(t, 4 + any_fmt, "Label", 0);
    for (int k = 0; k < d->nvars; k++) {
        Var *v = &d->vars[order[k]];
        table_row(t);
        table_set(t, 0, tmp_printf("%d", order[k] + 1));
        table_set(t, 1, v->name);
        table_set(t, 2, v->type == CHR ? "Char" : "Num");
        table_set(t, 3, tmp_printf("%d", v->len));
        if (any_fmt) table_set(t, 4, fmt_text(&v->fmt));
        if (any_label && v->label) table_set(t, 4 + any_fmt, v->label);
        tmp_reset();
    }
    table_print(t, 0);
    putchar('\n');
    free(order);
}

static void list_members(const char *lib) {
    Table *t = table_new(4);
    table_head(t, 0, "#", 1);
    table_head(t, 1, "Name", 0);
    table_head(t, 2, "Obs", 1);
    table_head(t, 3, "Vars", 1);
    int k = 0;
    // members saved in the library's directory that are not loaded yet
    const char *dir = lib_path(lib);
    if (dir) {
        // exs and Linux both have opendir; keep it simple and portable
        extern void load_library_members(const char *lib, const char *dir);
        load_library_members(lib, dir);
    }
    for (int i = 0; i < nsets; i++) {
        if (strcasecmp(sets[i]->lib, lib)) continue;
        table_row(t);
        table_set(t, 0, tmp_printf("%d", ++k));
        table_set(t, 1, sets[i]->name);
        table_set(t, 2, tmp_printf("%d", sets[i]->nobs));
        table_set(t, 3, tmp_printf("%d", sets[i]->nvars));
    }
    printf("Directory: library %s%s%s\n\n", lib, dir ? " in " : "", dir ? dir : "");
    table_print(t, 0);
    putchar('\n');
}

static void proc_contents(Opts *o) {
    Opt *data = opt_get(o, "DATA");
    proc_statements(skip_stmt_fn, 0);
    proc_heading("CONTENTS");
    if (data && data->ds == 0 && data->sval) { // DATA=lib._ALL_ is parsed as a reference below
    }
    if (data && data->ds && !strcasecmp(data->ds->name, "_ALL_")) {
        list_members(data->ds->lib);
        return;
    }
    contents_of(dsref_view(opt_data(o)), opt_flag(o, "VARNUM"));
}

typedef struct {
    char *lib;
    int nolist;
} DatasetsState;

static void datasets_stmt(const char *kw, void *p) {
    DatasetsState *s = p;
    if (!strcasecmp(kw, "DELETE")) {
        while (tok.kind == TK_ID) {
            char *name = expect_id("a data set");
            drop_set(s->lib, name);
            note("Deleting %s.%s.", s->lib, name);
        }
        expect_op(';');
    } else if (!strcasecmp(kw, "KILL")) {
        for (int i = nsets - 1; i >= 0; i--)
            if (!strcasecmp(sets[i]->lib, s->lib)) drop_set(s->lib, sets[i]->name);
        skip_statement();
    } else if (!strcasecmp(kw, "CHANGE")) {
        while (tok.kind == TK_ID) {
            char *from = expect_id("a data set");
            expect_op('=');
            char *to = expect_id("a new name");
            Dataset *d = find_set(s->lib, from);
            if (!d) fail("%s.%s does not exist", s->lib, from);
            Dataset *copy = ds_new(s->lib, to);
            for (int i = 0; i < d->nvars; i++) {
                Var *v = ds_add_var(copy, d->vars[i].name, d->vars[i].type, d->vars[i].len);
                v->fmt = d->vars[i].fmt;
            }
            for (int r = 0; r < d->nobs; r++) ds_add_row(copy, ds_row(d, r));
            drop_set(s->lib, from);
            store_set(copy);
        }
        expect_op(';');
    } else skip_stmt_fn(kw, p);
}

static void proc_datasets(Opts *o) {
    DatasetsState s = {0};
    Opt *lib = opt_get(o, "LIB");
    if (!lib) lib = opt_get(o, "LIBRARY");
    s.lib = lib && lib->sval ? upper_dup(lib->sval) : "WORK";
    s.nolist = opt_flag(o, "NOLIST");
    if (!s.nolist) list_members(s.lib);
    proc_statements(datasets_stmt, &s);
}

// ---------------------------------------------------------------- PROC IMPORT and EXPORT

static char **split_csv(const char *line, char dlm, int *n) {
    char **f = 0;
    int k = 0;
    const char *p = line;
    for (;;) {
        Buf b = {0};
        buf_add(&b, "", 0);
        while (*p == ' ' && dlm != ' ') p++;
        if (*p == '"') {
            p++;
            while (*p) {
                if (*p == '"' && p[1] == '"') buf_char(&b, '"'), p += 2;
                else if (*p == '"') {
                    p++;
                    break;
                } else buf_char(&b, *p++);
            }
            while (*p && *p != dlm) p++;
        } else
            while (*p && *p != dlm) buf_char(&b, *p++);
        f = xrealloc(f, (k + 1) * sizeof(char *));
        // trim trailing blanks
        while (b.n && b.s[b.n - 1] == ' ') b.s[--b.n] = 0;
        f[k++] = b.s;
        if (*p != dlm) break;
        p++;
    }
    *n = k;
    return f;
}

static int looks_numeric(const char *s, double *v) {
    while (*s == ' ') s++;
    if (!*s) return 1; // empty: missing
    char *end;
    *v = strtod(s, &end);
    while (*end == ' ') end++;
    return end != s && !*end;
}

static void proc_import(Opts *o) {
    proc_statements(skip_stmt_fn, 0);
    Opt *file = opt_get(o, "DATAFILE");
    if (!file) file = opt_get(o, "FILE");
    Opt *out = opt_get(o, "OUT");
    if (!file || !file->sval) fail("PROC IMPORT needs DATAFILE=");
    if (!out || !out->ds) fail("PROC IMPORT needs OUT=");
    Opt *dbms = opt_get(o, "DBMS");
    char dlm = ',';
    if (dbms && dbms->sval && !strcasecmp(dbms->sval, "TAB")) dlm = '\t';
    Opt *dl = opt_get(o, "DELIMITER");
    if (dl && dl->sval && dl->sval[0]) dlm = dl->sval[0];
    if (find_set(out->ds->lib, out->ds->name) && !opt_flag(o, "REPLACE")) {
        note("Import cancelled. Output data set %s.%s already exists. Specify REPLACE to overwrite it.", out->ds->lib, out->ds->name);
        return;
    }
    FILE *f = fopen(file->sval, "r");
    if (!f) fail("Physical file does not exist: %s", file->sval);
    char *line = 0;
    size_t cap = 0;
    ssize_t len;
    char ***rows = 0;
    int *rown = 0, nrows = 0, ncols = 0;
    while ((len = getline(&line, &cap, f)) >= 0) {
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = 0;
        if (!len) continue;
        rows = xrealloc(rows, (nrows + 1) * sizeof(char **));
        rown = xrealloc(rown, (nrows + 1) * sizeof(int));
        rows[nrows] = split_csv(line, dlm, &rown[nrows]);
        if (rown[nrows] > ncols) ncols = rown[nrows];
        nrows++;
    }
    free(line);
    fclose(f);
    int header = 1;
    Opt *gn = opt_get(o, "GETNAMES");
    if (gn && gn->sval && !strcasecmp(gn->sval, "NO")) header = 0;
    Dataset *d = ds_new(out->ds->lib, out->ds->name);
    for (int c = 0; c < ncols; c++) {
        char name[64];
        if (header && c < rown[0] && rows[0][c][0]) {
            int k = 0;
            for (const char *p = rows[0][c]; *p && k < 32; p++) name[k++] = ident_char((unsigned char)*p) ? *p : '_';
            name[k] = 0;
            if (isdigit((unsigned char)name[0])) memmove(name + 1, name, k + 1), name[0] = '_';
        } else snprintf(name, sizeof(name), "VAR%d", c + 1);
        int numeric = 1, maxlen = 1;
        for (int r = header; r < nrows; r++) {
            double v;
            const char *s = c < rown[r] ? rows[r][c] : "";
            if (!looks_numeric(s, &v)) numeric = 0;
            if ((int)strlen(s) > maxlen) maxlen = strlen(s);
        }
        ds_add_var(d, name, numeric ? NUM : CHR, numeric ? 8 : maxlen);
    }
    Val *row = xmalloc((ncols + 1) * sizeof(Val));
    for (int r = header; r < nrows; r++) {
        for (int c = 0; c < ncols; c++) {
            const char *s = c < rown[r] ? rows[r][c] : "";
            if (d->vars[c].type == NUM) {
                double v;
                row[c] = num_val(*s && looks_numeric(s, &v) ? v : MISSING);
            } else row[c] = str_val(s);
        }
        ds_add_row(d, row);
    }
    free(row);
    for (int r = 0; r < nrows; r++) {
        for (int c = 0; c < rown[r]; c++) free(rows[r][c]);
        free(rows[r]);
    }
    free(rows);
    free(rown);
    note("%s.%s data set was successfully created with %d observations and %d variables.", d->lib, d->name, d->nobs, d->nvars);
    store_set(d);
}

static void proc_export(Opts *o) {
    proc_statements(skip_stmt_fn, 0);
    Dataset *d = dsref_view(opt_data(o));
    Opt *file = opt_get(o, "OUTFILE");
    if (!file) file = opt_get(o, "FILE");
    if (!file || !file->sval) fail("PROC EXPORT needs OUTFILE=");
    Opt *dbms = opt_get(o, "DBMS");
    char dlm = ',';
    if (dbms && dbms->sval && !strcasecmp(dbms->sval, "TAB")) dlm = '\t';
    Opt *dl = opt_get(o, "DELIMITER");
    if (dl && dl->sval && dl->sval[0]) dlm = dl->sval[0];
    FILE *t = fopen(file->sval, "r");
    if (t) {
        fclose(t);
        if (!opt_flag(o, "REPLACE")) {
            note("%s already exists. Specify REPLACE to overwrite it.", file->sval);
            return;
        }
    }
    FILE *f = fopen(file->sval, "w");
    if (!f) fail("cannot write %s", file->sval);
    for (int c = 0; c < d->nvars; c++) fprintf(f, "%s%s", c ? (char[]){dlm, 0} : "", d->vars[c].name);
    fputc('\n', f);
    for (int r = 0; r < d->nobs; r++) {
        for (int c = 0; c < d->nvars; c++) {
            if (c) fputc(dlm, f);
            Val v = ds_row(d, r)[c];
            const char *s = apply_fmt(v, &d->vars[c].fmt);
            while (*s == ' ') s++;
            if (!v.s && IS_MISSING(v.n)) s = "";
            if (strchr(s, dlm) || strchr(s, '"')) {
                fputc('"', f);
                for (; *s; s++) {
                    if (*s == '"') fputc('"', f);
                    fputc(*s, f);
                }
                fputc('"', f);
            } else fputs(s, f);
        }
        fputc('\n', f);
        tmp_reset();
    }
    fclose(f);
    note("%d records were written to the file %s.", d->nobs + 1, file->sval);
}

// ---------------------------------------------------------------- PROC TRANSPOSE

typedef struct {
    Dataset *d;
    char **var, *id;
    int nvar;
    ByList by;
} TransState;

static void trans_stmt(const char *kw, void *p) {
    TransState *s = p;
    if (!strcasecmp(kw, "VAR")) s->var = ds_var_list(s->d, &s->nvar), expect_op(';');
    else if (!strcasecmp(kw, "ID")) s->id = expect_id("a variable"), expect_op(';');
    else if (!strcasecmp(kw, "BY")) parse_by_list(&s->by);
    else skip_stmt_fn(kw, p);
}

static void proc_transpose(Opts *o) {
    TransState s = {0};
    s.d = dsref_view(opt_data(o));
    proc_statements(trans_stmt, &s);
    Dataset *d = s.d;
    int nby, nv, *vcols;
    int *bycols = resolve_vars(d, s.by.names, s.by.n, &nby);
    if (nby) check_sorted(d, bycols, s.by.desc, nby);
    if (s.nvar) vcols = resolve_vars(d, s.var, s.nvar, &nv);
    else {
        vcols = xmalloc((d->nvars + 1) * sizeof(int));
        nv = 0;
        for (int i = 0; i < d->nvars; i++) {
            int skip = d->vars[i].type != NUM;
            for (int k = 0; k < nby; k++) skip |= bycols[k] == i;
            if (s.id && !strcasecmp(d->vars[i].name, s.id)) skip = 1;
            if (!skip) vcols[nv++] = i;
        }
    }
    int idcol = s.id ? ds_find_var(d, s.id) : -1;
    if (s.id && idcol < 0) fail("Variable %s not found", s.id);
    Opt *pre = opt_get(o, "PREFIX"), *nm = opt_get(o, "NAME");
    const char *prefix = pre && pre->sval ? pre->sval : "COL";
    const char *namecol = nm && nm->sval ? nm->sval : "_NAME_";
    int chr = 0;
    for (int i = 0; i < nv; i++) chr |= d->vars[vcols[i]].type == CHR;
    // the widest group decides the columns
    int maxg = 0;
    for (int b = 0; b < d->nobs;) {
        int e = b + 1;
        while (e < d->nobs && nby && same_group(d, b, e, bycols, nby)) e++;
        if (!nby) e = d->nobs;
        if (e - b > maxg) maxg = e - b;
        b = e;
    }
    Opt *out = opt_get(o, "OUT");
    DsRef *oref = out && out->ds ? out->ds : make_ref(tmp_printf("DATA%d", ++data_counter));
    Dataset *res = ds_new(oref->lib, oref->name);
    for (int k = 0; k < nby; k++) ds_add_var(res, d->vars[bycols[k]].name, d->vars[bycols[k]].type, d->vars[bycols[k]].len);
    ds_add_var(res, namecol, CHR, 32);
    int first_val = res->nvars;
    char **colnames = xmalloc((maxg + 1) * sizeof(char *));
    for (int j = 0; j < maxg; j++) {
        if (idcol >= 0 && j < d->nobs) {
            const char *t = cell_text(d, j, idcol, 0);
            while (*t == ' ') t++;
            char nmbuf[64];
            int k = 0;
            if (isdigit((unsigned char)t[0]) || d->vars[idcol].type == NUM) nmbuf[k++] = '_';
            for (; *t && k < 60; t++) nmbuf[k++] = ident_char((unsigned char)*t) ? *t : '_';
            nmbuf[k] = 0;
            colnames[j] = xstrdup(nmbuf);
        } else colnames[j] = xstrdup(tmp_printf("%s%d", prefix, j + 1));
        if (ds_find_var(res, colnames[j]) < 0) ds_add_var(res, colnames[j], chr ? CHR : NUM, chr ? 200 : 8);
    }
    Val *row = xmalloc((res->nvars + 1) * sizeof(Val));
    for (int b = 0; b < d->nobs;) {
        int e = b + 1;
        while (e < d->nobs && nby && same_group(d, b, e, bycols, nby)) e++;
        if (!nby) e = d->nobs;
        for (int i = 0; i < nv; i++) {
            for (int k = 0; k < nby; k++) row[k] = ds_row(d, b)[bycols[k]];
            row[nby] = str_val(d->vars[vcols[i]].name);
            for (int j = first_val; j < res->nvars; j++) row[j] = chr ? str_val("") : num_val(MISSING);
            for (int r = b; r < e; r++) {
                int col = first_val + (r - b);
                if (idcol >= 0) {
                    const char *t = cell_text(d, r, idcol, 0);
                    while (*t == ' ') t++;
                    char nmbuf[64];
                    int k = 0;
                    if (isdigit((unsigned char)t[0]) || d->vars[idcol].type == NUM) nmbuf[k++] = '_';
                    for (; *t && k < 60; t++) nmbuf[k++] = ident_char((unsigned char)*t) ? *t : '_';
                    nmbuf[k] = 0;
                    col = ds_find_var(res, nmbuf);
                    if (col < 0) {
                        warn("ID value %s appears in a later group only and was left out", nmbuf);
                        continue;
                    }
                }
                Val v = ds_row(d, r)[vcols[i]];
                row[col] = chr ? str_val(to_str(v)) : v;
            }
            ds_add_row(res, row);
            tmp_reset();
        }
        b = e;
    }
    note("The data set %s.%s has %d observations and %d variables.", res->lib, res->name, res->nobs, res->nvars);
    store_set(res);
    free(row);
}

// ---------------------------------------------------------------- PROC SQL

// Tables in FROM are joined into tuples of row numbers; columns are context
// variables named ALIAS.COLUMN. Aggregates (COUNT, SUM, AVG, ...) are
// evaluated over the tuples of the current group.

typedef struct {
    Dataset *d;
    char *alias;
    int first_var; // the table's first column in the context
} SqlTable;

static SqlTable sql_tabs[16];
static int sql_ntabs;
static int **sql_group; // tuples of the current group
static int sql_ngroup;
static int *sql_cur;    // the tuple loaded into the context

static void sql_load(int *tuple) {
    sql_cur = tuple;
    for (int t = 0; t < sql_ntabs; t++) {
        Dataset *d = sql_tabs[t].d;
        for (int c = 0; c < d->nvars; c++) {
            PVar *p = &cx->v[sql_tabs[t].first_var + c];
            if (tuple[t] < 0) p->v = d->vars[c].type == CHR ? str_val("") : num_val(MISSING);
            else p->v = ds_row(d, tuple[t])[c];
        }
    }
}

static Expr *sql_column(const char *name) {
    int v = -1;
    if (is_op('.') && pos < (int)strlen(src) && ident_start((unsigned char)src[pos])) { // alias.column
        next();
        char *col = expect_id("a column name");
        for (int t = 0; t < sql_ntabs; t++)
            if (!strcasecmp(sql_tabs[t].alias, name)) {
                int c = ds_find_var(sql_tabs[t].d, col);
                if (c >= 0) v = sql_tabs[t].first_var + c;
            }
        if (v < 0) fail("The following columns were not found: %s.%s", name, col);
    } else {
        for (int t = 0; t < sql_ntabs && v < 0; t++) {
            int c = ds_find_var(sql_tabs[t].d, name);
            if (c >= 0) v = sql_tabs[t].first_var + c;
        }
        if (v < 0) fail("The following columns were not found in the contributing tables: %s", name);
    }
    Expr *e = new_expr(E_VAR);
    e->var = v;
    e->type = cx->v[v].type;
    e->len = cx->v[v].len;
    return e;
}



enum { A_COUNT, A_SUM, A_AVG, A_MIN, A_MAX, A_NMISS, A_STD, A_VAR, A_COUNTSTAR };

static int sql_agg_kind(const char *name) {
    static const char *names[] = {"COUNT", "SUM", "AVG", "MIN", "MAX", "NMISS", "STD", "VAR", "MEAN", "N", "FREQ", 0};
    static const int kinds[] = {A_COUNT, A_SUM, A_AVG, A_MIN, A_MAX, A_NMISS, A_STD, A_VAR, A_AVG, A_COUNT, A_COUNT};
    for (int i = 0; names[i]; i++)
        if (!strcasecmp(names[i], name)) return kinds[i];
    return -1;
}


// name( ... ) in SQL: an aggregate when it has one argument
static Expr *sql_agg(const char *name) {
    int kind = sql_agg_kind(name);
    if (kind < 0) return 0;
    // look ahead: one argument (or *), not a list
    int p = pos, depth = 0, commas = 0;
    for (; src[p]; p++) {
        if (src[p] == '(') depth++;
        else if (src[p] == ')') {
            if (!depth) break;
            depth--;
        } else if (src[p] == ',' && !depth) commas++;
        else if (src[p] == '\'' || src[p] == '"') {
            char q = src[p++];
            while (src[p] && src[p] != q) p++;
        }
    }
    if (commas) return 0;
    next(); // (
    Expr *e = new_expr(E_AGG);
    e->fn = kind;
    if (accept_op('*')) e->fn = A_COUNTSTAR;
    else {
        if (accept_kw("DISTINCT")) e->op = 1;
        e->a = parse_expr();
        if ((kind == A_MIN || kind == A_MAX) && e->a->type == CHR) e->type = CHR, e->len = e->a->len;
    }
    expect_op(')');
    return e;
}

static Val sql_eval_agg(Expr *e) {
    int *keep = sql_cur;
    double sum = 0, ss = 0, lo = 0, hi = 0;
    int n = 0, nmiss = 0;
    const char *slo = 0, *shi = 0;
    Val *seen = 0;
    int nseen = 0;
    for (int g = 0; g < sql_ngroup; g++) {
        if (e->fn == A_COUNTSTAR) {
            n++;
            continue;
        }
        sql_load(sql_group[g]);
        Val v = eval(e->a);
        int miss = v.s ? !*v.s : IS_MISSING(v.n);
        if (miss) {
            nmiss++;
            continue;
        }
        if (e->op) { // DISTINCT
            int dup = 0;
            for (int k = 0; k < nseen && !dup; k++) dup = !compare_vals(seen[k], v);
            if (dup) continue;
            seen = xrealloc(seen, (nseen + 1) * sizeof(Val));
            seen[nseen++] = v.s ? str_val(xstrdup(v.s)) : v;
        }
        if (v.s) {
            if (!slo || str_cmp(v.s, slo) < 0) slo = v.s;
            if (!shi || str_cmp(v.s, shi) > 0) shi = v.s;
            n++;
            continue;
        }
        double x = v.n;
        if (!n || x < lo) lo = x;
        if (!n || x > hi) hi = x;
        sum += x;
        ss += x * x;
        n++;
    }
    for (int k = 0; k < nseen; k++) free((char *)seen[k].s);
    free(seen);
    if (keep) sql_load(keep);
    switch (e->fn) {
    case A_COUNT: case A_COUNTSTAR: return num_val(n);
    case A_NMISS: return num_val(nmiss);
    case A_SUM: return num_val(n ? sum : MISSING);
    case A_AVG: return num_val(n ? sum / n : MISSING);
    case A_MIN: return e->type == CHR ? str_val(slo ? slo : "") : num_val(n ? lo : MISSING);
    case A_MAX: return e->type == CHR ? str_val(shi ? shi : "") : num_val(n ? hi : MISSING);
    case A_VAR: case A_STD: {
        if (n < 2) return num_val(MISSING);
        double var = (ss - sum * sum / n) / (n - 1);
        if (var < 0) var = 0;
        return num_val(e->fn == A_VAR ? var : sqrt(var));
    }
    }
    return num_val(MISSING);
}

// CASE [x] WHEN a THEN b ... ELSE c END
static Expr *sql_case(void) {
    Expr *e = new_expr(E_CASE);
    if (!is_kw("WHEN")) e->a = parse_expr();
    while (accept_kw("WHEN")) {
        Expr *w = parse_expr();
        if (!accept_kw("THEN")) syntax("THEN");
        Expr *t = parse_expr();
        e->args = xrealloc(e->args, (e->nargs + 2) * sizeof(Expr *));
        e->args[e->nargs++] = w;
        e->args[e->nargs++] = t;
        if (t->type == CHR) e->type = CHR, e->len = t->len > e->len ? t->len : e->len;
    }
    if (accept_kw("ELSE")) {
        e->b = parse_expr();
        if (e->b->type == CHR) e->type = CHR, e->len = e->b->len > e->len ? e->b->len : e->len;
    }
    if (!accept_kw("END")) syntax("END");
    return e;
}

static Val sql_eval_case(Expr *e) {
    Val sel = e->a ? eval(e->a) : num_val(0);
    for (int i = 0; i + 1 < e->nargs; i += 2) {
        Val w = eval(e->args[i]);
        if (e->a ? !compare_vals(sel, w) : truth(w)) return eval(e->args[i + 1]);
    }
    if (e->b) return eval(e->b);
    return e->type == CHR ? str_val("") : num_val(MISSING);
}

static int has_agg(Expr *e) {
    if (!e) return 0;
    if (e->kind == E_AGG) return 1;
    if (has_agg(e->a) || has_agg(e->b)) return 1;
    for (int i = 0; i < e->nargs; i++)
        if (has_agg(e->args[i])) return 1;
    return 0;
}

static int has_bare_column(Expr *e) { // a column outside any aggregate
    if (!e || e->kind == E_AGG) return 0;
    if (e->kind == E_VAR) return 1;
    if (has_bare_column(e->a) || has_bare_column(e->b)) return 1;
    for (int i = 0; i < e->nargs; i++)
        if (has_bare_column(e->args[i])) return 1;
    return 0;
}

typedef struct {
    Expr *e;
    char *name, *label;
    Fmt fmt;
    int star_table; // -1, or the table whose columns * stands for
} SqlItem;

typedef struct {
    SqlItem *it;
    int n;
} SqlItems;

static SqlItems *sql_items_now;

Expr *sql_calculated(const char *alias) {
    if (sql_items_now)
        for (int i = 0; i < sql_items_now->n; i++)
            if (sql_items_now->it[i].name && !strcasecmp(sql_items_now->it[i].name, alias)) return sql_items_now->it[i].e;
    fail("CALCULATED %s: no earlier select item has that name", alias);
    return 0;
}

static int sql_outobs, sql_noprint;
static char *sql_into[64];
static int sql_ninto;
static char *sql_sep;

static int sql_tuple_cmp_cols(Val *a, Val *b, int n) {
    for (int i = 0; i < n; i++) {
        int c = compare_vals(a[i], b[i]);
        if (c) return c;
    }
    return 0;
}

// select ... from ... ; into a new data set (or printed when name is null)
static void sql_select(DsRef *create) {
    int distinct = accept_kw("DISTINCT");
    // the select list is parsed after FROM, so remember where it starts
    int list_start = tok.start, list_line = tok.line;
    int depth = 0;
    while (tok.kind != TK_EOF && !(depth == 0 && is_kw("FROM"))) {
        if (is_op('(')) depth++;
        if (is_op(')')) depth--;
        if (is_op(';')) fail("SELECT needs FROM");
        next();
    }
    next(); // FROM
    sql_ntabs = 0;
    int jtype[16] = {0}; // 0 cross, 1 inner, 2 left
    int on_start[16] = {0}, on_line[16] = {0};
    for (;;) {
        if (sql_ntabs >= 16) fail("too many tables");
        DsRef *r = parse_dsref(1);
        SqlTable *t = &sql_tabs[sql_ntabs];
        t->d = dsref_view(r);
        t->alias = r->name;
        if (accept_kw("AS")) t->alias = expect_id("an alias");
        else if (tok.kind == TK_ID && !is_kw("WHERE") && !is_kw("GROUP") && !is_kw("ORDER") && !is_kw("HAVING") &&
                 !is_kw("INNER") && !is_kw("LEFT") && !is_kw("JOIN") && !is_kw("ON") && !is_kw("RIGHT") && !is_kw("FULL"))
            t->alias = expect_id("an alias");
        sql_ntabs++;
        if (is_kw("ON")) {
            next();
            on_start[sql_ntabs - 1] = tok.start;
            on_line[sql_ntabs - 1] = tok.line;
            int dd = 0;
            while (tok.kind != TK_EOF && !is_op(';') && !(dd == 0 && (is_kw("WHERE") || is_kw("GROUP") || is_kw("ORDER") ||
                                                                         is_kw("HAVING") || is_kw("INNER") || is_kw("LEFT") || is_kw("JOIN")))) {
                if (is_op('(')) dd++;
                if (is_op(')')) dd--;
                next();
            }
        }
        if (accept_op(',')) {
            jtype[sql_ntabs] = 0;
            continue;
        }
        if (is_kw("INNER") || is_kw("JOIN")) {
            accept_kw("INNER");
            if (!accept_kw("JOIN")) syntax("JOIN");
            jtype[sql_ntabs] = 1;
            continue;
        }
        if (is_kw("LEFT")) {
            next();
            accept_kw("OUTER");
            if (!accept_kw("JOIN")) syntax("JOIN");
            jtype[sql_ntabs] = 2;
            continue;
        }
        if (is_kw("RIGHT") || is_kw("FULL")) fail("RIGHT and FULL joins are not supported; swap the tables and use LEFT JOIN");
        break;
    }
    // the context: every table's columns
    Ctx *c = xmalloc(sizeof(Ctx));
    memset(c, 0, sizeof(*c));
    c->borrowed = 1;
    Ctx *save = cx;
    cx = c;
    for (int t = 0; t < sql_ntabs; t++) {
        sql_tabs[t].first_var = c->nv;
        Dataset *d = sql_tabs[t].d;
        for (int k = 0; k < d->nvars; k++) {
            c->v = xrealloc(c->v, (c->nv + 1) * sizeof(PVar));
            PVar *p = &c->v[c->nv++];
            memset(p, 0, sizeof(*p));
            p->name = xstrdup(tmp_printf("%s.%s", sql_tabs[t].alias, d->vars[k].name));
            p->type = d->vars[k].type;
            p->len = d->vars[k].len;
            p->fmt = d->vars[k].fmt;
            p->label = d->vars[k].label;
            p->v = num_val(MISSING);
        }
    }
    sql_mode = 1;
    int after_from = tok.start, after_line = tok.line;
    // ON conditions
    Expr *on[16] = {0};
    for (int t = 1; t < sql_ntabs; t++)
        if (jtype[t]) {
            if (!on_start[t]) fail("JOIN needs ON");
            pos = on_start[t];
            line_no = on_line[t];
            next();
            on[t] = parse_expr();
        }
    // the select list
    pos = list_start;
    line_no = list_line;
    next();
    SqlItems items = {0};
    sql_items_now = &items;
    sql_ninto = 0;
    sql_sep = 0;
    for (;;) {
        SqlItem it = {0};
        it.star_table = -1;
        if (is_op('*')) {
            next();
            it.star_table = -2; // every table
        } else if (tok.kind == TK_ID && peek_char() == '.' && src[pos] == '.' && src[pos + 1] == '*') {
            char *alias = tok.text;
            next();
            next();
            next();
            for (int t = 0; t < sql_ntabs; t++)
                if (!strcasecmp(sql_tabs[t].alias, alias)) it.star_table = t;
            if (it.star_table < 0) fail("unknown table %s", alias);
        } else {
            it.e = parse_expr();
            for (;;) {
                if (accept_kw("AS")) it.name = expect_id("a column name");
                else if (is_kw("FORMAT") && peek_char() == '=') {
                    next();
                    next();
                    expect_format(&it.fmt);
                } else if (is_kw("LABEL") && peek_char() == '=') {
                    next();
                    next();
                    if (tok.kind != TK_STR) syntax("a label");
                    it.label = tok.text;
                    next();
                } else if (is_kw("LENGTH") && peek_char() == '=') {
                    next();
                    next();
                    it.e->len = (int)tok.num;
                    next();
                } else break;
            }
            if (!it.name && it.e->kind == E_VAR) {
                const char *full = cx->v[it.e->var].name, *dot = strchr(full, '.');
                it.name = xstrdup(dot ? dot + 1 : full);
                if (!it.label && cx->v[it.e->var].label) it.label = cx->v[it.e->var].label;
                if (!it.fmt.set) it.fmt = cx->v[it.e->var].fmt;
            }
            if (!it.name) it.name = xstrdup(tmp_printf("_TEMA%03d", items.n + 1));
        }
        items.it = xrealloc(items.it, (items.n + 1) * sizeof(SqlItem));
        items.it[items.n++] = it;
        if (!accept_op(',')) break;
    }
    if (accept_kw("INTO")) {
        for (;;) {
            expect_op(':');
            if (sql_ninto < 64) sql_into[sql_ninto++] = expect_id("a macro variable");
            if (accept_kw("SEPARATED")) {
                if (!accept_kw("BY")) syntax("BY");
                if (tok.kind != TK_STR) syntax("a separator");
                sql_sep = tok.text;
                next();
            }
            if (!accept_op(',')) break;
        }
    }
    // WHERE, GROUP BY, HAVING, ORDER BY
    pos = after_from;
    line_no = after_line;
    next();
    Expr *where = 0, *having = 0, **group = 0, **order = 0;
    int ngroup = 0, norder = 0, *order_desc = 0, *order_col = 0;
    for (;;) {
        if (accept_kw("WHERE")) where = parse_expr();
        else if (accept_kw("GROUP")) {
            if (!accept_kw("BY")) syntax("BY");
            for (;;) {
                group = xrealloc(group, (ngroup + 1) * sizeof(Expr *));
                if (tok.kind == TK_NUM) { // a position in the select list
                    int k = (int)tok.num - 1;
                    next();
                    if (k < 0 || k >= items.n || !items.it[k].e) fail("GROUP BY position out of range");
                    group[ngroup++] = items.it[k].e;
                } else group[ngroup++] = parse_expr();
                if (!accept_op(',')) break;
            }
        } else if (accept_kw("HAVING")) having = parse_expr();
        else if (accept_kw("ORDER")) {
            if (!accept_kw("BY")) syntax("BY");
            for (;;) {
                order = xrealloc(order, (norder + 1) * sizeof(Expr *));
                order_desc = xrealloc(order_desc, (norder + 1) * sizeof(int));
                order_col = xrealloc(order_col, (norder + 1) * sizeof(int));
                order[norder] = 0;
                order_col[norder] = -1;
                if (tok.kind == TK_NUM) {
                    order_col[norder] = (int)tok.num - 1;
                    next();
                } else {
                    int hit = -1;
                    if (tok.kind == TK_ID && peek_char() != '.' && peek_char() != '(')
                        for (int k = 0; k < items.n; k++)
                            if (items.it[k].name && !strcasecmp(items.it[k].name, tok.text)) hit = k;
                    if (hit >= 0 && items.it[hit].e && (items.it[hit].e->kind != E_VAR)) {
                        order_col[norder] = hit;
                        next();
                    } else order[norder] = parse_expr();
                }
                order_desc[norder] = 0;
                if (accept_kw("DESC")) order_desc[norder] = 1;
                else accept_kw("ASC");
                norder++;
                if (!accept_op(',')) break;
            }
        } else break;
    }
    if (!is_op(';')) syntax("';'");
    sql_mode = 0;
    // build the tuples
    int ntup = 1, cap = 1;
    int **tup = xmalloc(sizeof(int *));
    tup[0] = xmalloc(16 * sizeof(int));
    for (int t = 0; t < 16; t++) tup[0][t] = -1;
    for (int t = 0; t < sql_ntabs; t++) {
        int **nt = 0, nn = 0, ncap = 0;
        Dataset *d = sql_tabs[t].d;
        for (int i = 0; i < ntup; i++) {
            int matched = 0;
            for (int r = 0; r < d->nobs; r++) {
                int *x = xmalloc(16 * sizeof(int));
                memcpy(x, tup[i], 16 * sizeof(int));
                x[t] = r;
                if (on[t]) {
                    for (int k = t + 1; k < 16; k++) x[k] = -1;
                    sql_load(x);
                    tmp_reset();
                    if (!truth(eval(on[t]))) {
                        free(x);
                        continue;
                    }
                }
                matched = 1;
                if (nn == ncap) ncap = ncap ? ncap * 2 : 64, nt = xrealloc(nt, ncap * sizeof(int *));
                nt[nn++] = x;
            }
            if (!matched && jtype[t] == 2) { // LEFT JOIN keeps the row
                int *x = xmalloc(16 * sizeof(int));
                memcpy(x, tup[i], 16 * sizeof(int));
                x[t] = -1;
                if (nn == ncap) ncap = ncap ? ncap * 2 : 64, nt = xrealloc(nt, ncap * sizeof(int *));
                nt[nn++] = x;
            }
            free(tup[i]);
        }
        free(tup);
        tup = nt;
        ntup = nn;
        cap = ncap;
    }
    (void)cap;
    if (where) {
        int k = 0;
        for (int i = 0; i < ntup; i++) {
            sql_load(tup[i]);
            tmp_reset();
            if (truth(eval(where))) tup[k++] = tup[i];
            else free(tup[i]);
        }
        ntup = k;
    }
    // expand * into columns
    SqlItems out = {0};
    for (int i = 0; i < items.n; i++) {
        SqlItem *it = &items.it[i];
        if (it->star_table == -1) {
            out.it = xrealloc(out.it, (out.n + 1) * sizeof(SqlItem));
            out.it[out.n++] = *it;
            continue;
        }
        for (int t = 0; t < sql_ntabs; t++) {
            if (it->star_table >= 0 && it->star_table != t) continue;
            Dataset *d = sql_tabs[t].d;
            for (int k = 0; k < d->nvars; k++) {
                int dup = 0;
                for (int q = 0; q < out.n; q++) dup |= !strcasecmp(out.it[q].name, d->vars[k].name);
                if (dup && it->star_table == -2) continue; // the first table's column wins
                SqlItem x = {0};
                x.e = new_expr(E_VAR);
                x.e->var = sql_tabs[t].first_var + k;
                x.e->type = d->vars[k].type;
                x.e->len = d->vars[k].len;
                x.name = d->vars[k].name;
                x.label = d->vars[k].label;
                x.fmt = d->vars[k].fmt;
                out.it = xrealloc(out.it, (out.n + 1) * sizeof(SqlItem));
                out.it[out.n++] = x;
            }
        }
    }
    int any_agg = having != 0 && has_agg(having);
    int bare = 0;
    for (int i = 0; i < out.n; i++) {
        any_agg |= has_agg(out.it[i].e);
        if (!has_agg(out.it[i].e)) bare |= has_bare_column(out.it[i].e);
    }
    // group the tuples
    int *gid = xmalloc((ntup + 1) * sizeof(int)), ng = 0;
    Val *gkeys = 0;
    if (ngroup) {
        gkeys = xmalloc(((size_t)ntup * ngroup + 1) * sizeof(Val));
        for (int i = 0; i < ntup; i++) {
            sql_load(tup[i]);
            for (int k = 0; k < ngroup; k++) {
                Val v = eval(group[k]);
                gkeys[(size_t)i * ngroup + k] = v.s ? str_val(xstrdup(v.s)) : v;
            }
            tmp_reset();
        }
        // sort tuples by their keys, so groups come out in order
        int *idx = xmalloc((ntup + 1) * sizeof(int));
        for (int i = 0; i < ntup; i++) idx[i] = i;
        for (int i = 1; i < ntup; i++) // insertion sort is stable and fine for listing-sized data
            for (int j = i; j > 0 && sql_tuple_cmp_cols(&gkeys[(size_t)idx[j - 1] * ngroup], &gkeys[(size_t)idx[j] * ngroup], ngroup) > 0; j--) {
                int t = idx[j];
                idx[j] = idx[j - 1];
                idx[j - 1] = t;
            }
        int **t2 = xmalloc((ntup + 1) * sizeof(int *));
        Val *k2 = xmalloc(((size_t)ntup * ngroup + 1) * sizeof(Val));
        for (int i = 0; i < ntup; i++) {
            t2[i] = tup[idx[i]];
            memcpy(&k2[(size_t)i * ngroup], &gkeys[(size_t)idx[i] * ngroup], ngroup * sizeof(Val));
        }
        free(tup);
        free(gkeys);
        free(idx);
        tup = t2;
        gkeys = k2;
        for (int i = 0; i < ntup; i++) {
            if (i && !sql_tuple_cmp_cols(&gkeys[(size_t)(i - 1) * ngroup], &gkeys[(size_t)i * ngroup], ngroup)) gid[i] = gid[i - 1];
            else gid[i] = ng++;
        }
    } else if (any_agg) {
        for (int i = 0; i < ntup; i++) gid[i] = 0;
        ng = 1;
    } else {
        for (int i = 0; i < ntup; i++) gid[i] = i;
        ng = ntup;
    }
    // the result
    Dataset *res = ds_new(create ? create->lib : "WORK", create ? create->name : "_SQL_");
    for (int i = 0; i < out.n; i++) {
        SqlItem *it = &out.it[i];
        int len = it->e->type == CHR ? (it->e->len ? it->e->len : 200) : 8;
        Var *v = ds_add_var(res, it->name, it->e->type, len);
        v->fmt = it->fmt;
        if (it->label) v->label = xstrdup(it->label);
    }
    Val *row = xmalloc((out.n + norder + 1) * sizeof(Val));
    Dataset *keys = ds_new("WORK", "_KEYS_");
    for (int k = 0; k < norder; k++) {
        int type = order_col[k] >= 0 ? out.it[order_col[k]].e->type : order[k]->type;
        ds_add_var(keys, tmp_printf("K%d", k), type, 200);
    }
    int empty_agg = any_agg && !ngroup && ntup == 0; // count(*) of nothing is one row of 0
    int gstart = 0;
    while (gstart < ntup || empty_agg) {
        int gend = gstart + 1;
        while (gend < ntup && gid[gend] == gid[gstart]) gend++;
        if (empty_agg) gend = gstart;
        sql_group = tup + gstart;
        sql_ngroup = gend - gstart;
        int *rep_dummy = 0;
        if (empty_agg) {
            rep_dummy = xmalloc(16 * sizeof(int));
            for (int t = 0; t < 16; t++) rep_dummy[t] = -1;
        }
        int from = gstart, to = (any_agg && bare && !ngroup) ? gend : from + 1;
        if (empty_agg) to = from + 1;
        for (int r = from; r < to; r++) {
            sql_load(empty_agg ? rep_dummy : tup[r]);
            tmp_reset();
            if (having && !truth(eval(having))) continue;
            for (int i = 0; i < out.n; i++) {
                Val v = eval(out.it[i].e);
                row[i] = v.s ? str_val(tmp_strndup(v.s, strlen(v.s))) : v;
                if (out.it[i].e->type == NUM && v.s) row[i] = num_val(to_num(v));
                if (out.it[i].e->type == CHR && !v.s) row[i] = str_val(to_str(v));
            }
            if (distinct) {
                int dup = 0;
                for (int q = 0; q < res->nobs && !dup; q++) dup = !sql_tuple_cmp_cols(ds_row(res, q), row, out.n);
                if (dup) continue;
            }
            ds_add_row(res, row);
            Val kr[64];
            for (int k = 0; k < norder && k < 64; k++) {
                if (order_col[k] >= 0) kr[k] = row[order_col[k]];
                else kr[k] = eval(order[k]);
            }
            if (norder) ds_add_row(keys, kr);
        }
        free(rep_dummy);
        if (empty_agg) break;
        if (!any_agg || ngroup || !bare) gstart = gend;
        else gstart = gend;
    }
    if (norder) { // sort the result by the ORDER BY keys
        int *cols = xmalloc(norder * sizeof(int));
        for (int k = 0; k < norder; k++) cols[k] = k;
        int *rows = sorted_rows(keys, cols, order_desc, norder);
        Dataset *sorted = ds_new(res->lib, res->name);
        for (int i = 0; i < res->nvars; i++) {
            Var *v = ds_add_var(sorted, res->vars[i].name, res->vars[i].type, res->vars[i].len);
            v->fmt = res->vars[i].fmt;
            if (res->vars[i].label) v->label = xstrdup(res->vars[i].label);
        }
        for (int i = 0; i < res->nobs; i++) ds_add_row(sorted, ds_row(res, rows[i]));
        ds_free(res);
        res = sorted;
        free(rows);
        free(cols);
    }
    ds_free(keys);
    if (sql_outobs > 0 && res->nobs > sql_outobs) {
        for (size_t i = (size_t)sql_outobs * res->nvars; i < (size_t)res->nobs * res->nvars; i++) free((char *)res->cells[i].s);
        res->nobs = sql_outobs;
        warn("Statement terminated early due to OUTOBS=%d option.", sql_outobs);
    }
    cx = save;
    for (int i = 0; i < ntup; i++) free(tup[i]);
    free(tup);
    free(gid);
    free(row);
    next(); // past ';'
    if (sql_ninto) { // SELECT ... INTO :macro variables
        for (int k = 0; k < sql_ninto && k < res->nvars; k++) {
            Buf b = {0};
            buf_add(&b, "", 0);
            int rows = sql_sep ? res->nobs : res->nobs ? 1 : 0;
            for (int r = 0; r < rows; r++) {
                const char *s = apply_fmt(ds_row(res, r)[k], &res->vars[k].fmt);
                while (*s == ' ') s++;
                if (r) buf_str(&b, sql_sep);
                buf_str(&b, rtrim_tmp(s));
            }
            mvar_set(sql_into[k], b.s);
            free(b.s);
        }
        mvar_set("SQLOBS", tmp_printf("%d", res->nobs));
        ds_free(res);
        return;
    }
    mvar_set("SQLOBS", tmp_printf("%d", res->nobs));
    if (sql_noprint && !create) {
        ds_free(res);
        return;
    }
    if (create) {
        note("Table %s.%s created, with %d rows and %d columns.", res->lib, res->name, res->nobs, res->nvars);
        store_set(res);
        return;
    }
    Table *t = table_new(res->nvars);
    for (int i = 0; i < res->nvars; i++) {
        Var *v = &res->vars[i];
        table_head(t, i, v->label ? v->label : v->name[0] == '_' && !strncmp(v->name, "_TEMA", 5) ? "" : v->name, v->type == NUM);
    }
    for (int r = 0; r < res->nobs; r++) {
        table_row(t);
        for (int i = 0; i < res->nvars; i++) table_set(t, i, cell_text(res, r, i, 0));
        tmp_reset();
    }
    print_titles();
    table_print(t, 1);
    putchar('\n');
    ds_free(res);
}

static void proc_sql(Opts *o) {
    Opt *ob = opt_get(o, "OUTOBS");
    sql_outobs = ob ? (int)ob->nval : 0;
    sql_noprint = opt_flag(o, "NOPRINT");
    for (;;) {
        src_line = tok.line;
        if (tok.kind == TK_EOF || is_kw("DATA") || is_kw("PROC")) return;
        if (is_kw("QUIT")) {
            next();
            accept_op(';');
            return;
        }
        if (is_kw("RUN")) {
            next();
            accept_op(';');
            continue;
        }
        if (accept_op(';')) continue;
        if (tok.kind == TK_MACRO) {
            macro_statement();
            continue;
        }
        if (is_kw("TITLE") || is_kw("TITLE1") || is_kw("TITLE2") || is_kw("FOOTNOTE") || is_kw("OPTIONS")) {
            global_statement();
            continue;
        }
        if (accept_kw("SELECT")) {
            sql_select(0);
            continue;
        }
        if (accept_kw("CREATE")) {
            if (!accept_kw("TABLE")) syntax("TABLE");
            DsRef *r = parse_dsref(0);
            if (!accept_kw("AS")) syntax("AS");
            if (!accept_kw("SELECT")) syntax("SELECT");
            sql_select(r);
            continue;
        }
        if (accept_kw("DROP")) {
            if (!accept_kw("TABLE")) syntax("TABLE");
            for (;;) {
                DsRef *r = parse_dsref(0);
                drop_set(r->lib, r->name);
                note("Table %s.%s has been dropped.", r->lib, r->name);
                if (!accept_op(',')) break;
            }
            expect_op(';');
            continue;
        }
        if (accept_kw("INSERT")) {
            if (!accept_kw("INTO")) syntax("INTO");
            DsRef *r = parse_dsref(1);
            Dataset *d = dsref_set(r);
            int cols[256], nc = 0;
            if (accept_op('(')) {
                while (tok.kind == TK_ID && nc < 256) {
                    int c = ds_find_var(d, tok.text);
                    if (c < 0) fail("column %s not found", tok.text);
                    cols[nc++] = c;
                    next();
                    accept_op(',');
                }
                expect_op(')');
            } else
                for (int i = 0; i < d->nvars && i < 256; i++) cols[nc++] = i;
            if (!accept_kw("VALUES")) syntax("VALUES");
            int added = 0;
            Val *row = xmalloc((d->nvars + 1) * sizeof(Val));
            do {
                for (int i = 0; i < d->nvars; i++) row[i] = d->vars[i].type == CHR ? str_val("") : num_val(MISSING);
                expect_op('(');
                Ctx *save = cx;
                Ctx *empty = xmalloc(sizeof(Ctx));
                memset(empty, 0, sizeof(*empty));
                cx = empty;
                for (int k = 0; k < nc && !is_op(')'); k++) {
                    Expr *e = parse_expr();
                    Val v = eval(e);
                    row[cols[k]] = d->vars[cols[k]].type == CHR ? str_val(to_str(v)) : num_val(to_num(v));
                    accept_op(',');
                }
                cx = save;
                ctx_free(empty);
                expect_op(')');
                ds_add_row(d, row);
                added++;
            } while (accept_kw("VALUES") || accept_op(','));
            free(row);
            ds_save(d);
            expect_op(';');
            note("%d row%s inserted into %s.%s.", added, added == 1 ? " was" : "s were", d->lib, d->name);
            continue;
        }
        if (tok.kind == TK_ID) {
            char *kw = tok.text;
            skip_statement();
            fail("PROC SQL statement %s is not supported", kw);
        }
        syntax("an SQL statement");
    }
}

// ---------------------------------------------------------------- global statements

#include <dirent.h>

void load_library_members(const char *lib, const char *dir) {
    DIR *dp = opendir(dir);
    if (!dp) return;
    struct dirent *e;
    while ((e = readdir(dp))) {
        int n = strlen(e->d_name);
        if (n > 4 && !strcmp(e->d_name + n - 4, ".sbd")) {
            char name[64];
            snprintf(name, sizeof(name), "%.*s", n - 4, e->d_name);
            find_set(lib, name);
        }
    }
    closedir(dp);
}

static int ended; // ENDSAS

void macro_statement(void) {
    char *name = tok.text;
    src_line = tok.line;
    if (!strcasecmp(name, "LET")) {
        char *raw = raw_to_semi(pos);
        char *eq = strchr(raw, '=');
        if (!eq) {
            next();
            fail("%%LET needs name = value");
        }
        *eq = 0;
        char *var = trim_dup(raw), *val = trim_dup(eq + 1);
        char *res = resolve_text(val);
        mvar_set(var, res);
        free(res);
        free(var);
        free(val);
        free(raw);
        next();
        return;
    }
    if (!strcasecmp(name, "PUT")) {
        char *raw = raw_to_semi(pos), *t = trim_dup(raw);
        if (!strcasecmp(t, "_USER_") || !strcasecmp(t, "_ALL_")) {
            for (int i = 0; i < nmvars; i++) fprintf(stderr, "GLOBAL %s %s\n", mvars[i].name, mvars[i].value);
        } else {
            char *res = resolve_text(t);
            fprintf(stderr, "%s\n", res);
            free(res);
        }
        free(t);
        free(raw);
        next();
        return;
    }
    if (!strcasecmp(name, "MACRO")) {
        define_macro();
        return;
    }
    if (!strcasecmp(name, "GLOBAL") || !strcasecmp(name, "LOCAL")) {
        free(raw_to_semi(pos));
        next();
        return;
    }
    if (!strcasecmp(name, "INCLUDE")) {
        char *raw = raw_to_semi(pos), *t = trim_dup(raw);
        int n = strlen(t);
        if (n >= 2 && (t[0] == '\'' || t[0] == '"')) {
            t[n - 1] = 0;
            memmove(t, t + 1, n - 1);
        }
        FILE *f = fopen(t, "r");
        if (!f) {
            next();
            fail("cannot open %s", t);
        }
        Buf b = {0};
        char chunk[4096];
        size_t got;
        while ((got = fread(chunk, 1, sizeof(chunk), f)) > 0) buf_add(&b, chunk, got);
        fclose(f);
        buf_char(&b, '\n');
        splice(pos, pos, b.s);
        free(b.s);
        free(t);
        free(raw);
        next();
        return;
    }
    free(raw_to_semi(pos));
    next();
    fail("Apparent invocation of macro %s not resolved", name);
}

static char *filerefs[64][2];
static int nfilerefs;

void global_statement(void) {
    char *kw = tok.text;
    src_line = tok.line;
    next();
    if (!strncasecmp(kw, "TITLE", 5) || !strncasecmp(kw, "FOOTNOTE", 8)) {
        int title = !strncasecmp(kw, "TITLE", 5);
        int n = atoi(kw + (title ? 5 : 8));
        if (n < 1) n = 1;
        if (n > 10) n = 10;
        char **list = title ? titles : footnotes;
        for (int i = n - 1; i < 10; i++) {
            free(list[i]);
            list[i] = 0;
        }
        Buf b = {0};
        while (!is_op(';') && tok.kind != TK_EOF) {
            if (tok.kind == TK_STR) {
                if (b.n) buf_char(&b, ' ');
                buf_str(&b, tok.text);
            }
            next(); // options like j=center or h=2 are passed over
        }
        if (b.s) list[n - 1] = b.s;
        expect_op(';');
        return;
    }
    if (!strcasecmp(kw, "OPTIONS") || !strcasecmp(kw, "OPTION")) {
        while (tok.kind == TK_ID) {
            char *opt = tok.text;
            next();
            if (accept_op('=')) {
                if ((!strcasecmp(opt, "LINESIZE") || !strcasecmp(opt, "LS")) && tok.kind == TK_NUM) linesize = (int)tok.num;
                if (accept_op('(')) {
                    while (!is_op(')') && tok.kind != TK_EOF) next();
                }
                next();
            }
        }
        expect_op(';');
        return;
    }
    if (!strcasecmp(kw, "LIBNAME")) {
        char *name = expect_id("a libref");
        if (accept_kw("CLEAR")) {
            Lib *l = find_lib(name);
            if (l) *l = libs[--nlibs];
            expect_op(';');
            return;
        }
        if (accept_kw("LIST")) {
            for (int i = 0; i < nlibs; i++) fprintf(stderr, "Libref %s: %s\n", libs[i].name, libs[i].path);
            expect_op(';');
            return;
        }
        accept_kw("BASE");
        if (tok.kind != TK_STR) syntax("a directory in quotes");
        char *path = tok.text;
        next();
        while (!is_op(';') && tok.kind != TK_EOF) next();
        expect_op(';');
        if (strlen(name) > 8) fail("libref %s is longer than 8 characters", name);
        if (!strcasecmp(name, "WORK")) fail("WORK cannot be reassigned");
        DIR *dp = opendir(path);
        if (!dp) fail("Library %s does not exist: %s", name, path);
        closedir(dp);
        Lib *l = find_lib(name);
        if (!l) {
            if (nlibs >= 32) fail("too many libraries");
            l = &libs[nlibs++];
        }
        l->name = upper_dup(name);
        l->path = xstrdup(path);
        note("Libref %s was successfully assigned as follows: Physical Name: %s", l->name, path);
        return;
    }
    if (!strcasecmp(kw, "FILENAME")) {
        char *name = expect_id("a fileref");
        if (tok.kind != TK_STR) syntax("a file name in quotes");
        if (nfilerefs < 64) {
            filerefs[nfilerefs][0] = name;
            filerefs[nfilerefs++][1] = tok.text;
        }
        mvar_set(tmp_printf("__fileref_%s", name), tok.text);
        next();
        while (!is_op(';') && tok.kind != TK_EOF) next();
        expect_op(';');
        return;
    }
    if (!strcasecmp(kw, "ENDSAS")) {
        ended = 1;
        return;
    }
    if (!strcasecmp(kw, "RUN") || !strcasecmp(kw, "QUIT")) {
        accept_op(';');
        return;
    }
    if (!strcasecmp(kw, "ODS") || !strcasecmp(kw, "DM") || !strcasecmp(kw, "GOPTIONS") || !strcasecmp(kw, "X")) {
        skip_statement();
        return;
    }
    skip_statement();
    fail("Statement %s is not valid outside a DATA step or procedure", kw);
}

static void proc_step(void) {
    next(); // PROC
    char *name = expect_id("a procedure name");
    Opts o = {0};
    parse_opts(&o, 0);
    expect_op(';');
    if (!strcasecmp(name, "PRINT")) proc_print(&o);
    else if (!strcasecmp(name, "SORT")) proc_sort(&o);
    else if (!strcasecmp(name, "MEANS")) proc_means(&o, 0);
    else if (!strcasecmp(name, "SUMMARY")) proc_means(&o, 1);
    else if (!strcasecmp(name, "FREQ")) proc_freq(&o);
    else if (!strcasecmp(name, "CONTENTS")) proc_contents(&o);
    else if (!strcasecmp(name, "DATASETS")) proc_datasets(&o);
    else if (!strcasecmp(name, "IMPORT")) proc_import(&o);
    else if (!strcasecmp(name, "EXPORT")) proc_export(&o);
    else if (!strcasecmp(name, "TRANSPOSE")) proc_transpose(&o);
    else if (!strcasecmp(name, "SQL")) proc_sql(&o);
    else {
        proc_statements(skip_stmt_fn, 0);
        fail("Procedure %s not found", name);
    }
}

// After an error: skip to the next DATA or PROC statement, or past RUN/QUIT.
static void recover(void) {
    int at_start = 1;
    while (tok.kind != TK_EOF) {
        if (is_kw("RUN") || is_kw("QUIT")) {
            next();
            if (is_op(';')) next();
            return;
        }
        if (at_start && (is_kw("DATA") || is_kw("PROC"))) return;
        at_start = is_op(';');
        next();
    }
}

static void run_program(void) {
    pos = 0;
    line_no = 1;
    if (setjmp(step_fail)) { // a lexer error before anything was read
        tok.kind = TK_EOF;
    } else next();
    while (tok.kind != TK_EOF && !ended) {
        if (setjmp(step_fail)) {
            st = 0;
            cx = 0;
            tmp_reset();
            vl_single = sql_mode = 0;
            if (setjmp(step_fail)) return; // an error while skipping: give up
            recover();
            continue;
        }
        src_line = tok.line;
        if (is_kw("DATA")) {
            next();
            data_step();
        } else if (is_kw("PROC")) proc_step();
        else if (tok.kind == TK_MACRO) macro_statement();
        else if (accept_op(';')) {
        } else if (is_op('*')) {
            raw_to_semi(pos);
            next();
        } else if (tok.kind == TK_ID) global_statement();
        else syntax("a DATA step, procedure or global statement");
        tmp_reset();
        fflush(stdout);
    }
}

static void usage(FILE *f) {
    fputs("usage: sable [-q] [program.sas]\n"
          "Runs a program in the SAS language: DATA steps, PROC PRINT, SORT, MEANS,\n"
          "SUMMARY, FREQ, CONTENTS, DATASETS, IMPORT, EXPORT, TRANSPOSE and SQL, and\n"
          "%LET/%MACRO. Without a file it reads the program from stdin.\n"
          "  -q   leave NOTE: lines out of the log\n",
          f);
}

int main(int argc, char **argv) {
    const char *path = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-q")) quiet = 1;
        else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            usage(stdout);
            return 0;
        } else if (!strcmp(argv[i], "--version")) {
            printf("sable %s\n", VERSION);
            return 0;
        } else if (argv[i][0] == '-' && argv[i][1]) {
            usage(stderr);
            return 2;
        } else path = argv[i];
    }
    FILE *f = path && strcmp(path, "-") ? fopen(path, "r") : stdin;
    if (!f) {
        fprintf(stderr, "sable: cannot open %s\n", path);
        return 2;
    }
    Buf b = {0};
    char chunk[4096];
    size_t got;
    while ((got = fread(chunk, 1, sizeof(chunk), f)) > 0) buf_add(&b, chunk, got);
    if (f != stdin) fclose(f);
    buf_add(&b, "\n", 1);
    src = b.s;
    mvar_set("SYSDATE9", fmt_date(call(&(Expr){.kind = E_CALL, .fn = F_TODAY}).n, "DATE", 9));
    mvar_set("SYSVER", VERSION);
    tmp_reset();
    run_program();
    fflush(stdout);
    if (errors) fprintf(stderr, "NOTE: sable finished with %d error%s.\n", errors, errors == 1 ? "" : "s");
    return errors ? 1 : 0;
}
