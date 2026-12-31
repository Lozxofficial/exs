// Class file and jar output.
#include <stdlib.h>
#include <string.h>
#include "csc.h"
#include "../user/pkg/pkg.h"

typedef struct {
    uint8_t *buf;
    int len, cap;
} Bytes;

static void bgrow(Bytes *b, int n) {
    if (b->len + n > b->cap) {
        while (b->len + n > b->cap) b->cap = b->cap ? b->cap * 2 : 256;
        b->buf = xrealloc(b->buf, b->cap);
    }
}
static void b1(Bytes *b, int v) {
    bgrow(b, 1);
    b->buf[b->len++] = v;
}
static void b2(Bytes *b, int v) {
    b1(b, v >> 8);
    b1(b, v);
}
static void b4(Bytes *b, uint32_t v) {
    b2(b, v >> 16);
    b2(b, v);
}
static void bmem(Bytes *b, const void *p, int n) {
    bgrow(b, n);
    memcpy(b->buf + b->len, p, n);
    b->len += n;
}

typedef struct {
    char *key; // tag + contents, for deduplication
    int keylen;
    int index;
} CpEntry;

struct ClassWriter {
    Bytes pool;
    int pool_count;
    CpEntry *entries;
    int nentries, cap;
    int *hash;
    int hcap;
    int this_class, super_class, access;
    VEC(int) ifaces;
    Bytes fields, methods;
    int nfields, nmethods;
    Bytes bootstrap;
    int nbootstrap;
    int signature;
    int source;
};

ClassWriter *cw_new(const char *name, const char *super, int access) {
    ClassWriter *cw = xcalloc(1, sizeof(ClassWriter));
    cw->pool_count = 1;
    cw->access = access;
    cw->this_class = cp_class(cw, name);
    cw->super_class = super ? cp_class(cw, super) : 0;
    return cw;
}

void cw_add_iface(ClassWriter *cw, const char *name) {
    vpush(cw->ifaces, cp_class(cw, name));
}

static uint32_t hash_bytes(const char *s, int n) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < n; i++) h = (h ^ (uint8_t)s[i]) * 16777619u;
    return h;
}

// Finds or adds an entry; `key` is the tag byte and the entry's bytes.
static int cp_add(ClassWriter *cw, const char *key, int keylen, int slots) {
    if (cw->hcap == 0 || cw->nentries * 2 >= cw->hcap) {
        int ncap = cw->hcap ? cw->hcap * 2 : 256;
        int *nh = xmalloc(ncap * sizeof(int));
        for (int i = 0; i < ncap; i++) nh[i] = -1;
        for (int i = 0; i < cw->nentries; i++) {
            uint32_t h = hash_bytes(cw->entries[i].key, cw->entries[i].keylen) & (ncap - 1);
            while (nh[h] >= 0) h = (h + 1) & (ncap - 1);
            nh[h] = i;
        }
        free(cw->hash);
        cw->hash = nh;
        cw->hcap = ncap;
    }
    uint32_t h = hash_bytes(key, keylen) & (cw->hcap - 1);
    while (cw->hash[h] >= 0) {
        CpEntry *e = &cw->entries[cw->hash[h]];
        if (e->keylen == keylen && !memcmp(e->key, key, keylen)) return e->index;
        h = (h + 1) & (cw->hcap - 1);
    }
    if (cw->nentries == cw->cap) {
        cw->cap = cw->cap ? cw->cap * 2 : 64;
        cw->entries = xrealloc(cw->entries, cw->cap * sizeof(CpEntry));
    }
    CpEntry *e = &cw->entries[cw->nentries];
    e->key = xmalloc(keylen);
    memcpy(e->key, key, keylen);
    e->keylen = keylen;
    e->index = cw->pool_count;
    cw->hash[h] = cw->nentries++;
    cw->pool_count += slots;
    if (cw->pool_count > 65535) fatal("constant pool too large");
    bmem(&cw->pool, key, keylen);
    return e->index;
}

// Java's "modified UTF-8": U+0000 is two bytes, characters past the BMP
// are surrogate pairs of three bytes each.
static Bytes modified_utf8(const char *s, int n) {
    Bytes b = {0};
    const unsigned char *p = (const unsigned char *)s, *end = p + n;
    while (p < end) {
        uint32_t c = *p;
        if (c == 0) {
            b1(&b, 0xC0);
            b1(&b, 0x80);
            p++;
            continue;
        }
        if (c >= 0xF0 && p + 3 < end + 1 && p + 3 <= end) {
            uint32_t cp = (c & 7) << 18 | (p[1] & 63) << 12 | (p[2] & 63) << 6 | (p[3] & 63);
            p += 4;
            cp -= 0x10000;
            uint32_t hi = 0xD800 + (cp >> 10), lo = 0xDC00 + (cp & 0x3FF);
            uint32_t u[2] = {hi, lo};
            for (int i = 0; i < 2; i++) {
                b1(&b, 0xE0 | u[i] >> 12);
                b1(&b, 0x80 | (u[i] >> 6 & 63));
                b1(&b, 0x80 | (u[i] & 63));
            }
            continue;
        }
        b1(&b, c);
        p++;
    }
    return b;
}

static int cp_utf8n(ClassWriter *cw, const char *s, int n) {
    Bytes m = modified_utf8(s, n);
    Bytes k = {0};
    b1(&k, 1);
    b2(&k, m.len);
    bmem(&k, m.buf, m.len);
    int r = cp_add(cw, (char *)k.buf, k.len, 1);
    free(k.buf);
    free(m.buf);
    return r;
}

int cp_utf8(ClassWriter *cw, const char *s) {
    return cp_utf8n(cw, s, strlen(s));
}

static int cp_ref1(ClassWriter *cw, int tag, int a) {
    char k[3] = {tag, a >> 8, a};
    return cp_add(cw, k, 3, 1);
}
static int cp_ref2(ClassWriter *cw, int tag, int a, int b) {
    char k[5] = {tag, a >> 8, a, b >> 8, b};
    return cp_add(cw, k, 5, 1);
}

int cp_class(ClassWriter *cw, const char *name) {
    return cp_ref1(cw, 7, cp_utf8(cw, name));
}
int cp_string(ClassWriter *cw, const char *s, int len) {
    return cp_ref1(cw, 8, cp_utf8n(cw, s, len));
}
int cp_int(ClassWriter *cw, int32_t v) {
    char k[5] = {3, v >> 24, v >> 16, v >> 8, v};
    return cp_add(cw, k, 5, 1);
}
int cp_float(ClassWriter *cw, float f) {
    uint32_t v;
    memcpy(&v, &f, 4);
    char k[5] = {4, v >> 24, v >> 16, v >> 8, v};
    return cp_add(cw, k, 5, 1);
}
int cp_long(ClassWriter *cw, int64_t v) {
    char k[9] = {5};
    for (int i = 0; i < 8; i++) k[1 + i] = v >> (56 - 8 * i);
    return cp_add(cw, k, 9, 2);
}
int cp_double(ClassWriter *cw, double d) {
    uint64_t v;
    memcpy(&v, &d, 8);
    char k[9] = {6};
    for (int i = 0; i < 8; i++) k[1 + i] = v >> (56 - 8 * i);
    return cp_add(cw, k, 9, 2);
}
int cp_nametype(ClassWriter *cw, const char *name, const char *desc) {
    return cp_ref2(cw, 12, cp_utf8(cw, name), cp_utf8(cw, desc));
}
int cp_field(ClassWriter *cw, const char *cls, const char *name, const char *desc) {
    return cp_ref2(cw, 9, cp_class(cw, cls), cp_nametype(cw, name, desc));
}
int cp_method(ClassWriter *cw, const char *cls, const char *name, const char *desc, bool iface) {
    return cp_ref2(cw, iface ? 11 : 10, cp_class(cw, cls), cp_nametype(cw, name, desc));
}
int cp_methodhandle(ClassWriter *cw, int kind, int ref) {
    char k[4] = {15, kind, ref >> 8, ref};
    return cp_add(cw, k, 4, 1);
}
int cp_methodtype(ClassWriter *cw, const char *desc) {
    return cp_ref1(cw, 16, cp_utf8(cw, desc));
}
int cp_indy(ClassWriter *cw, int bsm, const char *name, const char *desc) {
    return cp_ref2(cw, 18, bsm, cp_nametype(cw, name, desc));
}

int cw_bootstrap(ClassWriter *cw, int mh, int *args, int nargs) {
    b2(&cw->bootstrap, mh);
    b2(&cw->bootstrap, nargs);
    for (int i = 0; i < nargs; i++) b2(&cw->bootstrap, args[i]);
    return cw->nbootstrap++;
}

void cw_field(ClassWriter *cw, int access, const char *name, const char *desc, int cv) {
    Bytes *b = &cw->fields;
    b2(b, access);
    b2(b, cp_utf8(cw, name));
    b2(b, cp_utf8(cw, desc));
    if (cv) {
        b2(b, 1);
        b2(b, cp_utf8(cw, "ConstantValue"));
        b4(b, 2);
        b2(b, cv);
    } else b2(b, 0);
    cw->nfields++;
}

void cw_method(ClassWriter *cw, int access, const char *name, const char *desc, Code *code,
               const char *signature) {
    Bytes *b = &cw->methods;
    b2(b, access);
    b2(b, cp_utf8(cw, name));
    b2(b, cp_utf8(cw, desc));
    int nattr = (code ? 1 : 0) + (signature ? 1 : 0);
    b2(b, nattr);
    if (code) {
        if (code->len > 65535) fatal("method %s is too large", name);
        int lnt = code->nlines ? 8 + 4 * code->nlines : 0;
        b2(b, cp_utf8(cw, "Code"));
        b4(b, 12 + code->len + 8 * code->nex + lnt);
        b2(b, code->max_stack);
        b2(b, code->max_locals);
        b4(b, code->len);
        bmem(b, code->buf, code->len);
        b2(b, code->nex);
        for (int i = 0; i < code->nex; i++) {
            b2(b, code->ex[i].start);
            b2(b, code->ex[i].end);
            b2(b, code->ex[i].handler);
            b2(b, code->ex[i].type);
        }
        b2(b, code->nlines ? 1 : 0);
        if (code->nlines) {
            b2(b, cp_utf8(cw, "LineNumberTable"));
            b4(b, 2 + 4 * code->nlines);
            b2(b, code->nlines);
            for (int i = 0; i < code->nlines; i++) {
                b2(b, code->lines[i].pc);
                b2(b, code->lines[i].line);
            }
        }
    }
    if (signature) {
        b2(b, cp_utf8(cw, "Signature"));
        b4(b, 2);
        b2(b, cp_utf8(cw, signature));
    }
    cw->nmethods++;
}

void cw_set_signature(ClassWriter *cw, const char *sig) {
    cw->signature = cp_utf8(cw, sig);
}

void cw_set_source(ClassWriter *cw, const char *file) {
    const char *s = strrchr(file, '/');
    cw->source = cp_utf8(cw, s ? s + 1 : file);
}

uint8_t *cw_finish(ClassWriter *cw, size_t *len) {
    int bsattr = cw->nbootstrap ? cp_utf8(cw, "BootstrapMethods") : 0;
    int sigattr = cw->signature ? cp_utf8(cw, "Signature") : 0;
    int srcattr = cw->source ? cp_utf8(cw, "SourceFile") : 0;
    Bytes b = {0};
    b4(&b, 0xCAFEBABE);
    b2(&b, 0);
    b2(&b, 49);
    b2(&b, cw->pool_count);
    bmem(&b, cw->pool.buf, cw->pool.len);
    b2(&b, cw->access);
    b2(&b, cw->this_class);
    b2(&b, cw->super_class);
    b2(&b, cw->ifaces.len);
    for (int i = 0; i < cw->ifaces.len; i++) b2(&b, cw->ifaces.data[i]);
    b2(&b, cw->nfields);
    bmem(&b, cw->fields.buf, cw->fields.len);
    b2(&b, cw->nmethods);
    bmem(&b, cw->methods.buf, cw->methods.len);
    b2(&b, (bsattr ? 1 : 0) + (sigattr ? 1 : 0) + (srcattr ? 1 : 0));
    if (bsattr) {
        b2(&b, bsattr);
        b4(&b, 2 + cw->bootstrap.len);
        b2(&b, cw->nbootstrap);
        bmem(&b, cw->bootstrap.buf, cw->bootstrap.len);
    }
    if (sigattr) {
        b2(&b, sigattr);
        b4(&b, 2);
        b2(&b, cw->signature);
    }
    if (srcattr) {
        b2(&b, srcattr);
        b4(&b, 2);
        b2(&b, cw->source);
    }
    *len = b.len;
    return b.buf;
}

// ---------------- zip ----------------

typedef struct {
    char *name;
    uint32_t crc, csize, size, offset;
    uint16_t method;
} ZipEntry;

struct Zip {
    Bytes data;
    VEC(ZipEntry) entries;
};

Zip *zip_new(void) {
    return xcalloc(1, sizeof(Zip));
}

bool zip_has(Zip *z, const char *name) {
    for (int i = 0; i < z->entries.len; i++)
        if (!strcmp(z->entries.data[i].name, name)) return true;
    return false;
}

static void le2(Bytes *b, int v) {
    b1(b, v);
    b1(b, v >> 8);
}
static void le4(Bytes *b, uint32_t v) {
    le2(b, v);
    le2(b, v >> 16);
}

static void local_header(Zip *z, ZipEntry *e) {
    Bytes *b = &z->data;
    le4(b, 0x04034b50);
    le2(b, 20);
    le2(b, 0x800); // UTF-8 names
    le2(b, e->method);
    le2(b, 0);
    le2(b, 0x21); // 1980-01-01
    le4(b, e->crc);
    le4(b, e->csize);
    le4(b, e->size);
    le2(b, strlen(e->name));
    le2(b, 0);
    bmem(b, e->name, strlen(e->name));
}

void zip_add(Zip *z, const char *name, const uint8_t *data, size_t len) {
    ZipEntry e = {xstrdup(name), crc32(data, len), len, len, z->data.len, 0};
    local_header(z, &e);
    bmem(&z->data, data, len);
    vpush(z->entries, e);
}

void zip_add_raw(Zip *z, const char *name, const uint8_t *cdata, size_t clen, uint32_t crc,
                 uint32_t csize, uint32_t size, uint16_t method) {
    ZipEntry e = {xstrdup(name), crc, csize, size, z->data.len, method};
    local_header(z, &e);
    bmem(&z->data, cdata, clen);
    vpush(z->entries, e);
}

bool zip_write(Zip *z, const char *path) {
    Bytes *b = &z->data;
    uint32_t cd = b->len;
    for (int i = 0; i < z->entries.len; i++) {
        ZipEntry *e = &z->entries.data[i];
        le4(b, 0x02014b50);
        le2(b, 20);
        le2(b, 20);
        le2(b, 0x800);
        le2(b, e->method);
        le2(b, 0);
        le2(b, 0x21);
        le4(b, e->crc);
        le4(b, e->csize);
        le4(b, e->size);
        le2(b, strlen(e->name));
        le2(b, 0);
        le2(b, 0);
        le2(b, 0);
        le2(b, 0);
        le4(b, 0);
        le4(b, e->offset);
        bmem(b, e->name, strlen(e->name));
    }
    uint32_t cdlen = b->len - cd;
    le4(b, 0x06054b50);
    le2(b, 0);
    le2(b, 0);
    le2(b, z->entries.len);
    le2(b, z->entries.len);
    le4(b, cdlen);
    le4(b, cd);
    le2(b, 0);
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    bool ok = fwrite(b->buf, 1, b->len, f) == (size_t)b->len;
    return fclose(f) == 0 && ok;
}
