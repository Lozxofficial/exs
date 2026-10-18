// Window geometry for exsd: hit testing, snap zones and tiling, resizing and
// keeping windows on screen. Pure functions of their arguments (no server
// state), so the host unit tests can check them (tests/unit/test_layout.c).
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "exs_gfx.h"

#define TITLE_H 32
#define BORDER 1
#define TASKBAR_H 42
#define BTN_W 40  // title bar buttons
#define MIN_W 160 // smallest content size a resize leaves
#define MIN_H 60
#define SNAP_EDGE 6     // pointer this close to a screen edge picks a snap zone
#define SNAP_CORNER 80  // ... and this close to a corner picks a quarter
#define MAGNET 12       // window edges this close to a screen edge stick to it
#define KEEP_VISIBLE 64 // pixels of a moved window that stay on screen

enum hit {
    HIT_NONE, HIT_CONTENT, HIT_TITLE, HIT_CLOSE, HIT_MAXIMIZE, HIT_MINIMIZE,
    // resize handles: bit 0 left, 1 right, 2 top, 3 bottom, offset by HIT_RESIZE
    HIT_RESIZE = 16,
    HIT_RESIZE_L = HIT_RESIZE | 1, HIT_RESIZE_R = HIT_RESIZE | 2,
    HIT_RESIZE_T = HIT_RESIZE | 4, HIT_RESIZE_TL = HIT_RESIZE | 5, HIT_RESIZE_TR = HIT_RESIZE | 6,
    HIT_RESIZE_B = HIT_RESIZE | 8, HIT_RESIZE_BL = HIT_RESIZE | 9, HIT_RESIZE_BR = HIT_RESIZE | 10,
};
#define EDGE_L 1
#define EDGE_R 2
#define EDGE_T 4
#define EDGE_B 8

// Where a window sits: free, or filling part of the work area.
enum snap { SNAP_NONE, SNAP_LEFT, SNAP_RIGHT, SNAP_MAX, SNAP_TL, SNAP_TR, SNAP_BL, SNAP_BR, SNAP_MINIMIZE };

// The screen above the taskbar.
struct gfx_rect layout_work_area(int sw, int sh);
// The frame (title bar and border included) around a decorated window's content.
struct gfx_rect layout_frame(struct gfx_rect content);
// Whether h is a resize handle.
bool layout_is_resize(enum hit h);
// What part of a window (content rectangle c, WIN_* flags) is at (x, y).
enum hit layout_hit(struct gfx_rect c, uint32_t flags, bool maximized, int x, int y);
// The snap zone for a window dragged with the pointer at (px, py), SNAP_NONE if none.
enum snap layout_snap_zone(int px, int py, int sw, int sh);
// The content rectangle of a decorated window in snap zone z (not SNAP_NONE).
struct gfx_rect layout_snap_rect(enum snap z, int sw, int sh);
// The zone Super+Left/Right/Up/Down (key: KEY_LEFT...) moves a window in zone cur to.
enum snap layout_key_snap(enum snap cur, int key);
// The new x of a snapped window of content rectangle cur, grabbed by its title
// at pointer x px, when it goes back to its free width restore_w: the pointer
// keeps its place along the title bar.
int layout_unsnap_x(int px, struct gfx_rect cur, int restore_w);
// Window c resized by (dx, dy) from the start rectangle, dragging the edges
// of edges (EDGE_*): never smaller than MIN_W x MIN_H, the edges not dragged
// stay put, and the title bar never goes above the top of the screen.
struct gfx_rect layout_resize(struct gfx_rect start, int edges, int dx, int dy);
// Where a window moved to content rectangle c ends up: frame edges within
// MAGNET pixels of the work area's edges stick to them, then it is kept
// reachable: its title bar below the top of the screen and above the taskbar,
// and KEEP_VISIBLE pixels of it horizontally on screen.
struct gfx_rect layout_place_moved(struct gfx_rect c, int sw, int sh);
