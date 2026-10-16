// Kernel entry point: brings up the hardware and kernel services, unpacks the
// initrd as the root filesystem and starts /bin/init as the first process.
#include "kernel.h"
#include "arch.h"
#include "arch/cpu.h"
#include "arch/acpi.h"
#include "arch/apic.h"
#include "dev/block.h"
#include "dev/console.h"
#include "dev/pci.h"
#include "dev/devices.h"
#include "dev/keyboard.h"
#include "dev/input.h"
#include "fs/vfs.h"
#include "mm/mm.h"
#include "proc/sched.h"

#define EXS_VERSION "0.3.0"

void kmain(struct boot_info *bi) {
    serial_init();
    if (bi->magic != BOOT_MAGIC) {
        kprintf("bad boot_info magic, refusing to start\n");
        halt_forever();
    }
    fbcon_init(&bi->fb);
    kprintf("\033[94mexs %s\033[0m\n", EXS_VERSION);
    kprintf("framebuffer: %ux%u at %p\n", bi->fb.width, bi->fb.height, (void *)bi->fb.phys);

    gdt_init();
    idt_init();
    cpu_init(); // after gdt_init, which clears the GS base

    pmm_init(bi);
    vmm_init(bi);
    fbcon_remap(vmm_map_mmio(bi->fb.phys, (uint64_t)bi->fb.pitch * bi->fb.height, CACHE_WC));
    kprintf("memory: %llu MiB free of %llu MiB\n", pmm_free_pages() * PAGE_SIZE >> 20,
            pmm_total_pages() * PAGE_SIZE >> 20);

    uint64_t rsdp = bi->rsdp_phys;
    acpi_init(rsdp);

    vfs_init();
    int files = tar_unpack(vfs_root(), P2V(bi->initrd_phys), bi->initrd_size);
    if (files < 0) panic("initrd is not a valid tar archive");
    kprintf("initrd: %d files, %lu KiB\n", files, bi->initrd_size / 1024);
    devices_init();
    pmm_reclaim_bootloader(); // boot_info, the initrd image and loader page tables
    bi = 0;

    sched_init();
    pic_init(); // remapped even when unused, so stray legacy interrupts land on harmless vectors
    apic_init();
    timer_init(100);
    rtc_init();
    keyboard_init();
    ps2_mouse_init();
    serial_enable_input();
    kprintf("timer at %u Hz (%s)\n", timer_hz(),
            apic_active() ? "local APIC" : "PIT");

    pci_init();
    ahci_init();
    nvme_init();
    xhci_init();
    vfs_automount();
    kprintf("\n");

    proc_spawn_init("/bin/init");
    irq_enable();
    thread_exit(); // the boot thread is done; the scheduler takes over
}
