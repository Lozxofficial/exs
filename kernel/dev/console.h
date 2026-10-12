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

// Writes to every console.
void console_write(const char *s, uint64_t len);
