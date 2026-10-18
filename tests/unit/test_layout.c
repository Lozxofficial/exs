/* desktop/exsd/layout.c: window geometry of the window manager, on a 1280x800 screen. */
#include "check.h"
#include "exs.h"
#include "../../libc/include/exs/input.h"

#define SW 1280
#define SH 800
#define DEC (WIN_DECORATED | WIN_RESIZABLE)

static int rect_is(struct gfx_rect r, int x, int y, int w, int h) { return r.x == x && r.y == y && r.w == w && r.h == h; }

static const struct gfx_rect win = {100, 100, 400, 300}; /* frame: x 99..500, y 67..400 */

TEST(layout_frame_and_work_area, "LLR-DESK-WM-001, LLR-DESK-WM-003") {
    CHECK(rect_is(layout_frame(win), 99, 67, 402, 334));
    CHECK(rect_is(layout_work_area(SW, SH), 0, 0, 1280, 758));
}

TEST(layout_hit_title_bar_and_content, "LLR-DESK-WM-001") {
    CHECK_EQ(layout_hit(win, DEC, false, 300, 200), HIT_CONTENT);
    CHECK_EQ(layout_hit(win, DEC, false, 102, 110), HIT_CONTENT);
    CHECK_EQ(layout_hit(win, DEC, false, 100, 110), HIT_RESIZE_L); /* the handle reaches 3 pixels inside */
    CHECK_EQ(layout_hit(win, DEC, false, 300, 80), HIT_TITLE);
    CHECK_EQ(layout_hit(win, DEC, false, 480, 85), HIT_CLOSE);
    CHECK_EQ(layout_hit(win, DEC, false, 450, 85), HIT_MAXIMIZE);
    CHECK_EQ(layout_hit(win, DEC, false, 410, 85), HIT_MINIMIZE);
    CHECK_EQ(layout_hit(win, DEC, false, 380, 85), HIT_TITLE);
    /* not resizable: no maximize button and no handles */
    CHECK_EQ(layout_hit(win, WIN_DECORATED, false, 450, 85), HIT_MINIMIZE);
    CHECK_EQ(layout_hit(win, WIN_DECORATED, false, 410, 85), HIT_TITLE);
    CHECK_EQ(layout_hit(win, WIN_DECORATED, false, 95, 200), HIT_NONE);
    CHECK_EQ(layout_hit(win, WIN_DECORATED, false, 99, 200), HIT_CONTENT);
    /* undecorated: the content rectangle only */
    CHECK_EQ(layout_hit(win, 0, false, 100, 100), HIT_CONTENT);
    CHECK_EQ(layout_hit(win, 0, false, 499, 399), HIT_CONTENT);
    CHECK_EQ(layout_hit(win, 0, false, 99, 100), HIT_NONE);
    CHECK_EQ(layout_hit(win, 0, false, 300, 80), HIT_NONE);
}

TEST(layout_hit_resize_handles, "LLR-DESK-WM-001") {
    CHECK_EQ(layout_hit(win, DEC, false, 95, 200), HIT_RESIZE_L);
    CHECK_EQ(layout_hit(win, DEC, false, 101, 200), HIT_RESIZE_L);
    CHECK_EQ(layout_hit(win, DEC, false, 503, 200), HIT_RESIZE_R);
    CHECK_EQ(layout_hit(win, DEC, false, 498, 200), HIT_RESIZE_R);
    CHECK_EQ(layout_hit(win, DEC, false, 300, 64), HIT_RESIZE_T);
    CHECK_EQ(layout_hit(win, DEC, false, 300, 69), HIT_RESIZE_T);
    CHECK_EQ(layout_hit(win, DEC, false, 300, 402), HIT_RESIZE_B);
    CHECK_EQ(layout_hit(win, DEC, false, 100, 64), HIT_RESIZE_TL);
    CHECK_EQ(layout_hit(win, DEC, false, 110, 64), HIT_RESIZE_TL); /* corners reach along the edges */
    CHECK_EQ(layout_hit(win, DEC, false, 95, 75), HIT_RESIZE_TL);
    CHECK_EQ(layout_hit(win, DEC, false, 495, 66), HIT_RESIZE_TR);
    CHECK_EQ(layout_hit(win, DEC, false, 95, 395), HIT_RESIZE_BL);
    CHECK_EQ(layout_hit(win, DEC, false, 500, 402), HIT_RESIZE_BR);
    CHECK_EQ(layout_hit(win, DEC, false, 490, 390), HIT_RESIZE_BR); /* the grip inside the corner */
    /* out of reach */
    CHECK_EQ(layout_hit(win, DEC, false, 300, 407), HIT_NONE);
    CHECK_EQ(layout_hit(win, DEC, false, 92, 200), HIT_NONE);
    CHECK_EQ(layout_hit(win, DEC, false, 507, 200), HIT_NONE);
    CHECK_EQ(layout_hit(win, DEC, false, 300, 60), HIT_NONE);
    CHECK(layout_is_resize(HIT_RESIZE_TL) && !layout_is_resize(HIT_TITLE) && !layout_is_resize(HIT_RESIZE));
}

TEST(layout_hit_maximized_has_no_handles, "LLR-DESK-WM-001") {
    CHECK_EQ(layout_hit(win, DEC, true, 95, 200), HIT_NONE);
    CHECK_EQ(layout_hit(win, DEC, true, 300, 64), HIT_NONE);
    CHECK_EQ(layout_hit(win, DEC, true, 300, 68), HIT_TITLE);
    CHECK_EQ(layout_hit(win, DEC, true, 490, 390), HIT_CONTENT);
    CHECK_EQ(layout_hit(win, DEC, true, 450, 85), HIT_MAXIMIZE);
}

TEST(layout_snap_zones, "LLR-DESK-WM-002") {
    CHECK_EQ(layout_snap_zone(0, 400, SW, SH), SNAP_LEFT);
    CHECK_EQ(layout_snap_zone(5, 400, SW, SH), SNAP_LEFT);
    CHECK_EQ(layout_snap_zone(6, 400, SW, SH), SNAP_NONE);
    CHECK_EQ(layout_snap_zone(1279, 400, SW, SH), SNAP_RIGHT);
    CHECK_EQ(layout_snap_zone(1274, 400, SW, SH), SNAP_RIGHT);
    CHECK_EQ(layout_snap_zone(1273, 400, SW, SH), SNAP_NONE);
    CHECK_EQ(layout_snap_zone(0, 0, SW, SH), SNAP_TL);
    CHECK_EQ(layout_snap_zone(0, 79, SW, SH), SNAP_TL);
    CHECK_EQ(layout_snap_zone(0, 80, SW, SH), SNAP_LEFT);
    CHECK_EQ(layout_snap_zone(0, 677, SW, SH), SNAP_LEFT);
    CHECK_EQ(layout_snap_zone(0, 678, SW, SH), SNAP_BL);
    CHECK_EQ(layout_snap_zone(0, 799, SW, SH), SNAP_BL); /* over the taskbar */
    CHECK_EQ(layout_snap_zone(1279, 10, SW, SH), SNAP_TR);
    CHECK_EQ(layout_snap_zone(1279, 700, SW, SH), SNAP_BR);
    CHECK_EQ(layout_snap_zone(640, 0, SW, SH), SNAP_MAX);
    CHECK_EQ(layout_snap_zone(640, 5, SW, SH), SNAP_MAX);
    CHECK_EQ(layout_snap_zone(640, 6, SW, SH), SNAP_NONE);
    CHECK_EQ(layout_snap_zone(640, 400, SW, SH), SNAP_NONE);
}

TEST(layout_snap_rects, "LLR-DESK-WM-003") {
    CHECK(rect_is(layout_snap_rect(SNAP_MAX, SW, SH), 1, 33, 1278, 724));
    CHECK(rect_is(layout_snap_rect(SNAP_LEFT, SW, SH), 1, 33, 638, 724));
    CHECK(rect_is(layout_snap_rect(SNAP_RIGHT, SW, SH), 641, 33, 638, 724));
    CHECK(rect_is(layout_snap_rect(SNAP_TL, SW, SH), 1, 33, 638, 345));
    CHECK(rect_is(layout_snap_rect(SNAP_TR, SW, SH), 641, 33, 638, 345));
    CHECK(rect_is(layout_snap_rect(SNAP_BL, SW, SH), 1, 412, 638, 345));
    CHECK(rect_is(layout_snap_rect(SNAP_BR, SW, SH), 641, 412, 638, 345));
    /* odd sizes: the halves still meet and fill the work area */
    for (int sw = 1023; sw <= 1026; sw++)
        for (int sh = 767; sh <= 770; sh++) {
            struct gfx_rect a = layout_work_area(sw, sh);
            struct gfx_rect l = layout_frame(layout_snap_rect(SNAP_LEFT, sw, sh));
            struct gfx_rect r = layout_frame(layout_snap_rect(SNAP_RIGHT, sw, sh));
            struct gfx_rect tl = layout_frame(layout_snap_rect(SNAP_TL, sw, sh));
            struct gfx_rect bl = layout_frame(layout_snap_rect(SNAP_BL, sw, sh));
            CHECK(l.x == 0 && l.x + l.w == r.x && r.x + r.w == a.w);
            CHECK(l.y == 0 && l.h == a.h && r.h == a.h);
            CHECK(tl.y == 0 && tl.y + tl.h == bl.y && bl.y + bl.h == a.h && bl.w == l.w);
        }
}

TEST(layout_key_snap_table, "LLR-DESK-WM-004") {
    static const int keys[4] = {KEY_LEFT, KEY_RIGHT, KEY_UP, KEY_DOWN};
    static const enum snap want[4][8] = {
        /* from: NONE, LEFT, RIGHT, MAX, TL, TR, BL, BR */
        {SNAP_LEFT, SNAP_LEFT, SNAP_NONE, SNAP_LEFT, SNAP_TL, SNAP_TL, SNAP_BL, SNAP_BL},
        {SNAP_RIGHT, SNAP_NONE, SNAP_RIGHT, SNAP_RIGHT, SNAP_TR, SNAP_TR, SNAP_BR, SNAP_BR},
        {SNAP_MAX, SNAP_TL, SNAP_TR, SNAP_MAX, SNAP_MAX, SNAP_MAX, SNAP_LEFT, SNAP_RIGHT},
        {SNAP_MINIMIZE, SNAP_BL, SNAP_BR, SNAP_NONE, SNAP_LEFT, SNAP_RIGHT, SNAP_MINIMIZE, SNAP_MINIMIZE},
    };
    for (int k = 0; k < 4; k++)
        for (int z = SNAP_NONE; z <= SNAP_BR; z++) CHECK_EQ(layout_key_snap((enum snap)z, keys[k]), want[k][z]);
    for (int z = SNAP_NONE; z <= SNAP_BR; z++) CHECK_EQ(layout_key_snap((enum snap)z, KEY_D), z); /* other keys */
}

TEST(layout_unsnap_keeps_the_pointer_on_the_title, "LLR-DESK-WM-005") {
    struct gfx_rect max = {1, 33, 1278, 724};
    CHECK_EQ(layout_unsnap_x(1, max, 560), 1);
    CHECK_EQ(layout_unsnap_x(640, max, 560), 360);
    CHECK_EQ(layout_unsnap_x(1279, max, 560), 719);
    CHECK_EQ(layout_unsnap_x(2000, max, 560), 1440); /* past the window: its edge stays under the pointer */
    CHECK_EQ(layout_unsnap_x(-5, max, 560), -5);
    CHECK_EQ(layout_unsnap_x(300, (struct gfx_rect){0, 0, 0, 0}, 560), 20);
}

TEST(layout_resize_edges, "LLR-DESK-WM-006") {
    CHECK(rect_is(layout_resize(win, EDGE_R, 50, 99), 100, 100, 450, 300));
    CHECK(rect_is(layout_resize(win, EDGE_L, 50, 99), 150, 100, 350, 300));
    CHECK(rect_is(layout_resize(win, EDGE_L, -50, 0), 50, 100, 450, 300));
    CHECK(rect_is(layout_resize(win, EDGE_B, 99, 20), 100, 100, 400, 320));
    CHECK(rect_is(layout_resize(win, EDGE_T, 99, 20), 100, 120, 400, 280));
    CHECK(rect_is(layout_resize(win, EDGE_R | EDGE_B, 50, 60), 100, 100, 450, 360));
    CHECK(rect_is(layout_resize(win, EDGE_L | EDGE_T, 10, 10), 110, 110, 390, 290));
    CHECK(rect_is(layout_resize(win, EDGE_R | EDGE_T, 10, -10), 100, 90, 410, 310));
    CHECK(rect_is(layout_resize(win, 0, 10, 10), 100, 100, 400, 300));
}

TEST(layout_resize_limits, "LLR-DESK-WM-006") {
    CHECK(rect_is(layout_resize(win, EDGE_R, -1000, 0), 100, 100, MIN_W, 300));
    CHECK(rect_is(layout_resize(win, EDGE_L, 1000, 0), 100 + 400 - MIN_W, 100, MIN_W, 300));
    CHECK(rect_is(layout_resize(win, EDGE_B, 0, -1000), 100, 100, 400, MIN_H));
    CHECK(rect_is(layout_resize(win, EDGE_T, 0, 1000), 100, 100 + 300 - MIN_H, 400, MIN_H));
    /* the title bar does not go above the screen */
    CHECK(rect_is(layout_resize(win, EDGE_T, 0, -200), 100, TITLE_H + BORDER, 400, 400 - TITLE_H - BORDER));
}

TEST(layout_place_moved_magnet, "LLR-DESK-WM-007") {
    CHECK(rect_is(layout_place_moved(win, SW, SH), 100, 100, 400, 300));
    CHECK(rect_is(layout_place_moved((struct gfx_rect){10, 100, 400, 300}, SW, SH), 1, 100, 400, 300));
    CHECK(rect_is(layout_place_moved((struct gfx_rect){870, 100, 400, 300}, SW, SH), 879, 100, 400, 300));
    CHECK(rect_is(layout_place_moved((struct gfx_rect){100, 40, 400, 300}, SW, SH), 100, 33, 400, 300));
    CHECK(rect_is(layout_place_moved((struct gfx_rect){100, 455, 400, 300}, SW, SH), 100, 457, 400, 300));
    CHECK(rect_is(layout_place_moved((struct gfx_rect){100, 420, 400, 300}, SW, SH), 100, 420, 400, 300));
}

TEST(layout_place_moved_stays_reachable, "LLR-DESK-WM-007") {
    CHECK(rect_is(layout_place_moved((struct gfx_rect){100, 900, 400, 300}, SW, SH), 100, SH - TASKBAR_H - 8, 400, 300));
    CHECK(rect_is(layout_place_moved((struct gfx_rect){100, -50, 400, 300}, SW, SH), 100, 33, 400, 300));
    CHECK(rect_is(layout_place_moved((struct gfx_rect){-1000, 100, 400, 300}, SW, SH), -337, 100, 400, 300));
    CHECK(rect_is(layout_place_moved((struct gfx_rect){1270, 100, 400, 300}, SW, SH), 1217, 100, 400, 300));
    /* bigger than the screen: still KEEP_VISIBLE pixels to grab */
    struct gfx_rect big = layout_place_moved((struct gfx_rect){-3000, -3000, 2000, 1500}, SW, SH);
    CHECK(big.x - BORDER + big.w + 2 * BORDER >= KEEP_VISIBLE && big.y == 33);
}
