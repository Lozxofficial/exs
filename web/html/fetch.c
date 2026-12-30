// Getting pages, style sheets and pictures: local files, file:// URLs,
// http:// (HTTP/1.1 with redirects and chunked bodies) and data: URLs.
// https needs TLS, which exs doesn't have yet.
#include <errno.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>
#include "image.h"
#include "web_fetch.h"

#define TIMEOUT_MS 15000
#define MAX_BODY (64u << 20)

static char *dupn(const char *s, size_t n) {
    char *d = malloc(n + 1);
    memcpy(d, s, n);
    d[n] = 0;
    return d;
}

static void set_err(char **err, const char *fmt, const char *a, const char *b) {
    if (!err) return;
    char buf[512];
    snprintf(buf, sizeof(buf), fmt, a ? a : "", b ? b : "");
    free(*err);
    *err = dupn(buf, strlen(buf));
}

int web_is_http(const char *url) { return !strncasecmp(url, "http://", 7) || !strncasecmp(url, "https://", 8); }

static int has_scheme(const char *s) {
    const char *c = s;
    while (*c && ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '+' ||
                  *c == '-' || *c == '.'))
        c++;
    return c > s + 1 && *c == ':';
}

// removes "." and ".." segments from a path (in place)
static void normalize(char *path) {
    char *out = path, *p = path;
    int abs = *p == '/';
    char *segs[256];
    int n = 0;
    char *copy = dupn(path, strlen(path));
    for (char *tok = copy; *tok;) {
        while (*tok == '/') tok++;
        if (!*tok) break;
        char *e = strchr(tok, '/');
        if (e) *e = 0;
        if (!strcmp(tok, "..")) {
            if (n) n--;
        } else if (strcmp(tok, ".") && n < 256) {
            segs[n++] = tok;
        }
        if (!e) break;
        tok = e + 1;
    }
    int trailing = strlen(path) && path[strlen(path) - 1] == '/';
    (void)p;
    out[0] = 0;
    if (abs) strcat(out, "/");
    for (int i = 0; i < n; i++) {
        strcat(out, segs[i]);
        if (i < n - 1 || trailing) strcat(out, "/");
    }
    free(copy);
}

char *web_resolve(const char *base, const char *href) {
    while (*href == ' ' || *href == '\t' || *href == '\n') href++;
    if (has_scheme(href)) return dupn(href, strlen(href));
    if (!base || !*base) return dupn(href, strlen(href));
    size_t blen = strlen(base), hlen = strlen(href);
    char *out = malloc(blen + hlen + 4);
    // the base without its fragment
    size_t keep = strcspn(base, "#");
    if (!*href) {
        memcpy(out, base, keep);
        out[keep] = 0;
        return out;
    }
    if (href[0] == '#') {
        memcpy(out, base, keep);
        strcpy(out + keep, href);
        return out;
    }
    // split base into "scheme://host" and path
    const char *path = base;
    size_t origin = 0;
    if (!strncasecmp(base, "http://", 7) || !strncasecmp(base, "https://", 8) || !strncasecmp(base, "file://", 7)) {
        const char *h = strstr(base, "://") + 3;
        const char *slash = strchr(h, '/');
        origin = slash ? (size_t)(slash - base) : blen;
        path = base + origin;
    }
    if (href[0] == '/' && href[1] == '/') { // //host/path keeps the scheme
        const char *colon = strchr(base, ':');
        size_t sl = colon && has_scheme(base) ? (size_t)(colon - base) + 1 : 0;
        memcpy(out, base, sl);
        strcpy(out + sl, href);
        return out;
    }
    memcpy(out, base, origin);
    char *p = out + origin;
    if (href[0] == '/') {
        strcpy(p, href);
    } else if (href[0] == '?') {
        size_t pl = strcspn(path, "?#");
        memcpy(p, path, pl);
        strcpy(p + pl, href);
        return out;
    } else {
        size_t pl = strcspn(path, "?#");
        const char *last = 0;
        for (size_t i = 0; i < pl; i++)
            if (path[i] == '/') last = path + i;
        size_t dl = last ? (size_t)(last - path) + 1 : 0;
        memcpy(p, path, dl);
        if (!dl && origin) p[dl++] = '/';
        strcpy(p + dl, href);
    }
    // normalize the path part, leaving the query alone
    char *q = p + strcspn(p, "?#");
    char *rest = dupn(q, strlen(q));
    *q = 0;
    normalize(p);
    strcat(out, rest);
    free(rest);
    return out;
}

static char *read_file(const char *path, size_t *len, char **err) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        set_err(err, "Can't open %s: %s", path, strerror(errno));
        return 0;
    }
    size_t cap = 65536, n = 0;
    char *buf = malloc(cap + 1);
    for (;;) {
        if (n == cap) {
            if (cap >= MAX_BODY) break;
            cap *= 2;
            buf = realloc(buf, cap + 1);
        }
        size_t k = fread(buf + n, 1, cap - n, f);
        if (!k) break;
        n += k;
    }
    fclose(f);
    buf[n] = 0;
    *len = n;
    return buf;
}

static int dial(const char *host, const char *port, char **err) {
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *res;
    int r = getaddrinfo(host, port, &hints, &res);
    if (r) {
        set_err(err, "Can't find %s: %s", host, gai_strerror(r));
        return -1;
    }
    int fd = -1;
    for (struct addrinfo *a = res; a && fd < 0; a = a->ai_next) {
        fd = socket(a->ai_family, a->ai_socktype, 0);
        if (fd >= 0 && connect(fd, a->ai_addr, a->ai_addrlen) < 0) {
            close(fd);
            fd = -1;
        }
    }
    freeaddrinfo(res);
    if (fd < 0) set_err(err, "Can't connect to %s: %s", host, strerror(errno));
    return fd;
}

static ssize_t read_some(int fd, void *buf, size_t len) {
    struct pollfd p = {fd, POLLIN, 0};
    int r = poll(&p, 1, TIMEOUT_MS);
    if (r == 0) {
        errno = ETIMEDOUT;
        return -1;
    }
    return r < 0 ? -1 : read(fd, buf, len);
}

static const char *header(const char *head, const char *name) {
    size_t k = strlen(name);
    for (const char *l = strstr(head, "\r\n"); l; l = strstr(l + 2, "\r\n")) {
        const char *s = l + 2;
        if (!strncasecmp(s, name, k) && s[k] == ':') {
            s += k + 1;
            while (*s == ' ' || *s == '\t') s++;
            return s;
        }
    }
    return 0;
}

static char *unchunk(char *body, size_t n, size_t *out_len) {
    char *out = malloc(n + 1);
    size_t o = 0, i = 0;
    while (i < n) {
        unsigned long size = strtoul(body + i, 0, 16);
        char *nl = memchr(body + i, '\n', n - i);
        if (!nl) break;
        i = (size_t)(nl - body) + 1;
        if (!size || i + size > n) {
            if (size && i < n) { // a short last chunk: keep what came
                memcpy(out + o, body + i, n - i);
                o += n - i;
            }
            break;
        }
        memcpy(out + o, body + i, size);
        o += size;
        i += size;
        while (i < n && (body[i] == '\r' || body[i] == '\n')) i++;
    }
    out[o] = 0;
    *out_len = o;
    free(body);
    return out;
}

static char *http_get(const char *url, size_t *len, char **final_url, char **content_type, char **err) {
    char *cur = dupn(url, strlen(url));
    for (int redirects = 0; redirects < 8; redirects++) {
        if (!strncasecmp(cur, "https://", 8)) {
            set_err(err, "%s: https needs TLS, which exs doesn't have yet. Try http://%s", cur, cur + 8);
            free(cur);
            return 0;
        }
        const char *h = cur + 7;
        size_t hl = strcspn(h, ":/?#");
        char host[256], port[16] = "80";
        snprintf(host, sizeof(host), "%.*s", (int)hl, h);
        const char *rest = h + hl;
        if (*rest == ':') {
            size_t pl = strcspn(rest + 1, "/?#");
            snprintf(port, sizeof(port), "%.*s", (int)pl, rest + 1);
            rest += 1 + pl;
        }
        char path[2048];
        size_t pathl = strcspn(rest, "#");
        snprintf(path, sizeof(path), "%s%.*s", *rest == '/' ? "" : "/", (int)pathl, rest);
        int fd = dial(host, port, err);
        if (fd < 0) {
            free(cur);
            return 0;
        }
        char req[2600];
        int rl = snprintf(req, sizeof(req),
                          "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: exs-htmlview/1.0\r\nAccept: */*\r\n"
                          "Accept-Encoding: identity\r\nConnection: close\r\n\r\n",
                          path, host);
        if (write(fd, req, (size_t)rl) != rl) {
            set_err(err, "Can't send to %s: %s", host, strerror(errno));
            close(fd);
            free(cur);
            return 0;
        }
        size_t cap = 65536, n = 0;
        char *buf = malloc(cap + 1);
        for (;;) {
            if (n == cap) {
                if (cap >= MAX_BODY) break;
                cap *= 2;
                buf = realloc(buf, cap + 1);
            }
            ssize_t k = read_some(fd, buf + n, cap - n);
            if (k <= 0) break;
            n += (size_t)k;
        }
        close(fd);
        buf[n] = 0;
        char *end = strstr(buf, "\r\n\r\n");
        if (!end || strncmp(buf, "HTTP/", 5)) {
            set_err(err, "%s: not an HTTP answer%s", cur, "");
            free(buf);
            free(cur);
            return 0;
        }
        *end = 0;
        int status = atoi(strchr(buf, ' ') ? strchr(buf, ' ') + 1 : "0");
        const char *loc = header(buf, "Location");
        if (status >= 300 && status < 400 && loc) {
            size_t ll = strcspn(loc, "\r\n");
            char *l = dupn(loc, ll);
            char *next = web_resolve(cur, l);
            free(l);
            free(buf);
            free(cur);
            cur = next;
            continue;
        }
        if (content_type) {
            const char *ct = header(buf, "Content-Type");
            *content_type = ct ? dupn(ct, strcspn(ct, "\r\n;")) : 0;
        }
        int chunked = 0;
        const char *te = header(buf, "Transfer-Encoding");
        if (te && !strncasecmp(te, "chunked", 7)) chunked = 1;
        size_t body_at = (size_t)(end - buf) + 4;
        size_t body_len = n - body_at;
        char *body = dupn(buf + body_at, body_len);
        free(buf);
        if (chunked) body = unchunk(body, body_len, &body_len);
        if (status >= 400 && err) {
            char code[16];
            snprintf(code, sizeof(code), "%d", status);
            set_err(err, "The server answered %s for %s", code, cur);
        }
        *len = body_len;
        if (final_url) *final_url = cur;
        else free(cur);
        return body;
    }
    set_err(err, "%s: too many redirects%s", url, "");
    free(cur);
    return 0;
}

static int b64(int c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+' || c == '-') return 62;
    if (c == '/' || c == '_') return 63;
    return -1;
}

static char *data_url(const char *url, size_t *len) {
    const char *comma = strchr(url, ',');
    if (!comma) return 0;
    int base64 = 0;
    for (const char *p = url; p < comma; p++)
        if (!strncmp(p, ";base64", 7)) base64 = 1;
    const char *s = comma + 1;
    size_t n = strlen(s);
    char *out = malloc(n + 1);
    size_t o = 0;
    if (base64) {
        unsigned acc = 0;
        int bits = 0;
        for (; *s; s++) {
            int v = b64((unsigned char)*s);
            if (v < 0) continue;
            acc = (acc << 6) | (unsigned)v;
            bits += 6;
            if (bits >= 8) {
                bits -= 8;
                out[o++] = (char)((acc >> bits) & 0xFF);
            }
        }
    } else {
        for (; *s; s++) {
            if (*s == '%' && s[1] && s[2]) {
                char hx[3] = {s[1], s[2], 0};
                out[o++] = (char)strtol(hx, 0, 16);
                s += 2;
            } else {
                out[o++] = *s;
            }
        }
    }
    out[o] = 0;
    *len = o;
    return out;
}

static void url_decode_path(char *p) {
    char *o = p;
    for (; *p; p++) {
        if (*p == '%' && p[1] && p[2]) {
            char hx[3] = {p[1], p[2], 0};
            *o++ = (char)strtol(hx, 0, 16);
            p += 2;
        } else {
            *o++ = *p;
        }
    }
    *o = 0;
}

char *web_fetch(const char *url, size_t *len, char **final_url, char **content_type, char **err) {
    if (final_url) *final_url = 0;
    if (content_type) *content_type = 0;
    if (!strncasecmp(url, "data:", 5)) {
        if (final_url) *final_url = dupn(url, strlen(url));
        return data_url(url, len);
    }
    if (web_is_http(url)) return http_get(url, len, final_url, content_type, err);
    const char *path = url;
    if (!strncasecmp(url, "file://", 7)) path = url + 7;
    else if (has_scheme(url)) {
        set_err(err, "%s: exs can't open this kind of address%s", url, "");
        return 0;
    }
    char *p = dupn(path, strcspn(path, "?#"));
    if (!strncasecmp(url, "file://", 7)) url_decode_path(p);
    char *data = read_file(p, len, err);
    if (data && final_url) *final_url = dupn(url, strlen(url));
    free(p);
    return data;
}

struct web_image *web_fetch_image(const char *url) {
    size_t n;
    char *data = web_fetch(url, &n, 0, 0, 0);
    if (!data) return 0;
    struct image img;
    const char *why;
    int r = image_decode((const uint8_t *)data, n, &img, &why);
    free(data);
    if (r) return 0;
    struct web_image *w = malloc(sizeof(*w));
    w->w = img.w;
    w->h = img.h;
    w->px = img.px;
    return w;
}
