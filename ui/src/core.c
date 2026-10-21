// exsui core: the connection to exsd, the event loop, windows and the
// dispatch of input to widgets.
#include "ui_internal.h"
#include <errno.h>
#include <exs/input.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static int conn = -1;
static int screen_w, screen_h;
static ui_window *windows;
static uint32_t next_window_id = 1;
static bool quitting;
static uint8_t inbuf[65536 + 64];
static int inlen;
static char *clipboard_reply;

uint64_t ui_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void ui_send(const void *msg, uint32_t size) {
    const uint8_t *p = msg;
    while (size && conn >= 0) {
        ssize_t n = write(conn, p, size);
        if (n <= 0) {
            fprintf(stderr, "exsui: lost the display server\n");
            exit(1);
        }
        p += n;
        size -= n;
    }
}

static void read_messages(bool block);

int ui_init(void) {
    if (conn >= 0) return 0;
    conn = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a = {AF_UNIX, EXS_DISPLAY_SOCKET};
    if (conn < 0 || connect(conn, (struct sockaddr *)&a, sizeof(a)) < 0) {
        if (conn >= 0) close(conn);
        conn = -1;
        fprintf(stderr, "exsui: no desktop is running (start one with exsd)\n");
        return -1;
    }
    struct wire_hello h = {{MSG_HELLO, sizeof(h)}, EXS_WIRE_VERSION, getpid()};
    ui_send(&h, sizeof(h));
    while (!screen_w) read_messages(true);
    return 0;
}

int ui_screen_width(void) { return screen_w; }
int ui_screen_height(void) { return screen_h; }
void ui_quit(void) { quitting = true; }

const struct ui_font *ui_font(int style) {
    switch (style) {
    case UI_TEXT_BOLD: return &ui_font_bold;
    case UI_TEXT_LARGE: return &ui_font_large;
    case UI_TEXT_SMALL: return &ui_font_small;
    case UI_TEXT_MONO: return &ui_font_mono;
    }
    return &ui_font_regular;
}

int ui_line_h(const struct ui_font *f) { return f->ascent + f->descent; }

// --- timers and watched descriptors ----------------------------------------------------

struct timer {
    int id;
    uint64_t due;
    int interval; // 0: once
    ui_callback cb;
    void *data;
    struct timer *next;
};

static struct timer *timers;
static int next_timer_id = 1;

int ui_timer_add(int ms, bool repeat, ui_callback cb, void *data) {
    struct timer *t = calloc(1, sizeof(*t));
    t->id = next_timer_id++;
    t->due = ui_now_ms() + (ms > 0 ? ms : 0);
    t->interval = repeat ? (ms > 0 ? ms : 1) : 0;
    t->cb = cb;
    t->data = data;
    t->next = timers;
    timers = t;
    return t->id;
}

void ui_timer_remove(int id) {
    for (struct timer **pp = &timers; *pp; pp = &(*pp)->next)
        if ((*pp)->id == id) {
            struct timer *t = *pp;
            *pp = t->next;
            free(t);
            return;
        }
}

static void run_timers(void) {
    uint64_t now = ui_now_ms();
    for (struct timer *t = timers; t; t = t->next) {
        if (t->due > now) continue;
        int id = t->id;
        if (t->interval) t->due = now + t->interval;
        else t->due = UINT64_MAX; // removed below, after the callback
        t->cb(t->data);           // may add or remove timers: restart the scan
        for (struct timer *u = timers; u; u = u->next)
            if (u->id == id && u->due == UINT64_MAX) {
                ui_timer_remove(id);
                break;
            }
        run_timers();
        return;
    }
}

static int next_timeout(void) {
    if (!timers) return -1;
    uint64_t now = ui_now_ms(), soonest = UINT64_MAX;
    for (struct timer *t = timers; t; t = t->next)
        if (t->due < soonest) soonest = t->due;
    return soonest <= now ? 0 : (int)(soonest - now);
}

struct watch {
    int fd;
    ui_fd_callback cb;
    void *data;
};
#define MAX_WATCH 32
static struct watch watches[MAX_WATCH];
static int nwatch;

void ui_watch_fd(int fd, ui_fd_callback cb, void *data) {
    ui_unwatch_fd(fd);
    if (nwatch < MAX_WATCH) watches[nwatch++] = (struct watch){fd, cb, data};
}

void ui_unwatch_fd(int fd) {
    for (int i = 0; i < nwatch; i++)
        if (watches[i].fd == fd) {
            watches[i] = watches[--nwatch];
            return;
        }
}

// --- clipboard ------------------------------------------------------------------

void ui_clipboard_set(const char *text) {
    uint32_t len = strlen(text);
    if (len > WIRE_CLIPBOARD_MAX) len = WIRE_CLIPBOARD_MAX;
    struct wire_clipboard *m = malloc(sizeof(*m) + len);
    m->hdr.type = MSG_CLIPBOARD_SET;
    m->hdr.size = sizeof(*m) + len;
    m->length = len;
    memcpy(m->text, text, len);
    ui_send(m, m->hdr.size);
    free(m);
}

char *ui_clipboard_get(void) {
    struct wire_header h = {MSG_CLIPBOARD_GET, sizeof(h)};
    ui_send(&h, sizeof(h));
    free(clipboard_reply);
    clipboard_reply = 0;
    while (!clipboard_reply) read_messages(true);
    char *r = clipboard_reply;
    clipboard_reply = 0;
    return r;
}

void ui_launch(const char *command) {
    struct wire_launch m = {{MSG_LAUNCH, sizeof(m)}, {0}};
    snprintf(m.command, sizeof(m.command), "%s", command);
    ui_send(&m, sizeof(m));
}

void ui_settings_changed(void) {
    struct wire_header h = {MSG_SETTINGS_CHANGED, sizeof(h)};
    ui_send(&h, sizeof(h));
}

// --- windows --------------------------------------------------------------------

static bool alloc_buffer(ui_window *win, int w, int h) {
    char name[64];
    snprintf(name, sizeof(name), "/exsui-%d-%u-%d", getpid(), win->id, ++win->shm_gen);
    shm_unlink(name);
    int fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd < 0) return false;
    uint64_t len = (uint64_t)w * h * 4;
    void *p = MAP_FAILED;
    if (ftruncate(fd, len) == 0) p = mmap(0, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (p == MAP_FAILED) {
        shm_unlink(name);
        return false;
    }
    // the previous buffer's name is no longer needed: exsd mapped it long ago
    if (win->shm[0]) shm_unlink(win->shm);
    if (win->px) munmap(win->px, win->px_len);
    win->px = p;
    win->px_len = len;
    win->w = w;
    win->h = h;
    snprintf(win->shm, sizeof(win->shm), "%s", name);
    gfx_init(&win->g, win->px, w, h, w);
    win->needs_layout = true;
    win->dirty = (struct gfx_rect){0, 0, w, h};
    return true;
}

ui_window *ui_window_new(const char *title, int width, int height, unsigned flags) {
    if (conn < 0 && ui_init() < 0) exit(1);
    ui_window *win = calloc(1, sizeof(*win));
    win->id = next_window_id++;
    win->flags = flags;
    if (!alloc_buffer(win, width, height)) {
        fprintf(stderr, "exsui: out of memory for a window\n");
        exit(1);
    }
    gfx_fill(&win->g, 0, 0, width, height, UI_COLOR_BG);
    struct wire_create m = {{MSG_CREATE, sizeof(m)}, win->id, 0, -1, -1, width, height, 0, {0}, {0}};
    m.flags = (flags & UI_UNDECORATED ? 0 : WIN_DECORATED) | (flags & UI_RESIZABLE ? WIN_RESIZABLE : 0) |
              (flags & UI_DIALOG ? WIN_DIALOG : 0);
    snprintf(m.title, sizeof(m.title), "%s", title ? title : "");
    memcpy(m.shm, win->shm, sizeof(m.shm));
    ui_send(&m, sizeof(m));
    win->next = windows;
    windows = win;
    return win;
}

static ui_window *find_window(uint32_t id) {
    for (ui_window *w = windows; w; w = w->next)
        if (w->id == id && !w->destroyed) return w;
    return 0;
}

void ui_window_set_content(ui_window *win, ui_widget *root) {
    if (win->root) ui_widget_destroy(win->root);
    win->root = root;
    win->focus = win->hover = win->capture = 0;
    if (root) {
        root->win = win;
        // the whole tree belongs to this window now
        ui_widget *stack[256];
        int n = 0;
        stack[n++] = root;
        while (n) {
            ui_widget *w = stack[--n];
            w->win = win;
            for (ui_widget *c = w->children; c && n < 256; c = c->next) stack[n++] = c;
        }
    }
    win->needs_layout = true;
    win->dirty = (struct gfx_rect){0, 0, win->w, win->h};
}

ui_widget *ui_window_content(ui_window *win) { return win->root; }

static void send_window_msg(ui_window *win, uint32_t type) {
    struct wire_window m = {{type, sizeof(m)}, win->id};
    ui_send(&m, sizeof(m));
}

static void first_focus(ui_window *win);

void ui_window_show(ui_window *win) {
    if (win->visible) return;
    win->visible = true;
    win->needs_layout = true;
    win->dirty = (struct gfx_rect){0, 0, win->w, win->h};
    if (!win->focus) first_focus(win);
    send_window_msg(win, MSG_SHOW);
}

void ui_window_hide(ui_window *win) {
    if (!win->visible) return;
    win->visible = false;
    send_window_msg(win, MSG_HIDE);
}

void ui_window_destroy(ui_window *win) {
    if (win->destroyed) return;
    win->destroyed = true; // freed by the loop, so callbacks on the stack stay safe
    send_window_msg(win, MSG_DESTROY);
}

void ui_window_set_title(ui_window *win, const char *title) {
    struct wire_title m = {{MSG_SET_TITLE, sizeof(m)}, win->id, {0}};
    snprintf(m.title, sizeof(m.title), "%s", title);
    ui_send(&m, sizeof(m));
}

void ui_window_resize(ui_window *win, int width, int height) {
    struct wire_rect m = {{MSG_RESIZE, sizeof(m)}, win->id, 0, 0, width, height};
    ui_send(&m, sizeof(m));
}

int ui_window_width(ui_window *win) { return win->w; }
int ui_window_height(ui_window *win) { return win->h; }

void ui_window_on_destroy(ui_window *win, ui_window_fn cb, void *data) {
    win->on_destroy = cb;
    win->destroy_data = data;
}

void ui_window_on_resize(ui_window *win, ui_window_fn cb, void *data) {
    win->on_resize = cb;
    win->resize_data = data;
}

void ui_window_on_key(ui_window *win, ui_key_fn cb, void *data) {
    win->on_key = cb;
    win->key_data = data;
}

void ui_window_on_close(ui_window *win, ui_close_fn cb, void *data) {
    win->on_close = cb;
    win->close_data = data;
}

void ui_window_set_cursor(ui_window *win, int cursor) {
    if (win->cursor == cursor) return;
    win->cursor = cursor;
    struct wire_cursor m = {{MSG_SET_CURSOR, sizeof(m)}, win->id, cursor};
    ui_send(&m, sizeof(m));
}

void ui_window_set_data(ui_window *win, void *data) { win->data = data; }
void *ui_window_data(ui_window *win) { return win->data; }

// --- painting -------------------------------------------------------------------

static void draw_tree(ui_widget *w, struct gfx *g) {
    if (!w->visible) return;
    struct gfx_rect x;
    if (!gfx_rect_intersect(w->r, g->clip, &x)) return;
    struct gfx_rect old = gfx_push_clip(g, w->r.x, w->r.y, w->r.w, w->r.h);
    if (w->cls->draw) w->cls->draw(w, g);
    for (ui_widget *c = w->children; c; c = c->next) draw_tree(c, g);
    gfx_set_clip(g, old);
}

static void paint(ui_window *win) {
    if (win->needs_layout && win->root) {
        win->root->r = (struct gfx_rect){0, 0, win->w, win->h};
        widget_layout(win->root);
        win->needs_layout = false;
        win->dirty = (struct gfx_rect){0, 0, win->w, win->h};
    }
    struct gfx_rect d;
    if (!gfx_rect_intersect(win->dirty, (struct gfx_rect){0, 0, win->w, win->h}, &d)) return;
    win->dirty = (struct gfx_rect){0, 0, 0, 0};
    struct gfx *g = &win->g;
    g->ox = g->oy = 0;
    gfx_set_clip(g, d);
    gfx_fill(g, d.x, d.y, d.w, d.h, UI_COLOR_BG);
    if (win->root) draw_tree(win->root, g);
    gfx_set_clip(g, (struct gfx_rect){0, 0, win->w, win->h});
    if (win->visible) {
        struct wire_damage m = {{MSG_DAMAGE, sizeof(m)}, win->id, d.x, d.y, d.w, d.h};
        ui_send(&m, sizeof(m));
    }
}

void ui_widget_redraw(ui_widget *w) {
    if (!w || !w->win) return;
    w->win->dirty = gfx_rect_union(w->win->dirty, w->r);
}

void ui_widget_relayout(ui_widget *w) {
    if (w && w->win) w->win->needs_layout = true;
}

// --- input dispatch ---------------------------------------------------------------

static ui_widget *hit(ui_widget *w, int x, int y) {
    if (!w->visible || !gfx_rect_contains(w->r, x, y)) return 0;
    for (ui_widget *c = w->children; c; c = c->next) {
        ui_widget *h = hit(c, x, y);
        if (h) return h;
    }
    return w;
}

static bool deliver(ui_widget *w, ui_event *e, int x, int y) {
    // to the widget, then up through its parents until one uses it
    for (; w; w = w->parent) {
        if (!w->enabled || !w->cls->event) continue;
        e->x = x - w->r.x;
        e->y = y - w->r.y;
        if (w->cls->event(w, e)) return true;
    }
    return false;
}

static void set_focus(ui_window *win, ui_widget *w) {
    if (win->focus == w) return;
    ui_event e = {0};
    if (win->focus) {
        ui_widget *old = win->focus;
        old->focused = false;
        win->focus = 0;
        e.type = UI_EVENT_BLUR;
        if (old->cls->event) old->cls->event(old, &e);
        ui_widget_redraw(old);
    }
    win->focus = w;
    if (w) {
        w->focused = true;
        e.type = UI_EVENT_FOCUS;
        if (w->cls->event) w->cls->event(w, &e);
        ui_widget_redraw(w);
    }
}

void ui_window_set_focus(ui_window *win, ui_widget *w) { set_focus(win, w); }
void ui_widget_focus(ui_widget *w) {
    if (w->win) set_focus(w->win, w);
}

// Focusable widgets in tree order, for Tab.
static int collect_focusable(ui_widget *w, ui_widget **out, int n, int max) {
    if (!w->visible || !w->enabled) return n;
    if (widget_is_focusable(w) && n < max) out[n++] = w;
    for (ui_widget *c = w->children; c; c = c->next) n = collect_focusable(c, out, n, max);
    return n;
}

static void first_focus(ui_window *win) {
    if (!win->root) return;
    ui_widget *list[1];
    if (collect_focusable(win->root, list, 0, 1)) set_focus(win, list[0]);
}

static void tab_focus(ui_window *win, bool back) {
    if (!win->root) return;
    ui_widget *list[256];
    int n = collect_focusable(win->root, list, 0, 256), cur = -1;
    if (!n) return;
    for (int i = 0; i < n; i++)
        if (list[i] == win->focus) cur = i;
    int next = cur < 0 ? 0 : (cur + (back ? n - 1 : 1)) % n;
    set_focus(win, list[next]);
}

static void set_hover(ui_window *win, ui_widget *w) {
    if (win->hover == w) return;
    ui_event e = {0};
    if (win->hover) {
        win->hover->hover = false;
        e.type = UI_EVENT_LEAVE;
        if (win->hover->cls->event) win->hover->cls->event(win->hover, &e);
        ui_widget_redraw(win->hover);
    }
    win->hover = w;
    if (w) {
        w->hover = true;
        e.type = UI_EVENT_ENTER;
        if (w->cls->event) w->cls->event(w, &e);
        ui_widget_redraw(w);
    }
}

static void close_requested(ui_window *win) {
    if (win->on_close && !win->on_close(win, win->close_data)) return;
    ui_window_destroy(win);
}

static void handle_event(const struct wire_event *m) {
    ui_window *win = find_window(m->window);
    if (!win) return;
    ui_event e = {0};
    e.mods = m->mods & (UI_MOD_SHIFT | UI_MOD_CTRL | UI_MOD_ALT | UI_MOD_META);
    switch (m->kind) {
    case EVENT_MOTION: {
        e.type = UI_EVENT_MOUSE_MOVE;
        if (win->capture) {
            deliver(win->capture, &e, m->x, m->y);
            break;
        }
        ui_widget *w = win->root ? hit(win->root, m->x, m->y) : 0;
        while (w && !w->enabled) w = w->parent;
        set_hover(win, w);
        if (w) deliver(w, &e, m->x, m->y);
        break;
    }
    case EVENT_LEAVE:
        if (!win->capture) set_hover(win, 0);
        break;
    case EVENT_BUTTON: {
        e.button = m->code;
        if (m->value) {
            uint64_t t = ui_now_ms();
            int dx = m->x - win->last_click_x, dy = m->y - win->last_click_y;
            win->clicks = t - win->last_click_ms < 400 && dx * dx + dy * dy < 25 ? win->clicks + 1 : 1;
            win->last_click_ms = t;
            win->last_click_x = m->x, win->last_click_y = m->y;
            e.clicks = win->clicks;
            e.type = UI_EVENT_MOUSE_DOWN;
            ui_widget *w = win->root ? hit(win->root, m->x, m->y) : 0;
            while (w && !w->enabled) w = w->parent;
            if (!w) break;
            ui_widget *f = w;
            while (f && !widget_is_focusable(f)) f = f->parent;
            if (f) set_focus(win, f);
            win->capture = w;
            w->pressed = true;
            ui_widget_redraw(w);
            deliver(w, &e, m->x, m->y);
        } else {
            e.type = UI_EVENT_MOUSE_UP;
            e.clicks = win->clicks;
            ui_widget *w = win->capture;
            if (!w) break;
            if (!m->buttons) win->capture = 0;
            w->pressed = false;
            ui_widget_redraw(w);
            deliver(w, &e, m->x, m->y);
            if (!win->capture) { // re-evaluate what is under the pointer
                ui_widget *h = win->root ? hit(win->root, m->x, m->y) : 0;
                set_hover(win, h);
            }
        }
        break;
    }
    case EVENT_WHEEL: {
        e.type = UI_EVENT_WHEEL;
        e.wheel = m->value;
        ui_widget *w = win->root ? hit(win->root, m->x, m->y) : 0;
        if (w) deliver(w, &e, m->x, m->y);
        break;
    }
    case EVENT_KEY:
        if (!m->value) break; // releases are not needed by any widget
        e.type = UI_EVENT_KEY;
        e.key = m->code;
        e.ch = m->ch;
        e.repeat = m->value == 2;
        if (win->on_key && win->on_key(win, &e, win->key_data)) break;
        if (win->focus && deliver(win->focus, &e, win->focus->r.x, win->focus->r.y)) break;
        if (m->code == KEY_TAB) tab_focus(win, e.mods & UI_MOD_SHIFT);
        else if (m->code == KEY_ESC && (win->flags & UI_DIALOG)) close_requested(win);
        break;
    case EVENT_FOCUS: break;
    case EVENT_CLOSE: close_requested(win); break;
    }
}

static void handle(const struct wire_header *h) {
    switch (h->type) {
    case MSG_WELCOME: {
        const struct wire_welcome *m = (const void *)h;
        screen_w = m->screen_width;
        screen_h = m->screen_height;
        break;
    }
    case MSG_EVENT:
        if (h->size >= sizeof(struct wire_event)) handle_event((const void *)h);
        break;
    case MSG_CONFIGURE: {
        const struct wire_rect *m = (const void *)h;
        ui_window *win = find_window(m->window);
        if (!win) break;
        if ((m->w != win->w || m->h != win->h) && alloc_buffer(win, m->w, m->h)) {
            paint(win);
            if (win->on_resize) win->on_resize(win, win->resize_data);
        }
        struct wire_attach a = {{MSG_ATTACH, sizeof(a)}, win->id, win->w, win->h, {0}};
        memcpy(a.shm, win->shm, sizeof(a.shm));
        ui_send(&a, sizeof(a));
        break;
    }
    case MSG_FRAME_DONE: break;
    case MSG_CLIPBOARD: {
        const struct wire_clipboard *m = (const void *)h;
        if (h->size < sizeof(*m) || m->length > h->size - sizeof(*m)) break;
        clipboard_reply = malloc(m->length + 1);
        memcpy(clipboard_reply, m->text, m->length);
        clipboard_reply[m->length] = 0;
        break;
    }
    }
}

static void read_messages(bool block) {
    if (!block) {
        struct pollfd p = {conn, POLLIN, 0};
        if (poll(&p, 1, 0) <= 0) return;
    }
    ssize_t n = read(conn, inbuf + inlen, sizeof(inbuf) - inlen);
    if (n <= 0) {
        fprintf(stderr, "exsui: the display server went away\n");
        exit(0);
    }
    inlen += n;
    int off = 0;
    while (inlen - off >= (int)sizeof(struct wire_header)) {
        struct wire_header *h = (void *)(inbuf + off);
        if (h->size < sizeof(*h) || h->size > sizeof(inbuf) - 64) exit(1);
        if (inlen - off < (int)h->size) break;
        handle(h);
        off += h->size;
    }
    memmove(inbuf, inbuf + off, inlen - off);
    inlen -= off;
}

static void reap_windows(void) {
    for (ui_window **pp = &windows; *pp;) {
        ui_window *w = *pp;
        if (!w->destroyed) {
            pp = &w->next;
            continue;
        }
        *pp = w->next;
        if (w->root) ui_widget_destroy(w->root);
        if (w->on_destroy) w->on_destroy(w, w->destroy_data);
        if (w->px) munmap(w->px, w->px_len);
        if (w->shm[0]) shm_unlink(w->shm);
        free(w);
    }
}

void ui_run(void) {
    if (conn < 0 && ui_init() < 0) exit(1);
    quitting = false;
    while (!quitting) {
        reap_windows();
        if (!windows) break; // the last window was closed
        for (ui_window *w = windows; w; w = w->next)
            if (!w->destroyed) paint(w);
        struct pollfd fds[1 + MAX_WATCH];
        struct watch snap[MAX_WATCH];
        int n = 0;
        fds[n++] = (struct pollfd){conn, POLLIN, 0};
        int nw = nwatch;
        memcpy(snap, watches, sizeof(snap));
        for (int i = 0; i < nw; i++) fds[n++] = (struct pollfd){snap[i].fd, POLLIN, 0};
        int r = poll(fds, n, next_timeout());
        if (r > 0 && (fds[0].revents & (POLLIN | POLLHUP))) read_messages(false);
        for (int i = 0; r > 0 && i < nw; i++)
            if (fds[1 + i].revents & (POLLIN | POLLHUP | POLLERR)) {
                bool still = false; // a callback may have unwatched it
                for (int j = 0; j < nwatch; j++)
                    if (watches[j].fd == snap[i].fd) still = true;
                if (still) snap[i].cb(snap[i].fd, snap[i].data);
            }
        run_timers();
    }
    for (ui_window *w = windows; w; w = w->next) ui_window_destroy(w);
    reap_windows();
}
