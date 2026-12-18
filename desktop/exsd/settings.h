// The desktop's settings: what the Settings app changes and exsd follows
// (wallpaper, accent colour, window manager, keyboard, mouse and the taskbar
// clock). They are kept as "key = value" lines: /etc/desktop/settings holds
// the system's defaults and /usr/etc/desktop/settings (on the EXSDATA disk,
// so it survives reboots) what the user chose. Pure functions of their
// arguments, so the host unit tests can check them (tests/unit/test_settings.c);
// reading and writing the files is in settings_file.c.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "image.h" // IMAGE_FILL ..., the ways a picture covers the screen

#define SETTINGS_SYSTEM "/etc/desktop/settings"
#define SETTINGS_USER "/usr/etc/desktop/settings"
#define SETTINGS_USER_DIR "/usr/etc/desktop"
#define SETTINGS_MAX_TEXT 1024 // what settings_format writes, its terminating zero included
#define SETTINGS_PATH_MAX 128  // the wallpaper picture's file name, its terminating zero included

// WALLPAPER_PICTURE shows the picture file wallpaper_picture names, drawn as
// wallpaper_fit says over its own dark gradient (what FIT and CENTER leave
// uncovered, and what shows when the picture can't be read).
enum {
    WALLPAPER_AURORA,
    WALLPAPER_SUNSET,
    WALLPAPER_FOREST,
    WALLPAPER_OCEAN,
    WALLPAPER_GRAPHITE,
    WALLPAPER_PICTURE,
    WALLPAPER_COUNT
};
enum { ACCENT_BLUE, ACCENT_VIOLET, ACCENT_GREEN, ACCENT_ORANGE, ACCENT_RED, ACCENT_PINK, ACCENT_COUNT };
enum { TITLE_CLICK_MAXIMIZE, TITLE_CLICK_MINIMIZE, TITLE_CLICK_NOTHING, TITLE_CLICK_COUNT };
enum { PLACE_CASCADE, PLACE_CENTER, PLACE_COUNT };

#define POINTER_SPEED_MIN 1
#define POINTER_SPEED_MAX 10

struct desk_settings {
    // appearance
    int wallpaper;        // WALLPAPER_*
    char wallpaper_picture[SETTINGS_PATH_MAX]; // the picture file for WALLPAPER_PICTURE ("" none)
    int wallpaper_fit;    // how the picture covers the screen: IMAGE_FILL ...
    int accent;           // ACCENT_*
    bool wallpaper_mark;  // the "exs" mark in the corner of the wallpaper
    // windows
    bool snap;            // dragging a window to a screen edge tiles it
    int title_click;      // what a double click on a title bar does: TITLE_CLICK_*
    int placement;        // where new windows open: PLACE_*
    // keyboard and mouse
    bool key_repeat;      // keys held down repeat
    bool meta_launcher;   // the Super key alone opens the launcher
    int pointer_speed;    // POINTER_SPEED_MIN..MAX, for mice (a tablet points where it points)
    bool left_handed;     // left and right buttons swapped
    bool natural_scroll;  // the wheel scrolls the other way
    // taskbar clock
    bool clock_24h;
    bool clock_seconds;
    bool clock_date;
    // the Welcome app opens when the desktop starts
    bool welcome;
};

// The settings exs starts with: the Aurora wallpaper (no picture, which would
// fill the screen), the blue accent, the
// mark shown, snapping on, a title double click maximizing, cascaded windows,
// key repeat on, Super opening the launcher, pointer speed 5, right-handed,
// classic scrolling, a 24-hour clock without seconds, with the date, and the
// Welcome app opening when the desktop starts.
void settings_defaults(struct desk_settings *s);

// Applies one "key = value" line (its line break, if any, is ignored; spaces
// around the key and the value are trimmed). Values: on/off (also yes/no,
// true/false, 1/0) for switches, a name from the tables below for choices, a
// number for pointer_speed (kept within its range), any text that fits for
// wallpaper_picture (empty for none). False, leaving s as it was, for
// comments (#), blank lines, unknown keys and values that don't fit.
bool settings_parse_line(struct desk_settings *s, const char *line);

// Applies every line of text. Returns how many were applied.
int settings_parse(struct desk_settings *s, const char *text);

// Writes every setting as a line "key = value", in the order of struct
// desk_settings, into buf (size bytes, always terminated). Returns the length
// of the whole text, which settings_parse reads back to the same settings.
int settings_format(const struct desk_settings *s, char *buf, int size);

// The names of the choices (as written in the file), and what the Settings app shows.
const char *settings_wallpaper_name(int wallpaper); // "aurora" ... ; 0 out of range
const char *settings_wallpaper_label(int wallpaper); // "Aurora" ...
const char *settings_accent_name(int accent);
const char *settings_accent_label(int accent);
const char *settings_title_click_name(int action);
const char *settings_placement_name(int placement);
const char *settings_fit_name(int fit);  // "fill", "fit", "stretch", "center", "tile"
const char *settings_fit_label(int fit); // "Fill" ...

// A wallpaper's two gradient colours (0xFFRRGGBB), top left to bottom right.
void settings_wallpaper_colors(int wallpaper, uint32_t *from, uint32_t *to);
// An accent's colour (0xFFRRGGBB); blue for values out of range.
uint32_t settings_accent_color(int accent);

// How far the pointer moves for a mouse movement of d at the given speed:
// d scaled by speed/5 (rounded away from zero, so at least 1 for any
// movement), then doubled when the mouse moved more than 3 units and tripled
// past 10, the acceleration exsd always had. Speed 5 leaves d as it was.
int settings_pointer_delta(int d, int speed);

// The strftime format of the taskbar clock: "%a %d %b  " when the date is
// shown, then "%H:%M" (24-hour) or "%I:%M" (12-hour), ":%S" with seconds,
// and " %p" (AM or PM) for the 12-hour clock.
void settings_clock_format(const struct desk_settings *s, char *buf, int size);

// A time zone's name as libc's localtime reads it from /usr/etc/timezone:
// "UTC" for offset 0, otherwise "UTC+hh:mm" or "UTC-hh:mm" for offset
// seconds east of UTC (whole minutes; the seconds are dropped).
void settings_timezone_name(long offset, char *buf, int size);
