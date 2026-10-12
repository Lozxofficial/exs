// Block devices (disks and their partitions) with a small sector cache.
#pragma once
#include <stdint.h>
#include <stdbool.h>

struct blockdev {
    char name[16];
    uint32_t sector_size; // bytes; only 512 is handled by the cache and filesystems yet
    uint64_t sectors;
    // Driver entry points. Buffers are kernel memory of any alignment.
    int (*read)(struct blockdev *bd, uint64_t lba, uint32_t count, void *buf);
    int (*write)(struct blockdev *bd, uint64_t lba, uint32_t count, const void *buf);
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

// Disk drivers: find their controllers on PCI and register each disk.
void ahci_init(void);
void nvme_init(void);
