// shutdown [-h|-P|-H|-r] [-f] [TIME] [MESSAGE...]   turn off (default), halt or restart
// shutdown -c                                       cancel a scheduled shutdown
// shutdown -k [TIME] [MESSAGE...]                   only print the warning
//
// TIME is "now", "+MINUTES" or "HH:MM" (the next time the clock shows it);
// without one it is +1, as on Linux. A later shutdown waits in the
// background; its process id is kept in /tmp/shutdown.pid for -c.
#include "power.h"
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>

#define PIDFILE "/tmp/shutdown.pid"

static int usage(int status) {
    fprintf(status ? stderr : stdout,
            "usage: shutdown [-h|-P|-H|-r] [-f] [TIME] [MESSAGE...]\n"
            "       shutdown -c          cancel a scheduled shutdown\n"
            "       shutdown -k [TIME]   only print the warning\n"
            "  -h, -P  turn the computer off (default)   -r  restart   -H  halt (power stays on)\n"
            "  -f      don't ask programs to finish first\n"
            "  TIME    now, +MINUTES or HH:MM (default +1)\n"
            "how this computer is turned off and restarted: cat /proc/power\n");
    return status;
}

// Seconds until TIME, or -1 if it is not one.
static long parse_when(const char *s) {
    if (!strcmp(s, "now")) return 0;
    char *end;
    if (s[0] == '+') {
        long m = strtol(s + 1, &end, 10);
        return *end || end == s + 1 || m < 0 ? -1 : m * 60;
    }
    long h = strtol(s, &end, 10);
    if (end == s || *end != ':' || h < 0 || h > 23) return -1;
    const char *ms = end + 1;
    long m = strtol(ms, &end, 10);
    if (*end || end == ms || m < 0 || m > 59) return -1;
    time_t now = time(0);
    struct tm tm;
    localtime_r(&now, &tm);
    long diff = (h * 3600 + m * 60) - (tm.tm_hour * 3600 + tm.tm_min * 60 + tm.tm_sec);
    return diff <= 0 ? diff + 24 * 3600 : diff;
}

static int read_pidfile(void) {
    FILE *f = fopen(PIDFILE, "r");
    if (!f) return 0;
    int pid = 0;
    if (fscanf(f, "%d", &pid) != 1) pid = 0;
    fclose(f);
    return pid > 1 && kill(pid, 0) == 0 ? pid : 0;
}

static int cancel(void) {
    int pid = read_pidfile();
    unlink(PIDFILE);
    if (!pid) {
        fprintf(stderr, "shutdown: no shutdown is scheduled\n");
        return 1;
    }
    kill(pid, SIGKILL);
    printf("Shutdown cancelled.\n");
    return 0;
}

int main(int argc, char **argv) {
    int cmd = RB_POWER_OFF, force = 0, warn_only = 0, i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--help")) return usage(0);
        if (a[1] == '-') {
            if (!strcmp(a, "--poweroff")) cmd = RB_POWER_OFF;
            else if (!strcmp(a, "--reboot")) cmd = RB_AUTOBOOT;
            else if (!strcmp(a, "--halt")) cmd = RB_HALT_SYSTEM;
            else return usage(2);
            continue;
        }
        for (const char *c = a + 1; *c; c++) switch (*c) {
            case 'h':
            case 'P': cmd = RB_POWER_OFF; break;
            case 'r': cmd = RB_AUTOBOOT; break;
            case 'H': cmd = RB_HALT_SYSTEM; break;
            case 'f': force = 1; break;
            case 'k': warn_only = 1; break;
            case 'c': return cancel();
            default: return usage(2);
            }
    }
    long delay = 60;
    if (i < argc) {
        delay = parse_when(argv[i]);
        if (delay < 0) {
            fprintf(stderr, "shutdown: bad time %s (now, +MINUTES or HH:MM)\n", argv[i]);
            return 2;
        }
        i++;
    }
    char msg[256] = "";
    for (int n = 0; i < argc; i++)
        n += snprintf(msg + n, sizeof(msg) - n, "%s%s", n ? " " : "", argv[i]), n = n < (int)sizeof(msg) ? n : (int)sizeof(msg) - 1;

    const char *what = cmd == RB_AUTOBOOT ? "restart" : cmd == RB_HALT_SYSTEM ? "halt" : "power off";
    if (warn_only) {
        printf("The system will %s %s.%s%s (warning only: nothing is scheduled)\n", what,
               delay ? "soon" : "now", msg[0] ? " " : "", msg);
        return 0;
    }
    if (delay == 0) {
        if (msg[0]) printf("%s\n", msg);
        return power_now("shutdown", cmd, force);
    }

    int old = read_pidfile();
    if (old) kill(old, SIGKILL); // the new time replaces the old one
    mkdir("/tmp", 0777);
    time_t at = time(0) + delay;
    struct tm tm;
    localtime_r(&at, &tm);
    char when[64];
    strftime(when, sizeof(when), "%a %Y-%m-%d %H:%M:%S", &tm);
    pid_t pid = fork();
    if (pid < 0) {
        perror("shutdown");
        return 1;
    }
    if (pid > 0) {
        FILE *f = fopen(PIDFILE, "w");
        if (f) {
            fprintf(f, "%d %ld %d\n", pid, (long)at, cmd);
            fclose(f);
        }
        printf("%s scheduled for %s, use 'shutdown -c' to cancel.%s%s\n",
               cmd == RB_AUTOBOOT ? "Restart" : cmd == RB_HALT_SYSTEM ? "Halt" : "Shutdown", when, msg[0] ? "\n" : "",
               msg);
        return 0;
    }
    setsid();
    signal(SIGHUP, SIG_IGN);
    struct timespec ts = {delay, 0};
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR) {
    }
    if (read_pidfile() != getpid()) return 0; // replaced or cancelled meanwhile
    unlink(PIDFILE);
    return power_now("shutdown", cmd, force);
}
