// reboot(2): restart, halt or turn off the machine (as on Linux/glibc).
#pragma once

#define RB_AUTOBOOT    0x01234567 // restart
#define RB_HALT_SYSTEM ((int)0xcdef0123) // stop the CPU, leave the power on
#define RB_POWER_OFF   0x4321fedc // turn the machine off
#define RB_ENABLE_CAD  ((int)0x89abcdef) // accepted; changes nothing
#define RB_DISABLE_CAD 0

// Writes the disks' caches out first (sync is up to the caller, as on Linux).
int reboot(int cmd);
