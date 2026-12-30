// Contract between the loaders (UEFI: boot/main.c, BIOS: boot/bios/main.c) and the kernel.
//
// The loader hands the kernel a pointer to struct boot_info (via %rdi on
// x86_64, x0 on ARM) with paging already set up:
//   * 0 .. phys_top                   identity mapped (dropped by the kernel later)
//   * HHDM_BASE .. HHDM_BASE+phys_top all physical memory, "higher-half direct map"
//   * KERNEL_VBASE ..                 the kernel image, from its ELF program headers
// Every pointer in boot_info is an HHDM virtual address.
#pragma once
#include <stdint.h>

#define HHDM_BASE    0xFFFF800000000000ULL
#define KERNEL_VBASE 0xFFFFFFFF80000000ULL

#define BOOT_MAGIC 0x5358454F4F42ULL // "BOOEXS"

// The kernel command line: words separated by spaces, NUL-terminated. It is
// the first line of \cmdline on the boot volume when there is one, and the
// loader adds "safe" when Shift is held while it loads and "text" when Ctrl
// is. Words the kernel knows:
//   safe   safe mode: the EXSDATA disk is mounted as /mnt/usr, not /usr, and
//          the network stays off, so nothing installed or changed by the
//          user is used
// and init (user/bin/init.c), which reads them from /dev/cmdline:
//   text   start the shell on the text console, not the desktop
#define BOOT_CMDLINE_MAX 256

enum mem_type {
    MEM_USABLE = 1,
    MEM_RESERVED,
    MEM_ACPI_RECLAIMABLE,
    MEM_ACPI_NVS,
    MEM_BAD,
    MEM_BOOTLOADER_RECLAIMABLE, // loader page tables, boot_info, memory map
    MEM_KERNEL,                 // the loaded kernel image
    MEM_FRAMEBUFFER,
};

struct mem_region {
    uint64_t base;
    uint64_t length;
    uint32_t type;
    uint32_t _pad;
};

struct framebuffer {
    uint64_t phys;
    uint64_t virt; // HHDM address
    uint32_t width;
    uint32_t height;
    uint32_t pitch; // bytes per scanline
    uint32_t bpp;
    // bit position of each 8-bit channel inside a 32-bit pixel
    uint8_t red_shift, green_shift, blue_shift, _pad;
};

struct boot_info {
    uint64_t magic;
    struct framebuffer fb;
    struct mem_region *mmap;
    uint64_t mmap_count;
    uint64_t rsdp_phys; // ACPI RSDP, 0 if the firmware did not provide one
    uint64_t kernel_phys;
    uint64_t kernel_size;
    uint64_t phys_top; // end of the identity / HHDM mapping
    uint64_t initrd_phys; // \initrd.tar from the boot volume (bootloader-reclaimable memory)
    uint64_t initrd_size;
    char cmdline[BOOT_CMDLINE_MAX];
    uint64_t efi_runtime; // UEFI runtime services table (physical), 0 on BIOS: used to restart and turn off
    uint64_t boot_time;   // the firmware's clock at boot, seconds since 1970 (UTC); 0 when not read (ARM: the clock)
};
