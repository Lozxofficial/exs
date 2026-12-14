// Window management: pointer and keyboard input, focus, stacking, moving,
// resizing, snapping and tiling, the Alt+Tab switcher, and the taskbar and
// launcher interactions. The geometry itself is in layout.c.
#include "exsd.h"
#include <exs/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void launch(const char *cmd) {
    fprintf(stderr, "exsd: starting %s\n", cmd);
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
    } else if ((w->x < 0 || w->y < 0) && S.set.placement == PLACE_CENTER) {
        w->x = (work.w - w->w) / 2;
        w->y = (work.h - w->h - deco) / 2 + deco;
    } else if (w->x < 0 || w->y < 0) { // cascaded down from the middle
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
    for (int i = 0; i < S.switcher_n; i++)
        if (S.switcher[i] == w) {
            struct gfx_rect r = switcher_rect();
            damage(r.x - SHADOW, r.y - SHADOW, r.w + 2 * SHADOW, r.h + 2 * SHADOW);
            for (int j = i; j + 1 < S.switcher_n; j++) S.switcher[j] = S.switcher[j + 1];
            if (--S.switcher_n < 1) S.switcher_open = false;
            if (S.switcher_sel >= S.switcher_n) S.switcher_sel = 0;
            break;
        }
    if (S.focus == w) {
        S.focus = 0;
        wm_focus(topmost_normal(w));
    }
    struct gfx_rect tb = taskbar_rect();
    damage(tb.x, tb.y, tb.w, tb.h);
}

void wm_snap(struct window *w, enum snap z) {
    if (z == SNAP_MINIMIZE) {
        wm_minimize(w);
        return;
    }
    if (!(w->flags & WIN_RESIZABLE) || w->snap == z) return;
    damage_window(w);
    if (w->snap == SNAP_NONE) w->restore = (struct gfx_rect){w->x, w->y, w->w, w->h};
    struct gfx_rect r = z == SNAP_NONE ? w->restore : layout_snap_rect(z, S.width, S.height);
    w->x = r.x, w->y = r.y, w->w = r.w, w->h = r.h;
    w->snap = z;
    damage_window(w);
    send_configure(w, w->w, w->h);
}

void wm_maximize(struct window *w, bool on) { wm_snap(w, on ? SNAP_MAX : SNAP_NONE); }

void wm_minimize(struct window *w) {
    damage_window(w);
    w->minimized = true;
    if (S.focus == w) wm_focus(topmost_normal(w));
    struct gfx_rect tb = taskbar_rect();
    damage(tb.x, tb.y, tb.w, tb.h);
}

static void restore_window(struct window *w) {
    w->minimized = false;
    w->desktop_hidden = false;
    wm_raise(w);
    wm_focus(w);
}

static void set_cursor(int c) {
    if (c < 0 || c >= CURSOR_ALL) c = CURSOR_ARROW;
    S.cursor = c; // compose() notices the change of shape through cursor_bounds
    damage(S.cursor_rect.x, S.cursor_rect.y, S.cursor_rect.w, S.cursor_rect.h);
}

static void close_menu(void) {
    if (!S.menu_open) return;
    menu_damage();
    S.menu_open = false;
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
    S.menu_hover = menu_item_at(S.px, S.py);
    menu_damage();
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

static void damage_snap_preview(void) {
    struct gfx_rect r = snap_preview_rect();
    damage(r.x, r.y, r.w, r.h);
}

static void start_drag(struct window *w, enum hit kind) {
    S.drag = w;
    S.drag_kind = kind;
    S.drag_moved = false;
    S.snap_preview = SNAP_NONE;
    S.drag_px = S.px, S.drag_py = S.py;
    S.drag_start = (struct gfx_rect){w->x, w->y, w->w, w->h};
}

static void drag_update(bool final) {
    struct window *w = S.drag;
    int dx = S.px - S.drag_px, dy = S.py - S.drag_py;
    if (!S.drag_moved) { // a press that has not moved yet (or the first half of a double click)
        if (dx * dx + dy * dy < 16) return;
        S.drag_moved = true;
        if (S.drag_kind == HIT_TITLE) set_cursor(CURSOR_MOVE);
    }
    damage_window(w);
    if (S.drag_kind == HIT_TITLE) {
        if (w->snap != SNAP_NONE) { // pulled out of a snap: back to its free size, under the pointer
            w->x = layout_unsnap_x(S.px, (struct gfx_rect){w->x, w->y, w->w, w->h}, w->restore.w);
            w->w = w->restore.w, w->h = w->restore.h;
            w->snap = SNAP_NONE;
            start_drag(w, HIT_TITLE);
            S.drag_moved = true;
            dx = dy = 0;
            send_configure(w, w->w, w->h);
        }
        struct gfx_rect r = {S.drag_start.x + dx, S.drag_start.y + dy, w->w, w->h};
        r = layout_place_moved(r, S.width, S.height);
        w->x = r.x, w->y = r.y;
        enum snap z = (w->flags & WIN_RESIZABLE) && S.set.snap ? layout_snap_zone(S.px, S.py, S.width, S.height) : SNAP_NONE;
        if (z != S.snap_preview) {
            damage_snap_preview();
            S.snap_preview = z;
            damage_snap_preview();
        }
    } else {
        w->snap = SNAP_NONE; // resizing a tiled window frees it
        struct gfx_rect r = layout_resize(S.drag_start, S.drag_kind & 15, dx, dy);
        w->x = r.x, w->y = r.y, w->w = r.w, w->h = r.h;
        uint64_t t = now_ms();
        if (final || t - S.last_configure_ms > 40) {
            send_configure(w, r.w, r.h);
            S.last_configure_ms = t;
        }
    }
    damage_window(w);
}

static void end_drag(void) {
    drag_update(true);
    struct window *w = S.drag;
    enum snap z = S.drag_kind == HIT_TITLE && S.drag_moved ? S.snap_preview : SNAP_NONE;
    damage_snap_preview();
    S.drag = 0;
    S.snap_preview = SNAP_NONE;
    if (z != SNAP_NONE) wm_snap(w, z);
}

static int resize_cursor(enum hit h) {
    int e = h & 15;
    bool across = e & (EDGE_L | EDGE_R), down = e & (EDGE_T | EDGE_B);
    if (across && down) return !(e & EDGE_L) == !(e & EDGE_T) ? CURSOR_RESIZE_NWSE : CURSOR_RESIZE_NESW;
    return across ? CURSOR_RESIZE_H : CURSOR_RESIZE_V;
}

static void hover_update(void) {
    // taskbar and menu highlights
    struct window *tw;
    int tb = taskbar_button_at(S.px, S.py, &tw);
    bool sh = start_button_at(S.px, S.py);
    int mh = S.menu_open ? menu_item_at(S.px, S.py) : MENU_OUTSIDE;
    if (tb != S.taskbar_hover || sh != S.start_hover) {
        S.taskbar_hover = tb;
        S.start_hover = sh;
        struct gfx_rect r = taskbar_rect();
        damage(r.x, r.y, r.w, r.h);
    }
    if (S.menu_open && mh != S.menu_hover) { // the highlight follows the pointer when it moves to another row
        if (mh <= MENU_LOGOUT || S.menu_hover <= MENU_LOGOUT) menu_damage(); // a footer button
        S.menu_hover = mh;
        menu_point(mh);
    }

    bool over_ui = gfx_rect_contains(taskbar_rect(), S.px, S.py) || (S.menu_open && mh != MENU_OUTSIDE);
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
    if (layout_is_resize(h)) set_cursor(resize_cursor(h));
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

// Starts what launcher row i stands for, and closes the menu.
static void menu_start(int i) {
    const char *cmd = menu_activate(i);
    if (!cmd) return;
    close_menu();
    launch(cmd);
}

static void left_press(void) {
    if (S.menu_open) {
        int i = menu_item_at(S.px, S.py);
        if (i >= 0) {
            menu_start(i);
            return;
        }
        if (i == MENU_LOGOUT) {
            close_menu();
            S.quit = true;
            return;
        }
        if (i == MENU_SHUTDOWN || i == MENU_RESTART) { // the programs end the desktop too
            close_menu();
            launch(i == MENU_SHUTDOWN ? "poweroff" : "reboot");
            return;
        }
        if (i == MENU_NOTHING) return; // the search box or a heading: the menu stays open
        close_menu();
        if (start_button_at(S.px, S.py)) return; // the button that toggles it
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
    if (S.alt_down && h == HIT_CONTENT && !(w->flags & WIN_POPUP)) h = HIT_TITLE; // Alt+drag moves from anywhere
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
        bool dbl = S.last_click_win == w && t - S.last_click_ms < 400 && !S.alt_down;
        if (dbl && S.set.title_click != TITLE_CLICK_NOTHING) { // a double click (nothing: the second one drags)
            if (S.set.title_click == TITLE_CLICK_MINIMIZE) wm_minimize(w);
            else wm_snap(w, w->snap == SNAP_NONE ? SNAP_MAX : SNAP_NONE);
            S.last_click_win = 0;
            break;
        }
        S.last_click_win = w;
        S.last_click_ms = t;
        start_drag(w, HIT_TITLE);
        break;
    }
    case HIT_CLOSE: send_event(w, EVENT_CLOSE, 0, 0, 0, 0, 0, 0); break;
    case HIT_MAXIMIZE: wm_maximize(w, !is_maximized(w)); break;
    case HIT_MINIMIZE: wm_minimize(w); break;
    default:
        if (layout_is_resize(h)) start_drag(w, h);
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
        struct window *tw;
        if (which == 3 && !S.grab && taskbar_button_at(S.px, S.py, &tw) >= 0) { // middle click closes
            send_event(tw, EVENT_CLOSE, 0, 0, 0, 0, 0, 0);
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
        end_drag();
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

// The Alt+Tab switcher lists the windows most recently used first; Tab and
// Shift+Tab (or the arrow keys) pick one while Alt is held, letting go of Alt
// switches to it and Esc keeps the current one.
static void damage_switcher(void) {
    struct gfx_rect r = switcher_rect();
    damage(r.x - SHADOW, r.y - SHADOW, r.w + 2 * SHADOW, r.h + 2 * SHADOW);
}

static void switcher_step(int dir) {
    if (!S.switcher_open) {
        S.switcher_n = 0;
        if (S.focus && !(S.focus->flags & (WIN_POPUP | WIN_NO_TASKBAR))) S.switcher[S.switcher_n++] = S.focus;
        struct window *all[64];
        int n = 0;
        for (struct window *w = S.windows; w && n < 64; w = w->next)
            if (w->visible && !(w->flags & (WIN_POPUP | WIN_NO_TASKBAR)) && w != S.focus) all[n++] = w;
        while (n-- > 0 && S.switcher_n < SWITCHER_MAX) S.switcher[S.switcher_n++] = all[n]; // top of the stack first
        if (S.switcher_n == 0) return;
        if (S.switcher_n == 1) {
            restore_window(S.switcher[0]);
            return;
        }
        S.switcher_open = true;
        S.switcher_sel = 0;
    }
    damage_switcher();
    S.switcher_sel = (S.switcher_sel + dir + S.switcher_n) % S.switcher_n;
    damage_switcher();
}

static void switcher_finish(bool pick) {
    if (!S.switcher_open) return;
    damage_switcher();
    S.switcher_open = false;
    if (pick && S.switcher_sel < S.switcher_n) restore_window(S.switcher[S.switcher_sel]);
}

static bool normal_window(struct window *w) { return w->visible && !(w->flags & (WIN_POPUP | WIN_NO_TASKBAR)); }

// Super+D: minimizes every window, or brings back the ones it minimized.
static void show_desktop(void) {
    bool any = false;
    for (struct window *w = S.windows; w; w = w->next)
        if (normal_window(w) && !w->minimized) any = true;
    for (struct window *w = S.windows; w; w = w->next) {
        if (!normal_window(w)) continue;
        if (any && !w->minimized) {
            wm_minimize(w);
            w->desktop_hidden = true;
        } else if (!any && w->desktop_hidden) {
            w->minimized = w->desktop_hidden = false;
            damage_window(w);
        }
    }
    if (!any) wm_focus(topmost_normal(0));
    struct gfx_rect tb = taskbar_rect();
    damage(tb.x, tb.y, tb.w, tb.h);
}

static void key(const struct exs_input_event *e) {
    if (e->value == 2 && !S.set.key_repeat) return; // a key held down, with repeating turned off
    bool ctrl = e->mods & MOD_CTRL, alt = e->mods & MOD_ALT, shift = e->mods & MOD_SHIFT;
    bool meta = e->mods & MOD_META;
    if (e->code == KEY_LEFTALT || e->code == KEY_RIGHTALT) {
        S.alt_down = e->value != 0;
        if (!e->value && S.switcher_open) {
            switcher_finish(true);
            return;
        }
    }
    if (e->code == KEY_LEFTMETA || e->code == KEY_RIGHTMETA) { // alone, it opens the menu when let go
        if (e->value == 1) S.meta_alone = true;
        if (e->value == 0 && S.meta_alone && S.set.meta_launcher) toggle_menu();
        if (e->value == 0) S.meta_alone = false;
        return;
    }
    if (e->value) {
        S.meta_alone = false;
        if (ctrl && alt && e->code == KEY_BACKSPACE) {
            S.quit = true;
            return;
        }
        if (ctrl && alt && e->ch == 't' - 'a' + 1) { // ctrl turns 't' into ^T
            launch("terminal");
            return;
        }
        if (alt && e->code == KEY_TAB) {
            switcher_step(shift ? -1 : 1);
            return;
        }
        if (S.switcher_open) { // the switcher has the keyboard while it is open
            if (e->code == KEY_ESC) switcher_finish(false);
            else if (e->code == KEY_ENTER) switcher_finish(true);
            else if (e->code == KEY_LEFT || e->code == KEY_UP) switcher_step(-1);
            else if (e->code == KEY_RIGHT || e->code == KEY_DOWN) switcher_step(1);
            return;
        }
        if (alt && e->code == KEY_F4) {
            if (S.focus) send_event(S.focus, EVENT_CLOSE, 0, 0, 0, 0, 0, 0);
            return;
        }
        if (meta && (e->code == KEY_LEFT || e->code == KEY_RIGHT || e->code == KEY_UP || e->code == KEY_DOWN)) {
            if (S.focus && !S.focus->minimized) wm_snap(S.focus, layout_key_snap(S.focus->snap, e->code));
            return;
        }
        if (meta && e->code == KEY_D) {
            show_desktop();
            return;
        }
    }
    if (S.menu_open) { // the launcher has the keyboard while it is open
        if (!e->value || ctrl || alt || meta) return;
        if (e->code == KEY_ESC) {
            if (!menu_clear_query()) close_menu();
        } else if (e->code == KEY_ENTER) {
            menu_start(menu_selected());
        } else {
            menu_key(e->code, e->ch);
        }
        return;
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
            wheel += S.set.natural_scroll ? -e->value : e->value;
            break;
        }
        {
            int d = settings_pointer_delta(e->value, S.set.pointer_speed); // with acceleration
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
            static const int map[] = {1, 2, 3}, left_handed[] = {2, 1, 3}; // left, right, middle
            button((S.set.left_handed ? left_handed : map)[e->code - BTN_LEFT], e->value != 0);
        } else {
            key(e);
        }
        break;
    case EV_SYN:
        if (moved) wm_pointer_moved();
        moved = false;
        if (wheel && S.menu_open && menu_item_at(S.px, S.py) != MENU_OUTSIDE) {
            menu_scroll(wheel);
            wheel = 0;
        }
        if (wheel) {
            struct window *w = S.grab ? S.grab : S.hover;
            if (w) send_pointer(w, EVENT_WHEEL, 0, wheel);
            wheel = 0;
        }
        break;
    }
}
