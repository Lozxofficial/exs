// Input events from keyboards and pointing devices.
//
// Drivers report keys with Linux key codes and pointer motion here. While
// /dev/events is closed, key presses become characters on the console
// terminal and pointer motion is dropped; while a program (the display
// server) has it open, everything arrives there as struct exs_input_event.
#pragma once
#include <stdint.h>

#define EV_SYN 0
#define EV_KEY 1
#define EV_REL 2
#define EV_ABS 3

#define REL_X 0
#define REL_Y 1
#define REL_WHEEL 8
#define ABS_X 0
#define ABS_Y 1
#define ABS_MAX_VALUE 32767 // absolute pointers report 0..32767 on each axis

#define BTN_LEFT 0x110
#define BTN_RIGHT 0x111
#define BTN_MIDDLE 0x112

// Linux key codes used by the drivers.
#define KEY_ESC 1
#define KEY_BACKSPACE 14
#define KEY_TAB 15
#define KEY_ENTER 28
#define KEY_LEFTCTRL 29
#define KEY_LEFTSHIFT 42
#define KEY_RIGHTSHIFT 54
#define KEY_KPASTERISK 55
#define KEY_LEFTALT 56
#define KEY_CAPSLOCK 58
#define KEY_KPMINUS 74
#define KEY_KPPLUS 78
#define KEY_KPENTER 96
#define KEY_RIGHTCTRL 97
#define KEY_KPSLASH 98
#define KEY_RIGHTALT 100
#define KEY_HOME 102
#define KEY_UP 103
#define KEY_PAGEUP 104
#define KEY_LEFT 105
#define KEY_RIGHT 106
#define KEY_END 107
#define KEY_DOWN 108
#define KEY_PAGEDOWN 109
#define KEY_INSERT 110
#define KEY_DELETE 111
#define KEY_LEFTMETA 125
#define KEY_RIGHTMETA 126

// Modifier bits in exs_input_event.mods
#define MOD_SHIFT 1
#define MOD_CTRL 2
#define MOD_ALT 4
#define MOD_META 8
#define MOD_CAPS 16

struct exs_input_event {
    uint32_t time_ms; // since boot
    uint16_t type;    // EV_*
    uint16_t code;    // key code, REL_* or ABS_*
    int32_t value;    // keys: 1 press, 0 release, 2 repeat; else the amount or position
    uint16_t ch;      // keys: the character typed (US layout), 0 if none
    uint16_t mods;    // keys: MOD_* held when the event happened
};

// value: 1 press, 0 release (repeats are detected here).
void input_key(int code, int value);
// Relative motion with a button bitmap (bit 0 left, 1 right, 2 middle).
void input_pointer_rel(int dx, int dy, int wheel, int buttons);
// Absolute position 0..ABS_MAX_VALUE (tablets, virtual machines).
void input_pointer_abs(int x, int y, int wheel, int buttons);
struct vnode;
void input_init(struct vnode *dev);

// The list of input devices in /proc/input, for seeing what exs found on a
// real machine. input_device_add returns an id (-1 if the list is full).
int input_device_add(const char *desc);
void input_device_remove(int id);
void input_device_report(int id); // counts a report the device sent
// A line about a device that was found but does not work (and why).
void input_device_note(const char *text);
// Writes the list into buf; returns its length.
int input_device_list(char *buf, int size);
// PS/2 mouse or touchpad on the controller's second port (keyboard.c).
void ps2_mouse_init(void);
// I2C HID touchpads and touchscreens described in ACPI (i2c_hid.c).
void i2c_hid_init(void);
