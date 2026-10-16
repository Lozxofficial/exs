// gzip compression for making packages: LZ77 matching over a 32 KiB window
// (hash chains of three-byte prefixes) written as one fixed-Huffman DEFLATE
// block (RFC 1951 3.2.6), or as stored blocks when those come out smaller,
// in a gzip wrapper (RFC 1952).
#include <stdlib.h>
#include <string.h>
#include "pkg.h"

#define WINDOW 32768
#define MIN_MATCH 3
#define MAX_MATCH 258
#define HASH_BITS 15
#define MAX_CHAIN 128

struct bits {
    uint8_t *buf;
    size_t len, cap;
    uint32_t acc; // bits not yet written, LSB first
    int n;
    bool failed;
};

static void put_byte(struct bits *b, uint8_t v) {
    if (b->failed) return;
    if (b->len == b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 4096;
        uint8_t *nb = realloc(b->buf, cap);
        if (!nb) {
            b->failed = true;
            return;
        }
        b->buf = nb;
        b->cap = cap;
    }
    b->buf[b->len++] = v;
}

// Appends n bits of v, least significant first (how DEFLATE packs fields).
static void put_bits(struct bits *b, uint32_t v, int n) {
    b->acc |= v << b->n;
    b->n += n;
    while (b->n >= 8) {
        put_byte(b, b->acc);
        b->acc >>= 8;
        b->n -= 8;
    }
}

static void flush_bits(struct bits *b) {
    if (b->n) put_byte(b, b->acc);
    b->acc = 0;
    b->n = 0;
}

// Huffman codes are sent most significant bit first.
static void put_code(struct bits *b, uint32_t code, int len) {
    uint32_t rev = 0;
    for (int i = 0; i < len; i++) rev |= ((code >> i) & 1) << (len - 1 - i);
    put_bits(b, rev, len);
}

static void put_literal(struct bits *b, int sym) {
    if (sym < 144) put_code(b, 0x30 + sym, 8);
    else if (sym < 256) put_code(b, 0x190 + sym - 144, 9);
    else if (sym < 280) put_code(b, sym - 256, 7);
    else put_code(b, 0xC0 + sym - 280, 8);
}

static const uint16_t len_base[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                      31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t len_extra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t dist_base[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                       193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const uint8_t dist_extra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

static void put_match(struct bits *b, int len, int dist) {
    int i = 28;
    while (len_base[i] > len) i--;
    put_literal(b, 257 + i);
    put_bits(b, len - len_base[i], len_extra[i]);
    int d = 29;
    while (dist_base[d] > dist) d--;
    put_code(b, d, 5);
    put_bits(b, dist - dist_base[d], dist_extra[d]);
}

static uint32_t hash3(const uint8_t *p) { return ((p[0] << 10) ^ (p[1] << 5) ^ p[2]) & ((1 << HASH_BITS) - 1); }

// One fixed-Huffman block holding everything. False when out of memory.
static bool compress_fixed(struct bits *b, const uint8_t *in, size_t len) {
    int32_t *head = malloc(sizeof(int32_t) << HASH_BITS);
    int32_t *prev = malloc(sizeof(int32_t) * WINDOW);
    if (!head || !prev) {
        free(head);
        free(prev);
        return false;
    }
    for (int i = 0; i < 1 << HASH_BITS; i++) head[i] = -1;
    put_bits(b, 1, 1); // BFINAL
    put_bits(b, 1, 2); // BTYPE 01: fixed Huffman codes
    size_t i = 0;
    while (i < len) {
        int best = 0, best_dist = 0;
        if (i + MIN_MATCH <= len) {
            uint32_t h = hash3(in + i);
            size_t max = len - i < MAX_MATCH ? len - i : MAX_MATCH;
            int chain = MAX_CHAIN;
            for (int32_t c = head[h]; c >= 0 && i - c <= WINDOW && chain--; c = prev[c % WINDOW]) {
                if (in[c + best] != in[i + best]) continue; // can't beat the best so far
                size_t n = 0;
                while (n < max && in[c + n] == in[i + n]) n++;
                if ((int)n > best) {
                    best = n;
                    best_dist = i - c;
                    if (n == max) break;
                }
            }
        }
        int step = best >= MIN_MATCH ? best : 1;
        if (best >= MIN_MATCH) put_match(b, best, best_dist);
        else put_literal(b, in[i]);
        for (int k = 0; k < step; k++, i++) { // remember every position passed
            if (i + MIN_MATCH > len) continue;
            uint32_t h = hash3(in + i);
            prev[i % WINDOW] = head[h];
            head[h] = i;
        }
    }
    put_literal(b, 256); // end of block
    flush_bits(b);
    free(head);
    free(prev);
    return !b->failed;
}

static void compress_stored(struct bits *b, const uint8_t *in, size_t len) {
    size_t i = 0;
    do {
        size_t n = len - i < 65535 ? len - i : 65535;
        put_bits(b, i + n == len, 1); // BFINAL on the last
        put_bits(b, 0, 2);            // BTYPE 00: stored
        flush_bits(b);
        put_byte(b, n), put_byte(b, n >> 8), put_byte(b, ~n), put_byte(b, ~n >> 8);
        for (size_t k = 0; k < n; k++) put_byte(b, in[i + k]);
        i += n;
    } while (i < len);
}

uint8_t *gzip_compress(const uint8_t *in, size_t len, size_t *out_len) {
    static const uint8_t header[10] = {0x1F, 0x8B, 8, 0, 0, 0, 0, 0, 2, 3}; // deflate, no mtime, max compression, Unix
    struct bits b = {0};
    for (int i = 0; i < 10; i++) put_byte(&b, header[i]);
    // stored costs 5 bytes per 64 KiB; use it when the Huffman block is no smaller
    size_t stored = len + 5 * (len / 65535 + 1);
    if (!compress_fixed(&b, in, len) || b.len - 10 >= stored) {
        b.len = 10;
        b.failed = false;
        b.acc = 0;
        b.n = 0;
        compress_stored(&b, in, len);
    }
    uint32_t crc = crc32(in, len);
    for (int i = 0; i < 4; i++) put_byte(&b, crc >> (8 * i));
    for (int i = 0; i < 4; i++) put_byte(&b, (uint32_t)len >> (8 * i));
    if (b.failed) {
        free(b.buf);
        return 0;
    }
    *out_len = b.len;
    return b.buf;
}
