// pkg: the exs package manager. Shared declarations.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// inflate.c: gzip decompression. Returns a malloc'd buffer, or 0 with a
// message in *err.
uint8_t *gunzip(const uint8_t *in, size_t in_len, size_t *out_len, const char **err);

// sha256.c
void sha256(const void *data, size_t len, uint8_t out[32]);
void sha256_hex(const void *data, size_t len, char out[65]);

// A file inside a package archive (ustar).
struct tar_entry {
    char path[256];
    char type; // '0' file, '5' directory
    uint32_t mode;
    const uint8_t *data;
    size_t size;
};
// tar.c: walks a ustar archive in memory. Returns entries found, or -1.
int tar_list(const uint8_t *tar, size_t len, struct tar_entry **out);

// http.c: whether s is an http:// URL, and fetching one into memory.
// Returns a malloc'd body (NUL-terminated), or 0 with a message in err.
// progress, if given, is called with the bytes received so far.
bool is_url(const char *s);
uint8_t *http_get(const char *url, size_t *len, char *err, size_t errlen, void (*progress)(size_t, void *), void *arg);
