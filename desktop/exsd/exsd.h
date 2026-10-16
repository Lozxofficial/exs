// exsd: the exs display server, compositor and window manager.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "exs_gfx.h"
#include "exs_wire.h"

#define TITLE_H 32
#define BORDER 1
#define SHADOW 14 // extra pixels a window's shadow may touch on each side
#define TASKBAR_H 42
#define BTN_W 40  // title bar buttons
#define MAX_DAMAGE 32

struct client {
    int fd;
    int pid;
    uint8_t in[65536];
    int in_len;
    bool dead;
    struct client *next;
};

struct window {
    struct client *client;
    uint32_t id;
    uint32_t flags;
    int x, y, w, h;   // content rectangle on screen
    uint32_t *buf;    // the client's pixels (mapped shared memory)
    int bw, bh;       // buffer size
    uint64_t map_len;
    char title[96];
    bool visible, minimized, maximized;
    struct gfx_rect restore; // geometry before maximizing
    int cursor;
    int seq;          // creation order, for the taskbar
    struct window *parent;
    bool configure_pending; // a MSG_CONFIGURE awaits its MSG_ATTACH
    int want_w, want_h;     // size to configure next
    struct window *next;    // z-order, bottom to top
};

enum hit {
    HIT_NONE, HIT_CONTENT, HIT_TITLE, HIT_CLOSE, HIT_MAXIMIZE, HIT_MINIMIZE,
    HIT_RESIZE_R, HIT_RESIZE_B, HIT_RESIZE_BR, HIT_RESIZE_L, HIT_RESIZE_BL,
};

struct server {
    int width, height;
    uint32_t *fb;         // video memory
    int fb_pitch;         // in pixels
    bool fb_rgb_native;   // framebuffer is 0x00RRGGBB
    int fb_shift[3];
    struct gfx screen;    // back buffer
    uint32_t *wallpaper;

    struct window *windows; // bottom to top
    struct window *focus;
    struct window *hover;   // window under the pointer (content)
    struct window *grab;    // receives pointer events while a button is held in it
    struct client *clients;

    int px, py, buttons;    // pointer
    int cursor;
    struct gfx_rect cursor_rect;

    // window move / resize in progress
    struct window *drag;
    enum hit drag_kind;
    int drag_dx, drag_dy;
    struct gfx_rect drag_start;
    int drag_px, drag_py;
    uint64_t last_configure_ms;

    // title-bar double click
    struct window *last_click_win;
    uint64_t last_click_ms;

    struct window *deco_hover; // window whose decorations are under the pointer
    enum hit deco_hit;
    bool menu_open;
    int menu_hover;
    int taskbar_hover; // index of the hovered taskbar button, -1 none
    bool start_hover;
    char clock[32];

    struct gfx_rect damage[MAX_DAMAGE];
    int ndamage;
    bool quit;
    char clipboard[WIRE_CLIPBOARD_MAX];
    int clipboard_len;
};

extern struct server S;

// compose.c
void damage(int x, int y, int w, int h);
void damage_all(void);
void damage_window(struct window *w);
void compose(void);
void compose_init(void);
struct gfx_rect frame_rect(struct window *w);  // decorations included, shadow excluded
struct gfx_rect window_bounds(struct window *w); // everything it may draw, shadow included
enum hit hit_test(struct window *w, int x, int y);
void taskbar_layout(void);
int taskbar_button_at(int x, int y, struct window **out);
bool start_button_at(int x, int y);
int menu_item_at(int x, int y);
struct gfx_rect menu_rect(void);
int menu_count(void);
const char *menu_command(int i);
void menu_load(void);
struct gfx_rect taskbar_rect(void);
bool update_clock(void);

// wm.c
void wm_input(const void *ev);
void wm_pointer_moved(void);
void wm_focus(struct window *w);
void wm_raise(struct window *w);
void wm_place(struct window *w);
void wm_window_gone(struct window *w);
void wm_maximize(struct window *w, bool on);
void wm_minimize(struct window *w);
struct window *window_at(int x, int y);
uint64_t now_ms(void);
void launch(const char *cmd);

// main.c
void send_event(struct window *w, int kind, int code, int x, int y, int value, uint32_t ch, int mods);
void send_configure(struct window *w, int width, int height);
