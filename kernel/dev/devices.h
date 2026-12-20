#pragma once

// Creates /dev and its device nodes (console, tty, null, zero).
void devices_init(void);
// Feeds one typed character into the console's line editor (interrupt context).
void tty_input(char c);
enum tty_key { KEY_UP_T, KEY_DOWN_T, KEY_LEFT_T, KEY_RIGHT_T, KEY_HOME_T, KEY_END_T, KEY_DELETE_T,
               KEY_PAGEUP_T, KEY_PAGEDOWN_T, KEY_INSERT_T };
// A key without an ASCII code (arrows etc.); delivered only in raw mode.
void tty_input_key(enum tty_key key);
struct vnode;
// /dev/fb0 (fbdev.c)
void fbdev_init(struct vnode *dev);
// /dev/events (input.c)
void input_init(struct vnode *dev);
// /dev/cov, in coverage builds only (cov.c)
void cov_init(struct vnode *dev);
// Enables serial receive interrupts; typed characters go to tty_input.
void serial_enable_input(void);
// USB host controllers (xHCI) and the keyboards attached to them.
void xhci_init(void);
