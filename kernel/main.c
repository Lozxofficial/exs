// Kernel entry point and a tiny built-in monitor for poking at the system
// until there is a real shell (step 2).
#include "kernel.h"
#include "arch.h"
#include "console.h"
#include "keyboard.h"

#define EXS_VERSION "0.1.0"

static struct boot_info *boot;

static const char *mem_type_name(uint32_t t) {
    switch (t) {
    case MEM_USABLE: return "usable";
    case MEM_RESERVED: return "reserved";
    case MEM_ACPI_RECLAIMABLE: return "ACPI reclaimable";
    case MEM_ACPI_NVS: return "ACPI NVS";
    case MEM_BAD: return "bad";
    case MEM_BOOTLOADER_RECLAIMABLE: return "bootloader";
    case MEM_KERNEL: return "kernel";
    case MEM_FRAMEBUFFER: return "framebuffer";
    default: return "?";
    }
}

static uint64_t usable_bytes(void) {
    uint64_t total = 0;
    for (uint64_t i = 0; i < boot->mmap_count; i++)
        if (boot->mmap[i].type == MEM_USABLE || boot->mmap[i].type == MEM_BOOTLOADER_RECLAIMABLE)
            total += boot->mmap[i].length;
    return total;
}

static void cmd_mem(void) {
    for (uint64_t i = 0; i < boot->mmap_count; i++) {
        struct mem_region *r = &boot->mmap[i];
        kprintf("  %016lx-%016lx %8lu KiB  %s\n", r->base, r->base + r->length, r->length / 1024,
                mem_type_name(r->type));
    }
    kprintf("usable RAM: %lu MiB\n", usable_bytes() >> 20);
}

static void cmd_uptime(void) {
    uint64_t t = timer_ticks(), hz = timer_hz();
    kprintf("up %lu.%02lu s (%lu ticks)\n", t / hz, (t % hz) * 100 / hz, t);
}

static noreturn void cmd_reboot(void) {
    kprintf("rebooting...\n");
    irq_disable();
    for (int i = 0; i < 100000 && (inb(0x64) & 2); i++) {
    }
    outb(0x64, 0xFE); // pulse the CPU reset line via the PS/2 controller
    outb(0xCF9, 0x06); // or via the chipset reset control register
    struct __attribute__((packed)) { uint16_t l; uint64_t b; } null_idt = {0, 0};
    __asm__ volatile("lidt %0; int3" ::"m"(null_idt)); // last resort: triple fault
    halt_forever();
}

static void run_command(char *line) {
    while (*line == ' ') line++;
    if (!*line) return;
    if (!strcmp(line, "help")) {
        kprintf("commands:\n"
                "  help      this list\n"
                "  mem       physical memory map\n"
                "  uptime    time since the timer started\n"
                "  echo ...  print the rest of the line\n"
                "  clear     clear the screen\n"
                "  fault     trigger a page fault (tests the exception handler)\n"
                "  reboot    restart the machine\n");
    } else if (!strcmp(line, "mem")) {
        cmd_mem();
    } else if (!strcmp(line, "uptime")) {
        cmd_uptime();
    } else if (!strncmp(line, "echo", 4) && (line[4] == ' ' || !line[4])) {
        kprintf("%s\n", line[4] ? line + 5 : "");
    } else if (!strcmp(line, "clear")) {
        fbcon_clear();
    } else if (!strcmp(line, "fault")) {
        volatile uint64_t *bad = (uint64_t *)0x0000700000000000ULL; // unmapped
        *bad = 1;
    } else if (!strcmp(line, "reboot")) {
        cmd_reboot();
    } else {
        kprintf("unknown command: %s (try 'help')\n", line);
    }
}

static noreturn void monitor(void) {
    char line[128];
    size_t len = 0;
    kprintf("exs> ");
    for (;;) {
        int c = keyboard_getc();
        if (c < 0) {
            __asm__ volatile("hlt"); // sleep until the next interrupt
            continue;
        }
        if (c == '\n') {
            kprintf("\n");
            line[len] = 0;
            run_command(line);
            len = 0;
            kprintf("exs> ");
        } else if (c == '\b') {
            if (len) {
                len--;
                kprintf("\b \b");
            }
        } else if (c == 3) { // ^C
            kprintf("^C\nexs> ");
            len = 0;
        } else if (c >= ' ' && c < 127 && len < sizeof(line) - 1) {
            line[len++] = (char)c;
            kprintf("%c", c);
        }
    }
}

void kmain(struct boot_info *bi) {
    boot = bi;
    serial_init();
    if (bi->magic != BOOT_MAGIC) {
        kprintf("bad boot_info magic, refusing to start\n");
        halt_forever();
    }
    fbcon_init(&bi->fb);

    fbcon_set_color(0x6CC3FF, 0x101418);
    kprintf("exs %s\n", EXS_VERSION);
    fbcon_set_color(0xD0D0D0, 0x101418);
    kprintf("framebuffer: %ux%u at %p\n", bi->fb.width, bi->fb.height, (void *)bi->fb.phys);
    kprintf("memory: %lu MiB usable in %lu regions, mapped up to %lu GiB\n", usable_bytes() >> 20,
            bi->mmap_count, bi->phys_top >> 30);
    kprintf("kernel: %lu KiB at phys %p\n", bi->kernel_size / 1024, (void *)bi->kernel_phys);
    kprintf("ACPI RSDP: %p\n", (void *)bi->rsdp_phys);

    gdt_init();
    idt_init();
    pic_init();
    pit_init(100);
    keyboard_init();
    irq_enable();
    kprintf("interrupts on: timer at %u Hz, PS/2 keyboard\n\n", timer_hz());
    kprintf("Type 'help' for commands.\n");

    monitor();
}
