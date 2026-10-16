// System Monitor: CPU and memory graphs and the process list, refreshed
// every second. "End process" sends SIGTERM to the selected process.
#include <exs.h>
#include <exsui.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysinfo.h>
#include <unistd.h>

#define HISTORY 60
#define MAXPROC 256

static ui_window *win;
static ui_widget *graph, *list, *summary, *end_button;
static double cpu_hist[HISTORY], mem_hist[HISTORY];
static int nhist;
static uint64_t last_idle, last_total;
static double cpu_now, mem_used_mib, mem_total_mib;

struct prev {
    int pid;
    uint64_t ticks;
};
static struct prev prev[MAXPROC];
static int nprev;
static int pids[MAXPROC];
static int npids;

static void push(double *h, double v) {
    if (nhist == HISTORY) memmove(h, h + 1, (HISTORY - 1) * sizeof(double));
    h[nhist < HISTORY ? nhist : HISTORY - 1] = v;
}

static uint64_t prev_ticks(int pid) {
    for (int i = 0; i < nprev; i++)
        if (prev[i].pid == pid) return prev[i].ticks;
    return (uint64_t)-1;
}

static void sample(void) {
    uint64_t idle, total;
    exs_cpustat(&idle, &total);
    uint64_t dt = total - last_total;
    cpu_now = last_total && dt ? 1.0 - (double)(idle - last_idle) / dt : 0;
    if (cpu_now < 0) cpu_now = 0;

    struct sysinfo si;
    sysinfo(&si);
    mem_total_mib = si.totalram / 1048576.0;
    mem_used_mib = (si.totalram - si.freeram) / 1048576.0;

    push(cpu_hist, cpu_now);
    push(mem_hist, mem_total_mib ? mem_used_mib / mem_total_mib : 0);
    if (nhist < HISTORY) nhist++;

    static struct exs_procinfo p[MAXPROC];
    int n = exs_proclist(p, MAXPROC);
    if (n < 0) n = 0;
    int sel = ui_list_selected(list), sel_pid = sel >= 0 && sel < npids ? pids[sel] : -1;
    ui_list_clear(list);
    npids = 0;
    int new_sel = -1;
    for (int i = 0; i < n; i++) {
        if (p[i].state) continue; // zombies
        uint64_t before = prev_ticks(p[i].pid);
        double pct = before != (uint64_t)-1 && dt ? 100.0 * (p[i].cpu_ticks - before) / dt : 0;
        char detail[96];
        snprintf(detail, sizeof(detail), "pid %d   %4.0f%%   %6.1f MiB", p[i].pid, pct, p[i].mem_kib / 1024.0);
        int k = ui_list_add(list, p[i].name, detail);
        ui_list_set_icon(list, k, (unsigned char)(p[i].name[0] >= 'a' ? p[i].name[0] - 32 : p[i].name[0]),
                         pct > 50 ? HEX(0xEF4444) : HEX(0x10B981));
        if (p[i].pid == sel_pid) new_sel = k;
        pids[npids++] = p[i].pid;
    }
    if (new_sel >= 0) ui_list_set_selected(list, new_sel);
    ui_widget_set_enabled(end_button, new_sel >= 0);
    nprev = 0;
    for (int i = 0; i < n && nprev < MAXPROC; i++) prev[nprev++] = (struct prev){p[i].pid, p[i].cpu_ticks};
    last_idle = idle;
    last_total = total;

    char buf[160];
    long up = total / 100;
    snprintf(buf, sizeof(buf), "%d processes   CPU %.0f%%   Memory %.0f of %.0f MiB   Up %ldh %02ldm %02lds", npids,
             cpu_now * 100, mem_used_mib, mem_total_mib, up / 3600, up / 60 % 60, up % 60);
    ui_label_set_text(summary, buf);
    ui_widget_redraw(graph);
}

static void tick(void *data) { sample(); }

static void draw_chart(struct gfx *g, int x, int y, int w, int h, const double *hist, uint32_t color, const char *title,
                       const char *value) {
    gfx_round_fill(g, x, y, w, h, 8, UI_COLOR_SURFACE);
    gfx_round_outline(g, x, y, w, h, 8, UI_COLOR_BORDER);
    gfx_text(g, x + 12, y + 22, ui_font(UI_TEXT_BOLD), title, UI_COLOR_TEXT);
    int vw = gfx_text_width(ui_font(UI_TEXT_BOLD), value);
    gfx_text(g, x + w - vw - 12, y + 22, ui_font(UI_TEXT_BOLD), value, color);
    int gx = x + 12, gy = y + 34, gw = w - 24, gh = h - 46;
    for (int k = 1; k < 4; k++) gfx_hline(g, gx, gy + gh * k / 4, gw, HEX(0xEEF0F3));
    if (nhist < 2) return;
    // filled area under the line, one column at a time
    double step = (double)gw / (HISTORY - 1);
    int first = HISTORY - nhist;
    for (int px = 0; px < gw; px++) {
        double pos = px / step;
        if (pos < first) continue;
        int i = (int)pos - first;
        double f = pos - (int)pos, a = hist[i], b = i + 1 < nhist ? hist[i + 1] : a;
        double v = a + (b - a) * f;
        int top = gy + gh - (int)(v * gh + 0.5);
        gfx_fill(g, gx + px, top, 1, gy + gh - top, (color & 0xFFFFFF) | 0x30000000);
        gfx_fill(g, gx + px, top, 1, 2, color);
    }
}

static void draw(ui_widget *w, struct gfx *g, int width, int height, void *data) {
    char v1[32], v2[48];
    snprintf(v1, sizeof(v1), "%.0f%%", cpu_now * 100);
    snprintf(v2, sizeof(v2), "%.0f / %.0f MiB", mem_used_mib, mem_total_mib);
    int half = (width - 12) / 2;
    draw_chart(g, 0, 0, half, height, cpu_hist, HEX(0x3B82F6), "CPU", v1);
    draw_chart(g, half + 12, 0, width - half - 12, height, mem_hist, HEX(0x8B5CF6), "Memory", v2);
}

static int ending_pid;
static void end_answer(bool yes, void *data) {
    if (!yes) return;
    if (kill(ending_pid, SIGTERM) < 0) ui_message(win, "System Monitor", "That process can't be ended.");
    sample();
}

static void end_clicked(ui_widget *w, void *data) {
    int sel = ui_list_selected(list);
    if (sel < 0 || sel >= npids) return;
    ending_pid = pids[sel];
    char q[160];
    snprintf(q, sizeof(q), "End \"%s\" (pid %d)? Unsaved work in it will be lost.", ui_list_text(list, sel), ending_pid);
    ui_confirm(win, "End process", q, "End process", end_answer, 0);
}

static void selected(ui_widget *w, void *data) { ui_widget_set_enabled(end_button, ui_list_selected(list) >= 0); }

int main(void) {
    if (ui_init() < 0) return 1;
    win = ui_window_new("System Monitor", 640, 520, UI_RESIZABLE);
    ui_widget *root = ui_vbox(12, 14);

    graph = ui_canvas(draw, 0, 0);
    ui_widget_set_min_size(graph, 300, 150);
    ui_box_add(root, graph, false);

    list = ui_list();
    ui_list_on_select(list, selected, 0);
    ui_box_add(root, list, true);

    ui_widget *foot = ui_hbox(8, 0);
    summary = ui_label("");
    ui_label_set_color(summary, UI_COLOR_TEXT_SECONDARY);
    ui_label_set_style(summary, UI_TEXT_SMALL);
    ui_box_add(foot, summary, true);
    end_button = ui_button("End process", end_clicked, 0);
    ui_box_add(foot, end_button, false);
    ui_box_add(root, foot, false);

    ui_window_set_content(win, root);
    sample();
    ui_window_show(win);
    ui_timer_add(1000, true, tick, 0);
    ui_run();
    return 0;
}
