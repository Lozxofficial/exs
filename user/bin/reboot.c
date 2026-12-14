// reboot [-f] [-p|--poweroff|--reboot|--halt]: restart the computer now (power.h)
#include "power.h"

int main(int argc, char **argv) { return power_main(argc, argv, RB_AUTOBOOT); }
