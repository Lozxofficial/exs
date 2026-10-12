#pragma once

void keyboard_init(void);
// Next typed character, or -1 if none is waiting.
int keyboard_getc(void);
