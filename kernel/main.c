// Kernel entry point: brings up the hardware and kernel services, unpacks the
// initrd as the root filesystem and starts /bin/init as the first process.
#include "kernel.h"
#include "arch.h"
#include "arch/cpu.h"
#include "arch/acpi.h"
#include "arch/power.h"
#if !defined(__aarch64__)
#include "arch/apic.h"
#endif
#include "dev/block.h"
#include "dev/console.h"
#include "dev/pci.h"
#include "dev/devices.h"
#include "dev/keyboard.h"
#include "dev/input.h"
#include "fs/vfs.h"
#include "mm/mm.h"
#include "net/net.h"
#include "proc/sched.h"

#define EXS_VERSION "0.3.0"

// A blue square next to the loader's progress marks (see boot/main.c): the
// kernel was entered. fbcon_init clears it a moment later.
static void entry_mark(const struct framebuffer *fb) {
    uint32_t px = (0x40u << fb->red_shift) | (0x80u << fb->green_shift) | (0xF0u << fb->blue_shift);
    for (uint32_t y = 4; y < 20; y++) {
        uint32_t *row = (uint32_t *)(fb->virt + (uint64_t)y * fb->pitch);
        for (uint32_t x = fb->width - 100; x < fb->width - 84; x++) row[x] = px;
    }
}

static char cmdline[BOOT_CMDLINE_MAX];
static bool safe, dev;

const char *boot_cmdline(void) { return cmdline; }
bool safe_mode(void) { return safe; }
bool dev_mode(void) { return dev; }

// Adds the words QEMU passes in fw_cfg's opt/exs/cmdline (make run and the
// boot tests give "dev") to the end of the command line.
static void add_qemu_cmdline(void) {
    char extra[BOOT_CMDLINE_MAX];
    int n = fwcfg_read_file("opt/exs/cmdline", extra, sizeof(extra) - 1);
    if (n <= 0) return;
    extra[n] = 0;
    for (int i = 0; i < n; i++)
        if (extra[i] == '\n' || extra[i] == '\r' || extra[i] == '\t') extra[i] = ' ';
    size_t len = strlen(cmdline);
    snprintf(cmdline + len, sizeof(cmdline) - len, "%s%s", len ? " " : "", extra);
    len = strlen(cmdline);
    while (len && cmdline[len - 1] == ' ') cmdline[--len] = 0;
}

static void read_cmdline(const struct boot_info *bi) {
    memcpy(cmdline, bi->cmdline, sizeof(cmdline) - 1);
    add_qemu_cmdline();
    safe = str_has_word(cmdline, "safe");
    dev = str_has_word(cmdline, "dev");
    if (cmdline[0]) kprintf("command line: %s\n", cmdline);
    if (safe) kprintf("\033[93msafe mode\033[0m: the EXSDATA disk goes to /mnt/usr, not /usr, and the network is off\n");
}

void kmain(struct boot_info *bi) {
    entry_mark(&bi->fb);
    serial_init();
    if (bi->magic != BOOT_MAGIC) {
        kprintf("bad boot_info magic, refusing to start\n");
        halt_forever();
    }
    fbcon_init(&bi->fb);
    kprintf("\033[94mexs %s\033[0m\n", EXS_VERSION);
    kprintf("framebuffer: %ux%u at %p\n", bi->fb.width, bi->fb.height, (void *)bi->fb.phys);
#if !defined(__aarch64__)
    read_cmdline(bi);
#endif

#if defined(__aarch64__)
    cpu_init();
    pmm_init(bi);
    vmm_init(bi);
    platform_init(bi); // the serial port (with what was logged so far), PCI I/O space, the clock
    read_cmdline(bi);  // (QEMU's fw_cfg is memory-mapped here: only now can it be reached)
#else
    gdt_init();
    idt_init();
    cpu_init(); // after gdt_init, which clears the GS base

    pmm_init(bi);
    vmm_init(bi);
#endif
    fbcon_remap(vmm_map_mmio(bi->fb.phys, (uint64_t)bi->fb.pitch * bi->fb.height, CACHE_WC));
    kprintf("memory: %llu MiB free of %llu MiB\n", pmm_free_pages() * PAGE_SIZE >> 20,
            pmm_total_pages() * PAGE_SIZE >> 20);

    uint64_t rsdp = bi->rsdp_phys;
    acpi_init(rsdp);
    power_init(bi->efi_runtime, bi->phys_top);

    vfs_init();
    // the developer tools (the initrd's devtools/) only when booted with "dev"
    int files = tar_unpack(vfs_root(), P2V(bi->initrd_phys), bi->initrd_size, dev);
    if (files < 0) panic("initrd is not a valid tar archive");
    kprintf("initrd: %d files, %lu KiB%s\n", files, bi->initrd_size / 1024,
            dev ? ", developer tools" : "");
    // the built-in apps: there to use, not to change or remove
    int kept = vfs_protect("/apps");
    if (kept >= 0) kprintf("protected /apps: %d files\n", kept);
    devices_init();
    struct vnode *proc;
    if (!vfs_mkdir("/proc", 0) && !vfs_lookup("/proc", 0, &proc)) vfs_mount(proc, procfs_create_root(), "proc", "proc");
    pmm_reclaim_bootloader(); // boot_info, the initrd image and loader page tables
    bi = 0;

    sched_init();
#if defined(__aarch64__)
    gic_init();
    timer_init(100);
    rtc_init();
    serial_enable_input();
    kprintf("timer at %u Hz (generic timer, %s)\n", timer_hz(), gic_describe());
#else
    pic_init(); // remapped even when unused, so stray legacy interrupts land on harmless vectors
    apic_init();
    timer_init(100);
    rtc_init();
    serial_enable_input();
    kprintf("timer at %u Hz (%s)\n", timer_hz(),
            apic_active() ? "local APIC" : "PIT");
#endif

    pci_init();
    ahci_init();
    nvme_init();
    // xHCI first: taking it from the firmware ends the firmware's PS/2
    // emulation of USB keyboards and mice, so the PS/2 set-up after it talks
    // to the real controller (or finds there is none).
    xhci_init();
    keyboard_init();
    ps2_mouse_init();
    i2c_hid_init();
    net_init();
    vfs_automount();
    kprintf("\n");

    proc_spawn_init("/bin/init");
    irq_enable();
    thread_exit(); // the boot thread is done; the scheduler takes over
}
