// exsui: the exs UI toolkit. Windows on the exs display server, a widget
// tree with automatic layout, and an event loop with timers and file
// descriptor watches. Single-threaded: call everything from the thread that
// runs ui_run().
//
//     ui_init();
//     ui_window *w = ui_window_new("Hello", 320, 160, UI_RESIZABLE);
//     ui_widget *box = ui_vbox(8, 16);
//     ui_box_add(box, ui_label("Hello, exs!"), false);
//     ui_box_add(box, ui_button("Quit", quit_clicked, 0), false);
//     ui_window_set_content(w, box);
//     ui_window_show(w);
//     ui_run();
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "exs_gfx.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ui_window ui_window;
typedef struct ui_widget ui_widget;

// --- the connection and the event loop ------------------------------------------------

// Connects to the display server. Returns 0, or -1 if there is no desktop.
int ui_init(void);
// Runs until ui_quit() or until the last window is closed.
void ui_run(void);
void ui_quit(void);
int ui_screen_width(void);
int ui_screen_height(void);

typedef void (*ui_callback)(void *data);
// Calls cb after ms milliseconds (again every ms if repeat). Returns an id.
int ui_timer_add(int ms, bool repeat, ui_callback cb, void *data);
void ui_timer_remove(int id);
typedef void (*ui_fd_callback)(int fd, void *data);
// Calls cb whenever fd is readable (or hung up).
void ui_watch_fd(int fd, ui_fd_callback cb, void *data);
void ui_unwatch_fd(int fd);

void ui_clipboard_set(const char *text);
// The clipboard's text; free() it. Never 0.
char *ui_clipboard_get(void);
// Asks the desktop to run a command (as the launcher does).
void ui_launch(const char *command);
// Tells the desktop that its settings files changed (what the Settings app does after saving).
void ui_settings_changed(void);

// --- windows ------------------------------------------------------------------------------

#define UI_RESIZABLE 0x02
#define UI_DIALOG 0x10
#define UI_UNDECORATED 0x100

ui_window *ui_window_new(const char *title, int width, int height, unsigned flags);
void ui_window_set_content(ui_window *win, ui_widget *root);
ui_widget *ui_window_content(ui_window *win);
void ui_window_show(ui_window *win);
void ui_window_hide(ui_window *win);
void ui_window_destroy(ui_window *win);
void ui_window_set_title(ui_window *win, const char *title);
void ui_window_resize(ui_window *win, int width, int height);
int ui_window_width(ui_window *win);
int ui_window_height(ui_window *win);
// Called when the user closes the window; return false to keep it open.
// Without a handler the window is destroyed (and the program ends with its last window).
typedef bool (*ui_close_fn)(ui_window *win, void *data);
void ui_window_on_close(ui_window *win, ui_close_fn cb, void *data);
typedef struct ui_event ui_event;
// Sees key presses before the focused widget (for shortcuts such as Ctrl+S);
// return true to stop them there.
typedef bool (*ui_key_fn)(ui_window *win, const ui_event *e, void *data);
void ui_window_on_key(ui_window *win, ui_key_fn cb, void *data);
void ui_window_set_cursor(ui_window *win, int cursor); // CURSOR_* from exs_wire.h
void ui_window_set_focus(ui_window *win, ui_widget *w);
void ui_window_set_data(ui_window *win, void *data);
void *ui_window_data(ui_window *win);
// Called once the window is gone (after its widgets), to free what data points to.
typedef void (*ui_window_fn)(ui_window *win, void *data);
void ui_window_on_destroy(ui_window *win, ui_window_fn cb, void *data);
// Called after the window manager gives the window a new size (resizing, maximizing, tiling).
void ui_window_on_resize(ui_window *win, ui_window_fn cb, void *data);

// --- events (for canvas widgets) -----------------------------------------------------

enum {
    UI_EVENT_MOUSE_DOWN = 1,
    UI_EVENT_MOUSE_UP,
    UI_EVENT_MOUSE_MOVE,
    UI_EVENT_WHEEL,
    UI_EVENT_KEY,   // a key press or repeat (releases are not delivered)
    UI_EVENT_ENTER, // the pointer came over the widget
    UI_EVENT_LEAVE,
    UI_EVENT_FOCUS, // keyboard focus gained
    UI_EVENT_BLUR,  // keyboard focus lost
    UI_EVENT_RESIZE, // the widget got a new size
};

#define UI_MOD_SHIFT 1
#define UI_MOD_CTRL 2
#define UI_MOD_ALT 4
#define UI_MOD_META 8

typedef struct ui_event {
    int type;
    int x, y;       // pointer position relative to the widget
    int button;     // 1 left, 2 right, 3 middle
    int clicks;     // 2 for a double click
    int wheel;      // notches, positive scrolls down
    int key;        // key code (exs/input.h)
    uint32_t ch;    // the character typed, 0 for keys without one
    int mods;       // UI_MOD_*
    bool repeat;
} ui_event;

// --- widgets ------------------------------------------------------------------------------

typedef void (*ui_widget_fn)(ui_widget *w, void *data);

void ui_widget_destroy(ui_widget *w); // and its children; removes it from its parent
void ui_widget_set_min_size(ui_widget *w, int width, int height);
void ui_widget_set_visible(ui_widget *w, bool visible);
void ui_widget_set_enabled(ui_widget *w, bool enabled);
bool ui_widget_is_visible(ui_widget *w);
void ui_widget_redraw(ui_widget *w);
void ui_widget_relayout(ui_widget *w);
void ui_widget_set_data(ui_widget *w, void *data);
void *ui_widget_data(ui_widget *w);
ui_window *ui_widget_window(ui_widget *w);
int ui_widget_width(ui_widget *w);
int ui_widget_height(ui_widget *w);
void ui_widget_focus(ui_widget *w);
// Called when the widget is destroyed (with its window, or by ui_widget_destroy).
void ui_widget_on_destroy(ui_widget *w, ui_widget_fn cb, void *data);

// Boxes stack children vertically or horizontally. Expanding children share
// the space left over; the others get their natural size.
ui_widget *ui_vbox(int spacing, int padding);
ui_widget *ui_hbox(int spacing, int padding);
void ui_box_add(ui_widget *box, ui_widget *child, bool expand);
void ui_box_clear(ui_widget *box);
void ui_box_set_background(ui_widget *box, uint32_t color); // 0: transparent
// Children of a vbox are stretched across its width unless centered.
void ui_box_set_center(ui_widget *box, bool center);

enum { UI_TEXT_NORMAL, UI_TEXT_BOLD, UI_TEXT_LARGE, UI_TEXT_SMALL, UI_TEXT_MONO };
enum { UI_ALIGN_LEFT, UI_ALIGN_CENTER, UI_ALIGN_RIGHT };

ui_widget *ui_label(const char *text); // may contain newlines
void ui_label_set_text(ui_widget *w, const char *text);
const char *ui_label_text(ui_widget *w);
void ui_label_set_style(ui_widget *w, int style);
void ui_label_set_align(ui_widget *w, int align);
void ui_label_set_color(ui_widget *w, uint32_t color); // 0: the theme's text colour
void ui_label_set_wrap(ui_widget *w, bool wrap);

ui_widget *ui_button(const char *text, ui_widget_fn on_click, void *data);
void ui_button_set_text(ui_widget *w, const char *text);
void ui_button_set_primary(ui_widget *w, bool primary);

ui_widget *ui_checkbox(const char *text, bool checked, ui_widget_fn on_change, void *data);
bool ui_checkbox_checked(ui_widget *w);
void ui_checkbox_set_checked(ui_widget *w, bool checked);

// Single-line text entry.
ui_widget *ui_textbox(const char *placeholder);
const char *ui_textbox_text(ui_widget *w);
void ui_textbox_set_text(ui_widget *w, const char *text);
void ui_textbox_on_change(ui_widget *w, ui_widget_fn cb, void *data);
void ui_textbox_on_enter(ui_widget *w, ui_widget_fn cb, void *data);

// Multi-line text editor with scrolling.
ui_widget *ui_textarea(void);
const char *ui_textarea_text(ui_widget *w);
void ui_textarea_set_text(ui_widget *w, const char *text);
void ui_textarea_set_mono(ui_widget *w, bool mono);
void ui_textarea_set_readonly(ui_widget *w, bool readonly);
// Puts the cursor after the last character and scrolls it into view (a log's newest lines).
void ui_textarea_scroll_to_end(ui_widget *w);
void ui_textarea_on_change(ui_widget *w, ui_widget_fn cb, void *data);
bool ui_textarea_modified(ui_widget *w);
void ui_textarea_set_modified(ui_widget *w, bool modified);
// 1-based line and column of the cursor.
void ui_textarea_cursor(ui_widget *w, int *line, int *column);

// A scrolling list of rows; each row has text, optional detail text on the
// right and an optional icon (a letter on a coloured square).
ui_widget *ui_list(void);
int ui_list_add(ui_widget *w, const char *text, const char *detail);
// ch can also be UI_ICON_FOLDER or UI_ICON_FILE, drawn in color.
#define UI_ICON_FOLDER 0xE000
#define UI_ICON_FILE 0xE001
void ui_list_set_icon(ui_widget *w, int index, uint32_t ch, uint32_t color);
void ui_list_clear(ui_widget *w);
int ui_list_count(ui_widget *w);
const char *ui_list_text(ui_widget *w, int index);
int ui_list_selected(ui_widget *w); // -1 if none
void ui_list_set_selected(ui_widget *w, int index);
void ui_list_on_select(ui_widget *w, ui_widget_fn cb, void *data);
void ui_list_on_activate(ui_widget *w, ui_widget_fn cb, void *data); // double click or Enter

ui_widget *ui_progress(void);
void ui_progress_set(ui_widget *w, double fraction); // 0..1

ui_widget *ui_separator(void);
ui_widget *ui_spacer(void); // add with expand = true to push siblings apart

// A widget you draw yourself. draw gets a canvas whose origin is the widget's
// top-left corner; event returns true when it used the event.
typedef void (*ui_draw_fn)(ui_widget *w, struct gfx *g, int width, int height, void *data);
typedef bool (*ui_event_fn)(ui_widget *w, const ui_event *e, void *data);
ui_widget *ui_canvas(ui_draw_fn draw, ui_event_fn event, void *data);
void ui_canvas_set_focusable(ui_widget *w, bool focusable);

// --- dialogs ------------------------------------------------------------------------------

// A small window with a message and an OK button.
void ui_message(ui_window *parent, const char *title, const char *text);
// Asks a yes/no question; cb gets data and whether the answer was yes.
typedef void (*ui_answer_fn)(bool yes, void *data);
void ui_confirm(ui_window *parent, const char *title, const char *text, const char *yes_label, ui_answer_fn cb,
                void *data);
// Asks for a line of text; cb gets the text (0 if cancelled).
typedef void (*ui_input_fn)(const char *text, void *data);
void ui_prompt(ui_window *parent, const char *title, const char *label, const char *initial, ui_input_fn cb,
               void *data);

// --- theme ----------------------------------------------------------------------------------

#define UI_COLOR_BG HEX(0xF5F6F8)
#define UI_COLOR_SURFACE HEX(0xFFFFFF)
#define UI_COLOR_TEXT HEX(0x1F2430)
#define UI_COLOR_TEXT_SECONDARY HEX(0x6B7280)
#define UI_COLOR_BORDER HEX(0xD5DAE1)
#define UI_COLOR_ACCENT HEX(0x3B82F6)
#define UI_COLOR_ACCENT_DARK HEX(0x2563EB)
#define UI_COLOR_SELECTION HEX(0xDBEAFE)

const struct ui_font *ui_font(int style);

#ifdef __cplusplus
}
#endif
