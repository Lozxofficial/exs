#pragma once

// Creates /dev and its device nodes (console, tty, null, zero).
void devices_init(void);
// Feeds one typed character into the console's line editor (interrupt context).
void tty_input(char c);
enum tty_key { KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_HOME, KEY_END, KEY_DELETE };
// A key without an ASCII code (arrows etc.); delivered only in raw mode.
void tty_input_key(enum tty_key key);
// Enables serial receive interrupts; typed characters go to tty_input.
void serial_enable_input(void);
// USB host controllers (xHCI) and the keyboards attached to them.
void xhci_init(void);
