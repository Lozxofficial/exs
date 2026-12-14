// halt [-f] [-p|--poweroff|--reboot|--halt]: stop the CPU now, leaving the power on (power.h)
#include "power.h"

int main(int argc, char **argv) { return power_main(argc, argv, RB_HALT_SYSTEM); }
