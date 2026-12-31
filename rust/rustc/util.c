// Small helpers: lists, growable buffers, interned strings, diagnostics.
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include "rustc.h"

int verbose;

void *xmalloc(size_t n) {
    void *p = calloc(1, n ? n : 1);
    if (!p) fatal("out of memory");
    return p;
}

void *xrealloc(void *p, size_t n) {
    p = realloc(p, n ? n : 1);
    if (!p) fatal("out of memory");
    return p;
}

char *xstrndup(const char *s, size_t n) {
    char *p = xmalloc(n + 1);
    memcpy(p, s, n);
    return p;
}

char *xstrdup(const char *s) { return xstrndup(s, strlen(s)); }

void list_push(List *l, void *p) {
    if (l->len == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 4;
        l->items = xrealloc(l->items, l->cap * sizeof(void *));
    }
    l->items[l->len++] = p;
}

void buf_add(Buf *b, const void *p, int n) {
    if (b->len + n + 1 > b->cap) {
        b->cap = (b->len + n + 1) * 2;
        b->s = xrealloc(b->s, b->cap);
    }
    memcpy(b->s + b->len, p, n);
    b->len += n;
    b->s[b->len] = 0;
}

void buf_addc(Buf *b, char c) { buf_add(b, &c, 1); }
void buf_adds(Buf *b, const char *s) { buf_add(b, s, strlen(s)); }

void buf_printf(Buf *b, const char *f, ...) {
    char tmp[512];
    va_list ap;
    va_start(ap, f);
    int n = vsnprintf(tmp, sizeof tmp, f, ap);
    va_end(ap);
    if (n < (int)sizeof tmp) {
        buf_add(b, tmp, n);
        return;
    }
    char *big = xmalloc(n + 1);
    va_start(ap, f);
    vsnprintf(big, n + 1, f, ap);
    va_end(ap);
    buf_add(b, big, n);
    free(big);
}

char *fmt(const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    int n = vsnprintf(NULL, 0, f, ap);
    va_end(ap);
    char *s = xmalloc(n + 1);
    va_start(ap, f);
    vsnprintf(s, n + 1, f, ap);
    va_end(ap);
    return s;
}

// interned strings: one copy of each, so names compare by pointer
typedef struct IStr {
    struct IStr *next;
    int len;
    char s[];
} IStr;
static IStr *itab[8192];

const char *intern(const char *s, int len) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < len; i++) h = (h ^ (uint8_t)s[i]) * 16777619u;
    IStr **slot = &itab[h % 8192];
    for (IStr *e = *slot; e; e = e->next)
        if (e->len == len && memcmp(e->s, s, len) == 0) return e->s;
    IStr *e = xmalloc(sizeof(IStr) + len + 1);
    e->len = len;
    memcpy(e->s, s, len);
    e->next = *slot;
    *slot = e;
    return e->s;
}

const char *intern0(const char *s) { return intern(s, strlen(s)); }

static void show_line(Loc loc) {
    if (!loc.file || !loc.file->text || loc.line <= 0) return;
    const char *p = loc.file->text, *end = p + loc.file->len;
    for (int l = 1; l < loc.line && p < end; p++)
        if (*p == '\n') l++;
    const char *e = p;
    while (e < end && *e != '\n') e++;
    fprintf(stderr, "%5d | %.*s\n      | ", loc.line, (int)(e - p), p);
    for (int i = 1; i < loc.col; i++) fputc(p[i - 1] == '\t' ? '\t' : ' ', stderr);
    fprintf(stderr, "^\n");
}

static void vdiag(const char *kind, Loc loc, const char *f, va_list ap) {
    fprintf(stderr, "%s: ", kind);
    vfprintf(stderr, f, ap);
    fprintf(stderr, "\n");
    if (loc.file) {
        fprintf(stderr, "  --> %s:%d:%d\n", loc.file->path, loc.line, loc.col);
        show_line(loc);
    }
}

_Noreturn void fatal_at(Loc loc, const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    vdiag("error", loc, f, ap);
    va_end(ap);
    exit(1);
}

void note_at(Loc loc, const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    vdiag("note", loc, f, ap);
    va_end(ap);
}

_Noreturn void fatal(const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    fprintf(stderr, "error: ");
    vfprintf(stderr, f, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    exit(1);
}
