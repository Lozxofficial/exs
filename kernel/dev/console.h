// Output devices: COM1 serial port and the framebuffer text console.
#pragma once
#include <stdint.h>
#include <bootinfo.h>

void serial_init(void);
void serial_putc(char c);

void fbcon_init(const struct framebuffer *fb);
void fbcon_remap(void *virt);
void fbcon_putc(char c);
void fbcon_clear(void);
int fbcon_cols(void);
int fbcon_rows(void);
void fbcon_set_color(uint32_t fg_rgb, uint32_t bg_rgb);
// The framebuffer, or 0 if there is none.
const struct framebuffer *fbcon_info(void);
// Stop (1) or resume (0) drawing while a program owns the screen.
void fbcon_hide(int hide);

// Writes to every console.
void console_write(const char *s, uint64_t len);
