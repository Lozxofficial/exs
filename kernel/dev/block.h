// Block devices (disks and their partitions) with a small sector cache.
#pragma once
#include <stdint.h>
#include <stdbool.h>

enum { BLOCK_SYNC, BLOCK_RESTART, BLOCK_POWER_OFF };

struct blockdev {
    char name[16];
    uint32_t sector_size; // bytes; only 512 is handled by the cache and filesystems yet
    uint64_t sectors;
    // Driver entry points. Buffers are kernel memory of any alignment.
    int (*read)(struct blockdev *bd, uint64_t lba, uint32_t count, void *buf);
    int (*write)(struct blockdev *bd, uint64_t lba, uint32_t count, const void *buf);
    // Optional: write the drive's own volatile cache to the media. stop is
    // BLOCK_SYNC, or BLOCK_RESTART / BLOCK_POWER_OFF when nothing will be
    // read or written again (NVMe shutdown; heads parked before power goes).
    int (*flush)(struct blockdev *bd, int stop);
    void *priv;
    struct blockdev *parent; // for partitions
    uint64_t start;          // first sector inside the parent
    uint8_t type_guid[16];   // GPT partition type, or MBR type in byte 0
    struct blockdev *next;
};

// Register a whole disk; its partitions are discovered and registered too.
void block_register(struct blockdev *bd);
struct blockdev *block_list(void);
struct blockdev *block_find(const char *name);

// Cached, partition-aware access in units of the device's sectors.
int block_read(struct blockdev *bd, uint64_t lba, uint32_t count, void *buf);
int block_write(struct blockdev *bd, uint64_t lba, uint32_t count, const void *buf);

// sync(): every whole disk writes out its own cache. Returns the first error.
int block_sync_all(void);
// Before a restart (power_off false) or turning off: flush, and with power_off
// also stop every disk. Nothing may be read or written after this.
void block_shutdown_all(bool power_off);

// Disk drivers: find their controllers on PCI and register each disk.
void ahci_init(void);
void nvme_init(void);
