// Web Viewer (htmlview): shows web pages and HTML files on the exs desktop.
//
//     htmlview [file-or-url]
//
// Opens local files (index.html, file:///usr/share/web/home.html), http://
// pages, pictures and text files. Links work, as do #anchors, Back/Forward
// (Alt+Left/Right, Backspace), Reload (F5, Ctrl+R), the address bar (Ctrl+L),
// page source (Ctrl+U), scrolling with the wheel, the scroll bar and the keys
// (arrows, Page Up/Down, Space, Home, End). No JavaScript.
#include <exs/input.h>
#include <exs_wire.h>
#include <exsui.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "exs_css.h"
#include "html.h"
#include "web_fetch.h"
#include "web_layout.h"

#define HOME_URL "/usr/share/web/home.html"
#define SCROLLBAR 12
#define HISTORY 64

static ui_window *win;
static ui_widget *canvas, *address, *status, *back_btn, *fwd_btn;

static char *url;            // the page's address
static char *base;           // what relative links resolve against
static html_document *doc;
static struct web_page *page;
static int scroll_y, scroll_x;
static int view_w, view_h;   // the canvas size the page was laid out for
static html_node *hover_link;
static int dragging_bar, drag_offset;

static char *history[HISTORY];
static int hist_scroll[HISTORY];
static int hist_len, hist_pos = -1;

// pictures, kept for the page's lifetime so a relayout doesn't fetch them again
struct cached_image {
    char *url;
    struct web_image *img; // 0: it failed
};
static struct cached_image *images;
static int nimages, cap_images;

static char *dup(const char *s) { return s ? strcpy(malloc(strlen(s) + 1), s) : 0; }

static void free_images(void) {
    for (int i = 0; i < nimages; i++) {
        free(images[i].url);
        if (images[i].img) {
            free(images[i].img->px);
            free(images[i].img);
        }
    }
    nimages = 0;
}

static struct web_image *load_image(const char *src, void *data) {
    (void)data;
    char *full = web_resolve(base, src);
    for (int i = 0; i < nimages; i++)
        if (!strcmp(images[i].url, full)) {
            free(full);
            return images[i].img;
        }
    struct web_image *img = web_fetch_image(full);
    if (nimages == cap_images) {
        cap_images = cap_images ? cap_images * 2 : 16;
        images = realloc(images, sizeof(*images) * (size_t)cap_images);
    }
    images[nimages].url = full;
    images[nimages].img = img;
    nimages++;
    return img;
}

static char *fetch_css(const char *href, size_t *len, void *data) {
    (void)data;
    char *full = web_resolve(base, href);
    char *text = web_fetch(full, len, 0, 0, 0);
    free(full);
    return text;
}

static void set_status(const char *s) { ui_label_set_text(status, s ? s : ""); }

static int max_scroll(void) {
    if (!page) return 0;
    int m = page->doc_height - view_h;
    return m > 0 ? m : 0;
}

static void clamp_scroll(void) {
    if (scroll_y > max_scroll()) scroll_y = max_scroll();
    if (scroll_y < 0) scroll_y = 0;
    int mx = page ? page->doc_width - view_w : 0;
    if (scroll_x > mx) scroll_x = mx;
    if (scroll_x < 0) scroll_x = 0;
}

static void relayout(int w, int h) {
    web_page_free(page);
    page = 0;
    view_w = w;
    view_h = h;
    if (!doc || w <= 0 || h <= 0) return;
    html_style_document(doc, w, h, fetch_css, 0);
    page = web_layout(doc, w, h, load_image, 0);
    hover_link = 0;
    clamp_scroll();
}

static void update_buttons(void) {
    ui_widget_set_enabled(back_btn, hist_pos > 0);
    ui_widget_set_enabled(fwd_btn, hist_pos >= 0 && hist_pos < hist_len - 1);
}

static char *escape_html(const char *s, size_t n) {
    char *out = malloc(n * 6 + 1), *o = out;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c == '<') o = stpcpy(o, "&lt;");
        else if (c == '>') o = stpcpy(o, "&gt;");
        else if (c == '&') o = stpcpy(o, "&amp;");
        else if (c) *o++ = c;
    }
    *o = 0;
    return out;
}

static int ends_with(const char *s, const char *suffix) {
    size_t a = strcspn(s, "?#"), b = strlen(suffix);
    return a >= b && !strncasecmp(s + a - b, suffix, b);
}

static int looks_like_html(const char *u, const char *type, const char *body, size_t n) {
    if (type) return !strcasecmp(type, "text/html") || !strcasecmp(type, "application/xhtml+xml");
    if (ends_with(u, ".html") || ends_with(u, ".htm") || ends_with(u, ".xhtml") || ends_with(u, "/")) return 1;
    // no extension: sniff for a tag near the start
    for (size_t i = 0; i < n && i < 512; i++) {
        if (body[i] == ' ' || body[i] == '\n' || body[i] == '\r' || body[i] == '\t') continue;
        return body[i] == '<';
    }
    return 0;
}

static int is_picture(const char *u, const char *type) {
    if (type) return !strncasecmp(type, "image/", 6);
    return ends_with(u, ".png") || ends_with(u, ".bmp") || ends_with(u, ".ppm") || ends_with(u, ".pgm");
}

// makes the page to show: the HTML itself, or one made for a picture, text or an error
static char *page_source(const char *u, char *body, size_t n, const char *type, const char *err, int source_view,
                         size_t *out_len) {
    char *html;
    if (!body) {
        char *e = escape_html(err ? err : "Unknown error", strlen(err ? err : "Unknown error"));
        char *eu = escape_html(u, strlen(u));
        size_t cap = strlen(e) + strlen(eu) + 1024;
        html = malloc(cap);
        snprintf(html, cap,
                 "<html><head><title>Can't open page</title></head><body style=\"font-family:sans-serif\">"
                 "<h1 style=\"color:#b42318\">Can't open this page</h1><p>%s</p>"
                 "<p style=\"color:#6b7280\">Address: <code>%s</code></p></body></html>",
                 e, eu);
        free(e);
        free(eu);
    } else if (source_view || !looks_like_html(u, type, body, n)) {
        if (!source_view && is_picture(u, type)) {
            char *eu = escape_html(u, strlen(u));
            size_t cap = strlen(eu) * 2 + 256;
            html = malloc(cap);
            snprintf(html, cap,
                     "<html><head><title>%s</title></head><body style=\"margin:0;background:#202124;text-align:center\">"
                     "<img src=\"%s\" style=\"max-width:100%%\"></body></html>",
                     eu, eu);
            free(eu);
        } else {
            char *e = escape_html(body, n);
            char *eu = escape_html(u, strlen(u));
            size_t cap = strlen(e) + strlen(eu) + 256;
            html = malloc(cap);
            snprintf(html, cap, "<html><head><title>%s%s</title></head><body><pre style=\"white-space:pre-wrap\">%s</pre></body></html>",
                     source_view ? "Source of " : "", eu, e);
            free(e);
            free(eu);
        }
    } else {
        html = malloc(n + 1);
        memcpy(html, body, n);
        html[n] = 0;
        *out_len = n;
        return html;
    }
    *out_len = strlen(html);
    return html;
}

static void scroll_to_fragment(void) {
    const char *hash = url ? strchr(url, '#') : 0;
    if (!hash || !page || !hash[1]) return;
    int y = web_anchor_y(page, hash + 1);
    if (y >= 0) {
        scroll_y = y;
        clamp_scroll();
    }
}

// shows the page at u; push: add it to the history
static void open_url(const char *target, int push) {
    int source_view = !strncmp(target, "view-source:", 12);
    const char *u = source_view ? target + 12 : target;
    if (!strcmp(u, "about:home") || !*u) u = HOME_URL;
    // a link to a place on this page: just scroll
    if (url && !source_view && u[0] != '#') {
        size_t a = strcspn(url, "#"), b = strcspn(u, "#");
        if (a == b && !strncmp(url, u, a) && u[b] == '#' && doc && push) {
            free(url);
            url = dup(u);
            scroll_to_fragment();
            if (hist_pos >= 0) hist_scroll[hist_pos] = scroll_y;
            hist_pos++;
            if (hist_pos >= HISTORY) hist_pos = HISTORY - 1;
            free(history[hist_pos]);
            history[hist_pos] = dup(u);
            hist_len = hist_pos + 1;
            ui_textbox_set_text(address, url);
            update_buttons();
            ui_widget_redraw(canvas);
            return;
        }
    }
    set_status("Loading...");
    size_t n = 0;
    char *final_url = 0, *type = 0, *err = 0;
    char *body = web_fetch(u, &n, &final_url, &type, &err);
    const char *shown = final_url ? final_url : u;
    size_t len;
    char *html = page_source(shown, body, n, type, err, source_view, &len);
    if (push && hist_pos >= 0) hist_scroll[hist_pos] = scroll_y;
    char *new_url = dup(source_view ? target : shown);
    if (source_view) {
        // keep "view-source:" in the address but resolve against the page
        free(final_url);
        final_url = dup(u);
    }
    free(url);
    url = new_url;
    free(base);
    base = dup(final_url ? final_url : u);
    html_free(doc);
    free_images();
    doc = html_parse(html, len);
    // <base href> changes what links resolve against
    html_node *b = doc->head ? html_find(doc->head, "base") : 0;
    if (b && html_attr_get(b, "href")) {
        char *nb = web_resolve(base, html_attr_get(b, "href"));
        free(base);
        base = nb;
    }
    if (push) {
        if (hist_pos < HISTORY - 1) hist_pos++;
        else memmove(history, history + 1, sizeof(char *) * (HISTORY - 1)); // drops the oldest
        free(history[hist_pos]);
        history[hist_pos] = dup(url);
        for (int i = hist_pos + 1; i < hist_len; i++) {
            free(history[i]);
            history[i] = 0;
        }
        hist_len = hist_pos + 1;
        scroll_y = 0;
    }
    scroll_x = 0;
    relayout(ui_widget_width(canvas) - SCROLLBAR, ui_widget_height(canvas));
    if (push) scroll_to_fragment();
    char title[300];
    snprintf(title, sizeof(title), "%s - Web Viewer", doc->title && *doc->title ? doc->title : url);
    ui_window_set_title(win, title);
    ui_textbox_set_text(address, url);
    set_status(err && !body ? err : 0);
    if (err && body) set_status(err);
    fprintf(stderr, "htmlview: showing %s (%s)\n", url, doc->title ? doc->title : "no title");
    update_buttons();
    ui_widget_redraw(canvas);
    free(body);
    free(html);
    free(final_url);
    free(type);
    free(err);
}

static void go_history(int delta) {
    int p = hist_pos + delta;
    if (p < 0 || p >= hist_len || !history[p]) return;
    hist_scroll[hist_pos] = scroll_y;
    hist_pos = p;
    char *u = dup(history[p]);
    open_url(u, 0);
    free(u);
    scroll_y = hist_scroll[p];
    clamp_scroll();
    ui_widget_redraw(canvas);
}

static void back(ui_widget *w, void *d) { go_history(-1); }
static void forward(ui_widget *w, void *d) { go_history(1); }
static void reload(ui_widget *w, void *d) {
    int y = scroll_y;
    char *u = dup(url ? url : HOME_URL);
    open_url(u, 0);
    free(u);
    scroll_y = y;
    clamp_scroll();
    ui_widget_redraw(canvas);
}
static void home(ui_widget *w, void *d) { open_url(HOME_URL, 1); }

static void address_entered(ui_widget *w, void *d) {
    const char *t = ui_textbox_text(address);
    while (*t == ' ') t++;
    if (!*t) return;
    char *u;
    // "example.com" means http://example.com
    if (t[0] != '/' && !strchr(t, ':') && strchr(t, '.') && !strchr(t, ' ')) {
        FILE *f = fopen(t, "r");
        if (f) {
            fclose(f);
            u = dup(t);
        } else {
            u = malloc(strlen(t) + 8);
            sprintf(u, "http://%s", t);
        }
    } else {
        u = dup(t);
    }
    open_url(u, 1);
    free(u);
    ui_widget_focus(canvas);
}

// --- drawing and input on the page ---------------------------------------------------------

static void bar_geometry(int height, int *thumb_y, int *thumb_h) {
    int total = page ? page->doc_height : height;
    if (total <= 0) total = 1;
    int h = height * height / total;
    if (h < 24) h = 24;
    if (h > height) h = height;
    int range = height - h, ms = max_scroll();
    *thumb_h = h;
    *thumb_y = ms ? (int)((long)range * scroll_y / ms) : 0;
}

static void draw(ui_widget *w, struct gfx *g, int width, int height, void *data) {
    if (width - SCROLLBAR != view_w || height != view_h) {
        // keep the same place in the text after a resize
        double frac = page && page->doc_height > 0 ? (double)scroll_y / page->doc_height : 0;
        relayout(width - SCROLLBAR, height);
        if (page) scroll_y = (int)(frac * page->doc_height);
        clamp_scroll();
    }
    if (!page) {
        gfx_fill(g, 0, 0, width, height, HEX(0xFFFFFF));
        return;
    }
    struct gfx_rect old = gfx_push_clip(g, 0, 0, width - SCROLLBAR, height);
    web_paint(page, g, scroll_x, scroll_y);
    gfx_set_clip(g, old);
    // the scroll bar
    gfx_fill(g, width - SCROLLBAR, 0, SCROLLBAR, height, HEX(0xF1F2F4));
    gfx_vline(g, width - SCROLLBAR, 0, height, HEX(0xE0E2E6));
    if (max_scroll() > 0) {
        int ty, th;
        bar_geometry(height, &ty, &th);
        gfx_round_fill(g, width - SCROLLBAR + 3, ty + 2, SCROLLBAR - 5, th - 4, 3,
                       dragging_bar ? HEX(0x7C828D) : HEX(0xB4B9C2));
    }
}

static void scroll_by(int dy) {
    scroll_y += dy;
    clamp_scroll();
    ui_widget_redraw(canvas);
}

static void follow(html_node *a) {
    const char *href = html_attr_get(a, "href");
    if (!href) return;
    if (!strncasecmp(href, "javascript:", 11)) {
        set_status("Links that run JavaScript don't work here: exs has no JavaScript.");
        return;
    }
    if (!strncasecmp(href, "mailto:", 7)) {
        set_status(href);
        return;
    }
    char *full = web_resolve(base, href);
    if (href[0] == '#') {
        // within this page: keep the address the user sees (view-source: stays out of it)
        free(full);
        size_t k = strcspn(url, "#");
        full = malloc(k + strlen(href) + 1);
        memcpy(full, url, k);
        strcpy(full + k, href);
    }
    a->state |= CSS_VISITED;
    open_url(full, 1);
    free(full);
}

static bool event(ui_widget *w, const ui_event *e, void *data) {
    int width = ui_widget_width(w), height = ui_widget_height(w);
    switch (e->type) {
    case UI_EVENT_WHEEL:
        scroll_by(e->wheel * 48);
        return true;
    case UI_EVENT_MOUSE_DOWN:
        ui_widget_focus(w);
        if (e->x >= width - SCROLLBAR) {
            int ty, th;
            bar_geometry(height, &ty, &th);
            if (e->y >= ty && e->y < ty + th) {
                dragging_bar = 1;
                drag_offset = e->y - ty;
            } else {
                scroll_by(e->y < ty ? -(height - 40) : height - 40);
            }
            ui_widget_redraw(w);
            return true;
        }
        return true;
    case UI_EVENT_MOUSE_UP:
        if (dragging_bar) {
            dragging_bar = 0;
            ui_widget_redraw(w);
            return true;
        }
        if (e->button == 1 && page && e->x < width - SCROLLBAR) {
            html_node *a = web_link_at(web_hit(page, e->x + scroll_x, e->y + scroll_y));
            if (a) follow(a);
        }
        return true;
    case UI_EVENT_MOUSE_MOVE: {
        if (dragging_bar) {
            int ty, th;
            bar_geometry(height, &ty, &th);
            int range = height - th;
            if (range > 0) {
                scroll_y = (int)((long)(e->y - drag_offset) * max_scroll() / range);
                clamp_scroll();
                ui_widget_redraw(w);
            }
            return true;
        }
        if (!page) return true;
        html_node *a = e->x < width - SCROLLBAR ? web_link_at(web_hit(page, e->x + scroll_x, e->y + scroll_y)) : 0;
        if (a != hover_link) {
            hover_link = a;
            ui_window_set_cursor(win, a ? CURSOR_HAND : CURSOR_ARROW);
            if (a) {
                char *full = web_resolve(base, html_attr_get(a, "href"));
                set_status(full);
                free(full);
            } else {
                set_status(0);
            }
        }
        return true;
    }
    case UI_EVENT_LEAVE:
        if (hover_link) {
            hover_link = 0;
            ui_window_set_cursor(win, CURSOR_ARROW);
            set_status(0);
        }
        return true;
    case UI_EVENT_KEY: {
        int line = 40, pg = height - 40;
        switch (e->key) {
        case KEY_UP: scroll_by(-line); return true;
        case KEY_DOWN: scroll_by(line); return true;
        case KEY_LEFT:
            if (e->mods & UI_MOD_ALT) return go_history(-1), true;
            scroll_x -= line;
            clamp_scroll();
            ui_widget_redraw(w);
            return true;
        case KEY_RIGHT:
            if (e->mods & UI_MOD_ALT) return go_history(1), true;
            scroll_x += line;
            clamp_scroll();
            ui_widget_redraw(w);
            return true;
        case KEY_PAGEUP: scroll_by(-pg); return true;
        case KEY_PAGEDOWN: scroll_by(pg); return true;
        case KEY_SPACE: scroll_by(e->mods & UI_MOD_SHIFT ? -pg : pg); return true;
        case KEY_HOME: scroll_by(-scroll_y); return true;
        case KEY_END: scroll_by(max_scroll() - scroll_y); return true;
        case KEY_BACKSPACE: go_history(e->mods & UI_MOD_SHIFT ? 1 : -1); return true;
        }
        return false;
    }
    }
    return false;
}

static bool keys(ui_window *w, const ui_event *e, void *data) {
    if (e->key == KEY_F5 || (e->key == KEY_R && e->mods & UI_MOD_CTRL)) return reload(0, 0), true;
    if (e->mods & UI_MOD_CTRL) {
        if (e->key == KEY_L) {
            ui_widget_focus(address);
            return true;
        }
        if (e->key == KEY_U && url && strncmp(url, "view-source:", 12)) {
            char *u = malloc(strlen(url) + 13);
            sprintf(u, "view-source:%s", url);
            open_url(u, 1);
            free(u);
            return true;
        }
    }
    if (e->mods & UI_MOD_ALT) {
        if (e->key == KEY_LEFT) return go_history(-1), true;
        if (e->key == KEY_RIGHT) return go_history(1), true;
        if (e->key == KEY_HOME) return home(0, 0), true;
    }
    return false;
}

int main(int argc, char **argv) {
    if (ui_init() < 0) {
        fprintf(stderr, "htmlview: no desktop (for the text console, try html2text)\n");
        return 1;
    }
    win = ui_window_new("Web Viewer", 900, 640, UI_RESIZABLE);
    ui_window_on_key(win, keys, 0);
    ui_widget *root = ui_vbox(0, 0);
    ui_widget *bar = ui_hbox(6, 8);
    back_btn = ui_button("\xE2\x86\x90", back, 0);
    fwd_btn = ui_button("\xE2\x86\x92", forward, 0);
    ui_box_add(bar, back_btn, false);
    ui_box_add(bar, fwd_btn, false);
    ui_box_add(bar, ui_button("Reload", reload, 0), false);
    ui_box_add(bar, ui_button("Home", home, 0), false);
    address = ui_textbox("Address or file");
    ui_textbox_on_enter(address, address_entered, 0);
    ui_box_add(bar, address, true);
    ui_box_add(root, bar, false);
    canvas = ui_canvas(draw, event, 0);
    ui_canvas_set_focusable(canvas, true);
    ui_box_add(root, canvas, true);
    ui_widget *foot = ui_hbox(8, 6);
    status = ui_label("");
    ui_label_set_style(status, UI_TEXT_SMALL);
    ui_label_set_color(status, UI_COLOR_TEXT_SECONDARY);
    ui_box_add(foot, status, true);
    ui_box_add(root, foot, false);
    ui_window_set_content(win, root);
    ui_window_show(win);
    update_buttons();
    open_url(argc > 1 ? argv[1] : HOME_URL, 1);
    ui_widget_focus(canvas);
    ui_run();
    return 0;
}
