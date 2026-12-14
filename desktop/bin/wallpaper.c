// wallpaper: shows or sets the desktop's wallpaper from the command line, as
// Settings > Appearance does. The choice is saved to /usr/etc/desktop/settings
// (kept across reboots) and a running desktop redraws at once.
//
//   wallpaper                          what the wallpaper is now
//   wallpaper FILE [fill|fit|stretch|center|tile]
//                                      a BMP, PNG or PPM picture, filling the screen by default
//   wallpaper fill|fit|stretch|center|tile
//                                      how the picture covers the screen
//   wallpaper aurora|sunset|forest|ocean|graphite
//                                      one of the built-in gradients
//   wallpaper picture                  back to the picture chosen before
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <exs_wire.h>
#include "../exsd/settings_file.h"

static void usage(FILE *f) {
    fprintf(f, "usage: wallpaper [FILE [fill|fit|stretch|center|tile]]\n"
               "       wallpaper fill|fit|stretch|center|tile\n"
               "       wallpaper aurora|sunset|forest|ocean|graphite|picture\n"
               "Shows or sets the desktop wallpaper. FILE is a BMP, PNG or PPM picture.\n");
}

static int find(const char *name, const char *(*names)(int), int count) {
    for (int i = 0; i < count; i++)
        if (!strcasecmp(name, names(i))) return i;
    return -1;
}

// Tells a running desktop to read the settings again. Whether one was told.
static int tell_desktop(void) {
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a = {AF_UNIX, EXS_DISPLAY_SOCKET};
    if (s < 0) return 0;
    struct wire_header h = {MSG_SETTINGS_CHANGED, sizeof(h)};
    int ok = connect(s, (struct sockaddr *)&a, sizeof(a)) == 0 && write(s, &h, sizeof(h)) == sizeof(h);
    close(s);
    return ok;
}

static void show(const struct desk_settings *s) {
    if (s->wallpaper == WALLPAPER_PICTURE)
        printf("picture %s, %s\n", s->wallpaper_picture[0] ? s->wallpaper_picture : "(none chosen)",
               settings_fit_name(s->wallpaper_fit));
    else
        printf("%s%s%s\n", settings_wallpaper_name(s->wallpaper), s->wallpaper_picture[0] ? "; picture " : "",
               s->wallpaper_picture);
}

int main(int argc, char **argv) {
    struct desk_settings set;
    settings_load(&set);
    if (argc == 1) {
        show(&set);
        return 0;
    }
    if (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help")) {
        usage(stdout);
        return 0;
    }
    if (argc > 3) {
        usage(stderr);
        return 2;
    }
    const char *arg = argv[1];
    int fit = find(arg, settings_fit_name, IMAGE_FIT_COUNT), gradient = find(arg, settings_wallpaper_name, WALLPAPER_COUNT);
    if (argc == 2 && fit >= 0 && access(arg, F_OK) < 0) {
        set.wallpaper_fit = fit;
        if (set.wallpaper_picture[0]) set.wallpaper = WALLPAPER_PICTURE;
    } else if (argc == 2 && gradient >= 0 && access(arg, F_OK) < 0) {
        if (gradient == WALLPAPER_PICTURE && !set.wallpaper_picture[0]) {
            fprintf(stderr, "wallpaper: no picture has been chosen yet: wallpaper FILE\n");
            return 1;
        }
        set.wallpaper = gradient;
    } else {
        if (argc == 3 && (fit = find(argv[2], settings_fit_name, IMAGE_FIT_COUNT)) < 0) {
            fprintf(stderr, "wallpaper: %s: not fill, fit, stretch, center or tile\n", argv[2]);
            return 2;
        }
        char path[SETTINGS_PATH_MAX + 1];
        if (!realpath(arg, path)) {
            fprintf(stderr, "wallpaper: %s: no such file\n", arg);
            return 1;
        }
        if (strlen(path) >= SETTINGS_PATH_MAX || strpbrk(path, "\r\n")) {
            fprintf(stderr, "wallpaper: %s: the file name is too long (%d characters at most)\n", path,
                    SETTINGS_PATH_MAX - 1);
            return 1;
        }
        struct image img;
        const char *err;
        if (image_load(path, &img, &err) < 0) {
            fprintf(stderr, "wallpaper: %s: %s\n", path, err);
            return 1;
        }
        printf("%s: %dx%d\n", path, img.w, img.h);
        image_free(&img);
        snprintf(set.wallpaper_picture, sizeof(set.wallpaper_picture), "%s", path);
        set.wallpaper = WALLPAPER_PICTURE;
        if (argc == 3) set.wallpaper_fit = fit;
    }
    if (settings_save(&set) < 0) {
        fprintf(stderr, "wallpaper: can't save to %s\n", SETTINGS_USER);
        return 1;
    }
    printf("wallpaper: ");
    show(&set);
    if (!tell_desktop()) printf("The desktop isn't running; it will show this when it starts.\n");
    return 0;
}
