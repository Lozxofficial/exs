// Window geometry: hit testing, snap zones, tiling, resizing and placement.
#include "layout.h"
#include <exs/input.h>
#include "exs_wire.h"

struct gfx_rect layout_work_area(int sw, int sh) { return (struct gfx_rect){0, 0, sw, sh - TASKBAR_H}; }

struct gfx_rect layout_frame(struct gfx_rect c) {
    return (struct gfx_rect){c.x - BORDER, c.y - TITLE_H - BORDER, c.w + 2 * BORDER, c.h + TITLE_H + 2 * BORDER};
}

static bool contains(struct gfx_rect r, int x, int y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }

bool layout_is_resize(enum hit h) { return h > HIT_RESIZE && h <= (HIT_RESIZE | 15); }

enum hit layout_hit(struct gfx_rect c, uint32_t flags, bool maximized, int x, int y) {
    bool decorated = flags & WIN_DECORATED;
    struct gfx_rect f = decorated ? layout_frame(c) : c;
    if (decorated && (flags & WIN_RESIZABLE) && !maximized) {
        // handles reach 6 pixels outside the frame and 3 inside it; corners
        // reach 16 pixels along each edge
        int out = 6, in = 3, corner = 16;
        if (x >= f.x - out && x < f.x + f.w + out && y >= f.y - out && y < f.y + f.h + out) {
            int e = 0;
            if (x < f.x + in) e |= EDGE_L;
            else if (x >= f.x + f.w - in) e |= EDGE_R;
            if (y < f.y + in) e |= EDGE_T;
            else if (y >= f.y + f.h - in) e |= EDGE_B;
            if (e & (EDGE_T | EDGE_B)) {
                if (x < f.x + corner) e |= EDGE_L;
                else if (x >= f.x + f.w - corner) e |= EDGE_R;
            }
            if (e & (EDGE_L | EDGE_R)) {
                if (y < f.y + corner) e |= EDGE_T;
                else if (y >= f.y + f.h - corner) e |= EDGE_B;
            }
            // a larger grip in the content's bottom-right corner
            if (!e && x >= f.x + f.w - 14 && y >= f.y + f.h - 14) e = EDGE_R | EDGE_B;
            if (e) return (enum hit)(HIT_RESIZE | e);
        }
    }
    if (!contains(f, x, y)) return HIT_NONE;
    if (!decorated || y >= c.y) return HIT_CONTENT;
    int bx = f.x + f.w - BORDER - x; // distance from the right edge
    if (bx < BTN_W) return HIT_CLOSE;
    if (flags & WIN_RESIZABLE) {
        if (bx < 2 * BTN_W) return HIT_MAXIMIZE;
        if (bx < 3 * BTN_W) return HIT_MINIMIZE;
    } else if (bx < 2 * BTN_W) {
        return HIT_MINIMIZE;
    }
    return HIT_TITLE;
}

enum snap layout_snap_zone(int px, int py, int sw, int sh) {
    struct gfx_rect a = layout_work_area(sw, sh);
    bool left = px < SNAP_EDGE, right = px >= sw - SNAP_EDGE;
    if (left || right) {
        if (py < SNAP_CORNER) return left ? SNAP_TL : SNAP_TR;
        if (py >= a.h - SNAP_CORNER) return left ? SNAP_BL : SNAP_BR;
        return left ? SNAP_LEFT : SNAP_RIGHT;
    }
    return py < SNAP_EDGE ? SNAP_MAX : SNAP_NONE;
}

struct gfx_rect layout_snap_rect(enum snap z, int sw, int sh) {
    struct gfx_rect a = layout_work_area(sw, sh), f = a;
    int hw = a.w / 2, hh = a.h / 2;
    bool left = z == SNAP_LEFT || z == SNAP_TL || z == SNAP_BL;
    bool right = z == SNAP_RIGHT || z == SNAP_TR || z == SNAP_BR;
    if (left) f.w = hw;
    if (right) f.x = hw, f.w = a.w - hw;
    if (z == SNAP_TL || z == SNAP_TR) f.h = hh;
    if (z == SNAP_BL || z == SNAP_BR) f.y = hh, f.h = a.h - hh;
    return (struct gfx_rect){f.x + BORDER, f.y + TITLE_H + BORDER, f.w - 2 * BORDER, f.h - TITLE_H - 2 * BORDER};
}

enum snap layout_key_snap(enum snap cur, int key) {
    switch (key) {
    case KEY_LEFT:
        if (cur == SNAP_RIGHT) return SNAP_NONE;
        if (cur == SNAP_TR || cur == SNAP_TL) return SNAP_TL;
        if (cur == SNAP_BR || cur == SNAP_BL) return SNAP_BL;
        return SNAP_LEFT;
    case KEY_RIGHT:
        if (cur == SNAP_LEFT) return SNAP_NONE;
        if (cur == SNAP_TL || cur == SNAP_TR) return SNAP_TR;
        if (cur == SNAP_BL || cur == SNAP_BR) return SNAP_BR;
        return SNAP_RIGHT;
    case KEY_UP:
        if (cur == SNAP_LEFT) return SNAP_TL;
        if (cur == SNAP_RIGHT) return SNAP_TR;
        if (cur == SNAP_BL) return SNAP_LEFT;
        if (cur == SNAP_BR) return SNAP_RIGHT;
        return SNAP_MAX;
    case KEY_DOWN:
        if (cur == SNAP_MAX) return SNAP_NONE;
        if (cur == SNAP_LEFT) return SNAP_BL;
        if (cur == SNAP_RIGHT) return SNAP_BR;
        if (cur == SNAP_TL) return SNAP_LEFT;
        if (cur == SNAP_TR) return SNAP_RIGHT;
        return SNAP_MINIMIZE;
    default: return cur;
    }
}

int layout_unsnap_x(int px, struct gfx_rect cur, int restore_w) {
    if (cur.w <= 0) return px - restore_w / 2;
    int along = px - cur.x;
    if (along < 0) along = 0;
    if (along > cur.w) along = cur.w;
    return px - (int)((long)along * restore_w / cur.w);
}

struct gfx_rect layout_resize(struct gfx_rect s, int edges, int dx, int dy) {
    struct gfx_rect r = s;
    if (edges & EDGE_R) r.w = s.w + dx;
    if (edges & EDGE_L) r.w = s.w - dx;
    if (edges & EDGE_B) r.h = s.h + dy;
    if (edges & EDGE_T) {
        int top = s.y + dy;
        if (top < TITLE_H + BORDER) top = TITLE_H + BORDER;
        r.h = s.y + s.h - top;
    }
    if (r.w < MIN_W) r.w = MIN_W;
    if (r.h < MIN_H) r.h = MIN_H;
    if (edges & EDGE_L) r.x = s.x + s.w - r.w;
    if (edges & EDGE_T) r.y = s.y + s.h - r.h;
    return r;
}

static int dist(int a, int b) { return a > b ? a - b : b - a; }

struct gfx_rect layout_place_moved(struct gfx_rect c, int sw, int sh) {
    struct gfx_rect a = layout_work_area(sw, sh), f = layout_frame(c);
    if (dist(f.x, a.x) < MAGNET) f.x = a.x;
    else if (dist(f.x + f.w, a.x + a.w) < MAGNET) f.x = a.x + a.w - f.w;
    if (dist(f.y, a.y) < MAGNET) f.y = a.y;
    else if (dist(f.y + f.h, a.y + a.h) < MAGNET) f.y = a.y + a.h - f.h;
    int max_y = a.y + a.h - 8 - TITLE_H - BORDER; // the title bar stays above the taskbar
    if (f.y > max_y) f.y = max_y;
    if (f.y < a.y) f.y = a.y;
    if (f.x + f.w < a.x + KEEP_VISIBLE) f.x = a.x + KEEP_VISIBLE - f.w;
    if (f.x > a.x + a.w - KEEP_VISIBLE) f.x = a.x + a.w - KEEP_VISIBLE;
    c.x = f.x + BORDER;
    c.y = f.y + TITLE_H + BORDER;
    return c;
}
