// exsui internals shared by the toolkit's source files.
#pragma once
#include "exsui.h"
#include "exs_wire.h"
#include <stddef.h>

struct widget_class {
    const char *name;
    // Natural size.
    void (*measure)(ui_widget *w, int *width, int *height);
    // Places the children inside w->r (absolute window coordinates).
    void (*layout)(ui_widget *w);
    // Draws the widget (not its children) with g's origin at the window's corner.
    void (*draw)(ui_widget *w, struct gfx *g);
    bool (*event)(ui_widget *w, const ui_event *e);
    void (*destroy)(ui_widget *w);
    bool focusable;
};

struct ui_widget {
    const struct widget_class *cls;
    ui_window *win;
    ui_widget *parent, *children, *next;
    struct gfx_rect r; // window coordinates
    int min_w, min_h;
    bool expand;
    bool visible, enabled;
    bool hover, pressed, focused;
    bool focusable; // overrides the class (canvas)
    void *data;     // the application's
    void *priv;     // the class's
    void (*on_destroy)(ui_widget *w, void *data);
    void *destroy_data;
};

struct ui_window {
    uint32_t id;
    unsigned flags;
    int w, h;
    uint32_t *px;
    uint64_t px_len;
    char shm[64];
    int shm_gen;
    struct gfx g;
    ui_widget *root;
    ui_widget *focus, *hover, *capture;
    struct gfx_rect dirty;
    bool needs_layout, visible, destroyed;
    int cursor;
    ui_close_fn on_close;
    void *close_data;
    ui_key_fn on_key;
    void *key_data;
    void (*on_destroy)(ui_window *win, void *data);
    void *destroy_data;
    void (*on_resize)(ui_window *win, void *data);
    void *resize_data;
    void *data;
    uint64_t last_click_ms;
    int last_click_x, last_click_y, clicks;
    ui_window *next;
};

ui_widget *widget_new(const struct widget_class *cls, size_t priv_size);
void widget_add_child(ui_widget *parent, ui_widget *child);
void widget_measure(ui_widget *w, int *width, int *height);
void widget_layout(ui_widget *w); // positions w's children (w->r already set)
bool widget_is_focusable(ui_widget *w);
void widget_draw_focus_ring(struct gfx *g, struct gfx_rect r, int radius);
uint64_t ui_now_ms(void);
void ui_send(const void *msg, uint32_t size);
int ui_line_h(const struct ui_font *f);
// Starts or stops the shared caret blink timer for w.
void ui_caret_start(ui_widget *w);
bool ui_caret_visible(void);
