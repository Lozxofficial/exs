// A small HTTP/1.0 client for fetching repository indexes and packages.
#include <errno.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>
#include "pkg.h"

#define TIMEOUT_MS 15000 // for the server to send anything at all

bool is_url(const char *s) { return !strncmp(s, "http://", 7); }

// Splits http://host[:port]/path. Returns false if it is not such a URL.
static bool parse_url(const char *url, char *host, size_t hsize, char *port, size_t psize, const char **path) {
    if (!is_url(url)) return false;
    const char *h = url + 7, *end = h + strcspn(h, ":/");
    if (end == h || (size_t)(end - h) >= hsize) return false;
    snprintf(host, hsize, "%.*s", (int)(end - h), h);
    snprintf(port, psize, "80");
    if (*end == ':') {
        const char *p = end + 1, *pe = p + strcspn(p, "/");
        if (pe == p || (size_t)(pe - p) >= psize) return false;
        snprintf(port, psize, "%.*s", (int)(pe - p), p);
        end = pe;
    }
    *path = *end ? end : "/";
    return true;
}

static int dial(const char *host, const char *port, char *err, size_t errlen) {
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *res;
    int r = getaddrinfo(host, port, &hints, &res);
    if (r) {
        snprintf(err, errlen, "%s: %s", host, gai_strerror(r));
        return -1;
    }
    int fd = -1, saved = 0;
    for (struct addrinfo *a = res; a && fd < 0; a = a->ai_next) {
        fd = socket(a->ai_family, a->ai_socktype, 0);
        if (fd < 0) {
            saved = errno;
            continue;
        }
        if (connect(fd, a->ai_addr, a->ai_addrlen) < 0) {
            saved = errno;
            close(fd);
            fd = -1;
        }
    }
    freeaddrinfo(res);
    if (fd < 0) snprintf(err, errlen, "%s:%s: %s", host, port, strerror(saved));
    return fd;
}

static bool send_all(int fd, const char *s, size_t len) {
    while (len) {
        ssize_t n = write(fd, s, len);
        if (n <= 0) return false;
        s += n;
        len -= n;
    }
    return true;
}

// Reads the whole response (the server closes the connection at the end).
static char *read_all(int fd, size_t *len, char *err, size_t errlen, void (*progress)(size_t, void *), void *arg) {
    size_t cap = 65536, got = 0;
    char *buf = malloc(cap + 1);
    if (!buf) return 0;
    for (;;) {
        struct pollfd p = {fd, POLLIN, 0};
        int r = poll(&p, 1, TIMEOUT_MS);
        if (r == 0) {
            snprintf(err, errlen, "the server stopped answering");
            free(buf);
            return 0;
        }
        if (got == cap) {
            char *nb = realloc(buf, cap * 2 + 1);
            if (!nb) {
                snprintf(err, errlen, "out of memory");
                free(buf);
                return 0;
            }
            buf = nb;
            cap *= 2;
        }
        ssize_t n = read(fd, buf + got, cap - got);
        if (n < 0) {
            snprintf(err, errlen, "%s", strerror(errno));
            free(buf);
            return 0;
        }
        if (n == 0) break;
        got += n;
        if (progress) progress(got, arg);
    }
    buf[got] = 0;
    *len = got;
    return buf;
}

uint8_t *http_get(const char *url, size_t *out_len, char *err, size_t errlen, void (*progress)(size_t, void *),
                  void *arg) {
    char current[1024];
    snprintf(current, sizeof(current), "%s", url);
    for (int redirects = 0; redirects < 4; redirects++) {
        char host[256], port[8], req[1400];
        const char *path;
        if (!parse_url(current, host, sizeof(host), port, sizeof(port), &path)) {
            snprintf(err, errlen, "%s: not an http:// address", current);
            return 0;
        }
        int fd = dial(host, port, err, errlen);
        if (fd < 0) return 0;
        int n = snprintf(req, sizeof(req),
                         "GET %s HTTP/1.0\r\nHost: %s%s%s\r\nUser-Agent: exs-pkg/1.0\r\nConnection: close\r\n\r\n",
                         path, host, strcmp(port, "80") ? ":" : "", strcmp(port, "80") ? port : "");
        if (!send_all(fd, req, n)) {
            snprintf(err, errlen, "%s: %s", host, strerror(errno));
            close(fd);
            return 0;
        }
        size_t len;
        char *resp = read_all(fd, &len, err, errlen, progress, arg);
        close(fd);
        if (!resp) return 0;

        char *body = strstr(resp, "\r\n\r\n");
        int status = 0;
        if (!body || sscanf(resp, "HTTP/%*d.%*d %d", &status) != 1) {
            snprintf(err, errlen, "%s: not an HTTP response", host);
            free(resp);
            return 0;
        }
        *body = 0;
        body += 4;
        size_t body_len = len - (body - resp);
        long content_length = -1;
        char location[1024] = "";
        for (char *save, *line = strtok_r(resp, "\r\n", &save); line; line = strtok_r(0, "\r\n", &save)) {
            if (!strncasecmp(line, "Content-Length:", 15)) content_length = atol(line + 15);
            else if (!strncasecmp(line, "Location:", 9)) snprintf(location, sizeof(location), "%s", line + 9 + strspn(line + 9, " "));
        }
        if ((status == 301 || status == 302 || status == 303 || status == 307 || status == 308) && location[0]) {
            if (location[0] == '/') { // same server
                char base[1024];
                snprintf(base, sizeof(base), "http://%s:%s%s", host, port, location);
                snprintf(current, sizeof(current), "%s", base);
            } else {
                snprintf(current, sizeof(current), "%s", location);
            }
            free(resp);
            continue;
        }
        if (status != 200) {
            char *reason = strchr(resp, ' ');
            reason = reason ? strchr(reason + 1, ' ') : 0;
            snprintf(err, errlen, "%s: HTTP %d%s", current, status, reason ? reason : "");
            free(resp);
            return 0;
        }
        if (content_length >= 0 && (size_t)content_length != body_len) {
            snprintf(err, errlen, "%s: the download was cut short (%zu of %ld bytes)", current, body_len,
                     content_length);
            free(resp);
            return 0;
        }
        uint8_t *out = malloc(body_len + 1);
        if (out) {
            memcpy(out, body, body_len);
            out[body_len] = 0;
            *out_len = body_len;
        } else {
            snprintf(err, errlen, "out of memory");
        }
        free(resp);
        return out;
    }
    snprintf(err, errlen, "%s: too many redirects", url);
    return 0;
}

int http_put(const char *url, const char *token, const void *data, size_t len, char *msg, size_t msglen) {
    char host[256], port[8], head[1600];
    const char *path;
    if (!parse_url(url, host, sizeof(host), port, sizeof(port), &path)) {
        snprintf(msg, msglen, "%s: not an http:// address", url);
        return -1;
    }
    int fd = dial(host, port, msg, msglen);
    if (fd < 0) return -1;
    int n = snprintf(head, sizeof(head),
                     "PUT %s HTTP/1.0\r\nHost: %s%s%s\r\nUser-Agent: exs-pkg/1.0\r\nContent-Type: "
                     "application/octet-stream\r\nContent-Length: %zu\r\n%s%s%sConnection: close\r\n\r\n",
                     path, host, strcmp(port, "80") ? ":" : "", strcmp(port, "80") ? port : "", len,
                     token && *token ? "Authorization: Bearer " : "", token && *token ? token : "",
                     token && *token ? "\r\n" : "");
    if (n >= (int)sizeof(head) || !send_all(fd, head, n) || !send_all(fd, data, len)) {
        snprintf(msg, msglen, "%s: %s", host, n >= (int)sizeof(head) ? "token too long" : strerror(errno));
        close(fd);
        return -1;
    }
    size_t rlen;
    char *resp = read_all(fd, &rlen, msg, msglen, 0, 0);
    close(fd);
    if (!resp) return -1;
    int status = 0;
    char *body = strstr(resp, "\r\n\r\n");
    if (!body || sscanf(resp, "HTTP/%*d.%*d %d", &status) != 1) {
        snprintf(msg, msglen, "%s: not an HTTP response", host);
        free(resp);
        return -1;
    }
    body += 4;
    body[strcspn(body, "\r\n")] = 0; // the server's one-line answer
    if (*body) snprintf(msg, msglen, "%s", body);
    else snprintf(msg, msglen, "HTTP %d", status);
    free(resp);
    return status;
}
