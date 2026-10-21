// Reading and writing the settings files: the desktop's (settings.h) and the
// time zone, which libc's localtime reads.
#pragma once
#include "settings.h"

#define TIMEZONE_USER "/usr/etc/timezone"

// The defaults, then what /etc/desktop/settings and /usr/etc/desktop/settings say.
void settings_load(struct desk_settings *s);
// Writes s to /usr/etc/desktop/settings (making its directory). 0, or -1 if it can't.
int settings_save(const struct desk_settings *s);
// Writes the time zone, offset seconds east of UTC, to /usr/etc/timezone. 0 or -1.
int settings_save_timezone(long offset);
