// Reading and writing the settings files (settings.h). Used by exsd and the
// Settings app.
#include "settings_file.h"
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void read_file(struct desk_settings *s, const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f)) settings_parse_line(s, line);
    fclose(f);
}

void settings_load(struct desk_settings *s) {
    settings_defaults(s);
    read_file(s, SETTINGS_SYSTEM);
    read_file(s, SETTINGS_USER);
}

// mkdir -p for the directories of path
static void make_dirs(const char *dir) {
    char p[128];
    snprintf(p, sizeof(p), "%s", dir);
    for (char *c = p + 1; *c; c++)
        if (*c == '/') {
            *c = 0;
            mkdir(p, 0755);
            *c = '/';
        }
    mkdir(p, 0755);
}

int settings_save(const struct desk_settings *s) {
    char text[SETTINGS_MAX_TEXT];
    int n = settings_format(s, text, sizeof(text));
    if (n >= (int)sizeof(text)) return -1;
    make_dirs(SETTINGS_USER_DIR);
    // written beside it, then renamed over it, so a reader never sees half a file
    const char *tmp = SETTINGS_USER ".new";
    FILE *f = fopen(tmp, "w");
    if (!f) return -1;
    fputs("# Desktop settings, written by the Settings app (keys: /etc/desktop/settings)\n", f);
    bool ok = fputs(text, f) >= 0;
    ok = fclose(f) == 0 && ok;
    if (!ok || rename(tmp, SETTINGS_USER) < 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

int settings_save_timezone(long offset) {
    make_dirs("/usr/etc");
    char text[32];
    settings_timezone_name(offset, text, sizeof(text));
    FILE *f = fopen(TIMEZONE_USER, "w");
    if (!f) return -1;
    fprintf(f, "%s\n", text);
    return fclose(f);
}
