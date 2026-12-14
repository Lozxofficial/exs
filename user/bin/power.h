// Shared by shutdown, poweroff, reboot and halt: ending the system.
//
// Every other process gets SIGTERM and half a second to finish (unless
// forced), the disks write out their caches (sync), and the kernel turns
// the machine off, restarts it or halts it (reboot(2), kernel/arch/power.c).
#pragma once
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/reboot.h>
#include <time.h>
#include <unistd.h>

static const char *power_verb(int cmd) {
    return cmd == RB_AUTOBOOT ? "restarting" : cmd == RB_HALT_SYSTEM ? "halting" : "turning off";
}

// Does not return unless the kernel refuses.
static int power_now(const char *prog, int cmd, int force) {
    signal(SIGHUP, SIG_IGN); // our terminal may go away with everything else
    signal(SIGTERM, SIG_IGN);
    printf("%s: %s the system\n", prog, power_verb(cmd));
    fflush(stdout);
    if (!force) {
        kill(-1, SIGTERM); // everyone but init and us
        struct timespec ts = {0, 500000000};
        nanosleep(&ts, 0);
    }
    sync();
    reboot(cmd);
    perror(prog);
    return 1;
}

// poweroff, reboot and halt: [-f] [-p] [--poweroff] [--reboot] [--halt]
__attribute__((unused)) static int power_main(int argc, char **argv, int cmd) {
    const char *prog = strrchr(argv[0], '/') ? strrchr(argv[0], '/') + 1 : argv[0];
    int force = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-f") || !strcmp(a, "--force")) force = 1;
        else if (!strcmp(a, "-p") || !strcmp(a, "--poweroff") || !strcmp(a, "-P")) cmd = RB_POWER_OFF;
        else if (!strcmp(a, "--reboot")) cmd = RB_AUTOBOOT;
        else if (!strcmp(a, "--halt")) cmd = RB_HALT_SYSTEM;
        else {
            if (strcmp(a, "-h") && strcmp(a, "--help")) fprintf(stderr, "%s: unknown option %s\n", prog, a);
            fprintf(stderr, "usage: %s [-f] [-p|--poweroff|--reboot|--halt]\n"
                            "  -f  don't ask programs to finish first (the disks are still synced)\n"
                            "  -p  turn the computer off   --reboot  restart it   --halt  stop the CPU only\n",
                    prog);
            return strcmp(a, "-h") && strcmp(a, "--help") ? 2 : 0;
        }
    }
    return power_now(prog, cmd, force);
}
