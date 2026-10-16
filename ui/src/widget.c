// The widget base, boxes and the simple widgets: label, button, checkbox,
// separator, spacer, progress bar and canvas.
#include "ui_internal.h"
#include <exs/input.h>
#include <stdlib.h>
#include <string.h>

ui_widget *widget_new(const struct widget_class *cls, size_t priv_size) {
    ui_widget *w = calloc(1, sizeof(*w));
    w->cls = cls;
    w->visible = w->enabled = true;
    w->focusable = cls->focusable;
    if (priv_size) w->priv = calloc(1, priv_size);
    return w;
}

void widget_add_child(ui_widget *parent, ui_widget *child) {
    child->parent = parent;
    child->win = parent->win;
    ui_widget **pp = &parent->children;
    while (*pp) pp = &(*pp)->next;
    *pp = child;
    if (child->win) { // adopt the subtree
        ui_widget *stack[256];
        int n = 0;
        stack[n++] = child;
        while (n) {
            ui_widget *w = stack[--n];
            w->win = parent->win;
            for (ui_widget *c = w->children; c && n < 256; c = c->next) stack[n++] = c;
        }
    }
    ui_widget_relayout(parent);
}

static void unlink_child(ui_widget *w) {
    if (!w->parent) return;
    for (ui_widget **pp = &w->parent->children; *pp; pp = &(*pp)->next)
        if (*pp == w) {
            *pp = w->next;
            break;
        }
    ui_widget_relayout(w->parent);
    w->parent = 0;
}

static void forget(ui_window *win, ui_widget *w) {
    if (!win) return;
    if (win->focus == w) win->focus = 0;
    if (win->hover == w) win->hover = 0;
    if (win->capture == w) win->capture = 0;
}

void ui_widget_on_destroy(ui_widget *w, ui_widget_fn cb, void *data) {
    w->on_destroy = cb;
    w->destroy_data = data;
}

void ui_widget_destroy(ui_widget *w) {
    if (!w) return;
    while (w->children) ui_widget_destroy(w->children);
    unlink_child(w);
    forget(w->win, w);
    if (w->win && w->win->root == w) w->win->root = 0;
    if (w->cls->destroy) w->cls->destroy(w);
    if (w->on_destroy) w->on_destroy(w, w->destroy_data);
    free(w->priv);
    free(w);
}

void widget_measure(ui_widget *w, int *width, int *height) {
    int mw = 0, mh = 0;
    if (w->cls->measure) w->cls->measure(w, &mw, &mh);
    *width = mw > w->min_w ? mw : w->min_w;
    *height = mh > w->min_h ? mh : w->min_h;
}

void widget_layout(ui_widget *w) {
    if (w->cls->layout) w->cls->layout(w);
    else
        for (ui_widget *c = w->children; c; c = c->next) {
            c->r = w->r;
            widget_layout(c);
        }
}

bool widget_is_focusable(ui_widget *w) { return w->focusable && w->visible && w->enabled; }

void widget_draw_focus_ring(struct gfx *g, struct gfx_rect r, int radius) {
    gfx_round_outline(g, r.x - 2, r.y - 2, r.w + 4, r.h + 4, radius + 2, WITH_ALPHA(UI_COLOR_ACCENT, 110));
    gfx_round_outline(g, r.x - 1, r.y - 1, r.w + 2, r.h + 2, radius + 1, WITH_ALPHA(UI_COLOR_ACCENT, 200));
}

void ui_widget_set_min_size(ui_widget *w, int width, int height) {
    w->min_w = width;
    w->min_h = height;
    ui_widget_relayout(w);
}

void ui_widget_set_visible(ui_widget *w, bool visible) {
    if (w->visible == visible) return;
    w->visible = visible;
    ui_widget_relayout(w);
}

void ui_widget_set_enabled(ui_widget *w, bool enabled) {
    w->enabled = enabled;
    ui_widget_redraw(w);
}

bool ui_widget_is_visible(ui_widget *w) { return w->visible; }
void ui_widget_set_data(ui_widget *w, void *data) { w->data = data; }
void *ui_widget_data(ui_widget *w) { return w->data; }
ui_window *ui_widget_window(ui_widget *w) { return w->win; }
int ui_widget_width(ui_widget *w) { return w->r.w; }
int ui_widget_height(ui_widget *w) { return w->r.h; }

// --- caret blinking (shared by text widgets) -------------------------------------

static ui_widget *caret_owner;
static int caret_timer;
static uint64_t caret_epoch;

static void caret_tick(void *data) {
    if (!caret_owner || !caret_owner->focused) {
        ui_timer_remove(caret_timer);
        caret_timer = 0;
        caret_owner = 0;
        return;
    }
    ui_widget_redraw(caret_owner);
}

void ui_caret_start(ui_widget *w) {
    caret_owner = w;
    caret_epoch = ui_now_ms();
    if (!caret_timer) caret_timer = ui_timer_add(530, true, caret_tick, 0);
    ui_widget_redraw(w);
}

bool ui_caret_visible(void) { return ((ui_now_ms() - caret_epoch) / 530) % 2 == 0; }

// --- boxes -------------------------------------------------------------------------

struct box {
    bool vertical, center;
    int spacing, padding;
    uint32_t background;
};

static void box_measure(ui_widget *w, int *width, int *height) {
    struct box *b = w->priv;
    int main = 0, cross = 0, n = 0;
    for (ui_widget *c = w->children; c; c = c->next) {
        if (!c->visible) continue;
        int cw, ch;
        widget_measure(c, &cw, &ch);
        int m = b->vertical ? ch : cw, x = b->vertical ? cw : ch;
        main += m;
        if (x > cross) cross = x;
        n++;
    }
    if (n > 1) main += b->spacing * (n - 1);
    main += 2 * b->padding;
    cross += 2 * b->padding;
    *width = b->vertical ? cross : main;
    *height = b->vertical ? main : cross;
}

static void box_layout(ui_widget *w) {
    struct box *b = w->priv;
    int total = 0, n = 0, expanders = 0;
    for (ui_widget *c = w->children; c; c = c->next) {
        if (!c->visible) continue;
        int cw, ch;
        widget_measure(c, &cw, &ch);
        total += b->vertical ? ch : cw;
        n++;
        if (c->expand) expanders++;
    }
    int avail = (b->vertical ? w->r.h : w->r.w) - 2 * b->padding - (n > 1 ? b->spacing * (n - 1) : 0);
    // Expanding children share what is left over, or give up what is missing
    // (down to their minimum size) when the box is too small for everyone.
    int extra = avail - total, pos = b->padding, given = 0, k = 0;
    if (extra < 0 && !expanders) extra = 0;
    for (ui_widget *c = w->children; c; c = c->next) {
        if (!c->visible) continue;
        int cw, ch;
        widget_measure(c, &cw, &ch);
        int size = b->vertical ? ch : cw;
        if (c->expand && expanders) {
            int share = ++k == expanders ? extra - given : extra / expanders;
            size += share;
            given += share;
            int least = b->vertical ? c->min_h : c->min_w;
            if (size < least) size = least;
            if (size < 0) size = 0;
        }
        int cross_avail = (b->vertical ? w->r.w : w->r.h) - 2 * b->padding;
        if (b->vertical) {
            int cwid = b->center ? (cw < cross_avail ? cw : cross_avail) : cross_avail;
            int cx = b->center ? (cross_avail - cwid) / 2 : 0;
            c->r = (struct gfx_rect){w->r.x + b->padding + cx, w->r.y + pos, cwid, size};
        } else {
            c->r = (struct gfx_rect){w->r.x + pos, w->r.y + b->padding, size, cross_avail};
        }
        pos += size + b->spacing;
        widget_layout(c);
    }
}

static void box_draw(ui_widget *w, struct gfx *g) {
    struct box *b = w->priv;
    if (b->background) gfx_fill(g, w->r.x, w->r.y, w->r.w, w->r.h, b->background);
}

static const struct widget_class box_class = {"box", box_measure, box_layout, box_draw, 0, 0, false};

static ui_widget *box_new(bool vertical, int spacing, int padding) {
    ui_widget *w = widget_new(&box_class, sizeof(struct box));
    struct box *b = w->priv;
    b->vertical = vertical;
    b->spacing = spacing;
    b->padding = padding;
    return w;
}

ui_widget *ui_vbox(int spacing, int padding) { return box_new(true, spacing, padding); }
ui_widget *ui_hbox(int spacing, int padding) { return box_new(false, spacing, padding); }

void ui_box_add(ui_widget *box, ui_widget *child, bool expand) {
    child->expand = expand;
    widget_add_child(box, child);
}

void ui_box_clear(ui_widget *box) {
    while (box->children) ui_widget_destroy(box->children);
    ui_widget_relayout(box);
}

void ui_box_set_background(ui_widget *box, uint32_t color) {
    ((struct box *)box->priv)->background = color;
    ui_widget_redraw(box);
}

void ui_box_set_center(ui_widget *box, bool center) {
    ((struct box *)box->priv)->center = center;
    ui_widget_relayout(box);
}

// --- label --------------------------------------------------------------------------

struct label {
    char *text;
    int style, align;
    uint32_t color;
    bool wrap;
};

// Calls fn for each line of text (split at newlines and, when wrapping, at
// spaces to fit max_w). Returns the number of lines.
static int label_lines(struct label *l, int max_w, void (*fn)(const char *s, int len, int i, void *ctx), void *ctx) {
    const struct ui_font *f = ui_font(l->style);
    const char *s = l->text;
    int n = 0;
    while (1) {
        int len = strcspn(s, "\n");
        if (l->wrap && max_w > 0) {
            while (len > 0 && gfx_text_width_n(f, s, len) > max_w) {
                int cut = len - 1;
                while (cut > 0 && s[cut] != ' ') cut--;
                if (cut == 0) break; // one long word
                len = cut;
            }
        }
        if (fn) fn(s, len, n, ctx);
        n++;
        s += len;
        if (*s == ' ' && l->wrap) s++;
        else if (*s == '\n') s++;
        else if (!*s) break;
        if (!*s && s[-1] != '\n') break;
    }
    return n;
}

static void max_width(const char *s, int len, int i, void *ctx) {
    void **c = ctx;
    int w = gfx_text_width_n(c[0], s, len);
    if (w > *(int *)c[1]) *(int *)c[1] = w;
}

static void label_measure(ui_widget *w, int *width, int *height) {
    struct label *l = w->priv;
    const struct ui_font *f = ui_font(l->style);
    int mw = 0;
    void *ctx[2] = {(void *)f, &mw};
    int lines = label_lines(l, l->wrap ? (w->r.w > 0 ? w->r.w : 400) : 0, max_width, ctx);
    *width = l->wrap ? 40 : mw;
    *height = lines * ui_line_h(f);
}

struct draw_ctx {
    ui_widget *w;
    struct gfx *g;
};

static void draw_line(const char *s, int len, int i, void *ctx) {
    struct draw_ctx *c = ctx;
    struct label *l = c->w->priv;
    const struct ui_font *f = ui_font(l->style);
    int tw = gfx_text_width_n(f, s, len), x = c->w->r.x;
    if (l->align == UI_ALIGN_CENTER) x += (c->w->r.w - tw) / 2;
    else if (l->align == UI_ALIGN_RIGHT) x += c->w->r.w - tw;
    uint32_t color = l->color ? l->color : c->w->enabled ? UI_COLOR_TEXT : UI_COLOR_TEXT_SECONDARY;
    int lines_h = ui_line_h(f);
    gfx_text_n(c->g, x, c->w->r.y + i * lines_h + f->ascent, f, s, len, color);
}

static void label_draw(ui_widget *w, struct gfx *g) {
    struct label *l = w->priv;
    struct draw_ctx c = {w, g};
    label_lines(l, l->wrap ? w->r.w : 0, draw_line, &c);
}

static void label_destroy(ui_widget *w) { free(((struct label *)w->priv)->text); }

static const struct widget_class label_class = {"label", label_measure, 0, label_draw, 0, label_destroy, false};

ui_widget *ui_label(const char *text) {
    ui_widget *w = widget_new(&label_class, sizeof(struct label));
    ((struct label *)w->priv)->text = strdup(text ? text : "");
    return w;
}

void ui_label_set_text(ui_widget *w, const char *text) {
    struct label *l = w->priv;
    if (!strcmp(l->text, text)) return;
    free(l->text);
    l->text = strdup(text);
    ui_widget_relayout(w);
    ui_widget_redraw(w);
}

const char *ui_label_text(ui_widget *w) { return ((struct label *)w->priv)->text; }
void ui_label_set_style(ui_widget *w, int style) {
    ((struct label *)w->priv)->style = style;
    ui_widget_relayout(w);
}
void ui_label_set_align(ui_widget *w, int align) {
    ((struct label *)w->priv)->align = align;
    ui_widget_redraw(w);
}
void ui_label_set_color(ui_widget *w, uint32_t color) {
    ((struct label *)w->priv)->color = color;
    ui_widget_redraw(w);
}
void ui_label_set_wrap(ui_widget *w, bool wrap) {
    ((struct label *)w->priv)->wrap = wrap;
    ui_widget_relayout(w);
}

// --- button ---------------------------------------------------------------------------

struct button {
    char *text;
    bool primary;
    ui_widget_fn cb;
    void *data;
};

static void button_measure(ui_widget *w, int *width, int *height) {
    struct button *b = w->priv;
    *width = gfx_text_width(&ui_font_regular, b->text) + 32;
    if (*width < 80) *width = 80;
    *height = 32;
}

static void button_draw(ui_widget *w, struct gfx *g) {
    struct button *b = w->priv;
    struct gfx_rect r = w->r;
    int h = w->min_h > 32 ? w->min_h : 32; // taller only when asked for
    if (h > r.h) h = r.h;
    r.y += (r.h - h) / 2;
    r.h = h;
    bool down = w->pressed && w->hover;
    uint32_t top, bottom, border, ink;
    if (b->primary) {
        top = down ? UI_COLOR_ACCENT_DARK : w->hover ? gfx_lighten(UI_COLOR_ACCENT, 12) : UI_COLOR_ACCENT;
        bottom = down ? UI_COLOR_ACCENT_DARK : UI_COLOR_ACCENT_DARK;
        border = RGBA(20, 60, 160, 140);
        ink = HEX(0xFFFFFF);
    } else {
        top = down ? HEX(0xE4E8EE) : w->hover ? HEX(0xFFFFFF) : HEX(0xFDFDFE);
        bottom = down ? HEX(0xE4E8EE) : w->hover ? HEX(0xF1F4F8) : HEX(0xF1F3F6);
        border = HEX(0xC9D0D9);
        ink = UI_COLOR_TEXT;
    }
    if (!w->enabled) {
        top = bottom = HEX(0xEEF0F3);
        border = HEX(0xDDE1E6);
        ink = HEX(0xA0A7B2);
    }
    gfx_round_fill(g, r.x, r.y + 1, r.w, r.h, 7, RGBA(0, 0, 0, 14)); // a hint of depth
    gfx_round_gradient(g, r.x, r.y, r.w, r.h, 7, top, bottom);
    gfx_round_outline(g, r.x, r.y, r.w, r.h, 7, border);
    const struct ui_font *f = &ui_font_regular;
    int tw = gfx_text_width(f, b->text);
    gfx_text(g, r.x + (r.w - tw) / 2, r.y + (r.h + f->ascent - f->descent) / 2 + 1, f, b->text, ink);
    if (w->focused) widget_draw_focus_ring(g, r, 7);
}

static bool button_event(ui_widget *w, const ui_event *e) {
    struct button *b = w->priv;
    bool activate = false;
    if (e->type == UI_EVENT_MOUSE_UP && e->button == 1)
        activate = e->x >= 0 && e->y >= 0 && e->x < w->r.w && e->y < w->r.h;
    else if (e->type == UI_EVENT_KEY && (e->key == KEY_ENTER || e->key == KEY_SPACE || e->key == KEY_KPENTER))
        activate = true;
    else return e->type == UI_EVENT_MOUSE_DOWN;
    if (activate && b->cb) b->cb(w, b->data);
    return true;
}

static void button_destroy(ui_widget *w) { free(((struct button *)w->priv)->text); }

static const struct widget_class button_class = {"button", button_measure, 0, button_draw, button_event,
                                                 button_destroy, true};

ui_widget *ui_button(const char *text, ui_widget_fn on_click, void *data) {
    ui_widget *w = widget_new(&button_class, sizeof(struct button));
    struct button *b = w->priv;
    b->text = strdup(text);
    b->cb = on_click;
    b->data = data;
    return w;
}

void ui_button_set_text(ui_widget *w, const char *text) {
    struct button *b = w->priv;
    free(b->text);
    b->text = strdup(text);
    ui_widget_relayout(w);
}

void ui_button_set_primary(ui_widget *w, bool primary) {
    ((struct button *)w->priv)->primary = primary;
    ui_widget_redraw(w);
}

// --- checkbox -------------------------------------------------------------------------

struct checkbox {
    char *text;
    bool checked;
    ui_widget_fn cb;
    void *data;
};

static void checkbox_measure(ui_widget *w, int *width, int *height) {
    *width = 26 + gfx_text_width(&ui_font_regular, ((struct checkbox *)w->priv)->text);
    *height = 24;
}

static void checkbox_draw(ui_widget *w, struct gfx *g) {
    struct checkbox *c = w->priv;
    int bx = w->r.x, by = w->r.y + (w->r.h - 18) / 2;
    if (c->checked) {
        gfx_round_fill(g, bx, by, 18, 18, 5, w->hover ? UI_COLOR_ACCENT_DARK : UI_COLOR_ACCENT);
        // a check mark from two thick strokes
        for (int t = 0; t < 2; t++) {
            gfx_line(g, bx + 4, by + 9 + t, bx + 7, by + 12 + t, HEX(0xFFFFFF));
            gfx_line(g, bx + 7, by + 12 + t, bx + 13, by + 5 + t, HEX(0xFFFFFF));
        }
    } else {
        gfx_round_fill(g, bx, by, 18, 18, 5, HEX(0xFFFFFF));
        gfx_round_outline(g, bx, by, 18, 18, 5, w->hover ? UI_COLOR_ACCENT : HEX(0xB8C0CC));
    }
    if (w->focused) widget_draw_focus_ring(g, (struct gfx_rect){bx, by, 18, 18}, 5);
    const struct ui_font *f = &ui_font_regular;
    gfx_text(g, bx + 26, w->r.y + (w->r.h + f->ascent - f->descent) / 2, f, c->text,
             w->enabled ? UI_COLOR_TEXT : UI_COLOR_TEXT_SECONDARY);
}

static bool checkbox_event(ui_widget *w, const ui_event *e) {
    struct checkbox *c = w->priv;
    bool toggle = (e->type == UI_EVENT_MOUSE_UP && e->button == 1 && e->x >= 0 && e->x < w->r.w && e->y >= 0 &&
                   e->y < w->r.h) ||
                  (e->type == UI_EVENT_KEY && e->key == KEY_SPACE);
    if (!toggle) return e->type == UI_EVENT_MOUSE_DOWN;
    c->checked = !c->checked;
    ui_widget_redraw(w);
    if (c->cb) c->cb(w, c->data);
    return true;
}

static void checkbox_destroy(ui_widget *w) { free(((struct checkbox *)w->priv)->text); }

static const struct widget_class checkbox_class = {"checkbox", checkbox_measure, 0, checkbox_draw, checkbox_event,
                                                   checkbox_destroy, true};

ui_widget *ui_checkbox(const char *text, bool checked, ui_widget_fn on_change, void *data) {
    ui_widget *w = widget_new(&checkbox_class, sizeof(struct checkbox));
    struct checkbox *c = w->priv;
    c->text = strdup(text);
    c->checked = checked;
    c->cb = on_change;
    c->data = data;
    return w;
}

bool ui_checkbox_checked(ui_widget *w) { return ((struct checkbox *)w->priv)->checked; }
void ui_checkbox_set_checked(ui_widget *w, bool checked) {
    ((struct checkbox *)w->priv)->checked = checked;
    ui_widget_redraw(w);
}

// --- separator, spacer, progress ------------------------------------------------------

static void separator_measure(ui_widget *w, int *width, int *height) {
    *width = 1;
    *height = 1;
}
static void separator_draw(ui_widget *w, struct gfx *g) {
    if (w->r.w >= w->r.h) gfx_hline(g, w->r.x, w->r.y + w->r.h / 2, w->r.w, UI_COLOR_BORDER);
    else gfx_vline(g, w->r.x + w->r.w / 2, w->r.y, w->r.h, UI_COLOR_BORDER);
}
static const struct widget_class separator_class = {"separator", separator_measure, 0, separator_draw, 0, 0, false};
ui_widget *ui_separator(void) { return widget_new(&separator_class, 0); }

static const struct widget_class spacer_class = {"spacer", 0, 0, 0, 0, 0, false};
ui_widget *ui_spacer(void) { return widget_new(&spacer_class, 0); }

static void progress_measure(ui_widget *w, int *width, int *height) {
    *width = 120;
    *height = 8;
}
static void progress_draw(ui_widget *w, struct gfx *g) {
    double v = *(double *)w->priv;
    int h = 8, y = w->r.y + (w->r.h - h) / 2;
    gfx_round_fill(g, w->r.x, y, w->r.w, h, 4, HEX(0xE3E7ED));
    int fw = (int)(w->r.w * (v < 0 ? 0 : v > 1 ? 1 : v));
    if (fw > 0) gfx_round_gradient(g, w->r.x, y, fw < h ? h : fw, h, 4, HEX(0x60A5FA), UI_COLOR_ACCENT);
}
static const struct widget_class progress_class = {"progress", progress_measure, 0, progress_draw, 0, 0, false};
ui_widget *ui_progress(void) { return widget_new(&progress_class, sizeof(double)); }
void ui_progress_set(ui_widget *w, double fraction) {
    *(double *)w->priv = fraction;
    ui_widget_redraw(w);
}

// --- canvas ---------------------------------------------------------------------------

struct canvas {
    ui_draw_fn draw;
    ui_event_fn event;
    void *data;
};

static void canvas_draw(ui_widget *w, struct gfx *g) {
    struct canvas *c = w->priv;
    if (!c->draw) return;
    int ox = g->ox, oy = g->oy;
    g->ox += w->r.x;
    g->oy += w->r.y;
    c->draw(w, g, w->r.w, w->r.h, c->data);
    g->ox = ox;
    g->oy = oy;
}

static bool canvas_event(ui_widget *w, const ui_event *e) {
    struct canvas *c = w->priv;
    return c->event ? c->event(w, e, c->data) : false;
}

static const struct widget_class canvas_class = {"canvas", 0, 0, canvas_draw, canvas_event, 0, false};

ui_widget *ui_canvas(ui_draw_fn draw, ui_event_fn event, void *data) {
    ui_widget *w = widget_new(&canvas_class, sizeof(struct canvas));
    struct canvas *c = w->priv;
    c->draw = draw;
    c->event = event;
    c->data = data;
    return w;
}

void ui_canvas_set_focusable(ui_widget *w, bool focusable) { w->focusable = focusable; }
