// The parts of making a package that need no files: the ustar writer and the
// checks on names and install paths. Kept apart from build.c so the host unit
// tests can run them.
#include <stdlib.h>
#include <string.h>
#include "pkg.h"

// --- ustar writing --------------------------------------------------------------------

static void tar_reserve(struct tar_writer *t, size_t more) {
    if (t->failed || t->len + more <= t->cap) return;
    size_t cap = t->cap ? t->cap : 65536;
    while (cap < t->len + more) cap *= 2;
    uint8_t *nb = realloc(t->buf, cap);
    if (!nb) {
        t->failed = true;
        return;
    }
    t->buf = nb;
    t->cap = cap;
}

static void octal(char *dst, int width, uint64_t v) {
    // width-1 digits and a NUL, as GNU and Python tar write them
    for (int i = width - 2; i >= 0; i--, v >>= 3) dst[i] = '0' + (v & 7);
    dst[width - 1] = 0;
}

void tar_add(struct tar_writer *t, const char *path, char type, uint32_t mode, const void *data, size_t size) {
    size_t plen = strlen(path);
    if (plen > 100 || size > 077777777777ULL) { // no prefix field: package paths are short
        t->failed = true;
        return;
    }
    size_t padded = (size + 511) & ~(size_t)511;
    tar_reserve(t, 512 + padded);
    if (t->failed) return;
    char *h = (char *)t->buf + t->len;
    memset(h, 0, 512);
    memcpy(h, path, plen);
    octal(h + 100, 8, mode & 07777);
    octal(h + 108, 8, 0);
    octal(h + 116, 8, 0);
    octal(h + 124, 12, type == '5' ? 0 : size);
    octal(h + 136, 12, 0); // mtime 0, so the same input makes the same package
    h[156] = type;
    memcpy(h + 257, "ustar", 6); // POSIX magic and version "00"
    memcpy(h + 263, "00", 2);
    memcpy(h + 265, "root", 4);
    memcpy(h + 297, "root", 4);
    memset(h + 148, ' ', 8);
    unsigned sum = 0;
    for (int i = 0; i < 512; i++) sum += (uint8_t)h[i];
    octal(h + 148, 7, sum);
    h[155] = ' ';
    t->len += 512;
    if (type != '5' && size) {
        memcpy(t->buf + t->len, data, size);
        memset(t->buf + t->len + size, 0, padded - size);
        t->len += padded;
    }
}

void tar_finish(struct tar_writer *t) {
    tar_reserve(t, 1024);
    if (t->failed) return;
    memset(t->buf + t->len, 0, 1024); // two empty blocks end the archive
    t->len += 1024;
}

// --- checking what goes in ---------------------------------------------------------------

const char *pkg_check_name(const char *name) {
    if (!*name) return "is empty";
    if (strlen(name) > 63) return "is longer than 63 characters";
    if (!((name[0] >= 'a' && name[0] <= 'z') || (name[0] >= 'A' && name[0] <= 'Z') || (name[0] >= '0' && name[0] <= '9')))
        return "must start with a letter or digit";
    for (const char *p = name; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || strchr("._+-", *p)))
            return "may only contain letters, digits and . _ + -";
    return 0;
}

const char *pkg_check_dest(const char *dest) {
    if (!*dest) return "is empty";
    if (strlen(dest) > 100) return "is longer than 100 characters";
    if (dest[0] == '/') return "must be relative to /usr (bin/name, not /usr/bin/name)";
    if (dest[strlen(dest) - 1] == '/') return "names a directory, not a file";
    for (const char *p = dest; *p;) { // no "", "." or ".." components
        size_t n = strcspn(p, "/");
        if (n == 0 || (n == 1 && p[0] == '.') || (n == 2 && p[0] == '.' && p[1] == '.'))
            return "may not contain empty, . or .. parts";
        p += n;
        if (*p) p++;
    }
    if (!strncmp(dest, "lib/pkg/", 8) || !strcmp(dest, "lib/pkg")) return "is pkg's own database";
    for (const char *p = dest; *p; p++)
        if ((unsigned char)*p < ' ' || *p == 0x7f || *p == '\\') return "contains a control character or backslash";
    return 0;
}
