// Pseudo-terminals: a terminal emulator holds the master side and runs a
// shell on the slave side.
#pragma once
#include <termios.h>
#include <sys/ioctl.h>
// name may be 0; termp and winp are applied when given.
int openpty(int *master, int *slave, char *name, const struct termios *termp, const struct winsize *winp);
int posix_openpt(int flags);
