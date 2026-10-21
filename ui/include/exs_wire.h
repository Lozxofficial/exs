// The exs window protocol: messages between programs and the display
// server (exsd) over a local stream socket named EXS_DISPLAY_SOCKET.
//
// Every message starts with struct wire_header; `size` counts the whole
// message. Window contents are shared memory objects (shm_open) that the
// client draws into and the server maps: 32-bit pixels, 0xAARRGGBB, rows of
// `width` pixels with no padding. Alpha is used only for windows created
// with WIN_TRANSPARENT.
#pragma once
#include <stdint.h>

#define EXS_DISPLAY_SOCKET "exsd"
#define EXS_WIRE_VERSION 1

struct wire_header {
    uint32_t type;
    uint32_t size;
};

// --- client to server ----------------------------------------------------------

enum {
    MSG_HELLO = 1,      // wire_hello
    MSG_CREATE,         // wire_create
    MSG_DESTROY,        // wire_window
    MSG_SHOW,           // wire_window
    MSG_HIDE,           // wire_window
    MSG_ATTACH,         // wire_attach: a new buffer (after a resize)
    MSG_DAMAGE,         // wire_damage: these pixels changed; redraw them
    MSG_SET_TITLE,      // wire_title
    MSG_MOVE,           // wire_rect (x, y only): place a window, e.g. a menu
    MSG_RESIZE,         // wire_rect (w, h only): ask for a new size
    MSG_SET_CURSOR,     // wire_cursor
    MSG_CLIPBOARD_SET,  // wire_clipboard: text the user copied
    MSG_CLIPBOARD_GET,  // header only: the server answers with MSG_CLIPBOARD
    MSG_LAUNCH,         // wire_launch: run a program (used by the launcher)
    MSG_SETTINGS_CHANGED, // header only: the desktop settings files changed; read them again
};

// Window flags
#define WIN_DECORATED 0x01   // title bar, border and buttons drawn by the server
#define WIN_RESIZABLE 0x02
#define WIN_TRANSPARENT 0x04 // honour the alpha channel
#define WIN_POPUP 0x08       // menus and tooltips: no focus change, closed by clicks outside
#define WIN_DIALOG 0x10      // centered over its parent window
#define WIN_NO_TASKBAR 0x20

struct wire_hello {
    struct wire_header hdr;
    uint32_t version;
    uint32_t pid;
};

struct wire_create {
    struct wire_header hdr;
    uint32_t window; // id chosen by the client, unique per connection
    uint32_t flags;
    int32_t x, y;    // -1, -1: let the server place it
    uint32_t width, height; // content size, without decorations
    uint32_t parent;  // for WIN_DIALOG and WIN_POPUP, 0 if none
    char title[96];
    char shm[64];     // name of the pixel buffer
};

struct wire_window {
    struct wire_header hdr;
    uint32_t window;
};

struct wire_attach {
    struct wire_header hdr;
    uint32_t window;
    uint32_t width, height;
    char shm[64];
};

struct wire_damage {
    struct wire_header hdr;
    uint32_t window;
    int32_t x, y, w, h;
};

struct wire_title {
    struct wire_header hdr;
    uint32_t window;
    char title[96];
};

struct wire_rect {
    struct wire_header hdr;
    uint32_t window;
    int32_t x, y, w, h;
};

enum { CURSOR_ARROW, CURSOR_TEXT, CURSOR_HAND, CURSOR_RESIZE, CURSOR_WAIT, CURSOR_COUNT };

struct wire_cursor {
    struct wire_header hdr;
    uint32_t window;
    uint32_t cursor;
};

#define WIRE_CLIPBOARD_MAX 16384

struct wire_clipboard {
    struct wire_header hdr;
    uint32_t length;
    char text[]; // `length` bytes, UTF-8, not terminated
};

struct wire_launch {
    struct wire_header hdr;
    char command[256];
};

// --- server to client ----------------------------------------------------------

enum {
    MSG_WELCOME = 100, // wire_welcome
    MSG_EVENT,         // wire_event
    MSG_CONFIGURE,     // wire_rect: the window is now w x h; attach a buffer of that size
    MSG_FRAME_DONE,    // wire_window: damage was shown; a good moment to draw again
    MSG_CLIPBOARD,     // wire_clipboard
};

struct wire_welcome {
    struct wire_header hdr;
    uint32_t version;
    uint32_t screen_width, screen_height;
};

enum {
    EVENT_MOTION = 1, // x, y; buttons held
    EVENT_BUTTON,     // x, y; code: 1 left, 2 right, 3 middle; value 1 down, 0 up
    EVENT_WHEEL,      // x, y; value: notches, positive = towards the user (scroll down)
    EVENT_ENTER,      // the pointer came over the window
    EVENT_LEAVE,
    EVENT_KEY,        // code: key code (exs/input.h); value 1 down, 0 up, 2 repeat; ch, mods
    EVENT_FOCUS,      // value 1 gained, 0 lost
    EVENT_CLOSE,      // the close button was pressed (or Alt+F4)
    EVENT_POPUP_DONE, // a popup was dismissed by a click elsewhere
};

struct wire_event {
    struct wire_header hdr;
    uint32_t window;
    uint16_t kind;
    uint16_t code;
    int32_t x, y; // pointer position in window content coordinates
    int32_t value;
    uint32_t ch;  // Unicode character for key events, 0 if none
    uint16_t mods;
    uint16_t buttons; // bit 0 left, 1 right, 2 middle
};
