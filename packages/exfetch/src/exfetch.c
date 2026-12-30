// exfetch [-n] [-m]: the exs logo beside facts about the running system
//
//   -n  no logo, only the facts
//   -m  no colours (also when stdout is not a terminal, or NO_COLOR is set)
//
// Everything comes from what exs already offers programs: uname, sysinfo,
// the process list, CPUID, the package database in $PKG_ROOT (or /usr)
// /lib/pkg/installed and the desktop's settings files.
#include <dirent.h>
#include <exs.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysinfo.h>
#include <sys/utsname.h>
#include <unistd.h>

#define MAX_FIELDS 20
#define VALUE_MAX 128

static bool colour = true;
static const char *accent = "34"; // SGR colour of the logo and the labels

// --- what is printed -------------------------------------------------------------

struct field {
    const char *label; // 0 for a line printed as it is (the title, rules)
    char value[VALUE_MAX];
};
static struct field fields[MAX_FIELDS];
static int nfields;

__attribute__((format(printf, 2, 3))) static void add(const char *label, const char *fmt, ...) {
    if (nfields == MAX_FIELDS) return;
    struct field *f = &fields[nfields++];
    f->label = label;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(f->value, sizeof(f->value), fmt, ap);
    va_end(ap);
}

// The logo: a screen showing "exs". Rows 1 to 3 hold the letters, which are
// drawn in white between the accent-coloured frame.
static const char *const logo[] = {
    "  .--------------------.",
    "  |    ___ __ __ ___   |",
    "  |   / -_)\\ \\ /(_-<   |",
    "  |   \\___|/_\\_\\/__/   |",
    "  |                    |",
    "  '--------.  .--------'",
    "       .---'  '---.     ",
    "       '----------'     ",
};
#define LOGO_ROWS (int)(sizeof(logo) / sizeof(logo[0]))
#define LOGO_WIDTH 24

static void sgr(const char *code) {
    if (colour) printf("\033[%sm", code);
}

static void print_logo_row(int row) {
    const char *s = logo[row];
    if (row >= 1 && row <= 3) {
        sgr(accent);
        printf("%.3s", s);
        sgr("1;37");
        printf("%.20s", s + 3);
        sgr("0");
        sgr(accent);
        printf("%s", s + 23);
    } else {
        sgr(accent);
        printf("%s", s);
    }
    sgr("0");
}

static void print_field(const struct field *f) {
    if (!f->label) {
        printf("%s", f->value);
        return;
    }
    sgr("1");
    sgr(accent);
    printf("%s", f->label);
    sgr("0");
    printf(": %s", f->value);
}

// A row of the eight colours, as the last line beside the logo.
static void print_palette(void) {
    for (int c = 0; c < 8; c++) printf("\033[4%dm   ", c);
    printf("\033[0m");
}

// --- facts ---------------------------------------------------------------------

#if defined(__aarch64__)
// ARM has no brand string: name the core from /proc/cpuinfo's model name.
static void cpu_name(char *out, size_t size) {
    snprintf(out, size, "ARM");
    FILE *f = fopen("/proc/cpuinfo", "r");
    if (!f) return;
    char line[160];
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "model name", 10)) continue;
        char *v = strchr(line, ':');
        if (!v) break;
        v++;
        while (*v == ' ' || *v == '\t') v++;
        v[strcspn(v, "\n")] = 0;
        snprintf(out, size, "%s", v);
        break;
    }
    fclose(f);
}
#else
static void cpuid(uint32_t leaf, uint32_t r[4]) {
    __asm__ volatile("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(leaf), "c"(0));
}

// The CPU's brand string with runs of spaces squeezed, or its vendor.
static void cpu_name(char *out, size_t size) {
    uint32_t r[4], brand[13] = {0};
    cpuid(0x80000000, r);
    if (r[0] >= 0x80000004)
        for (int i = 0; i < 3; i++) cpuid(0x80000002 + i, brand + 4 * i);
    const char *s = (const char *)brand;
    size_t n = 0;
    for (; *s && n + 1 < size; s++)
        if (*s != ' ' || (n && out[n - 1] != ' ')) out[n++] = *s;
    while (n && out[n - 1] == ' ') n--;
    out[n] = 0;
    if (!n) {
        char vendor[13] = {0};
        cpuid(0, r);
        memcpy(vendor, &r[1], 4), memcpy(vendor + 4, &r[3], 4), memcpy(vendor + 8, &r[2], 4);
        snprintf(out, size, "%s", vendor);
    }
}
#endif

// What exs runs on: a hypervisor named by CPUID, or the machine itself.
static const char *machine(const char *cpu) {
    static const struct {
        const char *id, *name;
    } known[] = {
        {"KVMKVMKVM", "QEMU/KVM"},         {"TCGTCGTCGTCG", "QEMU"},        {"Microsoft Hv", "Hyper-V"},
        {"VMwareVMware", "VMware"},       {"VBoxVBoxVBox", "VirtualBox"}, {" lrpepyh  vr", "Parallels"},
        {"bhyve bhyve ", "bhyve"},         {"XenVMMXenVMM", "Xen"},
    };
#if defined(__aarch64__)
    (void)known;
    FILE *f = fopen("/proc/cpuinfo", "r");
    if (f) {
        char line[160];
        int qemu = 0;
        while (fgets(line, sizeof(line), f))
            if (!strncmp(line, "Hardware", 8) && strstr(line, "QEMU")) qemu = 1;
        fclose(f);
        if (qemu) return "QEMU";
    }
#else
    uint32_t r[4];
    cpuid(1, r);
    if (r[2] & (1u << 31)) {
        static char id[13];
        cpuid(0x40000000, r);
        memcpy(id, &r[1], 4), memcpy(id + 4, &r[2], 4), memcpy(id + 8, &r[3], 4);
        id[12] = 0;
        for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); i++)
            if (!strcmp(id, known[i].id)) return known[i].name;
        return id[0] ? id : "a virtual machine";
    }
#endif
    // QEMU without KVM may not say it is a hypervisor, but names its CPUs
    if (strstr(cpu, "QEMU")) return "QEMU";
    return "bare metal";
}

static void format_uptime(long secs, char *out, size_t size) {
    long d = secs / 86400, h = secs / 3600 % 24, m = secs / 60 % 60;
    size_t n = 0;
    if (d) n += snprintf(out + n, size - n, "%ld day%s, ", d, d == 1 ? "" : "s");
    if (d || h) n += snprintf(out + n, size - n, "%ld hour%s, ", h, h == 1 ? "" : "s");
    if (d || h || m) snprintf(out + n, size - n, "%ld min%s", m, m == 1 ? "" : "s");
    else snprintf(out, size, "%ld s", secs);
}

static int count_dir(const char *path) {
    DIR *d = opendir(path);
    if (!d) return -1;
    int n = 0;
    for (struct dirent *e; (e = readdir(d));)
        if (e->d_name[0] != '.' && !strstr(e->d_name, ".tmp")) n++;
    closedir(d);
    return n;
}

static struct exs_procinfo procs[256];
static int nprocs;

static const struct exs_procinfo *find_proc(int pid) {
    for (int i = 0; i < nprocs; i++)
        if (procs[i].pid == pid) return &procs[i];
    return 0;
}

static bool running(const char *name) {
    for (int i = 0; i < nprocs; i++)
        if (!procs[i].state && !strcmp(procs[i].name, name)) return true;
    return false;
}

static bool is_shell(const char *name) {
    return !strcmp(name, "sh") || !strcmp(name, "exfetch") || !strcmp(name, "env") || !strcmp(name, "xargs");
}

// The shell is exfetch's parent; the terminal is the first ancestor above it
// that is not a shell.
static void shell_and_terminal(char *shell, char *term, size_t size) {
    const struct exs_procinfo *p = find_proc(getppid());
    snprintf(shell, size, "%s", p ? p->name : "unknown");
    for (int hops = 0; p && hops < 32; hops++, p = find_proc(p->ppid)) {
        if (is_shell(p->name)) continue;
        if (!strcmp(p->name, "terminal")) snprintf(term, size, "exs Terminal");
        else if (!strcmp(p->name, "init")) snprintf(term, size, "console (%s)", getenv("TERM") ? getenv("TERM") : "vt100");
        else snprintf(term, size, "%s", p->name);
        return;
    }
    snprintf(term, size, "%s", getenv("TERM") ? getenv("TERM") : "unknown");
}

// The desktop's look, from the system's settings and then the user's, the
// way exsd reads them. Returns false if there are no settings at all.
static bool desktop_theme(char *wallpaper, char *acc, size_t size, bool safe) {
    const char *files[] = {"/etc/desktop/settings", safe ? 0 : "/usr/etc/desktop/settings"};
    bool found = false;
    for (int i = 0; i < 2; i++) {
        FILE *f = files[i] ? fopen(files[i], "r") : 0;
        if (!f) continue;
        found = true;
        char line[256], key[64], val[64];
        while (fgets(line, sizeof(line), f))
            if (line[0] != '#' && sscanf(line, " %63[a-z_] = %63s", key, val) == 2) {
                if (!strcmp(key, "wallpaper")) snprintf(wallpaper, size, "%s", val);
                else if (!strcmp(key, "accent")) snprintf(acc, size, "%s", val);
            }
        fclose(f);
    }
    return found;
}

// The terminal colour closest to each of the desktop's accent colours.
static const char *accent_sgr(const char *name) {
    static const char *const map[][2] = {{"blue", "94"}, {"violet", "95"}, {"green", "92"},
                                         {"orange", "93"}, {"red", "91"},   {"pink", "95"}};
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++)
        if (!strcmp(name, map[i][0])) return map[i][1];
    return "94";
}

static void gather(void) {
    bool safe = getenv("EXS_SAFE") != 0;
    nprocs = exs_proclist(procs, 256);
    if (nprocs < 0) nprocs = 0;

    // the accent colours the title too, so the settings are read first
    bool desktop = running("exsd");
    char wallpaper[32] = "", acc[32] = "";
    bool themed = desktop_theme(wallpaper, acc, sizeof(wallpaper), safe);
    if (acc[0]) accent = accent_sgr(acc);

    char host[256] = "exs";
    gethostname(host, sizeof(host));
    const char *user = getenv("USER") ? getenv("USER") : getuid() == 0 ? "root" : "user";
    if (colour) add(0, "\033[1;%sm%s\033[0m@\033[1;%sm%s\033[0m", accent, user, accent, host);
    else add(0, "%s@%s", user, host);
    char rule[VALUE_MAX];
    size_t len = strlen(user) + 1 + strlen(host);
    if (len > sizeof(rule) - 1) len = sizeof(rule) - 1;
    memset(rule, '-', len);
    rule[len] = 0;
    add(0, "%s", rule);

    struct utsname u;
    if (uname(&u) == 0) {
        add("OS", "%s %s %s%s", u.sysname, u.release, u.machine, safe ? " (safe mode)" : "");
        add("Kernel", "%s %s %s", u.sysname, u.release, u.version);
    }
    char cpu[64];
    cpu_name(cpu, sizeof(cpu));
    add("Host", "%s", machine(cpu));

    struct sysinfo si;
    bool have_si = sysinfo(&si) == 0;
    if (have_si) {
        char up[64];
        format_uptime(si.uptime, up, sizeof(up));
        add("Uptime", "%s", up);
    }

    const char *root = getenv("PKG_ROOT") ? getenv("PKG_ROOT") : "/usr";
    char db[512];
    snprintf(db, sizeof(db), "%s/lib/pkg/installed", root);
    int pkgs = count_dir(db), bins = count_dir("/bin");
    add("Packages", "%d (pkg), %d (/bin)", pkgs < 0 ? 0 : pkgs, bins < 0 ? 0 : bins);

    char shell[48], term[48];
    shell_and_terminal(shell, term, sizeof(shell));
    add("Shell", "%s", shell);

    add("WM", "%s", desktop ? "exsd" : "none (text console)");
    if (themed) add("Theme", "%s wallpaper, %s accent", wallpaper[0] ? wallpaper : "default", acc[0] ? acc : "blue");
    add("Terminal", "%s", term);

    add("CPU", "%s (1)", cpu);
    uint64_t idle, total;
    if (exs_cpustat(&idle, &total) == 0 && total)
        add("CPU use", "%lu%% since boot", (unsigned long)((total - idle) * 100 / total));
    if (have_si) {
        unsigned long tot = si.totalram >> 20, used = (si.totalram - si.freeram) >> 20;
        add("Memory", "%lu MiB / %lu MiB (%lu%%)", used, tot, tot ? used * 100 / tot : 0);
    }
    add("Processes", "%d", nprocs);
}

int main(int argc, char **argv) {
    bool show_logo = true;
    int opt;
    while ((opt = getopt(argc, argv, "nmh")) != -1) {
        if (opt == 'n') show_logo = false;
        else if (opt == 'm') colour = false;
        else {
            fprintf(opt == 'h' ? stdout : stderr, "usage: exfetch [-n] [-m]\n  -n  no logo\n  -m  no colours\n");
            return opt == 'h' ? 0 : 2;
        }
    }
    if (!isatty(1) || getenv("NO_COLOR")) colour = false;

    gather();

    int rows = nfields + (colour ? 2 : 0); // a blank line and the colour row
    if (show_logo && rows < LOGO_ROWS) rows = LOGO_ROWS;
    for (int i = 0; i < rows; i++) {
        if (show_logo) {
            if (i < LOGO_ROWS) print_logo_row(i);
            else if (i < nfields) printf("%*s", LOGO_WIDTH, "");
            if (i < nfields || (colour && i == nfields + 1)) printf("   ");
        }
        if (i < nfields) print_field(&fields[i]);
        else if (colour && i == nfields + 1) print_palette();
        // nothing after the facts: trailing spaces would only wrap narrow screens
        printf("\n");
    }
    return 0;
}
