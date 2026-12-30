// Streams: buffered file descriptors and memory streams.
#include "pl.h"
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

Stream *cur_in, *cur_out, *s_user_in, *s_user_out, *s_user_err;
static Stream **streams;
static size_t nstreams;

static Stream *new_stream(int fd, bool input) {
    Stream *s = calloc(1, sizeof(Stream));
    s->fd = fd;
    s->input = input;
    s->line = 1;
    s->cap = 4096;
    s->buf = malloc(s->cap);
    size_t i;
    for (i = 0; i < nstreams; i++)
        if (!streams[i]) break;
    if (i == nstreams) {
        streams = realloc(streams, (nstreams + 1) * sizeof(Stream *));
        nstreams++;
    }
    streams[i] = s;
    s->id = (int)i;
    return s;
}

Stream *stream_open_fd(int fd, bool input) { return new_stream(fd, input); }

Stream *mem_in(const char *p, size_t n) {
    Stream *s = new_stream(-1, true);
    s->is_mem = true;
    free(s->buf);
    s->buf = malloc(n + 1);
    memcpy(s->buf, p, n);
    s->len = n;
    s->cap = n + 1;
    return s;
}

Stream *mem_out(void) {
    Stream *s = new_stream(-1, false);
    s->is_mem = true;
    return s;
}

void s_flush(Stream *s) {
    if (s->input || s->is_mem || s->fd < 0) return;
    size_t off = 0;
    while (off < s->len) {
        ssize_t w = write(s->fd, s->buf + off, s->len - off);
        if (w <= 0) break;
        off += (size_t)w;
    }
    s->len = 0;
}

void stream_close(Stream *s) {
    if (!s) return;
    if (s == s_user_in || s == s_user_out || s == s_user_err) return;
    s_flush(s);
    if (s->fd > 2) close(s->fd);
    if (cur_in == s) cur_in = s_user_in;
    if (cur_out == s) cur_out = s_user_out;
    streams[s->id] = NULL;
    free(s->buf);
    free(s->mem.s);
    free(s->path);
    free(s);
}

static bool fill(Stream *s) {
    if (s->is_mem || s->eof) return false;
    if (s == s_user_in) s_flush(s_user_out), s_flush(s_user_err);
    ssize_t n = read(s->fd, s->buf, s->cap);
    if (n <= 0) {
        s->eof = true;
        return false;
    }
    s->pos = 0;
    s->len = (size_t)n;
    return true;
}

// reads one byte (the reader works on UTF-8 bytes)
int s_getc(Stream *s) {
    int c;
    if (s->npeek) c = s->peekc[--s->npeek];
    else {
        if (s->pos >= s->len && !fill(s)) {
            s->past_eof = true;
            return -1;
        }
        c = s->buf[s->pos++];
    }
    if (c == '\n') {
        s->line++;
        s->col = 0;
    } else
        s->col++;
    return c;
}

void s_ungetc(Stream *s, int c) {
    if (c < 0) return;
    if (s->npeek < 8) s->peekc[s->npeek++] = c;
    if (c == '\n') s->line--;
    else if (s->col) s->col--;
}

int s_peekc(Stream *s) {
    if (s->npeek) return s->peekc[s->npeek - 1];
    if (s->pos >= s->len && !fill(s)) return -1;
    return s->buf[s->pos];
}

void s_write(Stream *s, const char *p, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (p[i] == '\n') s->col = 0;
        else if (((uint8_t)p[i] & 0xc0) != 0x80) s->col++;
    }
    if (s->is_mem) {
        buf_add(&s->mem, p, n);
        return;
    }
    if (s->len + n > s->cap) s_flush(s);
    if (n > s->cap) {
        size_t off = 0;
        while (off < n) {
            ssize_t w = write(s->fd, p + off, n - off);
            if (w <= 0) break;
            off += (size_t)w;
        }
        return;
    }
    memcpy(s->buf + s->len, p, n);
    s->len += n;
    if (s == s_user_err || (s->is_tty && memchr(p, '\n', n))) s_flush(s);
}
void s_putc(Stream *s, int c) {
    char ch = (char)c;
    s_write(s, &ch, 1);
}
void s_puts(Stream *s, const char *p) { s_write(s, p, strlen(p)); }

term stream_term(Stream *s) {
    if (s->alias) return MK(TAG_ATM, s->alias);
    term n = MKINT(s->id);
    return make_struct(f_stream, &n);
}

Stream *stream_get(term t, bool input) {
    t = deref(t);
    Stream *s = NULL;
    if (TAG(t) == TAG_REF) inst_error();
    if (TAG(t) == TAG_ATM) {
        const char *n = ANAME(t);
        if (!strcmp(n, "user_input")) s = s_user_in;
        else if (!strcmp(n, "user_output")) s = s_user_out;
        else if (!strcmp(n, "user_error")) s = s_user_err;
        else
            for (size_t i = 0; i < nstreams; i++)
                if (streams[i] && streams[i]->alias == VAL(t)) s = streams[i];
        if (!s) exist_error("stream", t);
    } else if (TAG(t) == TAG_STR && VAL(H[VAL(t)]) == f_stream) {
        term i = deref(H[VAL(t) + 1]);
        if (TAG(i) == TAG_INT && INTVAL(i) >= 0 && (size_t)INTVAL(i) < nstreams) s = streams[INTVAL(i)];
        if (!s) exist_error("stream", t);
    } else
        dom_error("stream_or_alias", t);
    if (input && !s->input) perm_error("input", "stream", t);
    if (!input && s->input) perm_error("output", "stream", t);
    return s;
}

Stream *stream_by_id(size_t i) { return i < nstreams ? streams[i] : NULL; }
size_t stream_count(void) { return nstreams; }

void streams_init(void) {
    s_user_in = new_stream(0, true);
    s_user_out = new_stream(1, false);
    s_user_err = new_stream(2, false);
    s_user_in->alias = intern_z("user_input");
    s_user_out->alias = intern_z("user_output");
    s_user_err->alias = intern_z("user_error");
    s_user_in->is_tty = isatty(0);
    s_user_out->is_tty = isatty(1);
    s_user_err->is_tty = isatty(2);
    cur_in = s_user_in;
    cur_out = s_user_out;
}

void streams_flush_all(void) {
    for (size_t i = 0; i < nstreams; i++)
        if (streams[i] && !streams[i]->input) s_flush(streams[i]);
}
