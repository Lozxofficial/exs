// Text entry widgets: the single-line textbox and the multi-line textarea.
#include "ui_internal.h"
#include <exs/input.h>
#include <stdlib.h>
#include <string.h>

// --- an editable UTF-8 buffer ---------------------------------------------------------

struct tbuf {
    char *s;
    int len, cap;
    int cursor, anchor; // byte offsets; selection is between them
};

static void tb_reserve(struct tbuf *b, int need) {
    if (need + 1 <= b->cap) return;
    int cap = b->cap ? b->cap : 64;
    while (cap < need + 1) cap *= 2;
    b->s = realloc(b->s, cap);
    b->cap = cap;
}

static void tb_set(struct tbuf *b, const char *text) {
    int n = strlen(text);
    tb_reserve(b, n);
    memcpy(b->s, text, n + 1);
    b->len = n;
    b->cursor = b->anchor = n;
}

static bool tb_has_sel(struct tbuf *b) { return b->cursor != b->anchor; }
static int tb_sel_start(struct tbuf *b) { return b->cursor < b->anchor ? b->cursor : b->anchor; }
static int tb_sel_end(struct tbuf *b) { return b->cursor > b->anchor ? b->cursor : b->anchor; }

static void tb_delete(struct tbuf *b, int from, int to) {
    if (to <= from) return;
    memmove(b->s + from, b->s + to, b->len - to + 1);
    b->len -= to - from;
    b->cursor = b->anchor = from;
}

static bool tb_delete_sel(struct tbuf *b) {
    if (!tb_has_sel(b)) return false;
    tb_delete(b, tb_sel_start(b), tb_sel_end(b));
    return true;
}

static void tb_insert(struct tbuf *b, const char *text, int n) {
    tb_delete_sel(b);
    tb_reserve(b, b->len + n);
    memmove(b->s + b->cursor + n, b->s + b->cursor, b->len - b->cursor + 1);
    memcpy(b->s + b->cursor, text, n);
    b->len += n;
    b->cursor = b->anchor = b->cursor + n;
}

static char *tb_sel_copy(struct tbuf *b) {
    int s = tb_sel_start(b), e = tb_sel_end(b);
    char *r = malloc(e - s + 1);
    memcpy(r, b->s + s, e - s);
    r[e - s] = 0;
    return r;
}

static bool is_word(char c) { return (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z') || c == '_' || (c & 0x80); }

static int word_left(struct tbuf *b, int pos) {
    while (pos > 0 && !is_word(b->s[pos - 1])) pos--;
    while (pos > 0 && is_word(b->s[pos - 1])) pos--;
    return pos;
}

static int word_right(struct tbuf *b, int pos) {
    while (pos < b->len && !is_word(b->s[pos])) pos++;
    while (pos < b->len && is_word(b->s[pos])) pos++;
    return pos;
}

static void tb_move(struct tbuf *b, int pos, bool extend) {
    b->cursor = pos < 0 ? 0 : pos > b->len ? b->len : pos;
    if (!extend) b->anchor = b->cursor;
}

// Clipboard and character keys common to both widgets. Returns 1 if the text
// changed, 0 if only the cursor did, -1 if the key wasn't handled.
static int tb_common_key(struct tbuf *b, const ui_event *e, bool readonly) {
    bool shift = e->mods & UI_MOD_SHIFT, ctrl = e->mods & UI_MOD_CTRL;
    if (ctrl && e->ch == 1) { // ^A
        b->anchor = 0;
        b->cursor = b->len;
        return 0;
    }
    if (ctrl && (e->ch == 3 || e->ch == 24)) { // ^C, ^X
        if (!tb_has_sel(b)) return 0;
        char *t = tb_sel_copy(b);
        ui_clipboard_set(t);
        free(t);
        if (e->ch == 24 && !readonly) {
            tb_delete_sel(b);
            return 1;
        }
        return 0;
    }
    if (ctrl && e->ch == 22) { // ^V
        if (readonly) return 0;
        char *t = ui_clipboard_get();
        tb_insert(b, t, strlen(t));
        free(t);
        return 1;
    }
    switch (e->key) {
    case KEY_LEFT:
        if (tb_has_sel(b) && !shift) tb_move(b, tb_sel_start(b), false);
        else tb_move(b, ctrl ? word_left(b, b->cursor) : utf8_prev(b->s, b->cursor), shift);
        return 0;
    case KEY_RIGHT:
        if (tb_has_sel(b) && !shift) tb_move(b, tb_sel_end(b), false);
        else tb_move(b, ctrl ? word_right(b, b->cursor) : utf8_next_pos(b->s, b->cursor), shift);
        return 0;
    case KEY_BACKSPACE:
        if (readonly) return 0;
        if (!tb_delete_sel(b) && b->cursor > 0)
            tb_delete(b, ctrl ? word_left(b, b->cursor) : utf8_prev(b->s, b->cursor), b->cursor);
        return 1;
    case KEY_DELETE:
        if (readonly) return 0;
        if (!tb_delete_sel(b) && b->cursor < b->len)
            tb_delete(b, b->cursor, ctrl ? word_right(b, b->cursor) : utf8_next_pos(b->s, b->cursor));
        return 1;
    }
    if (e->ch >= 32 && e->ch != 127 && !ctrl && !(e->mods & UI_MOD_ALT)) {
        if (readonly) return 0;
        char u[4];
        tb_insert(b, u, utf8_encode(e->ch, u));
        return 1;
    }
    return -1;
}

static void draw_field_frame(ui_widget *w, struct gfx *g, struct gfx_rect r) {
    gfx_round_fill(g, r.x, r.y, r.w, r.h, 7, w->enabled ? HEX(0xFFFFFF) : HEX(0xF1F3F6));
    gfx_round_outline(g, r.x, r.y, r.w, r.h, 7, w->focused ? UI_COLOR_ACCENT : w->hover ? HEX(0xB4BDC9) : UI_COLOR_BORDER);
    if (w->focused)
        gfx_round_outline(g, r.x - 1, r.y - 1, r.w + 2, r.h + 2, 8, WITH_ALPHA(UI_COLOR_ACCENT, 70));
}

// --- textbox --------------------------------------------------------------------------

struct textbox {
    struct tbuf b;
    char *placeholder;
    int scroll; // pixels
    ui_widget_fn on_change, on_enter;
    void *change_data, *enter_data;
};

#define TB_PAD 10

static void textbox_measure(ui_widget *w, int *width, int *height) {
    *width = 160;
    *height = 32;
}

static struct gfx_rect field_rect(ui_widget *w) {
    struct gfx_rect r = w->r;
    int h = r.h > 32 ? 32 : r.h;
    r.y += (r.h - h) / 2;
    r.h = h;
    return r;
}

static void textbox_scroll_to_cursor(ui_widget *w) {
    struct textbox *t = w->priv;
    int inner = w->r.w - 2 * TB_PAD;
    int cx = gfx_text_width_n(&ui_font_regular, t->b.s, t->b.cursor);
    if (cx - t->scroll > inner) t->scroll = cx - inner;
    if (cx - t->scroll < 0) t->scroll = cx;
    int total = gfx_text_width(&ui_font_regular, t->b.s);
    if (total - t->scroll < inner && t->scroll > 0) t->scroll = total > inner ? total - inner : 0;
}

static void textbox_draw(ui_widget *w, struct gfx *g) {
    textbox_scroll_to_cursor(w); // the width may have changed since the text did
    struct textbox *t = w->priv;
    struct gfx_rect r = field_rect(w);
    draw_field_frame(w, g, r);
    const struct ui_font *f = &ui_font_regular;
    int base = r.y + (r.h + f->ascent - f->descent) / 2;
    struct gfx_rect old = gfx_push_clip(g, r.x + 4, r.y + 2, r.w - 8, r.h - 4);
    int x0 = r.x + TB_PAD - t->scroll;
    if (!t->b.len && t->placeholder && !w->focused) {
        gfx_text(g, r.x + TB_PAD, base, f, t->placeholder, HEX(0x9CA3AF));
    } else {
        if (tb_has_sel(&t->b)) {
            int sx = gfx_text_width_n(f, t->b.s, tb_sel_start(&t->b));
            int ex = gfx_text_width_n(f, t->b.s, tb_sel_end(&t->b));
            gfx_fill(g, x0 + sx, r.y + 6, ex - sx, r.h - 12, w->focused ? UI_COLOR_SELECTION : HEX(0xE5E7EB));
        }
        gfx_text(g, x0, base, f, t->b.s, w->enabled ? UI_COLOR_TEXT : UI_COLOR_TEXT_SECONDARY);
        if (!t->b.len && t->placeholder) gfx_text(g, r.x + TB_PAD, base, f, t->placeholder, HEX(0xB6BCC6));
    }
    if (w->focused && ui_caret_visible()) {
        int cx = x0 + gfx_text_width_n(f, t->b.s, t->b.cursor);
        gfx_fill(g, cx, r.y + 7, 1, r.h - 14, UI_COLOR_TEXT);
    }
    gfx_set_clip(g, old);
}

static void textbox_changed(ui_widget *w) {
    struct textbox *t = w->priv;
    if (t->on_change) t->on_change(w, t->change_data);
}

static bool textbox_event(ui_widget *w, const ui_event *e) {
    struct textbox *t = w->priv;
    switch (e->type) {
    case UI_EVENT_FOCUS: ui_caret_start(w); return true;
    case UI_EVENT_ENTER: ui_window_set_cursor(w->win, CURSOR_TEXT); return true;
    case UI_EVENT_LEAVE: ui_window_set_cursor(w->win, CURSOR_ARROW); return true;
    case UI_EVENT_MOUSE_DOWN:
    case UI_EVENT_MOUSE_MOVE: {
        if (e->type == UI_EVENT_MOUSE_MOVE && !w->pressed) return false;
        int pos = gfx_text_hit(&ui_font_regular, t->b.s, e->x - TB_PAD + t->scroll);
        if (e->type == UI_EVENT_MOUSE_DOWN && e->clicks >= 2) {
            t->b.anchor = word_left(&t->b, pos);
            t->b.cursor = word_right(&t->b, pos);
            if (e->clicks >= 3) t->b.anchor = 0, t->b.cursor = t->b.len;
        } else {
            tb_move(&t->b, pos, e->type == UI_EVENT_MOUSE_MOVE || (e->mods & UI_MOD_SHIFT));
        }
        textbox_scroll_to_cursor(w);
        ui_caret_start(w);
        return true;
    }
    case UI_EVENT_KEY: {
        if (e->key == KEY_ENTER || e->key == KEY_KPENTER) {
            if (t->on_enter) t->on_enter(w, t->enter_data);
            return t->on_enter != 0;
        }
        bool shift = e->mods & UI_MOD_SHIFT;
        int r;
        if (e->key == KEY_HOME) tb_move(&t->b, 0, shift), r = 0;
        else if (e->key == KEY_END) tb_move(&t->b, t->b.len, shift), r = 0;
        else r = tb_common_key(&t->b, e, false);
        if (r < 0) return false;
        textbox_scroll_to_cursor(w);
        ui_caret_start(w);
        if (r) textbox_changed(w);
        return true;
    }
    }
    return false;
}

static void textbox_destroy(ui_widget *w) {
    struct textbox *t = w->priv;
    free(t->b.s);
    free(t->placeholder);
}

static const struct widget_class textbox_class = {"textbox", textbox_measure, 0, textbox_draw, textbox_event,
                                                  textbox_destroy, true};

ui_widget *ui_textbox(const char *placeholder) {
    ui_widget *w = widget_new(&textbox_class, sizeof(struct textbox));
    struct textbox *t = w->priv;
    tb_set(&t->b, "");
    if (placeholder) t->placeholder = strdup(placeholder);
    return w;
}

const char *ui_textbox_text(ui_widget *w) { return ((struct textbox *)w->priv)->b.s; }

void ui_textbox_set_text(ui_widget *w, const char *text) {
    struct textbox *t = w->priv;
    tb_set(&t->b, text);
    textbox_scroll_to_cursor(w);
    ui_widget_redraw(w);
}

void ui_textbox_on_change(ui_widget *w, ui_widget_fn cb, void *data) {
    struct textbox *t = w->priv;
    t->on_change = cb;
    t->change_data = data;
}

void ui_textbox_on_enter(ui_widget *w, ui_widget_fn cb, void *data) {
    struct textbox *t = w->priv;
    t->on_enter = cb;
    t->enter_data = data;
}

// --- textarea -------------------------------------------------------------------------

struct textarea {
    struct tbuf b;
    int *lines; // byte offset where each line starts
    int nlines, lines_cap;
    int scroll_y, scroll_x;
    int goal_x; // pixel column kept while moving up and down, -1 none
    bool mono, readonly, modified;
    bool dragging_bar;
    int bar_grab;
    ui_widget_fn on_change;
    void *change_data;
};

#define TA_PAD 8
#define BAR_W 10

static const struct ui_font *ta_font(struct textarea *t) { return t->mono ? &ui_font_mono : &ui_font_regular; }
static int ta_line_h(struct textarea *t) { return ui_line_h(ta_font(t)) + 2; }

static void ta_index(struct textarea *t) {
    t->nlines = 0;
    for (int i = 0;; i++) {
        if (t->nlines == t->lines_cap) {
            t->lines_cap = t->lines_cap ? t->lines_cap * 2 : 64;
            t->lines = realloc(t->lines, t->lines_cap * sizeof(int));
        }
        if (i == 0 || t->b.s[i - 1] == '\n') t->lines[t->nlines++] = i;
        if (i >= t->b.len) break;
    }
}

static int ta_line_of(struct textarea *t, int pos) {
    int lo = 0, hi = t->nlines - 1;
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if (t->lines[mid] <= pos) lo = mid;
        else hi = mid - 1;
    }
    return lo;
}

static int ta_line_end(struct textarea *t, int line) {
    return line + 1 < t->nlines ? t->lines[line + 1] - 1 : t->b.len;
}

static int ta_x_of(struct textarea *t, int pos) {
    int line = ta_line_of(t, pos);
    return gfx_text_width_n(ta_font(t), t->b.s + t->lines[line], pos - t->lines[line]);
}

// Byte offset on `line` closest to pixel column x.
static int ta_pos_at(struct textarea *t, int line, int x) {
    if (line < 0) return 0;
    if (line >= t->nlines) return t->b.len;
    int start = t->lines[line], end = ta_line_end(t, line);
    char saved = t->b.s[end];
    t->b.s[end] = 0;
    int i = gfx_text_hit(ta_font(t), t->b.s + start, x);
    t->b.s[end] = saved;
    return start + i;
}

static struct gfx_rect ta_view(ui_widget *w) {
    return (struct gfx_rect){w->r.x + 1, w->r.y + 1, w->r.w - 2 - BAR_W, w->r.h - 2};
}

static int ta_content_h(struct textarea *t) { return t->nlines * ta_line_h(t) + 2 * TA_PAD; }

static void ta_clamp_scroll(ui_widget *w) {
    struct textarea *t = w->priv;
    int max = ta_content_h(t) - ta_view(w).h;
    if (t->scroll_y > max) t->scroll_y = max;
    if (t->scroll_y < 0) t->scroll_y = 0;
    if (t->scroll_x < 0) t->scroll_x = 0;
}

static void ta_scroll_to_cursor(ui_widget *w) {
    struct textarea *t = w->priv;
    struct gfx_rect v = ta_view(w);
    int lh = ta_line_h(t), line = ta_line_of(t, t->b.cursor);
    int top = TA_PAD + line * lh;
    if (top < t->scroll_y) t->scroll_y = top - TA_PAD;
    if (top + lh > t->scroll_y + v.h) t->scroll_y = top + lh + TA_PAD - v.h;
    int cx = ta_x_of(t, t->b.cursor), inner = v.w - 2 * TA_PAD;
    if (cx - t->scroll_x > inner - 4) t->scroll_x = cx - inner + 40;
    if (cx - t->scroll_x < 0) t->scroll_x = cx > 40 ? cx - 40 : 0;
    ta_clamp_scroll(w);
}

static void textarea_measure(ui_widget *w, int *width, int *height) {
    *width = 200;
    *height = 120;
}

static void draw_scrollbar(struct gfx *g, int x, int y, int h, int content, int view, int pos, bool hot) {
    if (content <= view) return;
    int th = h * view / content;
    if (th < 24) th = 24;
    int ty = y + (h - th) * pos / (content - view);
    gfx_round_fill(g, x + 2, ty + 2, BAR_W - 4, th - 4, 3, hot ? RGBA(60, 70, 90, 150) : RGBA(60, 70, 90, 90));
}

static void textarea_draw(ui_widget *w, struct gfx *g) {
    struct textarea *t = w->priv;
    const struct ui_font *f = ta_font(t);
    gfx_fill(g, w->r.x, w->r.y, w->r.w, w->r.h, HEX(0xFFFFFF));
    gfx_outline(g, w->r.x, w->r.y, w->r.w, w->r.h, w->focused ? UI_COLOR_ACCENT : UI_COLOR_BORDER);
    struct gfx_rect v = ta_view(w);
    struct gfx_rect old = gfx_push_clip(g, v.x, v.y, v.w, v.h);
    int lh = ta_line_h(t), first = (t->scroll_y - TA_PAD) / lh;
    if (first < 0) first = 0;
    int s0 = tb_sel_start(&t->b), s1 = tb_sel_end(&t->b);
    int x0 = v.x + TA_PAD - t->scroll_x;
    for (int line = first; line < t->nlines; line++) {
        int y = v.y + TA_PAD + line * lh - t->scroll_y;
        if (y > v.y + v.h) break;
        int start = t->lines[line], end = ta_line_end(t, line);
        if (s1 > start && s0 <= end && s0 != s1) { // selection on this line
            int a = s0 > start ? s0 : start, b = s1 < end ? s1 : end;
            int ax = gfx_text_width_n(f, t->b.s + start, a - start), bx = gfx_text_width_n(f, t->b.s + start, b - start);
            if (s1 > end) bx += 6; // the newline is selected too
            gfx_fill(g, x0 + ax, y, bx - ax, lh, w->focused ? UI_COLOR_SELECTION : HEX(0xE5E7EB));
        }
        gfx_text_n(g, x0, y + 1 + f->ascent, f, t->b.s + start, end - start, UI_COLOR_TEXT);
    }
    if (w->focused && ui_caret_visible() && !t->readonly) {
        int line = ta_line_of(t, t->b.cursor);
        int y = v.y + TA_PAD + line * lh - t->scroll_y;
        gfx_fill(g, x0 + ta_x_of(t, t->b.cursor), y + 1, 1, lh - 2, UI_COLOR_TEXT);
    }
    gfx_set_clip(g, old);
    draw_scrollbar(g, w->r.x + w->r.w - 1 - BAR_W, w->r.y + 1, w->r.h - 2, ta_content_h(t), v.h, t->scroll_y,
                   t->dragging_bar);
}

static void ta_changed(ui_widget *w) {
    struct textarea *t = w->priv;
    ta_index(t);
    t->modified = true;
    if (t->on_change) t->on_change(w, t->change_data);
}

static bool textarea_event(ui_widget *w, const ui_event *e) {
    struct textarea *t = w->priv;
    struct gfx_rect v = ta_view(w);
    int lh = ta_line_h(t);
    switch (e->type) {
    case UI_EVENT_FOCUS: ui_caret_start(w); return true;
    case UI_EVENT_ENTER: ui_window_set_cursor(w->win, CURSOR_TEXT); return true;
    case UI_EVENT_LEAVE: ui_window_set_cursor(w->win, CURSOR_ARROW); return true;
    case UI_EVENT_WHEEL:
        t->scroll_y += e->wheel * lh * 3;
        ta_clamp_scroll(w);
        ui_widget_redraw(w);
        return true;
    case UI_EVENT_MOUSE_DOWN:
        if (e->x >= w->r.w - 1 - BAR_W) { // scrollbar
            t->dragging_bar = true;
            t->bar_grab = e->y;
            return true;
        }
        /* fall through */
    case UI_EVENT_MOUSE_MOVE: {
        if (e->type == UI_EVENT_MOUSE_MOVE && !w->pressed) return false;
        if (t->dragging_bar) {
            int content = ta_content_h(t);
            if (content > v.h) t->scroll_y += (e->y - t->bar_grab) * content / v.h;
            t->bar_grab = e->y;
            ta_clamp_scroll(w);
            ui_widget_redraw(w);
            return true;
        }
        int line = (e->y - 1 - TA_PAD + t->scroll_y) / lh;
        int pos = ta_pos_at(t, line, e->x - 1 - TA_PAD + t->scroll_x);
        if (e->type == UI_EVENT_MOUSE_DOWN && e->clicks == 2) {
            t->b.anchor = word_left(&t->b, pos);
            t->b.cursor = word_right(&t->b, pos);
        } else if (e->type == UI_EVENT_MOUSE_DOWN && e->clicks >= 3) {
            int l = ta_line_of(t, pos);
            t->b.anchor = t->lines[l];
            t->b.cursor = ta_line_end(t, l);
        } else {
            tb_move(&t->b, pos, e->type == UI_EVENT_MOUSE_MOVE || (e->mods & UI_MOD_SHIFT));
        }
        t->goal_x = -1;
        ta_scroll_to_cursor(w);
        ui_caret_start(w);
        return true;
    }
    case UI_EVENT_MOUSE_UP:
        t->dragging_bar = false;
        ui_widget_redraw(w);
        return true;
    case UI_EVENT_KEY: {
        bool shift = e->mods & UI_MOD_SHIFT, ctrl = e->mods & UI_MOD_CTRL;
        int line = ta_line_of(t, t->b.cursor), r = 0;
        int page = v.h / lh - 1;
        if (page < 1) page = 1;
        switch (e->key) {
        case KEY_UP:
        case KEY_DOWN:
        case KEY_PAGEUP:
        case KEY_PAGEDOWN: {
            if (t->goal_x < 0) t->goal_x = ta_x_of(t, t->b.cursor);
            int d = e->key == KEY_UP ? -1 : e->key == KEY_DOWN ? 1 : e->key == KEY_PAGEUP ? -page : page;
            int target = line + d;
            int pos = target < 0 ? 0 : target >= t->nlines ? t->b.len : ta_pos_at(t, target, t->goal_x);
            tb_move(&t->b, pos, shift);
            ta_scroll_to_cursor(w);
            ui_caret_start(w);
            return true;
        }
        case KEY_HOME: tb_move(&t->b, ctrl ? 0 : t->lines[line], shift); break;
        case KEY_END: tb_move(&t->b, ctrl ? t->b.len : ta_line_end(t, line), shift); break;
        case KEY_ENTER:
        case KEY_KPENTER:
            if (t->readonly) return true;
            tb_insert(&t->b, "\n", 1);
            r = 1;
            break;
        case KEY_TAB:
            if (t->readonly || ctrl) return false;
            tb_insert(&t->b, "    ", 4);
            r = 1;
            break;
        default:
            r = tb_common_key(&t->b, e, t->readonly);
            if (r < 0) return false;
        }
        t->goal_x = -1;
        if (r) ta_changed(w);
        ta_scroll_to_cursor(w);
        ui_caret_start(w);
        return true;
    }
    }
    return false;
}

static void textarea_destroy(ui_widget *w) {
    struct textarea *t = w->priv;
    free(t->b.s);
    free(t->lines);
}

static const struct widget_class textarea_class = {"textarea", textarea_measure, 0, textarea_draw, textarea_event,
                                                   textarea_destroy, true};

ui_widget *ui_textarea(void) {
    ui_widget *w = widget_new(&textarea_class, sizeof(struct textarea));
    struct textarea *t = w->priv;
    tb_set(&t->b, "");
    t->goal_x = -1;
    ta_index(t);
    return w;
}

const char *ui_textarea_text(ui_widget *w) { return ((struct textarea *)w->priv)->b.s; }

void ui_textarea_set_text(ui_widget *w, const char *text) {
    struct textarea *t = w->priv;
    tb_set(&t->b, text);
    t->b.cursor = t->b.anchor = 0;
    t->scroll_x = t->scroll_y = 0;
    ta_index(t);
    t->modified = false;
    ui_widget_redraw(w);
}

void ui_textarea_scroll_to_end(ui_widget *w) {
    struct textarea *t = w->priv;
    t->b.cursor = t->b.anchor = t->b.len;
    ta_scroll_to_cursor(w);
    ui_widget_redraw(w);
}

void ui_textarea_set_mono(ui_widget *w, bool mono) {
    ((struct textarea *)w->priv)->mono = mono;
    ui_widget_redraw(w);
}

void ui_textarea_set_readonly(ui_widget *w, bool readonly) { ((struct textarea *)w->priv)->readonly = readonly; }

void ui_textarea_on_change(ui_widget *w, ui_widget_fn cb, void *data) {
    struct textarea *t = w->priv;
    t->on_change = cb;
    t->change_data = data;
}

bool ui_textarea_modified(ui_widget *w) { return ((struct textarea *)w->priv)->modified; }
void ui_textarea_set_modified(ui_widget *w, bool modified) { ((struct textarea *)w->priv)->modified = modified; }

void ui_textarea_cursor(ui_widget *w, int *line, int *column) {
    struct textarea *t = w->priv;
    int l = ta_line_of(t, t->b.cursor), col = 1;
    for (const char *p = t->b.s + t->lines[l]; p < t->b.s + t->b.cursor; col++) utf8_next(&p);
    *line = l + 1;
    *column = col;
}
