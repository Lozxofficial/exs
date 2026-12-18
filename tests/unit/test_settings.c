/* desktop/exsd/settings.c: the desktop's settings, their file format, colours, pointer speed and clock. */
#include <string.h>
#include "check.h"
#include "exs.h"

/* field by field: the padding between them may differ */
static int same(const struct desk_settings *a, const struct desk_settings *b) {
    return a->wallpaper == b->wallpaper && !strcmp(a->wallpaper_picture, b->wallpaper_picture) &&
           a->wallpaper_fit == b->wallpaper_fit && a->accent == b->accent && a->wallpaper_mark == b->wallpaper_mark &&
           a->snap == b->snap && a->title_click == b->title_click && a->placement == b->placement &&
           a->key_repeat == b->key_repeat && a->meta_launcher == b->meta_launcher &&
           a->pointer_speed == b->pointer_speed && a->left_handed == b->left_handed &&
           a->natural_scroll == b->natural_scroll && a->clock_24h == b->clock_24h &&
           a->clock_seconds == b->clock_seconds && a->clock_date == b->clock_date && a->welcome == b->welcome;
}

TEST(settings_defaults_values, "LLR-DESK-SET-001") {
    struct desk_settings s;
    memset(&s, 0x55, sizeof s);
    settings_defaults(&s);
    CHECK_EQ(s.wallpaper, WALLPAPER_AURORA);
    CHECK_STR(s.wallpaper_picture, "");
    CHECK_EQ(s.wallpaper_fit, IMAGE_FILL);
    CHECK_EQ(s.accent, ACCENT_BLUE);
    CHECK(s.wallpaper_mark && s.snap && s.key_repeat && s.meta_launcher);
    CHECK_EQ(s.title_click, TITLE_CLICK_MAXIMIZE);
    CHECK_EQ(s.placement, PLACE_CASCADE);
    CHECK_EQ(s.pointer_speed, 5);
    CHECK(!s.left_handed && !s.natural_scroll);
    CHECK(s.clock_24h && !s.clock_seconds && s.clock_date);
    CHECK(s.welcome);
}

TEST(settings_parse_values, "LLR-DESK-SET-002") {
    struct desk_settings s;
    settings_defaults(&s);
    CHECK(settings_parse_line(&s, "wallpaper = sunset\n"));
    CHECK_EQ(s.wallpaper, WALLPAPER_SUNSET);
    CHECK(settings_parse_line(&s, "  accent=Pink  \r\n")); /* spaces, case and CR */
    CHECK_EQ(s.accent, ACCENT_PINK);
    CHECK(settings_parse_line(&s, "SNAP = off"));
    CHECK(!s.snap);
    CHECK(settings_parse_line(&s, "snap = yes"));
    CHECK(s.snap);
    CHECK(settings_parse_line(&s, "left_handed = true"));
    CHECK(s.left_handed);
    CHECK(settings_parse_line(&s, "left_handed = 0"));
    CHECK(!s.left_handed);
    CHECK(settings_parse_line(&s, "natural_scroll = 1"));
    CHECK(s.natural_scroll);
    CHECK(settings_parse_line(&s, "clock_24h = no"));
    CHECK(!s.clock_24h);
    CHECK(settings_parse_line(&s, "clock_seconds = on"));
    CHECK(settings_parse_line(&s, "clock_date = false"));
    CHECK(s.clock_seconds && !s.clock_date);
    CHECK(settings_parse_line(&s, "title_click = minimize"));
    CHECK_EQ(s.title_click, TITLE_CLICK_MINIMIZE);
    CHECK(settings_parse_line(&s, "placement = center"));
    CHECK_EQ(s.placement, PLACE_CENTER);
    CHECK(settings_parse_line(&s, "key_repeat = off"));
    CHECK(settings_parse_line(&s, "meta_launcher = off"));
    CHECK(settings_parse_line(&s, "wallpaper_mark = off"));
    CHECK(!s.key_repeat && !s.meta_launcher && !s.wallpaper_mark);
    CHECK(settings_parse_line(&s, "pointer_speed = 8"));
    CHECK_EQ(s.pointer_speed, 8);
    CHECK(settings_parse_line(&s, "wallpaper = Picture"));
    CHECK_EQ(s.wallpaper, WALLPAPER_PICTURE);
    CHECK(settings_parse_line(&s, "wallpaper_picture =  /usr/home/My Photos/sea.png \n")); /* inner spaces kept */
    CHECK_STR(s.wallpaper_picture, "/usr/home/My Photos/sea.png");
    CHECK(settings_parse_line(&s, "wallpaper_picture ="));
    CHECK_STR(s.wallpaper_picture, "");
    CHECK(settings_parse_line(&s, "wallpaper_fit = tile"));
    CHECK_EQ(s.wallpaper_fit, IMAGE_TILE);
    CHECK(settings_parse_line(&s, "wallpaper_fit = CENTER"));
    CHECK_EQ(s.wallpaper_fit, IMAGE_CENTER);
    CHECK(settings_parse_line(&s, "pointer_speed = 0")); /* kept within 1..10 */
    CHECK_EQ(s.pointer_speed, 1);
    CHECK(settings_parse_line(&s, "pointer_speed = 250"));
    CHECK_EQ(s.pointer_speed, 10);
}

TEST(settings_parse_rejects, "LLR-DESK-SET-002") {
    struct desk_settings s, before;
    settings_defaults(&s);
    before = s;
    CHECK(!settings_parse_line(&s, "# wallpaper = sunset"));
    CHECK(!settings_parse_line(&s, "   # indented"));
    CHECK(!settings_parse_line(&s, ""));
    CHECK(!settings_parse_line(&s, "\n"));
    CHECK(!settings_parse_line(&s, "wallpaper sunset")); /* no = */
    CHECK(!settings_parse_line(&s, "wallpaper = plaid")); /* not a wallpaper */
    CHECK(!settings_parse_line(&s, "wallpaper = sunsets"));
    CHECK(!settings_parse_line(&s, "wallpaper = "));
    CHECK(!settings_parse_line(&s, "snap = maybe"));
    CHECK(!settings_parse_line(&s, "snap = o"));
    CHECK(!settings_parse_line(&s, "wallpaper_fit = zoom"));
    {
        char line[200] = "wallpaper_picture = /";
        memset(line + 21, 'x', 127); /* 128 characters: no room for the terminating zero */
        CHECK(!settings_parse_line(&s, line));
        line[21 + 126] = 0; /* 127 fit */
        CHECK(settings_parse_line(&s, line));
        CHECK_EQ(strlen(s.wallpaper_picture), 127);
        settings_parse_line(&s, "wallpaper_picture =");
    }
    CHECK(!settings_parse_line(&s, "pointer_speed = fast"));
    CHECK(!settings_parse_line(&s, "pointer_speed = -3"));
    CHECK(!settings_parse_line(&s, "pointer_speed = 1000"));
    CHECK(!settings_parse_line(&s, "pointer_speed ="));
    CHECK(!settings_parse_line(&s, "colour = blue")); /* unknown key */
    CHECK(!settings_parse_line(&s, "snapp = on"));
    CHECK(!settings_parse_line(&s, " = on"));
    CHECK(same(&s, &before));
}

TEST(settings_text_round_trip, "LLR-DESK-SET-003") {
    struct desk_settings s, back;
    char buf[SETTINGS_MAX_TEXT];
    settings_defaults(&s);
    int n = settings_format(&s, buf, sizeof buf);
    CHECK_EQ(n, (int)strlen(buf));
    CHECK(!strncmp(buf, "wallpaper = aurora\nwallpaper_picture = \nwallpaper_fit = fill\naccent = blue\n", 75));
    CHECK(strstr(buf, "\nwallpaper_mark = on\nsnap = on\n") != 0);
    CHECK(strstr(buf, "\npointer_speed = 5\n") != 0);
    CHECK(strstr(buf, "\nclock_date = on\n") != 0);
    CHECK(strstr(buf, "\nwelcome = on\n") != 0);
    /* every value, changed, reads back the same */
    s.wallpaper = WALLPAPER_PICTURE, s.accent = ACCENT_ORANGE, s.wallpaper_mark = false, s.snap = false;
    strcpy(s.wallpaper_picture, "/usr/home/a b.bmp"), s.wallpaper_fit = IMAGE_STRETCH;
    s.title_click = TITLE_CLICK_NOTHING, s.placement = PLACE_CENTER, s.key_repeat = false;
    s.meta_launcher = false, s.pointer_speed = 9, s.left_handed = true, s.natural_scroll = true;
    s.clock_24h = false, s.clock_seconds = true, s.clock_date = false, s.welcome = false;
    n = settings_format(&s, buf, sizeof buf);
    settings_defaults(&back);
    CHECK_EQ(settings_parse(&back, buf), 17);
    CHECK(same(&s, &back));
    /* too small a buffer: cut and terminated, the length it needs returned */
    char small[20];
    CHECK_EQ(settings_format(&s, small, sizeof small), n);
    CHECK_EQ(strlen(small), sizeof small - 1);
    /* a choice out of range is written as the first */
    s.wallpaper = 99;
    settings_format(&s, buf, sizeof buf);
    CHECK(!strncmp(buf, "wallpaper = aurora\n", 19));
    /* comments and unknown lines in a file are skipped, the last line may lack its line break */
    settings_defaults(&back);
    CHECK_EQ(settings_parse(&back, "# settings\nwallpaper = ocean\nbogus = 1\n\naccent = green"), 2);
    CHECK(back.wallpaper == WALLPAPER_OCEAN && back.accent == ACCENT_GREEN);
    CHECK_EQ(settings_parse(&back, ""), 0);
}

TEST(settings_names_and_colors, "LLR-DESK-SET-004") {
    CHECK_STR(settings_wallpaper_name(WALLPAPER_FOREST), "forest");
    CHECK_STR(settings_wallpaper_label(WALLPAPER_OCEAN), "Ocean");
    CHECK(settings_wallpaper_name(WALLPAPER_COUNT) == 0 && settings_wallpaper_name(-1) == 0);
    CHECK(settings_wallpaper_label(WALLPAPER_COUNT) == 0);
    CHECK_STR(settings_accent_name(ACCENT_VIOLET), "violet");
    CHECK_STR(settings_accent_label(ACCENT_RED), "Red");
    CHECK(settings_accent_name(ACCENT_COUNT) == 0 && settings_accent_label(-1) == 0);
    CHECK_STR(settings_title_click_name(TITLE_CLICK_NOTHING), "nothing");
    CHECK(settings_title_click_name(TITLE_CLICK_COUNT) == 0);
    CHECK_STR(settings_placement_name(PLACE_CENTER), "center");
    CHECK(settings_placement_name(-1) == 0);
    CHECK_STR(settings_wallpaper_name(WALLPAPER_PICTURE), "picture");
    CHECK_STR(settings_wallpaper_label(WALLPAPER_PICTURE), "Picture");
    CHECK_STR(settings_fit_name(IMAGE_FILL), "fill");
    CHECK_STR(settings_fit_name(IMAGE_TILE), "tile");
    CHECK_STR(settings_fit_label(IMAGE_STRETCH), "Stretch");
    CHECK(settings_fit_name(IMAGE_FIT_COUNT) == 0 && settings_fit_label(-1) == 0);
    uint32_t a, b;
    settings_wallpaper_colors(WALLPAPER_AURORA, &a, &b); /* the wallpaper exs always had */
    CHECK(a == 0xFF17357A && b == 0xFF4B2A86);
    settings_wallpaper_colors(WALLPAPER_SUNSET, &a, &b);
    CHECK(a == 0xFF7C2D52 && b == 0xFFE07B39);
    settings_wallpaper_colors(42, &a, &b);
    CHECK(a == 0xFF17357A && b == 0xFF4B2A86);
    CHECK_EQ(settings_accent_color(ACCENT_BLUE), 0xFF3B82F6u);
    CHECK_EQ(settings_accent_color(ACCENT_GREEN), 0xFF22C55Eu);
    CHECK_EQ(settings_accent_color(-1), 0xFF3B82F6u);
    CHECK_EQ(settings_accent_color(ACCENT_COUNT), 0xFF3B82F6u);
}

TEST(settings_pointer_speed, "LLR-DESK-SET-005") {
    /* speed 5: what exsd always did */
    CHECK_EQ(settings_pointer_delta(0, 5), 0);
    CHECK_EQ(settings_pointer_delta(1, 5), 1);
    CHECK_EQ(settings_pointer_delta(-3, 5), -3);
    CHECK_EQ(settings_pointer_delta(4, 5), 8);
    CHECK_EQ(settings_pointer_delta(10, 5), 20);
    CHECK_EQ(settings_pointer_delta(-11, 5), -33);
    /* slower and faster */
    CHECK_EQ(settings_pointer_delta(1, 1), 1); /* never stops */
    CHECK_EQ(settings_pointer_delta(-1, 1), -1);
    CHECK_EQ(settings_pointer_delta(3, 1), 1);
    CHECK_EQ(settings_pointer_delta(10, 1), 4);
    CHECK_EQ(settings_pointer_delta(2, 10), 4);
    CHECK_EQ(settings_pointer_delta(-12, 10), -72);
    /* out of range: kept within 1..10 */
    CHECK_EQ(settings_pointer_delta(3, 0), settings_pointer_delta(3, 1));
    CHECK_EQ(settings_pointer_delta(3, 99), settings_pointer_delta(3, 10));
}

TEST(settings_clock, "LLR-DESK-SET-006") {
    struct desk_settings s;
    char f[40];
    settings_defaults(&s);
    settings_clock_format(&s, f, sizeof f);
    CHECK_STR(f, "%a %d %b  %H:%M");
    s.clock_seconds = true;
    settings_clock_format(&s, f, sizeof f);
    CHECK_STR(f, "%a %d %b  %H:%M:%S");
    s.clock_24h = false, s.clock_date = false;
    settings_clock_format(&s, f, sizeof f);
    CHECK_STR(f, "%I:%M:%S %p");
    s.clock_seconds = false;
    settings_clock_format(&s, f, sizeof f);
    CHECK_STR(f, "%I:%M %p");
}

TEST(settings_timezones, "LLR-DESK-SET-007") {
    char b[16];
    settings_timezone_name(0, b, sizeof b);
    CHECK_STR(b, "UTC");
    settings_timezone_name(7200, b, sizeof b);
    CHECK_STR(b, "UTC+02:00");
    settings_timezone_name(-34200, b, sizeof b); /* -9:30 */
    CHECK_STR(b, "UTC-09:30");
    settings_timezone_name(50400 + 59, b, sizeof b); /* seconds dropped */
    CHECK_STR(b, "UTC+14:00");
    settings_timezone_name(30, b, sizeof b);
    CHECK_STR(b, "UTC");
    /* what libc reads back */
    long off;
    settings_timezone_name(-19800, b, sizeof b);
    CHECK_EQ(exs___timezone_parse(b, &off), 0);
    CHECK_EQ(off, -19800);
}
