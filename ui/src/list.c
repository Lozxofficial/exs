// The list widget: rows of text with optional detail text and icons,
// selection with the mouse or arrow keys, and scrolling.
#include "ui_internal.h"
#include <exs/input.h>
#include <stdlib.h>
#include <string.h>

#define ROW_H 32
#define BAR_W 10

struct item {
    char *text, *detail;
    uint32_t icon_ch, icon_color;
};

struct list {
    struct item *items;
    int n, cap;
    int selected, hover_row;
    int scroll;
    bool dragging_bar;
    int bar_grab;
    ui_widget_fn on_select, on_activate;
    void *select_data, *activate_data;
};

static int content_h(struct list *l) { return l->n * ROW_H; }

static void clamp(ui_widget *w) {
    struct list *l = w->priv;
    int max = content_h(l) - (w->r.h - 2);
    if (l->scroll > max) l->scroll = max;
    if (l->scroll < 0) l->scroll = 0;
}

static void scroll_to(ui_widget *w, int row) {
    struct list *l = w->priv;
    int top = row * ROW_H, view = w->r.h - 2;
    if (top < l->scroll) l->scroll = top;
    if (top + ROW_H > l->scroll + view) l->scroll = top + ROW_H - view;
    clamp(w);
}

static void list_measure(ui_widget *w, int *width, int *height) {
    *width = 160;
    *height = ROW_H * 3 + 2;
}

static void list_draw(ui_widget *w, struct gfx *g) {
    struct list *l = w->priv;
    gfx_fill(g, w->r.x, w->r.y, w->r.w, w->r.h, HEX(0xFFFFFF));
    gfx_outline(g, w->r.x, w->r.y, w->r.w, w->r.h, w->focused ? UI_COLOR_ACCENT : UI_COLOR_BORDER);
    struct gfx_rect old = gfx_push_clip(g, w->r.x + 1, w->r.y + 1, w->r.w - 2, w->r.h - 2);
    const struct ui_font *f = &ui_font_regular;
    bool bar = content_h(l) > w->r.h - 2;
    int right = w->r.x + w->r.w - 1 - (bar ? BAR_W : 0);
    for (int i = l->scroll / ROW_H; i < l->n; i++) {
        int y = w->r.y + 1 + i * ROW_H - l->scroll;
        if (y > w->r.y + w->r.h) break;
        struct item *it = &l->items[i];
        if (i == l->selected)
            gfx_round_fill(g, w->r.x + 4, y + 2, right - w->r.x - 8, ROW_H - 4, 6,
                           w->focused ? UI_COLOR_SELECTION : HEX(0xE9ECF1));
        else if (i == l->hover_row)
            gfx_round_fill(g, w->r.x + 4, y + 2, right - w->r.x - 8, ROW_H - 4, 6, HEX(0xF3F5F8));
        int x = w->r.x + 12, base = y + (ROW_H + f->ascent - f->descent) / 2;
        if (it->icon_ch == UI_ICON_FOLDER) {
            gfx_round_fill(g, x, y + 8, 8, 5, 2, it->icon_color); // the tab
            gfx_round_fill(g, x, y + 10, 18, 14, 3, it->icon_color);
            gfx_fill(g, x + 1, y + 13, 16, 1, RGBA(255, 255, 255, 90));
            x += 28;
        } else if (it->icon_ch == UI_ICON_FILE) {
            gfx_round_fill(g, x + 2, y + 6, 14, 19, 3, it->icon_color);
            gfx_round_fill(g, x + 3, y + 7, 12, 17, 2, HEX(0xFFFFFF));
            for (int k = 0; k < 3; k++) gfx_fill(g, x + 5, y + 12 + k * 4, k == 2 ? 5 : 8, 1, it->icon_color);
            x += 28;
        } else if (it->icon_ch) {
            gfx_round_fill(g, x, y + 7, 18, 18, 5, it->icon_color);
            char u[5] = {0};
            utf8_encode(it->icon_ch, u);
            int iw = gfx_text_width(&ui_font_small, u);
            gfx_text(g, x + 9 - iw / 2, y + 7 + 13, &ui_font_small, u, HEX(0xFFFFFF));
            x += 28;
        }
        int dw = it->detail ? gfx_text_width(&ui_font_small, it->detail) : 0;
        gfx_text_fit(g, x, base, f, it->text, right - x - dw - 20, UI_COLOR_TEXT);
        if (it->detail) gfx_text(g, right - 12 - dw, base, &ui_font_small, it->detail, UI_COLOR_TEXT_SECONDARY);
    }
    gfx_set_clip(g, old);
    if (bar) {
        int view = w->r.h - 2, ch = content_h(l);
        int th = view * view / ch;
        if (th < 24) th = 24;
        int ty = w->r.y + 1 + (view - th) * l->scroll / (ch - view);
        gfx_round_fill(g, right + 2, ty + 2, BAR_W - 4, th - 4, 3,
                       l->dragging_bar ? RGBA(60, 70, 90, 150) : RGBA(60, 70, 90, 90));
    }
}

static void select_row(ui_widget *w, int row) {
    struct list *l = w->priv;
    if (row < 0 || row >= l->n) return;
    bool changed = row != l->selected;
    l->selected = row;
    scroll_to(w, row);
    ui_widget_redraw(w);
    if (changed && l->on_select) l->on_select(w, l->select_data);
}

static bool list_event(ui_widget *w, const ui_event *e) {
    struct list *l = w->priv;
    int row = (e->y - 1 + l->scroll) / ROW_H;
    bool bar = content_h(l) > w->r.h - 2;
    switch (e->type) {
    case UI_EVENT_WHEEL:
        l->scroll += e->wheel * ROW_H * 2;
        clamp(w);
        ui_widget_redraw(w);
        return true;
    case UI_EVENT_MOUSE_MOVE:
        if (l->dragging_bar) {
            int view = w->r.h - 2;
            l->scroll += (e->y - l->bar_grab) * content_h(l) / view;
            l->bar_grab = e->y;
            clamp(w);
            ui_widget_redraw(w);
            return true;
        }
        if (row != l->hover_row) {
            l->hover_row = e->y >= 0 && e->y < w->r.h && row < l->n ? row : -1;
            ui_widget_redraw(w);
        }
        return true;
    case UI_EVENT_LEAVE:
        l->hover_row = -1;
        ui_widget_redraw(w);
        return true;
    case UI_EVENT_MOUSE_DOWN:
        if (bar && e->x >= w->r.w - 1 - BAR_W) {
            l->dragging_bar = true;
            l->bar_grab = e->y;
            return true;
        }
        select_row(w, row);
        if (e->clicks == 2 && row == l->selected && row < l->n && l->on_activate) l->on_activate(w, l->activate_data);
        return true;
    case UI_EVENT_MOUSE_UP:
        l->dragging_bar = false;
        ui_widget_redraw(w);
        return true;
    case UI_EVENT_KEY: {
        int page = (w->r.h - 2) / ROW_H;
        switch (e->key) {
        case KEY_UP: select_row(w, l->selected > 0 ? l->selected - 1 : 0); return true;
        case KEY_DOWN: select_row(w, l->selected + 1 < l->n ? l->selected + 1 : l->n - 1); return true;
        case KEY_PAGEUP: select_row(w, l->selected - page > 0 ? l->selected - page : 0); return true;
        case KEY_PAGEDOWN: select_row(w, l->selected + page < l->n ? l->selected + page : l->n - 1); return true;
        case KEY_HOME: select_row(w, 0); return true;
        case KEY_END: select_row(w, l->n - 1); return true;
        case KEY_ENTER:
        case KEY_KPENTER:
            if (l->selected >= 0 && l->on_activate) l->on_activate(w, l->activate_data);
            return true;
        }
        if (e->ch > 32 && !(e->mods & UI_MOD_CTRL)) { // jump to the next row starting with the letter
            for (int k = 1; k <= l->n; k++) {
                int i = (l->selected + k) % l->n;
                char c = l->items[i].text[0];
                if ((c | 32) == ((int)e->ch | 32)) {
                    select_row(w, i);
                    break;
                }
            }
            return true;
        }
        return false;
    }
    }
    return false;
}

static void list_destroy(ui_widget *w) {
    ui_list_clear(w);
    free(((struct list *)w->priv)->items);
}

static const struct widget_class list_class = {"list", list_measure, 0, list_draw, list_event, list_destroy, true};

ui_widget *ui_list(void) {
    ui_widget *w = widget_new(&list_class, sizeof(struct list));
    struct list *l = w->priv;
    l->selected = l->hover_row = -1;
    return w;
}

int ui_list_add(ui_widget *w, const char *text, const char *detail) {
    struct list *l = w->priv;
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 32;
        l->items = realloc(l->items, l->cap * sizeof(struct item));
    }
    l->items[l->n] = (struct item){strdup(text), detail ? strdup(detail) : 0, 0, 0};
    ui_widget_redraw(w);
    return l->n++;
}

void ui_list_set_icon(ui_widget *w, int index, uint32_t ch, uint32_t color) {
    struct list *l = w->priv;
    if (index < 0 || index >= l->n) return;
    l->items[index].icon_ch = ch;
    l->items[index].icon_color = color;
    ui_widget_redraw(w);
}

void ui_list_clear(ui_widget *w) {
    struct list *l = w->priv;
    for (int i = 0; i < l->n; i++) {
        free(l->items[i].text);
        free(l->items[i].detail);
    }
    l->n = 0;
    l->selected = l->hover_row = -1;
    l->scroll = 0;
    ui_widget_redraw(w);
}

int ui_list_count(ui_widget *w) { return ((struct list *)w->priv)->n; }

const char *ui_list_text(ui_widget *w, int index) {
    struct list *l = w->priv;
    return index >= 0 && index < l->n ? l->items[index].text : 0;
}

int ui_list_selected(ui_widget *w) { return ((struct list *)w->priv)->selected; }

void ui_list_set_selected(ui_widget *w, int index) {
    struct list *l = w->priv;
    l->selected = index >= 0 && index < l->n ? index : -1;
    if (l->selected >= 0 && w->r.h > 0) scroll_to(w, l->selected);
    ui_widget_redraw(w);
}

void ui_list_on_select(ui_widget *w, ui_widget_fn cb, void *data) {
    struct list *l = w->priv;
    l->on_select = cb;
    l->select_data = data;
}

void ui_list_on_activate(ui_widget *w, ui_widget_fn cb, void *data) {
    struct list *l = w->priv;
    l->on_activate = cb;
    l->activate_data = data;
}
