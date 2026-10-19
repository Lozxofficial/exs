// Paint: draw with a brush, lines, rectangles and ellipses, fill areas and
// erase, in a choice of colours and sizes, with undo. Pictures are saved and
// opened as PPM files (P6). Ctrl+N new, Ctrl+O open, Ctrl+S save, Ctrl+Z undo.
//
// Usage: paint [file.ppm]
#include <exsui.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define UNDO_MAX 8

enum tool { BRUSH, LINE, RECT, ELLIPSE, FILL, ERASER, NTOOLS };
static const char *tool_names[] = {"Brush", "Line", "Rectangle", "Ellipse", "Fill", "Eraser"};
static const uint32_t palette[] = {0x1F2430, 0x6B7280, 0xFFFFFF, 0xEF4444, 0xF97316, 0xF59E0B,
                                   0x84CC16, 0x10B981, 0x06B6D4, 0x3B82F6, 0x8B5CF6, 0xEC4899};
#define NCOLORS 12
static const int sizes[] = {2, 5, 10, 20};

static ui_window *win;
static ui_widget *canvas, *swatches, *status, *tool_buttons[NTOOLS], *size_buttons[4];
static uint32_t *img;
static int iw = 640, ih = 420;
static uint32_t *undo[UNDO_MAX];
static int nundo;
static enum tool tool;
static uint32_t color = 0x1F2430;
static int size_i = 1;
static char path[512];
static bool modified;

// drawing in progress
static bool down;
static int sx, sy, lx, ly, cx, cy; // start, last and current points (image coordinates)

static void set_status(const char *fmt, const char *arg) {
    char buf[600];
    snprintf(buf, sizeof(buf), fmt, arg);
    ui_label_set_text(status, buf);
}

static void update_title(void) {
    char t[600];
    const char *base = path[0] ? strrchr(path, '/') ? strrchr(path, '/') + 1 : path : "Untitled";
    snprintf(t, sizeof(t), "%s%s - Paint", modified ? "*" : "", base);
    ui_window_set_title(win, t);
}

// --- the picture ----------------------------------------------------------------------------

static void new_image(int w, int h) {
    free(img);
    iw = w, ih = h;
    img = malloc((size_t)w * h * 4);
    for (int i = 0; i < w * h; i++) img[i] = 0xFFFFFFFF;
    while (nundo) free(undo[--nundo]);
}

static void push_undo(void) {
    uint32_t *copy = malloc((size_t)iw * ih * 4);
    if (!copy) return;
    memcpy(copy, img, (size_t)iw * ih * 4);
    if (nundo == UNDO_MAX) {
        free(undo[0]);
        memmove(undo, undo + 1, (UNDO_MAX - 1) * sizeof(undo[0]));
        nundo--;
    }
    undo[nundo++] = copy;
}

static void do_undo(void) {
    if (!nundo) return;
    free(img);
    img = undo[--nundo];
    modified = true;
    update_title();
    ui_widget_redraw(canvas);
}

static void dot(struct gfx *g, int x, int y, int r, uint32_t c) {
    if (r <= 1) gfx_fill(g, x, y, 1, 1, c);
    else gfx_circle_fill(g, x, y, r / 2, c);
}

// A thick line: dots along it.
static void stroke(struct gfx *g, int x0, int y0, int x1, int y1, int r, uint32_t c) {
    int dx = abs(x1 - x0), dy = abs(y1 - y0), n = dx > dy ? dx : dy;
    if (n == 0) {
        dot(g, x0, y0, r, c);
        return;
    }
    for (int i = 0; i <= n; i++) dot(g, x0 + (x1 - x0) * i / n, y0 + (y1 - y0) * i / n, r, c);
}

static void shape(struct gfx *g, enum tool t, int x0, int y0, int x1, int y1, int r, uint32_t c) {
    if (t == LINE) {
        stroke(g, x0, y0, x1, y1, r, c);
    } else if (t == RECT) {
        stroke(g, x0, y0, x1, y0, r, c);
        stroke(g, x1, y0, x1, y1, r, c);
        stroke(g, x1, y1, x0, y1, r, c);
        stroke(g, x0, y1, x0, y0, r, c);
    } else if (t == ELLIPSE) {
        int ex = (x0 + x1) / 2, ey = (y0 + y1) / 2, ax = abs(x1 - x0) / 2, ay = abs(y1 - y0) / 2;
        int px = ex + ax, py = ey;
        int steps = 4 * (ax + ay) + 8;
        for (int i = 1; i <= steps; i++) {
            double t = 2 * M_PI * i / steps;
            int nx = ex + (int)floor(ax * cos(t) + 0.5), ny = ey + (int)floor(ay * sin(t) + 0.5);
            stroke(g, px, py, nx, ny, r, c);
            px = nx, py = ny;
        }
    }
}

// Scanline flood fill of the area of (x, y)'s colour.
static void flood(int x, int y, uint32_t c) {
    uint32_t from = img[y * iw + x];
    if (from == c) return;
    int cap = iw * ih / 2 + 16, n = 0;
    int *stack = malloc(cap * sizeof(int) * 2);
    if (!stack) return;
    stack[n++] = x, stack[n++] = y;
    while (n) {
        y = stack[--n], x = stack[--n];
        uint32_t *row = &img[y * iw];
        if (row[x] != from) continue;
        int l = x, r = x;
        while (l > 0 && row[l - 1] == from) l--;
        while (r < iw - 1 && row[r + 1] == from) r++;
        for (int i = l; i <= r; i++) row[i] = c;
        for (int dy = -1; dy <= 1; dy += 2) {
            int ny = y + dy;
            if (ny < 0 || ny >= ih) continue;
            uint32_t *nr = &img[ny * iw];
            for (int i = l; i <= r; i++)
                if (nr[i] == from && (i == l || nr[i - 1] != from) && n + 2 <= cap * 2) stack[n++] = i, stack[n++] = ny;
        }
    }
    free(stack);
}

// --- files ------------------------------------------------------------------------------------

static bool save_ppm(const char *p) {
    FILE *f = fopen(p, "w");
    if (!f) return false;
    fprintf(f, "P6\n%d %d\n255\n", iw, ih);
    uint8_t *row = malloc(iw * 3);
    bool ok = row != 0;
    for (int y = 0; ok && y < ih; y++) {
        for (int x = 0; x < iw; x++) {
            uint32_t c = img[y * iw + x];
            row[3 * x] = c >> 16, row[3 * x + 1] = c >> 8, row[3 * x + 2] = c;
        }
        ok = fwrite(row, 1, iw * 3, f) == (size_t)iw * 3;
    }
    free(row);
    return fclose(f) == 0 && ok;
}

static int ppm_number(FILE *f) {
    int c, v = 0;
    while ((c = fgetc(f)) != EOF) {
        if (c == '#')
            while ((c = fgetc(f)) != EOF && c != '\n') {
            }
        else if (c >= '0' && c <= '9') break;
        else if (c != ' ' && c != '\t' && c != '\n' && c != '\r') return -1;
    }
    if (c == EOF) return -1;
    while (c >= '0' && c <= '9') {
        v = v * 10 + c - '0';
        if (v > 100000) return -1;
        c = fgetc(f);
    }
    return v; // the one whitespace character after it is used up
}

static const char *open_ppm(const char *p) {
    FILE *f = fopen(p, "r");
    if (!f) return "can't open it";
    char magic[3] = {0};
    const char *err = 0;
    int w, h, max;
    if (fread(magic, 1, 2, f) != 2 || strcmp(magic, "P6")) err = "not a PPM (P6) picture";
    else if ((w = ppm_number(f)) <= 0 || (h = ppm_number(f)) <= 0 || (max = ppm_number(f)) != 255) err = "unsupported PPM";
    else if (w > 4096 || h > 4096) err = "too large";
    if (err) {
        fclose(f);
        return err;
    }
    uint8_t *data = malloc((size_t)w * h * 3);
    if (!data || fread(data, 1, (size_t)w * h * 3, f) != (size_t)w * h * 3) err = "the file is cut short";
    fclose(f);
    if (!err) {
        new_image(w, h);
        for (int i = 0; i < w * h; i++) img[i] = HEX(data[3 * i] << 16 | data[3 * i + 1] << 8 | data[3 * i + 2]);
    }
    free(data);
    return err;
}

static void save_answer(const char *text, void *data) {
    if (!text || !text[0]) return;
    if (!save_ppm(text)) {
        ui_message(win, "Save", "The picture could not be saved there.");
        return;
    }
    snprintf(path, sizeof(path), "%s", text);
    modified = false;
    update_title();
    set_status("Saved %s", path);
    printf("paint: saved %s\n", path);
    fflush(stdout);
}

// The file name to offer: the picture's own, or picture.ppm in the home folder.
static const char *suggested(void) {
    static char buf[512];
    if (path[0]) return path;
    const char *home = getenv("HOME");
    if (!home || !home[0]) home = "/";
    snprintf(buf, sizeof(buf), "%s%spicture.ppm", home, home[strlen(home) - 1] == '/' ? "" : "/");
    return buf;
}

static void save(bool ask) {
    if (!ask && path[0]) save_answer(path, 0);
    else ui_prompt(win, "Save picture", "File name (.ppm)", suggested(), save_answer, 0);
}

static void open_answer(const char *text, void *data) {
    if (!text || !text[0]) return;
    const char *err = open_ppm(text);
    if (err) {
        char msg[300];
        snprintf(msg, sizeof(msg), "Can't open %s: %s.", text, err);
        ui_message(win, "Open", msg);
        return;
    }
    snprintf(path, sizeof(path), "%s", text);
    modified = false;
    update_title();
    ui_widget_redraw(canvas);
    set_status("Opened %s", path);
}

// --- the canvas --------------------------------------------------------------------------------

static int ox, oy; // where the picture is drawn in the canvas

static void draw(ui_widget *w, struct gfx *g, int width, int height, void *data) {
    gfx_clear(g, HEX(0xE5E7EB));
    ox = iw < width ? (width - iw) / 2 : 0;
    oy = ih < height ? (height - ih) / 2 : 0;
    gfx_shadow(g, ox, oy, iw, ih, 4, 6, 40);
    gfx_blit(g, ox, oy, img, iw, ih, iw, false);
    if (down && (tool == LINE || tool == RECT || tool == ELLIPSE)) { // the shape being dragged out
        struct gfx_rect old = gfx_push_clip(g, ox, oy, iw, ih);
        shape(g, tool, ox + sx, oy + sy, ox + cx, oy + cy, sizes[size_i], HEX(color));
        gfx_set_clip(g, old);
    }
}

static void paint_to(int x, int y) {
    struct gfx ig;
    gfx_init(&ig, img, iw, ih, iw);
    uint32_t c = tool == ERASER ? HEX(0xFFFFFF) : HEX(color);
    stroke(&ig, lx, ly, x, y, tool == ERASER ? sizes[size_i] * 2 : sizes[size_i], c);
    lx = x, ly = y;
}

static void touched(void) {
    if (!modified) {
        modified = true;
        update_title();
    }
}

static bool event(ui_widget *w, const ui_event *e, void *data) {
    int x = e->x - ox, y = e->y - oy;
    switch (e->type) {
    case UI_EVENT_MOUSE_DOWN:
        if (e->button != 1 || x < 0 || y < 0 || x >= iw || y >= ih) return true;
        ui_widget_focus(w);
        push_undo();
        touched();
        if (tool == FILL) {
            flood(x, y, HEX(color));
            ui_widget_redraw(w);
            return true;
        }
        down = true;
        sx = lx = cx = x, sy = ly = cy = y;
        if (tool == BRUSH || tool == ERASER) paint_to(x, y);
        ui_widget_redraw(w);
        return true;
    case UI_EVENT_MOUSE_MOVE:
        if (!down) return false;
        cx = x, cy = y;
        if (tool == BRUSH || tool == ERASER) paint_to(x, y);
        ui_widget_redraw(w);
        return true;
    case UI_EVENT_MOUSE_UP:
        if (!down || e->button != 1) return false;
        down = false;
        cx = x, cy = y;
        if (tool == LINE || tool == RECT || tool == ELLIPSE) {
            struct gfx ig;
            gfx_init(&ig, img, iw, ih, iw);
            shape(&ig, tool, sx, sy, cx, cy, sizes[size_i], HEX(color));
        }
        printf("paint: drew with the %s\n", tool_names[tool]);
        fflush(stdout);
        ui_widget_redraw(w);
        return true;
    }
    return false;
}

// --- tools and colours ---------------------------------------------------------------------------

static void pick_tool(ui_widget *w, void *data) {
    tool = (enum tool)(long)data;
    for (int i = 0; i < NTOOLS; i++) ui_button_set_primary(tool_buttons[i], i == (int)tool);
}

static void pick_size(ui_widget *w, void *data) {
    size_i = (int)(long)data;
    for (int i = 0; i < 4; i++) ui_button_set_primary(size_buttons[i], i == size_i);
}

static void draw_swatches(ui_widget *w, struct gfx *g, int width, int height, void *data) {
    int s = height - 4;
    for (int i = 0; i < NCOLORS; i++) {
        int x = 2 + i * (s + 6);
        if (palette[i] == color) gfx_round_fill(g, x - 2, 0, s + 4, s + 4, 7, UI_COLOR_ACCENT);
        gfx_round_fill(g, x, 2, s, s, 5, HEX(palette[i]));
        if (palette[i] == 0xFFFFFF) gfx_round_outline(g, x, 2, s, s, 5, UI_COLOR_BORDER);
    }
}

static bool swatch_event(ui_widget *w, const ui_event *e, void *data) {
    if (e->type != UI_EVENT_MOUSE_DOWN) return false;
    int s = ui_widget_height(w) - 4, i = (e->x - 2) / (s + 6);
    if (i >= 0 && i < NCOLORS) {
        color = palette[i];
        if (tool == ERASER) pick_tool(0, (void *)BRUSH);
        ui_widget_redraw(w);
    }
    return true;
}

static void new_clicked(ui_widget *w, void *data) {
    push_undo();
    for (int i = 0; i < iw * ih; i++) img[i] = 0xFFFFFFFF;
    touched();
    ui_widget_redraw(canvas);
}
static void open_clicked(ui_widget *w, void *data) {
    ui_prompt(win, "Open picture", "File name (.ppm)", suggested(), open_answer, 0);
}
static void save_clicked(ui_widget *w, void *data) { save(true); }
static void undo_clicked(ui_widget *w, void *data) { do_undo(); }

static bool keys(ui_window *w, const ui_event *e, void *data) {
    if (!(e->mods & UI_MOD_CTRL)) return false;
    char k = e->ch >= 1 && e->ch <= 26 ? (char)('a' + e->ch - 1) : (char)e->ch;
    switch (k) {
    case 's': save(false); return true;
    case 'o': open_clicked(0, 0); return true;
    case 'n': new_clicked(0, 0); return true;
    case 'z': do_undo(); return true;
    }
    return false;
}

static ui_widget *button(ui_widget *box, const char *text, ui_widget_fn fn, long arg) {
    ui_widget *b = ui_button(text, fn, (void *)arg);
    ui_box_add(box, b, false);
    return b;
}

int main(int argc, char **argv) {
    if (ui_init() < 0) return 1;
    new_image(iw, ih);
    win = ui_window_new("Paint", 820, 600, UI_RESIZABLE);
    ui_widget *root = ui_vbox(8, 12);

    ui_widget *bar = ui_hbox(6, 0);
    button(bar, "New", new_clicked, 0);
    button(bar, "Open", open_clicked, 0);
    button(bar, "Save", save_clicked, 0);
    button(bar, "Undo", undo_clicked, 0);
    ui_box_add(bar, ui_spacer(), true);
    for (int i = 0; i < 4; i++) {
        char t[8];
        snprintf(t, sizeof(t), "%d", sizes[i]);
        size_buttons[i] = button(bar, t, pick_size, i);
    }
    ui_box_add(root, bar, false);

    ui_widget *tools = ui_hbox(6, 0);
    for (int i = 0; i < NTOOLS; i++) tool_buttons[i] = button(tools, tool_names[i], pick_tool, i);
    ui_box_add(root, tools, false);

    swatches = ui_canvas(draw_swatches, swatch_event, 0);
    ui_widget_set_min_size(swatches, NCOLORS * 30, 28);
    ui_box_add(root, swatches, false);

    canvas = ui_canvas(draw, event, 0);
    ui_canvas_set_focusable(canvas, true);
    ui_box_add(root, canvas, true);
    status = ui_label("Draw with the mouse. Ctrl+S saves, Ctrl+Z undoes.");
    ui_label_set_color(status, UI_COLOR_TEXT_SECONDARY);
    ui_box_add(root, status, false);

    pick_tool(0, (void *)BRUSH);
    pick_size(0, (void *)1);
    ui_window_set_content(win, root);
    ui_window_on_key(win, keys, 0);
    if (argc > 1) open_answer(argv[1], 0);
    update_title();
    ui_window_show(win);
    printf("paint: ready\n");
    fflush(stdout);
    ui_run();
    return 0;
}
