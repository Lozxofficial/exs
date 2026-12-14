// exsd: the exs display server, compositor and window manager.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "exs_gfx.h"
#include "exs_wire.h"
#include "launcher.h"
#include "layout.h"
#include "settings.h"

// The built-in apps: programs the kernel protects (they can't be changed or
// removed), and the launcher's list of them. exsd puts the folder first on
// PATH, so its apps are found by name and nothing installed later can stand
// in for one.
#define APPS_DIR "/apps"
#define APPS_LIST APPS_DIR "/.list"

#define SHADOW 14 // extra pixels a window's shadow may touch on each side
#define MAX_DAMAGE 32
#define SWITCHER_MAX 16 // windows the Alt+Tab switcher shows

#define C_ACCENT settings_accent_color(S.set.accent)
#define C_MENU_BG HEX(0xFFFFFF)

// what menu_item_at finds, besides a row of the launcher
#define MENU_NOTHING -1 // inside the menu: the search box, a heading, empty space
#define MENU_OUTSIDE -2
#define MENU_LOGOUT -3
#define MENU_SHUTDOWN -4 // runs poweroff
#define MENU_RESTART -5  // runs reboot

// cursor shapes of the server's own, after the ones clients can ask for
enum { CURSOR_RESIZE_H = CURSOR_COUNT, CURSOR_RESIZE_V, CURSOR_RESIZE_NWSE, CURSOR_RESIZE_NESW, CURSOR_MOVE, CURSOR_ALL };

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
    bool visible, minimized;
    bool desktop_hidden;     // minimized by Super+D, which brings it back
    enum snap snap;          // maximized (SNAP_MAX), tiled to a half or quarter, or free
    struct gfx_rect restore; // free geometry, to go back to from a snap
    int cursor;
    int seq;          // creation order, for the taskbar
    struct window *parent;
    bool configure_pending; // a MSG_CONFIGURE awaits its MSG_ATTACH
    int want_w, want_h;     // size to configure next
    struct window *next;    // z-order, bottom to top
};

struct server {
    int width, height;
    uint32_t *fb;         // video memory
    int fb_pitch;         // in pixels
    bool fb_rgb_native;   // framebuffer is 0x00RRGGBB
    int fb_shift[3];
    struct gfx screen;    // back buffer
    uint32_t *wallpaper;
    struct desk_settings set; // settings.h: what the Settings app chose
    char clock_format[40];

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
    bool drag_moved;        // the pointer has left the press position
    enum snap snap_preview; // the zone a window being moved will snap to
    uint64_t last_configure_ms;

    // title-bar double click
    struct window *last_click_win;
    uint64_t last_click_ms;

    struct window *deco_hover; // window whose decorations are under the pointer
    enum hit deco_hit;
    bool menu_open;
    int menu_hover; // what menu_item_at found under the pointer
    int taskbar_hover; // index of the hovered taskbar button, -1 none
    bool start_hover;
    bool meta_alone;  // Meta is held and no other key was pressed with it
    bool alt_down;

    // Alt+Tab switcher: open while Alt is held after Alt+Tab
    bool switcher_open;
    struct window *switcher[SWITCHER_MAX];
    int switcher_n, switcher_sel;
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
struct gfx_rect taskbar_rect(void);
struct gfx_rect switcher_rect(void);
struct gfx_rect snap_preview_rect(void);
bool update_clock(void);
void settings_reload(void); // reads the settings files again and redraws what they change
void draw_logo(struct gfx *g, int x, int y, int size);

// menu.c: the launcher
void menu_load(void);                 // reads the entries; empty search, first app highlighted
struct gfx_rect menu_rect(void);
void menu_damage(void);               // the menu and its shadow
int menu_item_at(int x, int y);       // a row, or MENU_NOTHING, MENU_OUTSIDE, or a footer button (MENU_LOGOUT...)
void menu_point(int row);             // the pointer moved onto a row: highlight it
int menu_selected(void);              // the highlighted row, -1 if none
const char *menu_activate(int row);   // the command a row starts (0: none), noted as recent
bool menu_clear_query(void);          // false if the search was empty already
void menu_key(int code, int ch);      // moves the highlight or edits the search
void menu_scroll(int notches);
void menu_draw(struct gfx *g);

// wm.c
void wm_input(const void *ev);
void wm_pointer_moved(void);
void wm_focus(struct window *w);
void wm_raise(struct window *w);
void wm_place(struct window *w);
void wm_window_gone(struct window *w);
void wm_maximize(struct window *w, bool on);
void wm_snap(struct window *w, enum snap z);
static inline bool is_maximized(const struct window *w) { return w->snap == SNAP_MAX; }
void wm_minimize(struct window *w);
struct window *window_at(int x, int y);
uint64_t now_ms(void);
void launch(const char *cmd);

// main.c
void send_event(struct window *w, int kind, int code, int x, int y, int value, uint32_t ch, int mods);
void send_configure(struct window *w, int width, int height);
