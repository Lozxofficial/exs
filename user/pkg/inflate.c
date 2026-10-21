// gzip / DEFLATE decompression (RFC 1951 and 1952), for package archives.
#include <stdlib.h>
#include <string.h>
#include "pkg.h"

struct in {
    const uint8_t *p, *end;
    uint32_t bits; // bit buffer, least significant first
    int nbits;
    int overrun;
};

struct out {
    uint8_t *buf;
    size_t len, cap;
};

static uint32_t getbits(struct in *s, int n) {
    while (s->nbits < n) {
        uint32_t byte = 0;
        if (s->p < s->end) byte = *s->p++;
        else s->overrun = 1;
        s->bits |= byte << s->nbits;
        s->nbits += 8;
    }
    uint32_t v = s->bits & ((1u << n) - 1);
    s->bits >>= n;
    s->nbits -= n;
    return v;
}

static int put(struct out *o, uint8_t c) {
    if (o->len == o->cap) {
        size_t cap = o->cap ? o->cap * 2 : 65536;
        uint8_t *b = realloc(o->buf, cap);
        if (!b) return -1;
        o->buf = b;
        o->cap = cap;
    }
    o->buf[o->len++] = c;
    return 0;
}

// Canonical Huffman code: counts per length and symbols sorted by code.
struct huff {
    uint16_t count[16];
    uint16_t symbol[288];
};

static int build(struct huff *h, const uint8_t *lengths, int n) {
    memset(h->count, 0, sizeof(h->count));
    for (int i = 0; i < n; i++) h->count[lengths[i]]++;
    h->count[0] = 0;
    uint16_t offs[16];
    offs[1] = 0;
    for (int len = 1; len < 15; len++) offs[len + 1] = offs[len] + h->count[len];
    for (int i = 0; i < n; i++)
        if (lengths[i]) h->symbol[offs[lengths[i]]++] = i;
    return 0;
}

// Reads one symbol bit by bit (codes are stored most significant bit first).
static int decode(struct in *s, const struct huff *h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len < 16; len++) {
        code |= getbits(s, 1);
        if (s->overrun) return -1; // past the end: the zero bits are not data
        int count = h->count[len];
        if (code - count < first) return h->symbol[index + (code - first)];
        index += count;
        first = (first + count) << 1;
        code <<= 1;
    }
    return -1;
}

static const uint16_t len_base[] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                    31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t len_extra[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t dist_base[] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                     193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const uint8_t dist_extra[] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

static int codes(struct in *s, struct out *o, const struct huff *lit, const struct huff *dist) {
    for (;;) {
        int sym = decode(s, lit);
        if (sym < 0) return -1;
        if (sym < 256) {
            if (put(o, sym)) return -1;
            continue;
        }
        if (sym == 256) return 0;
        sym -= 257;
        if (sym >= 29) return -1;
        int len = len_base[sym] + getbits(s, len_extra[sym]);
        int ds = decode(s, dist);
        if (ds < 0 || ds >= 30) return -1;
        size_t d = dist_base[ds] + getbits(s, dist_extra[ds]);
        if (d > o->len || s->overrun) return -1;
        while (len--)
            if (put(o, o->buf[o->len - d])) return -1;
    }
}

static int fixed(struct in *s, struct out *o) {
    static struct huff lit, dist;
    static int ready;
    if (!ready) {
        uint8_t l[288];
        int i = 0;
        for (; i < 144; i++) l[i] = 8;
        for (; i < 256; i++) l[i] = 9;
        for (; i < 280; i++) l[i] = 7;
        for (; i < 288; i++) l[i] = 8;
        build(&lit, l, 288);
        for (i = 0; i < 30; i++) l[i] = 5;
        build(&dist, l, 30);
        ready = 1;
    }
    return codes(s, o, &lit, &dist);
}

static int dynamic(struct in *s, struct out *o) {
    static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    int nlen = getbits(s, 5) + 257, ndist = getbits(s, 5) + 1, ncode = getbits(s, 4) + 4;
    if (nlen > 286 || ndist > 30) return -1;
    uint8_t lengths[320] = {0};
    for (int i = 0; i < ncode; i++) lengths[order[i]] = getbits(s, 3);
    struct huff lencode, lit, dist;
    build(&lencode, lengths, 19);
    int i = 0;
    while (i < nlen + ndist) {
        int sym = decode(s, &lencode);
        if (sym < 0) return -1;
        if (sym < 16) {
            lengths[i++] = sym;
            continue;
        }
        int rep, val = 0;
        if (sym == 16) {
            if (!i) return -1;
            val = lengths[i - 1];
            rep = 3 + getbits(s, 2);
        } else if (sym == 17) {
            rep = 3 + getbits(s, 3);
        } else {
            rep = 11 + getbits(s, 7);
        }
        if (i + rep > nlen + ndist) return -1;
        while (rep--) lengths[i++] = val;
    }
    build(&lit, lengths, nlen);
    build(&dist, lengths + nlen, ndist);
    return codes(s, o, &lit, &dist);
}

// The DEFLATE blocks from s->p on, into o; -1 on corrupt data.
static int blocks(struct in *s, struct out *o) {
    int last, r = 0;
    do {
        last = getbits(s, 1);
        int type = getbits(s, 2);
        if (type == 0) { // stored: byte aligned length, then raw bytes
            s->bits = 0;
            s->nbits = 0;
            if (s->end - s->p < 4) return -1;
            uint16_t n = s->p[0] | s->p[1] << 8, nn = s->p[2] | s->p[3] << 8;
            s->p += 4;
            if ((uint16_t)~n != nn || s->end - s->p < n) return -1;
            for (int i = 0; i < n && !r; i++) r = put(o, *s->p++);
        } else if (type == 1) {
            r = fixed(s, o);
        } else if (type == 2) {
            r = dynamic(s, o);
        } else {
            r = -1;
        }
    } while (!last && !r && !s->overrun);
    return r;
}

uint32_t crc32(const uint8_t *p, size_t n) {
    static uint32_t table[256];
    if (!table[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320 ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
    uint32_t c = ~0u;
    while (n--) c = table[(c ^ *p++) & 0xFF] ^ (c >> 8);
    return ~c;
}

uint8_t *gunzip(const uint8_t *in, size_t len, size_t *out_len, const char **err) {
    if (len < 18 || in[0] != 0x1F || in[1] != 0x8B || in[2] != 8) {
        *err = "not a gzip file";
        return 0;
    }
    uint8_t flags = in[3];
    size_t pos = 10;
    if (flags & 4) pos += 2 + (in[10] | in[11] << 8); // FEXTRA
    if (flags & 8)
        while (pos < len && in[pos++]) { // FNAME
        }
    if (flags & 16)
        while (pos < len && in[pos++]) { // FCOMMENT
        }
    if (flags & 2) pos += 2; // FHCRC
    if (pos >= len - 8) {
        *err = "truncated gzip header";
        return 0;
    }
    struct in s = {in + pos, in + len - 8, 0, 0, 0};
    struct out o = {0, 0, 0};
    int r = blocks(&s, &o);
    const uint8_t *t = in + len - 8;
    uint32_t want_crc = t[0] | t[1] << 8 | t[2] << 16 | (uint32_t)t[3] << 24;
    uint32_t want_len = t[4] | t[5] << 8 | t[6] << 16 | (uint32_t)t[7] << 24;
    if (r || s.overrun) {
        *err = "corrupt compressed data";
    } else if ((uint32_t)o.len != want_len || crc32(o.buf, o.len) != want_crc) {
        *err = "checksum mismatch in compressed data";
        r = -1;
    }
    if (r || s.overrun) {
        free(o.buf);
        return 0;
    }
    *out_len = o.len;
    return o.buf ? o.buf : malloc(1);
}

uint8_t *inflate(const uint8_t *in, size_t len, size_t *out_len, const char **err) {
    struct in s = {in, in + len, 0, 0, 0};
    struct out o = {0, 0, 0};
    if (blocks(&s, &o) || s.overrun) {
        free(o.buf);
        *err = "corrupt compressed data";
        return 0;
    }
    *out_len = o.len;
    return o.buf ? o.buf : malloc(1);
}
