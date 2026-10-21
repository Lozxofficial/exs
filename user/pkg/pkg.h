// pkg: the exs package manager. Shared declarations.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// inflate.c: gzip decompression. Returns a malloc'd buffer, or 0 with a
// message in *err.
uint8_t *gunzip(const uint8_t *in, size_t in_len, size_t *out_len, const char **err);
// The same for a raw DEFLATE stream (RFC 1951), as in zip and jar files.
uint8_t *inflate(const uint8_t *in, size_t in_len, size_t *out_len, const char **err);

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
// Sends data to url with an HTTP PUT (with "Authorization: Bearer token"
// when token is set). Returns the HTTP status with the server's answer in
// msg, or -1 with why it could not be sent.
int http_put(const char *url, const char *token, const void *data, size_t len, char *msg, size_t msglen);

// inflate.c: the gzip CRC-32
uint32_t crc32(const uint8_t *p, size_t n);

// deflate.c: gzip compression (LZ77 with fixed Huffman codes, or stored
// blocks when that is smaller). Returns a malloc'd buffer, or 0 when out of memory.
uint8_t *gzip_compress(const uint8_t *in, size_t len, size_t *out_len);

// build.c: making packages.
struct pkg_file {
    char src[512];  // where the file is now
    char dest[256]; // where it installs, relative to /usr (bin/hello)
};
struct pkg_spec {
    char name[64], version[32], description[256], depends[512];
    struct pkg_file *files;
    int nfiles;
};
// Checks a name, version, or install path; returns 0, or why it is not valid.
const char *pkg_check_name(const char *name);
const char *pkg_check_dest(const char *dest);
// Adds a file (or every file under a directory) to install at dest.
bool pkg_spec_add(struct pkg_spec *s, const char *src, const char *dest, char *err, size_t errlen);
void pkg_spec_free(struct pkg_spec *s);
// Reads a package source directory: DIR/PKGINFO ("key: value" lines: name,
// version, description, depends) and the files under DIR/files, laid out
// relative to /usr. The same layout tools/mkrepo.py builds from.
bool pkg_spec_load(struct pkg_spec *s, const char *dir, char *err, size_t errlen);
// Writes the spec back as DIR/PKGINFO (files are not copied).
// Builds the package: a gzip'd ustar archive with .PKGINFO first. Returns a
// malloc'd buffer, or 0 with why in err.
uint8_t *pkg_build(const struct pkg_spec *s, size_t *len, char *err, size_t errlen);
// ustar writing (build.c), for the archive pkg_build makes.
struct tar_writer {
    uint8_t *buf;
    size_t len, cap;
    bool failed; // out of memory, or a path too long for ustar
};
void tar_add(struct tar_writer *t, const char *path, char type, uint32_t mode, const void *data, size_t size);
void tar_finish(struct tar_writer *t);
