// The desktop's settings: defaults, reading and writing "key = value" lines.
#include "settings.h"
#include <stddef.h>
#include <stdio.h>
#include <string.h>

static const char *const wallpaper_names[] = {"aurora", "sunset", "forest", "ocean", "graphite", "picture"};
static const char *const wallpaper_labels[] = {"Aurora", "Sunset", "Forest", "Ocean", "Graphite", "Picture"};
static const uint32_t wallpaper_from[] = {0xFF17357A, 0xFF7C2D52, 0xFF14532D, 0xFF0C4A6E, 0xFF1F2430, 0xFF0F172A};
static const uint32_t wallpaper_to[] = {0xFF4B2A86, 0xFFE07B39, 0xFF4D7C0F, 0xFF0E7490, 0xFF4B5563, 0xFF1E293B};
static const char *const fit_names[] = {"fill", "fit", "stretch", "center", "tile"};
static const char *const fit_labels[] = {"Fill", "Fit", "Stretch", "Center", "Tile"};
static const char *const accent_names[] = {"blue", "violet", "green", "orange", "red", "pink"};
static const char *const accent_labels[] = {"Blue", "Violet", "Green", "Orange", "Red", "Pink"};
static const uint32_t accent_colors[] = {0xFF3B82F6, 0xFF8B5CF6, 0xFF22C55E, 0xFFF97316, 0xFFEF4444, 0xFFEC4899};
static const char *const title_click_names[] = {"maximize", "minimize", "nothing"};
static const char *const placement_names[] = {"cascade", "center"};

void settings_defaults(struct desk_settings *s) {
    *s = (struct desk_settings){
        .wallpaper = WALLPAPER_AURORA,
        .wallpaper_picture = "",
        .wallpaper_fit = IMAGE_FILL,
        .accent = ACCENT_BLUE,
        .wallpaper_mark = true,
        .snap = true,
        .title_click = TITLE_CLICK_MAXIMIZE,
        .placement = PLACE_CASCADE,
        .key_repeat = true,
        .meta_launcher = true,
        .pointer_speed = 5,
        .left_handed = false,
        .natural_scroll = false,
        .clock_24h = true,
        .clock_seconds = false,
        .clock_date = true,
        .welcome = true,
    };
}

// --- the table of keys ------------------------------------------------------------------------

enum kind { SWITCH, CHOICE, NUMBER, TEXT };

struct key {
    const char *name;
    enum kind kind;
    size_t offset;
    const char *const *names; // CHOICE: the values, count of them
    int count;                // TEXT: the size of the field
};

#define SW(f) {#f, SWITCH, offsetof(struct desk_settings, f), 0, 0}
#define CH(f, t, n) {#f, CHOICE, offsetof(struct desk_settings, f), t, n}

static const struct key keys[] = {
    CH(wallpaper, wallpaper_names, WALLPAPER_COUNT),
    {"wallpaper_picture", TEXT, offsetof(struct desk_settings, wallpaper_picture), 0, SETTINGS_PATH_MAX},
    CH(wallpaper_fit, fit_names, IMAGE_FIT_COUNT),
    CH(accent, accent_names, ACCENT_COUNT),
    SW(wallpaper_mark),
    SW(snap),
    CH(title_click, title_click_names, TITLE_CLICK_COUNT),
    CH(placement, placement_names, PLACE_COUNT),
    SW(key_repeat),
    SW(meta_launcher),
    {"pointer_speed", NUMBER, offsetof(struct desk_settings, pointer_speed), 0, 0},
    SW(left_handed),
    SW(natural_scroll),
    SW(clock_24h),
    SW(clock_seconds),
    SW(clock_date),
    SW(welcome),
};
#define NKEYS (int)(sizeof(keys) / sizeof(keys[0]))

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c; }

// Whether s (n bytes) is word, ignoring case.
static bool is(const char *s, int n, const char *word) {
    int i = 0;
    for (; i < n && word[i]; i++)
        if (lower(s[i]) != word[i]) return false;
    return i == n && !word[i];
}

static void trim(const char **s, const char **end) {
    while (*s < *end && (**s == ' ' || **s == '\t')) (*s)++;
    while (*end > *s && ((*end)[-1] == ' ' || (*end)[-1] == '\t')) (*end)--;
}

bool settings_parse_line(struct desk_settings *s, const char *line) {
    const char *end = line + strcspn(line, "\r\n");
    const char *k = line;
    while (k < end && (*k == ' ' || *k == '\t')) k++;
    if (k == end || *k == '#') return false;
    const char *eq = memchr(k, '=', end - k);
    if (!eq) return false;
    const char *kend = eq, *v = eq + 1, *vend = end;
    trim(&k, &kend);
    trim(&v, &vend);
    int kn = (int)(kend - k), vn = (int)(vend - v);
    for (int i = 0; i < NKEYS; i++) {
        const struct key *key = &keys[i];
        if (!is(k, kn, key->name)) continue;
        char *field = (char *)s + key->offset;
        switch (key->kind) {
        case SWITCH:
            if (is(v, vn, "on") || is(v, vn, "yes") || is(v, vn, "true") || is(v, vn, "1")) {
                *(bool *)field = true;
                return true;
            }
            if (is(v, vn, "off") || is(v, vn, "no") || is(v, vn, "false") || is(v, vn, "0")) {
                *(bool *)field = false;
                return true;
            }
            return false;
        case CHOICE:
            for (int c = 0; c < key->count; c++)
                if (is(v, vn, key->names[c])) {
                    *(int *)field = c;
                    return true;
                }
            return false;
        case NUMBER: {
            if (vn < 1 || vn > 3) return false;
            int n = 0;
            for (int j = 0; j < vn; j++) {
                if (v[j] < '0' || v[j] > '9') return false;
                n = n * 10 + v[j] - '0';
            }
            if (n < POINTER_SPEED_MIN) n = POINTER_SPEED_MIN;
            if (n > POINTER_SPEED_MAX) n = POINTER_SPEED_MAX;
            *(int *)field = n;
            return true;
        }
        case TEXT:
            if (vn >= key->count) return false;
            memcpy(field, v, vn);
            field[vn] = 0;
            return true;
        }
    }
    return false;
}

int settings_parse(struct desk_settings *s, const char *text) {
    int n = 0;
    while (*text) {
        n += settings_parse_line(s, text);
        const char *nl = strchr(text, '\n');
        if (!nl) break;
        text = nl + 1;
    }
    return n;
}

int settings_format(const struct desk_settings *s, char *buf, int size) {
    int n = 0;
    if (size > 0) buf[0] = 0;
    for (int i = 0; i < NKEYS; i++) {
        const struct key *key = &keys[i];
        const char *field = (const char *)s + key->offset;
        char value[16];
        const char *v = value;
        switch (key->kind) {
        case SWITCH: v = *(const bool *)field ? "on" : "off"; break;
        case CHOICE: {
            int c = *(const int *)field;
            v = c >= 0 && c < key->count ? key->names[c] : key->names[0];
            break;
        }
        case NUMBER: snprintf(value, sizeof(value), "%d", *(const int *)field); break;
        case TEXT: v = field; break;
        }
        int room = size - n;
        n += snprintf(buf + (room > 0 ? n : 0), room > 0 ? room : 0, "%s = %s\n", key->name, v);
    }
    return n;
}

// --- names and colours ---------------------------------------------------------------------------

const char *settings_wallpaper_name(int w) { return w >= 0 && w < WALLPAPER_COUNT ? wallpaper_names[w] : 0; }
const char *settings_wallpaper_label(int w) { return w >= 0 && w < WALLPAPER_COUNT ? wallpaper_labels[w] : 0; }
const char *settings_accent_name(int a) { return a >= 0 && a < ACCENT_COUNT ? accent_names[a] : 0; }
const char *settings_accent_label(int a) { return a >= 0 && a < ACCENT_COUNT ? accent_labels[a] : 0; }
const char *settings_title_click_name(int t) { return t >= 0 && t < TITLE_CLICK_COUNT ? title_click_names[t] : 0; }
const char *settings_placement_name(int p) { return p >= 0 && p < PLACE_COUNT ? placement_names[p] : 0; }
const char *settings_fit_name(int f) { return f >= 0 && f < IMAGE_FIT_COUNT ? fit_names[f] : 0; }
const char *settings_fit_label(int f) { return f >= 0 && f < IMAGE_FIT_COUNT ? fit_labels[f] : 0; }

void settings_wallpaper_colors(int w, uint32_t *from, uint32_t *to) {
    if (w < 0 || w >= WALLPAPER_COUNT) w = WALLPAPER_AURORA;
    *from = wallpaper_from[w];
    *to = wallpaper_to[w];
}

uint32_t settings_accent_color(int a) { return accent_colors[a >= 0 && a < ACCENT_COUNT ? a : ACCENT_BLUE]; }

// --- the pointer and the clock -------------------------------------------------------------------

int settings_pointer_delta(int d, int speed) {
    if (d == 0) return 0;
    if (speed < POINTER_SPEED_MIN) speed = POINTER_SPEED_MIN;
    if (speed > POINTER_SPEED_MAX) speed = POINTER_SPEED_MAX;
    int ad = d < 0 ? -d : d;
    int scaled = (ad * speed + 4) / 5; // rounded away from zero
    if (scaled < 1) scaled = 1;
    if (ad > 10) scaled *= 3; // acceleration, from how far the mouse itself moved
    else if (ad > 3) scaled *= 2;
    return d < 0 ? -scaled : scaled;
}

void settings_clock_format(const struct desk_settings *s, char *buf, int size) {
    snprintf(buf, size, "%s%s%s%s", s->clock_date ? "%a %d %b  " : "", s->clock_24h ? "%H:%M" : "%I:%M",
             s->clock_seconds ? ":%S" : "", s->clock_24h ? "" : " %p");
}

void settings_timezone_name(long offset, char *buf, int size) {
    long m = (offset < 0 ? -offset : offset) / 60;
    if (!m) snprintf(buf, size, "UTC");
    else snprintf(buf, size, "UTC%c%02ld:%02ld", offset < 0 ? '-' : '+', m / 60, m % 60);
}
