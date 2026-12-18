// exsd: takes the screen (/dev/fb0) and input (/dev/events), accepts
// programs on the EXS_DISPLAY_SOCKET socket and composites their windows.
//
// Usage: exsd [command]   the command (default "terminal") starts with the desktop.
// With no command (as init starts it), the Welcome app opens too, if the
// "welcome" setting is on.
// Ctrl+Alt+Backspace or "Log out" in the launcher returns to the console.
#include "exsd.h"
#include "settings_file.h"
#include <errno.h>
#include <exs/fb.h>
#include <exs/input.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

struct server S;
static int next_seq;

// --- sending ---------------------------------------------------------------------

static void client_send(struct client *c, const void *msg, uint32_t size) {
    if (c->dead) return;
    const uint8_t *p = msg;
    while (size) {
        ssize_t n = write(c->fd, p, size);
        if (n <= 0) { // the client stopped reading (its buffer is full) or went away
            c->dead = true;
            return;
        }
        p += n;
        size -= n;
    }
}

void send_event(struct window *w, int kind, int code, int x, int y, int value, uint32_t ch, int mods) {
    struct wire_event e = {{MSG_EVENT, sizeof(e)}, w->id, kind, code, x, y, value, ch, mods, S.buttons};
    client_send(w->client, &e, sizeof(e));
}

void send_configure(struct window *w, int width, int height) {
    w->want_w = width;
    w->want_h = height;
    if (w->configure_pending) return; // sent when the current one is answered
    w->configure_pending = true;
    struct wire_rect r = {{MSG_CONFIGURE, sizeof(r)}, w->id, w->x, w->y, width, height};
    client_send(w->client, &r, sizeof(r));
}

// --- windows ---------------------------------------------------------------------

static struct window *find_window(struct client *c, uint32_t id) {
    for (struct window *w = S.windows; w; w = w->next)
        if (w->client == c && w->id == id) return w;
    return 0;
}

static void unmap_buffer(struct window *w) {
    if (w->buf) munmap(w->buf, w->map_len);
    w->buf = 0;
}

// Maps the client's shared memory object holding width x height pixels.
static bool map_buffer(struct window *w, const char *shm, int width, int height) {
    char name[65];
    memcpy(name, shm, 64);
    name[64] = 0;
    if (width <= 0 || height <= 0 || width > 8192 || height > 8192) return false;
    int fd = shm_open(name, O_RDONLY, 0);
    if (fd < 0) return false;
    uint64_t len = (uint64_t)width * height * 4;
    struct stat st;
    void *p = MAP_FAILED;
    if (fstat(fd, &st) == 0 && (uint64_t)st.st_size >= len) p = mmap(0, len, PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (p == MAP_FAILED) return false;
    unmap_buffer(w);
    w->buf = p;
    w->map_len = len;
    w->bw = width;
    w->bh = height;
    return true;
}

static void destroy_window(struct window *w) {
    damage_window(w);
    struct window **pp = &S.windows;
    while (*pp && *pp != w) pp = &(*pp)->next;
    if (*pp) *pp = w->next;
    wm_window_gone(w);
    unmap_buffer(w);
    free(w);
}

static void create_window(struct client *c, const struct wire_create *m) {
    if (find_window(c, m->window)) return;
    struct window *w = calloc(1, sizeof(*w));
    w->client = c;
    w->id = m->window;
    w->flags = m->flags;
    w->x = m->x, w->y = m->y;
    w->w = m->width, w->h = m->height;
    w->seq = next_seq++;
    w->parent = m->parent ? find_window(c, m->parent) : 0;
    memcpy(w->title, m->title, sizeof(w->title) - 1);
    if (!map_buffer(w, m->shm, m->width, m->height))
        fprintf(stderr, "exsd: cannot map the buffer of window %u\n", m->window);
    wm_place(w);
    struct window **pp = &S.windows; // new windows go on top
    while (*pp) pp = &(*pp)->next;
    *pp = w;
}

// What to start once the first window is up (the Welcome app at boot), so
// that it opens over the terminal the desktop starts with, not under it.
static const char *start_next;

static void show_window(struct window *w, bool show) {
    if (w->visible == show) return;
    w->visible = show;
    damage_window(w);
    if (show && !(w->flags & WIN_POPUP)) {
        wm_raise(w);
        wm_focus(w);
        if (start_next) {
            launch(start_next);
            start_next = 0;
        }
    } else if (!show) {
        wm_window_gone(w);
    }
    struct gfx_rect tb = taskbar_rect();
    damage(tb.x, tb.y, tb.w, tb.h);
}

// --- clients ---------------------------------------------------------------------

static void handle(struct client *c, const struct wire_header *h) {
    const struct wire_window *ww = (const void *)h;
    struct window *w = h->size >= sizeof(*ww) && h->type != MSG_HELLO && h->type != MSG_CREATE &&
                               h->type != MSG_CLIPBOARD_SET && h->type != MSG_CLIPBOARD_GET && h->type != MSG_LAUNCH
                           ? find_window(c, ww->window)
                           : 0;
    switch (h->type) {
    case MSG_HELLO: {
        const struct wire_hello *m = (const void *)h;
        if (h->size < sizeof(*m)) break;
        c->pid = m->pid;
        struct wire_welcome r = {{MSG_WELCOME, sizeof(r)}, EXS_WIRE_VERSION, S.width, S.height};
        client_send(c, &r, sizeof(r));
        break;
    }
    case MSG_CREATE:
        if (h->size >= sizeof(struct wire_create)) create_window(c, (const void *)h);
        break;
    case MSG_DESTROY:
        if (w) destroy_window(w);
        break;
    case MSG_SHOW:
    case MSG_HIDE:
        if (w) show_window(w, h->type == MSG_SHOW);
        break;
    case MSG_ATTACH: {
        const struct wire_attach *m = (const void *)h;
        if (!w || h->size < sizeof(*m)) break;
        damage_window(w);
        map_buffer(w, m->shm, m->width, m->height);
        w->configure_pending = false;
        if (w->want_w && (w->want_w != (int)m->width || w->want_h != (int)m->height)) // the size moved on meanwhile
            send_configure(w, w->want_w, w->want_h);
        damage_window(w);
        break;
    }
    case MSG_DAMAGE: {
        const struct wire_damage *m = (const void *)h;
        if (!w || h->size < sizeof(*m)) break;
        if (w->visible && !w->minimized) damage(w->x + m->x, w->y + m->y, m->w, m->h);
        struct wire_window r = {{MSG_FRAME_DONE, sizeof(r)}, w->id};
        client_send(c, &r, sizeof(r));
        break;
    }
    case MSG_SET_TITLE: {
        const struct wire_title *m = (const void *)h;
        if (!w || h->size < sizeof(*m)) break;
        memcpy(w->title, m->title, sizeof(w->title) - 1);
        damage_window(w);
        struct gfx_rect tb = taskbar_rect();
        damage(tb.x, tb.y, tb.w, tb.h);
        break;
    }
    case MSG_MOVE: {
        const struct wire_rect *m = (const void *)h;
        if (!w || h->size < sizeof(*m)) break;
        damage_window(w);
        w->x = m->x, w->y = m->y;
        if ((w->flags & WIN_POPUP) && w->parent) w->x += w->parent->x, w->y += w->parent->y;
        damage_window(w);
        break;
    }
    case MSG_RESIZE: {
        const struct wire_rect *m = (const void *)h;
        if (!w || h->size < sizeof(*m) || m->w <= 0 || m->h <= 0) break;
        damage_window(w);
        w->w = m->w, w->h = m->h;
        damage_window(w);
        send_configure(w, m->w, m->h);
        break;
    }
    case MSG_SET_CURSOR: {
        const struct wire_cursor *m = (const void *)h;
        if (!w || h->size < sizeof(*m)) break;
        w->cursor = m->cursor < CURSOR_COUNT ? m->cursor : CURSOR_ARROW;
        if (S.hover == w) wm_pointer_moved();
        break;
    }
    case MSG_CLIPBOARD_SET: {
        const struct wire_clipboard *m = (const void *)h;
        if (h->size < sizeof(*m) || m->length > h->size - sizeof(*m) || m->length > WIRE_CLIPBOARD_MAX) break;
        memcpy(S.clipboard, m->text, m->length);
        S.clipboard_len = m->length;
        break;
    }
    case MSG_CLIPBOARD_GET: {
        static uint8_t buf[sizeof(struct wire_clipboard) + WIRE_CLIPBOARD_MAX];
        struct wire_clipboard *r = (void *)buf;
        r->hdr.type = MSG_CLIPBOARD;
        r->hdr.size = sizeof(*r) + S.clipboard_len;
        r->length = S.clipboard_len;
        memcpy(r->text, S.clipboard, S.clipboard_len);
        client_send(c, r, r->hdr.size);
        break;
    }
    case MSG_SETTINGS_CHANGED: settings_reload(); break;
    case MSG_LAUNCH: {
        const struct wire_launch *m = (const void *)h;
        if (h->size < sizeof(*m)) break;
        char cmd[257];
        memcpy(cmd, m->command, 256);
        cmd[256] = 0;
        launch(cmd);
        break;
    }
    }
}

static void client_read(struct client *c) {
    ssize_t n = read(c->fd, c->in + c->in_len, sizeof(c->in) - c->in_len);
    if (n <= 0) {
        if (n == 0 || errno != EAGAIN) c->dead = true;
        return;
    }
    c->in_len += n;
    int off = 0;
    while (c->in_len - off >= (int)sizeof(struct wire_header)) {
        struct wire_header *h = (void *)(c->in + off);
        if (h->size < sizeof(*h) || h->size > sizeof(c->in)) {
            c->dead = true; // garbage
            return;
        }
        if (c->in_len - off < (int)h->size) break;
        handle(c, h);
        off += h->size;
    }
    memmove(c->in, c->in + off, c->in_len - off);
    c->in_len -= off;
}

static void client_gone(struct client *c) {
    for (struct window *w = S.windows, *next; w; w = next) {
        next = w->next;
        if (w->client == c) destroy_window(w);
    }
    struct client **pp = &S.clients;
    while (*pp && *pp != c) pp = &(*pp)->next;
    if (*pp) *pp = c->next;
    close(c->fd);
    free(c);
}

// --- setup -----------------------------------------------------------------------

static int open_screen(void) {
    int fd = open("/dev/fb0", O_RDWR);
    if (fd < 0) {
        perror("exsd: /dev/fb0");
        return -1;
    }
    struct exs_fb_info info;
    if (ioctl(fd, EXS_FB_GET_INFO, &info) < 0 || info.bpp != 32) {
        fprintf(stderr, "exsd: unsupported framebuffer\n");
        return -1;
    }
    S.fb = mmap(0, info.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (S.fb == MAP_FAILED) {
        perror("exsd: mmap framebuffer");
        return -1;
    }
    S.width = info.width;
    S.height = info.height;
    S.fb_pitch = info.pitch / 4;
    S.fb_rgb_native = info.red_shift == 16 && info.green_shift == 8 && info.blue_shift == 0;
    S.fb_shift[0] = info.red_shift, S.fb_shift[1] = info.green_shift, S.fb_shift[2] = info.blue_shift;
    uint32_t *back = malloc((size_t)S.width * S.height * 4);
    if (!back) return -1;
    gfx_init(&S.screen, back, S.width, S.height, S.width);
    return fd;
}

// Puts the built-in apps first on PATH, for everything the desktop starts.
static void path_with_apps(void) {
    const char *path = getenv("PATH");
    char with[1024];
    if (path && (!strcmp(path, APPS_DIR) || !strncmp(path, APPS_DIR ":", sizeof(APPS_DIR)))) return;
    snprintf(with, sizeof(with), APPS_DIR ":%s", path && *path ? path : "/bin:/usr/bin");
    setenv("PATH", with, 1);
}

int main(int argc, char **argv) {
    path_with_apps();
    int fb = open_screen();
    if (fb < 0) return 1;
    int ev = open("/dev/events", O_RDONLY | O_NONBLOCK);
    if (ev < 0) {
        perror("exsd: /dev/events");
        return 1;
    }
    int ls = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0);
    struct sockaddr_un addr = {AF_UNIX, EXS_DISPLAY_SOCKET};
    if (ls < 0 || bind(ls, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(ls, 16) < 0) {
        perror("exsd: socket");
        return 1;
    }
    S.px = S.width / 2;
    S.py = S.height / 2;
    settings_load(&S.set);
    compose_init();
    compose();
    fprintf(stderr, "exsd: ready, %dx%d\n", S.width, S.height);
    if (getenv("EXS_SAFE"))
        fprintf(stderr, "exsd: safe mode, wallpaper %s, accent %s\n", settings_wallpaper_name(S.set.wallpaper),
                settings_accent_name(S.set.accent));
    // Started as it is at boot (by init, with no command), the desktop also
    // opens the Welcome app, unless it was switched off or this is safe mode.
    if (argc <= 1 && S.set.welcome && !getenv("EXS_SAFE") && access(APPS_DIR "/welcome", X_OK) == 0)
        start_next = "welcome";
    launch(argc > 1 ? argv[1] : "terminal");

    struct pollfd fds[2 + 64];
    struct client *polled[64];
    while (!S.quit) {
        int n = 0;
        fds[n++] = (struct pollfd){ev, POLLIN, 0};
        fds[n++] = (struct pollfd){ls, POLLIN, 0};
        int nc = 0;
        for (struct client *c = S.clients; c && nc < 64; c = c->next) {
            polled[nc++] = c;
            fds[n++] = (struct pollfd){c->fd, POLLIN, 0};
        }
        int timeout = 1000 - (int)(now_ms() % 1000); // the clock ticks over on the second
        if (poll(fds, n, timeout) < 0) continue;

        if (fds[0].revents & POLLIN) {
            struct exs_input_event buf[64];
            ssize_t r;
            while ((r = read(ev, buf, sizeof(buf))) > 0)
                for (int i = 0; i < r / (int)sizeof(buf[0]); i++) wm_input(&buf[i]);
        }
        if (fds[1].revents & POLLIN) {
            int fd;
            while ((fd = accept4(ls, 0, 0, SOCK_NONBLOCK)) >= 0) {
                struct client *c = calloc(1, sizeof(*c));
                c->fd = fd;
                c->next = S.clients;
                S.clients = c;
            }
        }
        for (int i = 0; i < nc; i++)
            if (fds[2 + i].revents & (POLLIN | POLLHUP | POLLERR)) client_read(polled[i]);
        for (struct client *c = S.clients, *next; c; c = next) {
            next = c->next;
            if (c->dead) client_gone(c);
        }
        if (update_clock()) {
            struct gfx_rect tb = taskbar_rect();
            damage(tb.x, tb.y, tb.w, tb.h);
        }
        while (waitpid(-1, 0, WNOHANG) > 0) {
        }
        compose();
    }
    fprintf(stderr, "exsd: bye\n");
    return 0; // closing /dev/fb0 gives the screen back to the console
}
