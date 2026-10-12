#pragma once

// Creates /dev and its device nodes (console, tty, null, zero).
void devices_init(void);
// Feeds one typed character into the console's line editor (interrupt context).
void tty_input(char c);
// Enables serial receive interrupts; typed characters go to tty_input.
void serial_enable_input(void);
// USB host controllers (xHCI) and the keyboards attached to them.
void xhci_init(void);
