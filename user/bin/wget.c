// wget: download a file over HTTP.
//   wget [-q] [-O FILE] URL
// Saves to the last part of the URL's path (index.html for a directory), or
// to FILE ("-" for standard output). Follows up to 5 redirects to other
// http:// URLs. HTTPS is not supported (exs has no TLS).
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define TIMEOUT_MS 15000

static bool quiet;

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...) {
    if (quiet) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

static bool parse_url(const char *url, char *host, size_t hs, char *port, size_t ps, char *path, size_t pas) {
    if (!strncasecmp(url, "https://", 8)) {
        fprintf(stderr, "wget: %s: https is not supported (no TLS yet); try http://\n", url);
        exit(1);
    }
    if (!strncasecmp(url, "http://", 7)) url += 7;
    const char *end = url + strcspn(url, ":/");
    if (end == url || (size_t)(end - url) >= hs) return false;
    snprintf(host, hs, "%.*s", (int)(end - url), url);
    snprintf(port, ps, "80");
    if (*end == ':') {
        const char *p = end + 1, *pe = p + strcspn(p, "/");
        if (pe == p || (size_t)(pe - p) >= ps) return false;
        snprintf(port, ps, "%.*s", (int)(pe - p), p);
        end = pe;
    }
    snprintf(path, pas, "%s", *end ? end : "/");
    return true;
}

static int dial(const char *host, const char *port) {
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *res;
    int r = getaddrinfo(host, port, &hints, &res);
    if (r) {
        fprintf(stderr, "wget: %s: %s\n", host, gai_strerror(r));
        return -1;
    }
    int fd = -1, saved = 0;
    for (struct addrinfo *a = res; a && fd < 0; a = a->ai_next) {
        char ip[16];
        unsigned char *b = (unsigned char *)&((struct sockaddr_in *)a->ai_addr)->sin_addr;
        snprintf(ip, sizeof(ip), "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
        say("Connecting to %s (%s):%s... ", host, ip, port);
        fd = socket(a->ai_family, a->ai_socktype, 0);
        if (fd >= 0 && connect(fd, a->ai_addr, a->ai_addrlen) < 0) {
            saved = errno;
            close(fd);
            fd = -1;
        }
        say(fd >= 0 ? "connected.\n" : "failed.\n");
    }
    freeaddrinfo(res);
    if (fd < 0) fprintf(stderr, "wget: %s:%s: %s\n", host, port, strerror(saved));
    return fd;
}

// Reads with a timeout; 0 at the end, -1 on an error.
static ssize_t read_some(int fd, void *buf, size_t len) {
    struct pollfd p = {fd, POLLIN, 0};
    int r = poll(&p, 1, TIMEOUT_MS);
    if (r == 0) {
        errno = ETIMEDOUT;
        return -1;
    }
    return r < 0 ? -1 : read(fd, buf, len);
}

static bool write_all(int fd, const void *buf, size_t len) {
    const char *p = buf;
    while (len) {
        ssize_t n = write(fd, p, len);
        if (n <= 0) return false;
        p += n;
        len -= n;
    }
    return true;
}

static const char *basename_of(const char *path) {
    static char name[256];
    snprintf(name, sizeof(name), "%.*s", (int)strcspn(path, "?#"), path);
    char *slash = strrchr(name, '/');
    char *b = slash ? slash + 1 : name;
    return *b ? b : "index.html";
}

static void human(char *out, size_t size, double v) {
    const char *units[] = {"B", "K", "M", "G"};
    int u = 0;
    while (v >= 1024 && u < 3) v /= 1024, u++;
    snprintf(out, size, u ? "%.1f%s" : "%.0f%s", v, units[u]);
}

int main(int argc, char **argv) {
    const char *outname = 0;
    int opt;
    while ((opt = getopt(argc, argv, "qO:")) != -1) {
        if (opt == 'q') quiet = true;
        else if (opt == 'O') outname = optarg;
        else {
            fprintf(stderr, "usage: wget [-q] [-O FILE] URL\n");
            return 2;
        }
    }
    if (optind != argc - 1) {
        fprintf(stderr, "usage: wget [-q] [-O FILE] URL\n");
        return 2;
    }
    char url[1024];
    snprintf(url, sizeof(url), "%s", argv[optind]);

    for (int redirects = 0;; redirects++) {
        char host[256], port[8], path[1024];
        if (!parse_url(url, host, sizeof(host), port, sizeof(port), path, sizeof(path))) {
            fprintf(stderr, "wget: %s: not an http:// URL\n", url);
            return 1;
        }
        int fd = dial(host, port);
        if (fd < 0) return 4;
        char req[1600];
        int rl = snprintf(req, sizeof(req),
                          "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: exs-wget/1.0\r\nAccept: */*\r\nConnection: close\r\n\r\n",
                          path, host);
        if (rl >= (int)sizeof(req) || !write_all(fd, req, rl)) {
            fprintf(stderr, "wget: sending the request: %s\n", strerror(errno));
            return 4;
        }
        say("HTTP request sent, awaiting response... ");
        // the head: everything up to the blank line
        static char buf[65536];
        size_t have = 0;
        char *body = 0;
        while (!body) {
            if (have == sizeof(buf) - 1) {
                fprintf(stderr, "\nwget: the response head is too long\n");
                return 8;
            }
            ssize_t n = read_some(fd, buf + have, sizeof(buf) - 1 - have);
            if (n <= 0) {
                fprintf(stderr, "\nwget: %s\n", n ? strerror(errno) : "the server closed the connection");
                return 4;
            }
            have += n;
            buf[have] = 0;
            char *e = strstr(buf, "\r\n\r\n");
            if (e) body = e + 4;
            else if ((e = strstr(buf, "\n\n"))) body = e + 2;
        }
        int status = 0;
        if (sscanf(buf, "HTTP/%*d.%*d %d", &status) != 1) {
            fprintf(stderr, "\nwget: not an HTTP response\n");
            return 8;
        }
        char *eol = strpbrk(buf, "\r\n");
        say("%.*s\n", (int)(eol - buf) - 9 > 0 ? (int)(eol - buf) - 9 : 0, buf + 9);
        long length = -1;
        char location[1024] = "";
        for (char *l = eol; l && l < body;) {
            while (*l == '\r' || *l == '\n') l++;
            if (l >= body) break;
            char *end = strpbrk(l, "\r\n");
            int ll = end ? (int)(end - l) : (int)strlen(l);
            if (!strncasecmp(l, "Content-Length:", 15)) length = atol(l + 15);
            else if (!strncasecmp(l, "Location:", 9)) {
                const char *v = l + 9;
                while (*v == ' ') v++;
                snprintf(location, sizeof(location), "%.*s", ll - (int)(v - l), v);
            }
            l = end;
        }
        if (status >= 300 && status < 400 && *location) {
            close(fd);
            if (redirects == 5) {
                fprintf(stderr, "wget: too many redirects\n");
                return 8;
            }
            if (location[0] == '/') { // relative to the same server
                char abs[1024];
                snprintf(abs, sizeof(abs), "http://%s:%s%s", host, port, location);
                snprintf(url, sizeof(url), "%s", abs);
            } else {
                snprintf(url, sizeof(url), "%s", location);
            }
            say("Location: %s [following]\n", url);
            continue;
        }
        if (status != 200) {
            fprintf(stderr, "wget: server returned error %d\n", status);
            close(fd);
            return 8;
        }
        if (length >= 0) {
            char h[16];
            human(h, sizeof(h), length);
            say("Length: %ld (%s)\n", length, h);
        } else {
            say("Length: unspecified\n");
        }
        const char *name = outname ? outname : basename_of(path);
        bool to_stdout = !strcmp(name, "-");
        int out = to_stdout ? 1 : open(name, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (out < 0) {
            fprintf(stderr, "wget: %s: %s\n", name, strerror(errno));
            return 3;
        }
        if (!to_stdout) say("Saving to: '%s'\n", name);
        long got = have - (body - buf);
        if (got && !write_all(out, body, got)) {
            fprintf(stderr, "wget: %s: %s\n", name, strerror(errno));
            return 3;
        }
        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        for (;;) {
            if (length >= 0 && got >= length) break;
            ssize_t n = read_some(fd, buf, sizeof(buf));
            if (n < 0) {
                fprintf(stderr, "wget: %s\n", strerror(errno));
                return 4;
            }
            if (n == 0) break;
            if (!write_all(out, buf, n)) {
                fprintf(stderr, "wget: %s: %s\n", name, strerror(errno));
                return 3;
            }
            got += n;
        }
        close(fd);
        if (!to_stdout) close(out);
        clock_gettime(CLOCK_MONOTONIC, &t1);
        double secs = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
        if (length >= 0 && got < length) {
            fprintf(stderr, "wget: the connection closed after %ld of %ld bytes\n", got, length);
            return 4;
        }
        char h[16];
        human(h, sizeof(h), secs > 0.001 ? got / secs : got);
        if (to_stdout) say("%ld bytes written to standard output (%s/s)\n", got, h);
        else say("'%s' saved [%ld bytes, %s/s]\n", name, got, h);
        return 0;
    }
}
