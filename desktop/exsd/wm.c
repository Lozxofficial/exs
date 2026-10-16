// Window management: pointer and keyboard input, focus, stacking, moving,
// resizing, maximizing and the taskbar and launcher interactions.
#include "exsd.h"
#include <exs/input.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define MIN_W 160
#define MIN_H 60

uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void launch(const char *cmd) {
    pid_t pid = fork();
    if (pid == 0) {
        for (int fd = 3; fd < 64; fd++) close(fd);
        execl("/bin/sh", "sh", "-c", cmd, (char *)0);
        _exit(127);
    }
}

static bool shown(struct window *w) { return w->visible && !w->minimized; }

struct window *window_at(int x, int y) {
    struct window *found = 0;
    for (struct window *w = S.windows; w; w = w->next) // the last match is the topmost
        if (shown(w) && hit_test(w, x, y) != HIT_NONE) found = w;
    return found;
}

static struct window *topmost_normal(struct window *except) {
    struct window *found = 0;
    for (struct window *w = S.windows; w; w = w->next)
        if (w != except && shown(w) && !(w->flags & WIN_POPUP)) found = w;
    return found;
}

void wm_raise(struct window *w) {
    struct window **pp = &S.windows;
    while (*pp && *pp != w) pp = &(*pp)->next;
    if (!*pp) return;
    *pp = w->next;
    w->next = 0;
    pp = &S.windows;
    while (*pp) pp = &(*pp)->next;
    *pp = w;
    damage_window(w);
}

void wm_focus(struct window *w) {
    if (w && (w->flags & WIN_POPUP)) return;
    if (S.focus == w) return;
    if (S.focus) {
        send_event(S.focus, EVENT_FOCUS, 0, 0, 0, 0, 0, 0);
        damage_window(S.focus);
    }
    S.focus = w;
    if (w) {
        send_event(w, EVENT_FOCUS, 0, 0, 0, 1, 0, 0);
        damage_window(w);
    }
    struct gfx_rect tb = taskbar_rect();
    damage(tb.x, tb.y, tb.w, tb.h);
}

static int placed;

void wm_place(struct window *w) {
    struct gfx_rect work = {0, 0, S.width, S.height - TASKBAR_H};
    int deco = (w->flags & WIN_DECORATED) ? TITLE_H + BORDER : 0;
    if (w->flags & WIN_POPUP) {
        if (w->parent) w->x += w->parent->x, w->y += w->parent->y;
    } else if ((w->flags & WIN_DIALOG) && w->parent) {
        w->x = w->parent->x + (w->parent->w - w->w) / 2;
        w->y = w->parent->y + (w->parent->h - w->h) / 2;
    } else if (w->x < 0 || w->y < 0) {
        int step = (placed++ % 8) * 32;
        w->x = (work.w - w->w) / 2 - 96 + step;
        w->y = (work.h - w->h - deco) / 2 + deco - 64 + step;
    }
    if (w->x + w->w > work.w) w->x = work.w - w->w;
    if (w->y + w->h > work.h) w->y = work.h - w->h;
    if (w->x < 0) w->x = 0;
    if (w->y < deco) w->y = deco;
}

void wm_window_gone(struct window *w) {
    if (S.hover == w) S.hover = 0;
    if (S.grab == w) S.grab = 0;
    if (S.drag == w) S.drag = 0;
    if (S.deco_hover == w) S.deco_hover = 0;
    if (S.last_click_win == w) S.last_click_win = 0;
    if (S.focus == w) {
        S.focus = 0;
        wm_focus(topmost_normal(w));
    }
    struct gfx_rect tb = taskbar_rect();
    damage(tb.x, tb.y, tb.w, tb.h);
}

void wm_maximize(struct window *w, bool on) {
    if (!(w->flags & WIN_RESIZABLE) || w->maximized == on) return;
    damage_window(w);
    if (on) {
        w->restore = (struct gfx_rect){w->x, w->y, w->w, w->h};
        w->x = BORDER;
        w->y = TITLE_H + BORDER;
        w->w = S.width - 2 * BORDER;
        w->h = S.height - TASKBAR_H - TITLE_H - 2 * BORDER;
    } else {
        w->x = w->restore.x, w->y = w->restore.y, w->w = w->restore.w, w->h = w->restore.h;
    }
    w->maximized = on;
    damage_window(w);
    send_configure(w, w->w, w->h);
}

void wm_minimize(struct window *w) {
    damage_window(w);
    w->minimized = true;
    if (S.focus == w) wm_focus(topmost_normal(w));
    struct gfx_rect tb = taskbar_rect();
    damage(tb.x, tb.y, tb.w, tb.h);
}

static void restore_window(struct window *w) {
    w->minimized = false;
    wm_raise(w);
    wm_focus(w);
}

static void set_cursor(int c) {
    if (c < 0 || c >= CURSOR_COUNT) c = CURSOR_ARROW;
    S.cursor = c; // compose() notices the change of shape through cursor_bounds
    damage(S.cursor_rect.x, S.cursor_rect.y, S.cursor_rect.w, S.cursor_rect.h);
}

static void close_menu(void) {
    if (!S.menu_open) return;
    S.menu_open = false;
    struct gfx_rect m = menu_rect();
    damage(m.x - SHADOW, m.y - SHADOW, m.w + 2 * SHADOW, m.h + 2 * SHADOW);
    struct gfx_rect tb = taskbar_rect();
    damage(tb.x, tb.y, tb.w, tb.h);
}

static void toggle_menu(void) {
    if (S.menu_open) {
        close_menu();
        return;
    }
    menu_load();
    S.menu_open = true;
    S.menu_hover = -1;
    struct gfx_rect m = menu_rect();
    damage(m.x - SHADOW, m.y - SHADOW, m.w + 2 * SHADOW, m.h + 2 * SHADOW);
    struct gfx_rect tb = taskbar_rect();
    damage(tb.x, tb.y, tb.w, tb.h);
}

static void dismiss_popups(struct window *except) {
    for (struct window *w = S.windows; w; w = w->next)
        if ((w->flags & WIN_POPUP) && w->visible && w != except) send_event(w, EVENT_POPUP_DONE, 0, 0, 0, 0, 0, 0);
}

static void send_pointer(struct window *w, int kind, int code, int value) {
    send_event(w, kind, code, S.px - w->x, S.py - w->y, value, 0, 0);
}

// --- pointer ----------------------------------------------------------------------

static void drag_update(bool final) {
    struct window *w = S.drag;
    int dx = S.px - S.drag_px, dy = S.py - S.drag_py;
    damage_window(w);
    if (S.drag_kind == HIT_TITLE) {
        w->x = S.drag_start.x + dx;
        w->y = S.drag_start.y + dy;
        if (w->y < TITLE_H + BORDER) w->y = TITLE_H + BORDER;
        if (w->y > S.height - TASKBAR_H - 8) w->y = S.height - TASKBAR_H - 8;
    } else {
        struct gfx_rect r = S.drag_start;
        int nw = r.w, nh = r.h, nx = r.x;
        if (S.drag_kind == HIT_RESIZE_R || S.drag_kind == HIT_RESIZE_BR) nw = r.w + dx;
        if (S.drag_kind == HIT_RESIZE_L || S.drag_kind == HIT_RESIZE_BL) nw = r.w - dx;
        if (S.drag_kind == HIT_RESIZE_B || S.drag_kind == HIT_RESIZE_BR || S.drag_kind == HIT_RESIZE_BL) nh = r.h + dy;
        if (nw < MIN_W) nw = MIN_W;
        if (nh < MIN_H) nh = MIN_H;
        if (S.drag_kind == HIT_RESIZE_L || S.drag_kind == HIT_RESIZE_BL) nx = r.x + r.w - nw;
        w->x = nx;
        w->w = nw;
        w->h = nh;
        uint64_t t = now_ms();
        if (final || t - S.last_configure_ms > 40) {
            send_configure(w, nw, nh);
            S.last_configure_ms = t;
        }
    }
    damage_window(w);
}

static void hover_update(void) {
    // taskbar and menu highlights
    struct window *tw;
    int tb = taskbar_button_at(S.px, S.py, &tw);
    bool sh = start_button_at(S.px, S.py);
    int mh = S.menu_open ? menu_item_at(S.px, S.py) : -1;
    if (tb != S.taskbar_hover || sh != S.start_hover) {
        S.taskbar_hover = tb;
        S.start_hover = sh;
        struct gfx_rect r = taskbar_rect();
        damage(r.x, r.y, r.w, r.h);
    }
    if (mh != S.menu_hover) {
        S.menu_hover = mh;
        struct gfx_rect m = menu_rect();
        damage(m.x, m.y, m.w, m.h);
    }

    bool over_ui = gfx_rect_contains(taskbar_rect(), S.px, S.py) || (S.menu_open && mh != -2);
    struct window *w = over_ui ? 0 : window_at(S.px, S.py);
    enum hit h = w ? hit_test(w, S.px, S.py) : HIT_NONE;
    struct window *content = h == HIT_CONTENT ? w : 0;
    if (content != S.hover) {
        if (S.hover) send_pointer(S.hover, EVENT_LEAVE, 0, 0);
        if (content) send_pointer(content, EVENT_ENTER, 0, 0);
        S.hover = content;
    }
    if (content) send_event(content, EVENT_MOTION, 0, S.px - content->x, S.py - content->y, 0, 0, 0);
    struct window *dw = h != HIT_CONTENT && h != HIT_NONE ? w : 0;
    enum hit dh = dw ? h : HIT_NONE;
    if (dw != S.deco_hover || dh != S.deco_hit) {
        if (S.deco_hover) damage_window(S.deco_hover);
        if (dw) damage_window(dw);
        S.deco_hover = dw;
        S.deco_hit = dh;
    }
    if (h >= HIT_RESIZE_R) set_cursor(CURSOR_RESIZE);
    else if (content) set_cursor(content->cursor);
    else set_cursor(CURSOR_ARROW);
}

void wm_pointer_moved(void) {
    if (S.drag) {
        drag_update(false);
        return;
    }
    if (S.grab) {
        send_event(S.grab, EVENT_MOTION, 0, S.px - S.grab->x, S.py - S.grab->y, 0, 0, 0);
        return;
    }
    hover_update();
}

static void left_press(void) {
    if (S.menu_open) {
        int i = menu_item_at(S.px, S.py);
        if (i >= 0) {
            close_menu();
            const char *cmd = menu_command(i);
            if (!cmd[0]) S.quit = true;
            else launch(cmd);
            return;
        }
        close_menu();
        if (i == -1 || start_button_at(S.px, S.py)) return; // the menu header, or the button that toggles it
    }
    if (start_button_at(S.px, S.py)) {
        toggle_menu();
        return;
    }
    struct window *tw;
    if (taskbar_button_at(S.px, S.py, &tw) >= 0) {
        if (tw == S.focus && !tw->minimized) wm_minimize(tw);
        else restore_window(tw);
        return;
    }
    if (gfx_rect_contains(taskbar_rect(), S.px, S.py)) return;

    struct window *w = window_at(S.px, S.py);
    dismiss_popups(w);
    if (!w) return;
    enum hit h = hit_test(w, S.px, S.py);
    if (!(w->flags & WIN_POPUP)) {
        if (w != topmost_normal(0)) wm_raise(w);
        wm_focus(w);
    }
    switch (h) {
    case HIT_CONTENT:
        S.grab = w;
        send_pointer(w, EVENT_BUTTON, 1, 1);
        break;
    case HIT_TITLE: {
        uint64_t t = now_ms();
        if (S.last_click_win == w && t - S.last_click_ms < 400) {
            wm_maximize(w, !w->maximized);
            S.last_click_win = 0;
            break;
        }
        S.last_click_win = w;
        S.last_click_ms = t;
        if (w->maximized) break;
        S.drag = w;
        S.drag_kind = HIT_TITLE;
        S.drag_px = S.px, S.drag_py = S.py;
        S.drag_start = (struct gfx_rect){w->x, w->y, w->w, w->h};
        break;
    }
    case HIT_CLOSE: send_event(w, EVENT_CLOSE, 0, 0, 0, 0, 0, 0); break;
    case HIT_MAXIMIZE: wm_maximize(w, !w->maximized); break;
    case HIT_MINIMIZE: wm_minimize(w); break;
    default:
        if (h >= HIT_RESIZE_R) {
            S.drag = w;
            S.drag_kind = h;
            S.drag_px = S.px, S.drag_py = S.py;
            S.drag_start = (struct gfx_rect){w->x, w->y, w->w, w->h};
        }
    }
}

static void button(int which, bool down) {
    int bit = 1 << (which - 1);
    S.buttons = down ? S.buttons | bit : S.buttons & ~bit;
    if (down) {
        if (which == 1 && !S.grab) {
            left_press();
            return;
        }
        if (!S.grab) {
            struct window *w = window_at(S.px, S.py);
            if (w && hit_test(w, S.px, S.py) == HIT_CONTENT) {
                dismiss_popups(w);
                if (!(w->flags & WIN_POPUP)) {
                    wm_raise(w);
                    wm_focus(w);
                }
                S.grab = w;
            } else {
                return;
            }
        }
        send_pointer(S.grab, EVENT_BUTTON, which, 1);
        return;
    }
    if (S.drag && which == 1) {
        drag_update(true);
        S.drag = 0;
        hover_update();
        return;
    }
    if (S.grab) {
        send_pointer(S.grab, EVENT_BUTTON, which, 0);
        if (!S.buttons) {
            S.grab = 0;
            hover_update();
        }
    }
}

// --- keyboard ---------------------------------------------------------------------

static void cycle_focus(void) {
    // bring the bottom-most normal window to the top
    for (struct window *w = S.windows; w; w = w->next)
        if (w->visible && !(w->flags & (WIN_POPUP | WIN_NO_TASKBAR)) && w != S.focus) {
            restore_window(w);
            return;
        }
}

static void key(const struct exs_input_event *e) {
    bool ctrl = e->mods & MOD_CTRL, alt = e->mods & MOD_ALT;
    if (e->value) {
        if (ctrl && alt && e->code == KEY_BACKSPACE) {
            S.quit = true;
            return;
        }
        if (ctrl && alt && e->ch == 't' - 'a' + 1) { // ctrl turns 't' into ^T
            launch("terminal");
            return;
        }
        if (alt && e->code == KEY_TAB) {
            cycle_focus();
            return;
        }
        if (alt && e->code == KEY_F4) {
            if (S.focus) send_event(S.focus, EVENT_CLOSE, 0, 0, 0, 0, 0, 0);
            return;
        }
        if (e->code == KEY_LEFTMETA || e->code == KEY_RIGHTMETA) {
            if (e->value == 1) toggle_menu();
            return;
        }
        if (S.menu_open && e->code == KEY_ESC) {
            close_menu();
            return;
        }
    }
    struct window *target = S.focus;
    for (struct window *w = S.windows; w; w = w->next) // an open popup takes the keyboard
        if ((w->flags & WIN_POPUP) && w->visible) target = w;
    if (target) send_event(target, EVENT_KEY, e->code, 0, 0, e->value, e->ch, e->mods);
}

// --- event stream from /dev/events ---------------------------------------------------

static bool moved;
static int wheel;

void wm_input(const void *p) {
    const struct exs_input_event *e = p;
    switch (e->type) {
    case EV_REL:
        if (e->code == REL_WHEEL) {
            wheel += e->value;
            break;
        }
        {
            int d = e->value, ad = d < 0 ? -d : d;
            if (ad > 3) d = d * (ad > 10 ? 3 : 2); // simple acceleration
            if (e->code == REL_X) S.px += d;
            else S.py += d;
        }
        if (S.px < 0) S.px = 0;
        if (S.py < 0) S.py = 0;
        if (S.px >= S.width) S.px = S.width - 1;
        if (S.py >= S.height) S.py = S.height - 1;
        moved = true;
        break;
    case EV_ABS:
        if (e->code == ABS_X) S.px = (int)((int64_t)e->value * (S.width - 1) / ABS_MAX_VALUE);
        else S.py = (int)((int64_t)e->value * (S.height - 1) / ABS_MAX_VALUE);
        moved = true;
        break;
    case EV_KEY:
        if (e->code >= BTN_LEFT && e->code <= BTN_MIDDLE) {
            if (moved) wm_pointer_moved();
            moved = false;
            static const int map[] = {1, 2, 3}; // left, right, middle
            button(map[e->code - BTN_LEFT], e->value != 0);
        } else {
            key(e);
        }
        break;
    case EV_SYN:
        if (moved) wm_pointer_moved();
        moved = false;
        if (wheel) {
            struct window *w = S.grab ? S.grab : S.hover;
            if (w) send_pointer(w, EVENT_WHEEL, 0, wheel);
            wheel = 0;
        }
        break;
    }
}
