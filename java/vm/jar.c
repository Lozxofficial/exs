// Jar (zip) files: the central directory, and entries stored or compressed
// with DEFLATE (inflate() from pkg's inflate.c).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "jvm.h"
#include "../../user/pkg/pkg.h"

typedef struct {
    char *name;
    uint32_t offset, csize, size;
    uint16_t method;
} Entry;

struct Jar {
    uint8_t *data;
    size_t len;
    Entry *entries;
    int n;
};

static uint16_t le16(const uint8_t *p) {
    return p[0] | p[1] << 8;
}
static uint32_t le32(const uint8_t *p) {
    return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static int by_name(const void *a, const void *b) {
    return strcmp(((const Entry *)a)->name, ((const Entry *)b)->name);
}

Jar *jar_open(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (len < 22) {
        fclose(f);
        return 0;
    }
    uint8_t *data = xmalloc(len);
    if (fread(data, 1, len, f) != (size_t)len) {
        fclose(f);
        free(data);
        return 0;
    }
    fclose(f);
    // the end of central directory record, before an optional comment
    long eocd = -1;
    for (long i = len - 22; i >= 0 && i >= len - 22 - 65535; i--)
        if (le32(data + i) == 0x06054b50) {
            eocd = i;
            break;
        }
    if (eocd < 0) {
        free(data);
        return 0;
    }
    int count = le16(data + eocd + 10);
    uint32_t cd = le32(data + eocd + 16);
    Jar *j = xcalloc(1, sizeof(Jar));
    j->data = data;
    j->len = len;
    j->entries = xcalloc(count ? count : 1, sizeof(Entry));
    size_t p = cd;
    for (int i = 0; i < count; i++) {
        if (p + 46 > (size_t)len || le32(data + p) != 0x02014b50) break;
        uint16_t nlen = le16(data + p + 28), xlen = le16(data + p + 30), clen = le16(data + p + 32);
        if (p + 46 + nlen > (size_t)len) break;
        Entry *e = &j->entries[j->n++];
        e->method = le16(data + p + 10);
        e->csize = le32(data + p + 20);
        e->size = le32(data + p + 24);
        e->offset = le32(data + p + 42);
        e->name = xmalloc(nlen + 1);
        memcpy(e->name, data + p + 46, nlen);
        e->name[nlen] = 0;
        p += 46 + nlen + xlen + clen;
    }
    qsort(j->entries, j->n, sizeof(Entry), by_name);
    return j;
}

// The contents of an entry (malloc'd), or 0 when there is none.
uint8_t *jar_get(Jar *j, const char *name, size_t *len) {
    Entry key = {.name = (char *)name};
    Entry *e = bsearch(&key, j->entries, j->n, sizeof(Entry), by_name);
    if (!e) return 0;
    size_t p = e->offset;
    if (p + 30 > j->len || le32(j->data + p) != 0x04034b50) return 0;
    p += 30 + le16(j->data + p + 26) + le16(j->data + p + 28);
    if (p + e->csize > j->len) return 0;
    if (e->method == 0) {
        uint8_t *out = xmalloc(e->size + 1);
        memcpy(out, j->data + p, e->size);
        *len = e->size;
        return out;
    }
    if (e->method != 8) return 0;
    const char *err;
    uint8_t *out = inflate(j->data + p, e->csize, len, &err);
    if (out && *len != e->size) {
        free(out);
        return 0;
    }
    return out;
}
