// poweroff [-f] [-p|--poweroff|--reboot|--halt]: turn the computer off now (power.h)
#include "power.h"

int main(int argc, char **argv) { return power_main(argc, argv, RB_POWER_OFF); }
