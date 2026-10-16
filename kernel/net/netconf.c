// Parsers for /etc/hostname and /etc/net.conf (see netconf.h).
#include "net/netconf.h"

char hostname[HOSTNAME_MAX + 1] = "exs";

static bool is_blank(char c) { return c == ' ' || c == '\t' || c == '\r'; }
static bool is_digit(char c) { return c >= '0' && c <= '9'; }

// A decimal number of 1 to 3 digits, at most max; advances *p.
static bool number(const char **p, uint32_t max, uint32_t *out) {
    const char *s = *p;
    uint32_t v = 0;
    int n = 0;
    while (is_digit(*s) && n < 3) v = v * 10 + (*s++ - '0'), n++;
    if (!n || is_digit(*s) || v > max) return false;
    *p = s;
    *out = v;
    return true;
}

// a.b.c.d, and /prefix when prefix is not null, filling the whole of s..end.
static bool parse_ip(const char *s, const char *end, uint32_t *ip, uint32_t *prefix) {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        uint32_t part;
        if (i && *s++ != '.') return false;
        if (s >= end || !number(&s, 255, &part)) return false;
        v = v << 8 | part;
    }
    if (prefix && s < end && *s == '/') {
        s++;
        if (s >= end || !number(&s, 32, prefix)) return false;
    }
    if (s != end) return false;
    *ip = v;
    return true;
}

static bool equals(const char *s, const char *end, const char *word) {
    size_t n = strlen(word);
    return (size_t)(end - s) == n && !memcmp(s, word, n);
}

int netconf_parse(const char *text, struct netconf *out) {
    struct netconf c = {0};
    bool have_address = false;
    int line = 0;
    *out = c;
    for (const char *s = text; *s;) {
        const char *eol = strchr(s, '\n');
        if (!eol) eol = s + strlen(s);
        line++;
        while (s < eol && is_blank(*s)) s++;
        const char *end = eol;
        while (end > s && is_blank(end[-1])) end--;
        if (s < end && *s != '#') {
            const char *key = s;
            while (s < end && ((*s >= 'a' && *s <= 'z') || *s == '_')) s++;
            const char *key_end = s;
            while (s < end && is_blank(*s)) s++;
            if (key == key_end || s == end || *s != '=') return line;
            s++;
            while (s < end && is_blank(*s)) s++;
            uint32_t prefix = 24;
            if (equals(key, key_end, "mode")) {
                if (equals(s, end, "static")) c.is_static = true;
                else if (equals(s, end, "dhcp")) c.is_static = false;
                else return line;
            } else if (equals(key, key_end, "address")) {
                if (!parse_ip(s, end, &c.ip, &prefix)) return line;
                c.mask = prefix ? 0xFFFFFFFFu << (32 - prefix) : 0;
                have_address = true;
            } else if (equals(key, key_end, "gateway")) {
                if (!parse_ip(s, end, &c.gateway, 0)) return line;
            } else if (equals(key, key_end, "dns")) {
                if (!parse_ip(s, end, &c.dns, 0)) return line;
            } else {
                return line;
            }
        }
        s = *eol ? eol + 1 : eol;
    }
    if (c.is_static && !have_address) return -1;
    *out = c;
    return 0;
}

int hostname_parse(const char *text, char out[HOSTNAME_MAX + 1]) {
    const char *s = text;
    while (*s == ' ' || *s == '\t') s++;
    const char *end = s;
    while (*end && *end != '\n') end++;
    while (end > s && is_blank(end[-1])) end--;
    int n = (int)(end - s);
    if (n < 1 || n > HOSTNAME_MAX) return -1;
    for (int i = 0; i < n; i++) {
        char ch = s[i];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || is_digit(ch) || ch == '-' || ch == '.'))
            return -1;
    }
    memcpy(out, s, n);
    out[n] = 0;
    return n;
}
