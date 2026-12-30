// exs BIOS loader, stage 2: loads exs on a PC that boots the old way (BIOS,
// or UEFI firmware in legacy/CSM mode), as boot/main.c does on UEFI.
//
// Runs in 32-bit protected mode, entered from entry.S, and calls the BIOS
// through bios_int for the disk, keyboard, screen and memory map. It finds
// the FAT partition on the boot disk (GPT: the EFI system partition, MBR:
// the active FAT partition), loads \kernel.elf, \initrd.tar and \cmdline from
// it, sets a VESA graphics mode for the framebuffer, builds the same page
// tables and struct boot_info (include/bootinfo.h) as the UEFI loader, and
// jumps to the kernel in long mode. Holding Shift asks for safe mode and Ctrl
// for the text console, as on UEFI; S and T typed while it loads do too.
// It is started from a hard disk or USB stick by mbr.S and from a CD by
// cdboot.S (El Torito), where the drive's sectors are 2048 bytes.
//
// What it says goes to the screen (BIOS text mode, until the graphics mode
// is set) and to the first serial port, as the UEFI loader's text does on
// OVMF, so the boot test reads the same lines with either loader.
#include <stddef.h>
#include <stdint.h>
#include "../../include/bootinfo.h"
#include "../../include/elf.h"

#define PAGE_SIZE 4096ULL
#define PAGES(n) (((n) + PAGE_SIZE - 1) / PAGE_SIZE)
#define GiB (1ULL << 30)
#define MiB2 (2ULL << 20)
#define SECTOR 512

#define PTE_P  (1ULL << 0)
#define PTE_RW (1ULL << 1)
#define PTE_PS (1ULL << 7)
#define PTE_ADDR 0x000FFFFFFFFFF000ULL

// struct boot_info and struct framebuffer as the 64-bit kernel lays them out.
// Compiled as 32-bit code, include/bootinfo.h's would have 4-byte pointers
// and 64-bit fields aligned to 4, so the loader fills in these instead.
typedef uint64_t u64 __attribute__((aligned(8)));

struct framebuffer64 {
    u64 phys, virt;
    uint32_t width, height, pitch, bpp;
    uint8_t red_shift, green_shift, blue_shift, _pad;
};

struct boot_info64 {
    u64 magic;
    struct framebuffer64 fb;
    u64 mmap; // struct mem_region *, an HHDM address
    u64 mmap_count;
    u64 rsdp_phys;
    u64 kernel_phys;
    u64 kernel_size;
    u64 phys_top;
    u64 initrd_phys;
    u64 initrd_size;
    char cmdline[BOOT_CMDLINE_MAX];
    u64 efi_runtime; // always 0 here: no UEFI
    u64 boot_time;   // 0: the kernel reads the CMOS clock itself
};

// the kernel's layout (clang, x86_64)
_Static_assert(sizeof(struct framebuffer64) == 40, "struct framebuffer layout");
_Static_assert(offsetof(struct boot_info64, fb) == 8, "struct boot_info layout");
_Static_assert(offsetof(struct boot_info64, mmap) == 48, "struct boot_info layout");
_Static_assert(offsetof(struct boot_info64, cmdline) == 112, "struct boot_info layout");
_Static_assert(offsetof(struct boot_info64, efi_runtime) == 112 + BOOT_CMDLINE_MAX, "struct boot_info layout");
_Static_assert(offsetof(struct boot_info64, boot_time) == 120 + BOOT_CMDLINE_MAX, "struct boot_info layout");
_Static_assert(sizeof(struct mem_region) == 24, "struct mem_region layout");

#define EFLAGS_CF 0x01
#define EFLAGS_ZF 0x40

// --- the way to the BIOS and the kernel (entry.S) ---------------------------

struct rmregs {
    uint32_t eax, ebx, ecx, edx, esi, edi, ebp;
    uint16_t ds, es;
    uint32_t eflags;
} __attribute__((packed));

void bios_int(int n, struct rmregs *r);
__attribute__((noreturn)) void enter_kernel(uint32_t pml4, uint64_t entry, uint64_t boot_info);

// A real-mode segment:offset for a buffer below 1 MiB (this image and its .bss).
#define SEG(p) ((uint16_t)((uint32_t)(p) >> 4))
#define OFF(p) ((uint16_t)((uint32_t)(p) & 0xF))

static void zero_regs(struct rmregs *r) {
    uint8_t *p = (uint8_t *)r;
    for (size_t i = 0; i < sizeof(*r); i++) p[i] = 0;
}

// The compiler may emit calls to these even in freestanding code.
void *memset(void *d, int c, size_t n) {
    uint8_t *p = d;
    while (n--) *p++ = (uint8_t)c;
    return d;
}

void *memcpy(void *d, const void *s, size_t n) {
    __asm__ volatile("cld; rep movsb" : "+D"(d), "+S"(s), "+c"(n) : : "memory");
    return d;
}

static int bytes_eq(const void *a, const void *b, size_t n) {
    const uint8_t *x = a, *y = b;
    while (n--)
        if (*x++ != *y++) return 0;
    return 1;
}

static inline void outb(uint16_t port, uint8_t v) {
    __asm__ volatile("outb %0, %1" ::"a"(v), "Nd"(port));
}

static inline uint8_t inb(uint16_t port) {
    uint8_t v;
    __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

// --- console: the screen and COM1 -------------------------------------------

#define COM1 0x3F8
static int graphics; // the VESA mode is set: no more BIOS text

static void serial_init(void) {
    outb(COM1 + 1, 0x00); // no interrupts
    outb(COM1 + 3, 0x80); // divisor follows
    outb(COM1 + 0, 0x01); // 115200 baud
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03); // 8N1
    outb(COM1 + 2, 0xC7); // FIFO on
    outb(COM1 + 4, 0x03);
}

static void serial_putc(char c) {
    for (int i = 0; i < 100000 && !(inb(COM1 + 5) & 0x20); i++)
        ;
    outb(COM1, (uint8_t)c);
}

static void screen_putc(char c) {
    struct rmregs r;
    zero_regs(&r);
    r.eax = 0x0E00 | (uint8_t)c;
    r.ebx = 0x0007;
    bios_int(0x10, &r);
}

static void con_putc(char c) {
    if (c == '\n') con_putc('\r');
    serial_putc(c);
    if (!graphics) screen_putc(c);
}

static void con_puts(const char *s) {
    while (*s) con_putc(*s++);
}

static void con_puthex(uint64_t v) {
    char buf[19] = "0x";
    for (int i = 0; i < 16; i++) buf[2 + i] = "0123456789abcdef"[(v >> (60 - 4 * i)) & 0xF];
    buf[18] = 0;
    con_puts(buf);
}

static void con_putdec(uint32_t v) {
    char buf[11];
    int i = 10;
    buf[i] = 0;
    do buf[--i] = (char)('0' + v % 10);
    while (v /= 10);
    con_puts(buf + i);
}

__attribute__((noreturn)) static void fail(const char *what) {
    if (graphics) { // back to text mode, where the message can be read
        struct rmregs r;
        zero_regs(&r);
        r.eax = 0x0003;
        bios_int(0x10, &r);
        graphics = 0;
    }
    con_puts("exs-boot: error: ");
    con_puts(what);
    con_puts("\nHalting.\n");
    for (;;) __asm__ volatile("cli; hlt");
}

// --- memory: the BIOS map (E820) and the loader's allocations -----------------

struct e820_entry {
    uint64_t base, length;
    uint32_t type, attr;
} __attribute__((packed));

#define E820_MAX 128
static struct e820_entry e820[E820_MAX];
static int e820_count;
static struct e820_entry e820_buf; // where the BIOS writes one entry: below 1 MiB

static void read_e820(void) {
    uint32_t next = 0;
    do {
        struct rmregs r;
        zero_regs(&r);
        e820_buf.attr = 1;
        r.eax = 0xE820;
        r.edx = 0x534D4150; // "SMAP"
        r.ecx = 24;
        r.ebx = next;
        r.es = SEG(&e820_buf);
        r.edi = OFF(&e820_buf);
        bios_int(0x15, &r);
        if ((r.eflags & EFLAGS_CF) || r.eax != 0x534D4150) break;
        if (r.ecx < 24) e820_buf.attr = 1;
        if ((e820_buf.attr & 1) && e820_buf.length && e820_count < E820_MAX) e820[e820_count++] = e820_buf;
        next = r.ebx;
    } while (next);
    if (!e820_count) fail("the BIOS gave no memory map (E820)");

    // sorted by address, and without overlaps (the later entry gives way)
    for (int i = 1; i < e820_count; i++)
        for (int j = i; j > 0 && e820[j].base < e820[j - 1].base; j--) {
            struct e820_entry t = e820[j];
            e820[j] = e820[j - 1];
            e820[j - 1] = t;
        }
    for (int i = 1; i < e820_count; i++) {
        uint64_t prev_end = e820[i - 1].base + e820[i - 1].length;
        if (e820[i].base < prev_end) {
            uint64_t end = e820[i].base + e820[i].length;
            e820[i].base = prev_end;
            e820[i].length = end > prev_end ? end - prev_end : 0;
        }
    }
}

// Everything the loader hands to the kernel is allocated upwards from 1 MiB,
// in the largest usable block below 4 GiB, which 32-bit code can reach.
static uint32_t heap_start, heap_next, heap_end;

static void heap_init(void) {
    uint64_t best = 0;
    for (int i = 0; i < e820_count; i++) {
        if (e820[i].type != 1) continue;
        uint64_t base = e820[i].base, end = base + e820[i].length;
        if (base < 0x100000) base = 0x100000;
        if (end > 0xFFFFF000ULL) end = 0xFFFFF000ULL;
        base = (base + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
        end &= ~(PAGE_SIZE - 1);
        if (end > base && end - base > best) {
            best = end - base;
            heap_start = heap_next = (uint32_t)base;
            heap_end = (uint32_t)end;
        }
    }
    if (best < 16 * 1024 * 1024) fail("not enough memory above 1 MiB");
}

static void *alloc_pages(uint64_t pages, int zero) {
    uint64_t bytes = pages * PAGE_SIZE;
    if (bytes > heap_end - heap_next) fail("out of memory while loading");
    void *p = (void *)heap_next;
    heap_next += (uint32_t)bytes;
    if (zero) memset(p, 0, (size_t)bytes);
    return p;
}

// --- the boot disk ------------------------------------------------------------

static uint8_t boot_drive_id;
#define BOUNCE_SECTORS 64
static uint8_t bounce[BOUNCE_SECTORS * SECTOR] __attribute__((aligned(16)));

struct dap {
    uint8_t size, zero;
    uint16_t count, off, seg;
    uint64_t lba;
} __attribute__((packed));
static struct dap dap __attribute__((aligned(16)));

// The drive's sector size: 512 on hard disks and USB sticks, 2048 on a CD
// booted through El Torito (boot/bios/cdboot.S). The rest of the loader
// always counts in 512-byte sectors, as on the ISO's partition table.
static uint32_t drive_sector = SECTOR;

static void detect_sector_size(void) {
    static struct {
        uint16_t size, flags;
        uint32_t cyls, heads, spt;
        uint64_t sectors;
        uint16_t bytes;
    } __attribute__((packed)) params __attribute__((aligned(16)));
    struct rmregs r;
    params.size = 0x1A;
    params.bytes = 0;
    zero_regs(&r);
    r.eax = 0x4800;
    r.edx = boot_drive_id;
    r.ds = SEG(&params);
    r.esi = OFF(&params);
    bios_int(0x13, &r);
    if (!(r.eflags & EFLAGS_CF) && params.bytes == 2048) drive_sector = 2048;
}

// count drive sectors from drive sector lba into bounce
static void drive_read(uint64_t lba, uint32_t n) {
    for (int tries = 0;; tries++) {
        struct rmregs r;
        dap.size = 16;
        dap.zero = 0;
        dap.count = (uint16_t)n;
        dap.off = OFF(bounce);
        dap.seg = SEG(bounce);
        dap.lba = lba;
        zero_regs(&r);
        r.eax = 0x4200;
        r.edx = boot_drive_id;
        r.ds = SEG(&dap);
        r.esi = OFF(&dap);
        bios_int(0x13, &r);
        if (!(r.eflags & EFLAGS_CF)) return;
        if (tries == 3) fail("cannot read the boot disk");
        zero_regs(&r); // reset the disk and try again
        r.edx = boot_drive_id;
        bios_int(0x13, &r);
    }
}

// count 512-byte sectors from 512-byte sector lba
static void disk_read(uint64_t lba, uint32_t count, void *dst) {
    uint8_t *out = dst;
    uint32_t per = drive_sector / SECTOR; // 512-byte sectors in one drive sector
    while (count) {
        uint32_t skip = (uint32_t)(lba % per); // 512-byte sectors before lba in its drive sector
        uint32_t n = count > BOUNCE_SECTORS - skip ? BOUNCE_SECTORS - skip : count;
        drive_read(lba / per, (skip + n + per - 1) / per);
        memcpy(out, bounce + skip * SECTOR, n * SECTOR);
        out += n * SECTOR;
        lba += n;
        count -= n;
    }
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)rd16(p) | (uint32_t)rd16(p + 2) << 16; }
static uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | (uint64_t)rd32(p + 4) << 32; }

// The partition exs boots from: on a GPT disk the EFI system partition (the
// first partition if there is none), on an MBR disk the active FAT partition
// (the first FAT partition if none is marked active).
static uint64_t find_partition(void) {
    static const uint8_t esp_guid[16] = {0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11,
                                         0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B};
    static const uint8_t no_guid[16];
    uint8_t sec[SECTOR];
    disk_read(0, 1, sec);
    const uint8_t *pt = sec + 446;
    int gpt = 0;
    for (int i = 0; i < 4; i++)
        if (pt[i * 16 + 4] == 0xEE) gpt = 1;

    if (gpt) {
        disk_read(1, 1, sec);
        if (!bytes_eq(sec, "EFI PART", 8)) fail("the disk has a protective MBR but no GPT");
        uint64_t entries = rd64(sec + 72);
        uint32_t count = rd32(sec + 80), esize = rd32(sec + 84);
        if (esize < 128 || esize > SECTOR || SECTOR % esize) fail("unexpected GPT entry size");
        uint64_t first = 0;
        for (uint32_t i = 0; i < count && i < 256; i++) {
            if (i % (SECTOR / esize) == 0) disk_read(entries + i / (SECTOR / esize), 1, sec);
            const uint8_t *e = sec + (i % (SECTOR / esize)) * esize;
            if (bytes_eq(e, no_guid, 16)) continue;
            if (bytes_eq(e, esp_guid, 16)) return rd64(e + 32);
            if (!first) first = rd64(e + 32);
        }
        if (!first) fail("the GPT has no partitions");
        return first;
    }

    if (sec[510] != 0x55 || sec[511] != 0xAA) fail("the boot disk has no partition table");
    uint64_t first = 0;
    for (int i = 0; i < 4; i++) {
        const uint8_t *e = pt + i * 16;
        uint8_t type = e[4];
        int fat = type == 0x01 || type == 0x04 || type == 0x06 || type == 0x0B || type == 0x0C ||
                  type == 0x0E || type == 0xEF;
        if (!fat || !rd32(e + 8)) continue;
        if (e[0] & 0x80) return rd32(e + 8);
        if (!first) first = rd32(e + 8);
    }
    if (!first) fail("no FAT partition on the boot disk");
    return first;
}

// --- FAT16/FAT32, read only, the root directory only ---------------------------

static struct {
    int type; // 16 or 32
    uint32_t sec_per_clus;
    uint64_t fat_lba, root_lba, data_lba;
    uint32_t root_secs, root_clus;
} fat;

static void fat_init(uint64_t part) {
    uint8_t b[SECTOR];
    disk_read(part, 1, b);
    if (rd16(b + 0x0B) != SECTOR || !b[0x0D] || b[510] != 0x55 || b[511] != 0xAA)
        fail("the boot partition is not FAT with 512-byte sectors");
    fat.sec_per_clus = b[0x0D];
    uint32_t reserved = rd16(b + 0x0E), nfats = b[0x10], root_entries = rd16(b + 0x11);
    uint32_t total = rd16(b + 0x13) ? rd16(b + 0x13) : rd32(b + 0x20);
    uint32_t fat_size = rd16(b + 0x16) ? rd16(b + 0x16) : rd32(b + 0x24);
    fat.root_secs = (root_entries * 32 + SECTOR - 1) / SECTOR;
    fat.fat_lba = part + reserved;
    fat.root_lba = fat.fat_lba + (uint64_t)nfats * fat_size;
    fat.data_lba = fat.root_lba + fat.root_secs;
    uint32_t meta = reserved + nfats * fat_size + fat.root_secs;
    if (total <= meta) fail("the boot partition's FAT header is damaged");
    uint32_t clusters = (total - meta) / fat.sec_per_clus;
    if (clusters < 4085) fail("the boot partition is FAT12, which the loader does not read");
    fat.type = clusters < 65525 ? 16 : 32;
    fat.root_clus = fat.type == 32 ? rd32(b + 0x2C) : 0;
}

static uint8_t fat_cache[SECTOR];
static uint64_t fat_cached = ~0ULL;

static uint32_t fat_next(uint32_t clus) {
    uint32_t off = clus * (fat.type == 32 ? 4 : 2);
    uint64_t lba = fat.fat_lba + off / SECTOR;
    if (lba != fat_cached) {
        disk_read(lba, 1, fat_cache);
        fat_cached = lba;
    }
    off %= SECTOR;
    return fat.type == 32 ? rd32(fat_cache + off) & 0x0FFFFFFF : rd16(fat_cache + off);
}

static int fat_end(uint32_t clus) {
    return clus < 2 || clus >= (fat.type == 32 ? 0x0FFFFFF7U : 0xFFF7U);
}

static uint64_t clus_lba(uint32_t clus) {
    return fat.data_lba + (uint64_t)(clus - 2) * fat.sec_per_clus;
}

// Looks for an 8.3 name ("KERNEL  ELF") in the root directory.
static int fat_find(const char *name83, uint32_t *clus, uint32_t *size) {
    uint8_t sec[SECTOR];
    uint32_t c = fat.root_clus;
    uint64_t lba = fat.type == 32 ? clus_lba(c) : fat.root_lba;
    uint32_t left = fat.type == 32 ? fat.sec_per_clus : fat.root_secs;
    for (;;) {
        if (!left) {
            if (fat.type != 32) return 0;
            c = fat_next(c);
            if (fat_end(c)) return 0;
            lba = clus_lba(c);
            left = fat.sec_per_clus;
        }
        disk_read(lba++, 1, sec);
        left--;
        for (int i = 0; i < SECTOR; i += 32) {
            const uint8_t *e = sec + i;
            if (e[0] == 0) return 0;
            if (e[0] == 0xE5 || (e[11] & 0x0F) == 0x0F || (e[11] & 0x18)) continue; // free, long name, label, dir
            int same = 1;
            for (int k = 0; k < 11 && same; k++) {
                uint8_t ch = e[k];
                if (ch >= 'a' && ch <= 'z') ch -= 32;
                same = ch == (uint8_t)name83[k];
            }
            if (!same) continue;
            *clus = (uint32_t)rd16(e + 26) | (fat.type == 32 ? (uint32_t)rd16(e + 20) << 16 : 0);
            *size = rd32(e + 28);
            return 1;
        }
    }
}

// Reads a root directory file into newly allocated pages. A file that is not
// there stops the boot, unless it is optional: then the result is 0.
static uint8_t *read_file(const char *name83, const char *shown, uint32_t *size_out, int optional) {
    uint32_t clus, size;
    if (!fat_find(name83, &clus, &size)) {
        if (optional) return 0;
        con_puts("exs-boot: ");
        con_puts(shown);
        fail(" is not on the boot partition");
    }
    if (!size) return 0;
    uint32_t clus_bytes = fat.sec_per_clus * SECTOR;
    uint32_t nclus = (size + clus_bytes - 1) / clus_bytes;
    uint8_t *data = alloc_pages(PAGES((uint64_t)nclus * clus_bytes), 0);
    uint8_t *out = data;
    while (nclus) {
        if (fat_end(clus)) fail("a file on the boot partition is shorter than its size");
        // a run of consecutive clusters is one read
        uint32_t run = 1, last = clus;
        while (run < nclus) {
            uint32_t n = fat_next(last);
            if (n != last + 1) break;
            last = n;
            run++;
        }
        disk_read(clus_lba(clus), run * fat.sec_per_clus, out);
        out += run * clus_bytes;
        nclus -= run;
        clus = fat_next(last);
    }
    *size_out = size;
    return data;
}

// --- kernel loading -------------------------------------------------------------

// Copies the kernel's PT_LOAD segments into one physically contiguous block.
// Returns the block's physical address; *vbase/*span describe its virtual range.
static uint32_t load_kernel(const uint8_t *elf, uint32_t size, uint64_t *entry, uint64_t *vbase,
                            uint64_t *span) {
    const Elf64_Ehdr *eh = (const Elf64_Ehdr *)elf;
    if (size < sizeof(*eh) || eh->e_magic != ELF_MAGIC || eh->e_class != ELFCLASS64 ||
        eh->e_machine != EM_X86_64)
        fail("kernel.elf is not an x86_64 ELF64 file");

    uint64_t lo = ~0ULL, hi = 0;
    for (int i = 0; i < eh->e_phnum; i++) {
        const Elf64_Phdr *ph = (const Elf64_Phdr *)(elf + (uint32_t)eh->e_phoff + i * eh->e_phentsize);
        if (ph->p_type != PT_LOAD) continue;
        if (ph->p_vaddr < lo) lo = ph->p_vaddr;
        if (ph->p_vaddr + ph->p_memsz > hi) hi = ph->p_vaddr + ph->p_memsz;
    }
    if (hi == 0 || lo < KERNEL_VBASE) fail("kernel.elf has no loadable segments above KERNEL_VBASE");
    lo &= ~(PAGE_SIZE - 1);

    uint64_t pages = PAGES(hi - lo);
    uint8_t *phys = alloc_pages(pages, 1);
    for (int i = 0; i < eh->e_phnum; i++) {
        const Elf64_Phdr *ph = (const Elf64_Phdr *)(elf + (uint32_t)eh->e_phoff + i * eh->e_phentsize);
        if (ph->p_type != PT_LOAD) continue;
        if (ph->p_offset + ph->p_filesz > size) fail("kernel.elf is cut short");
        memcpy(phys + (uint32_t)(ph->p_vaddr - lo), elf + (uint32_t)ph->p_offset, (size_t)ph->p_filesz);
    }
    *entry = eh->e_entry;
    *vbase = lo;
    *span = pages * PAGE_SIZE;
    return (uint32_t)phys;
}

// --- command line and safe mode ------------------------------------------------

static void read_cmdline(char *out) {
    uint32_t size, n = 0;
    uint8_t *text = read_file("CMDLINE    ", "\\cmdline", &size, 1);
    if (text)
        while (n < size && n < BOOT_CMDLINE_MAX - 1 && text[n] >= ' ' && text[n] < 127) {
            out[n] = (char)text[n];
            n++;
        }
    out[n] = 0;
}

static void cmdline_add(char *cmdline, const char *word) {
    uint32_t n = 0, w = 0;
    while (cmdline[n]) n++;
    while (word[w]) w++;
    if (n + 1 + w >= BOOT_CMDLINE_MAX) return;
    if (n) cmdline[n++] = ' ';
    memcpy(cmdline + n, word, w + 1);
}

// As on UEFI: Shift held asks for safe mode, Ctrl held for the text console,
// and S or T typed do the same. The BIOS always knows which modifier keys
// are down, so the loader looks a few times while it loads and never waits.
static const char *safe_asked; // "Shift held" or "S pressed", 0 when neither
static const char *text_asked; // "Ctrl held" or "T pressed", 0 when neither

static void keys_poll(void) {
    struct rmregs r;
    for (int n = 0; n < 64; n++) { // typed keys
        zero_regs(&r);
        r.eax = 0x0100;
        bios_int(0x16, &r);
        if (r.eflags & EFLAGS_ZF) break;
        zero_regs(&r);
        bios_int(0x16, &r);
        char ch = (char)(r.eax & 0xFF);
        if ((ch == 's' || ch == 'S') && !safe_asked) safe_asked = "S pressed";
        if ((ch == 't' || ch == 'T') && !text_asked) text_asked = "T pressed";
    }
    zero_regs(&r); // held keys: bit 0 right Shift, 1 left Shift, 2 Ctrl
    r.eax = 0x0200;
    bios_int(0x16, &r);
    if (r.eax & 0x03) safe_asked = "Shift held";
    if (r.eax & 0x04) text_asked = "Ctrl held";
}

// --- framebuffer: a VESA (VBE) graphics mode ---------------------------------

struct vbe_info {
    char signature[4];
    uint16_t version;
    uint32_t oem;
    uint32_t caps;
    uint32_t modes; // segment:offset of the mode list
    uint16_t memory;
    uint8_t rest[492];
} __attribute__((packed));

static struct vbe_info vbe_info __attribute__((aligned(16)));
static uint8_t mode_info[256] __attribute__((aligned(16)));
static uint8_t edid[128] __attribute__((aligned(16)));

static int vbe_call(uint32_t ax, uint32_t bx, uint32_t cx, void *buf) {
    struct rmregs r;
    zero_regs(&r);
    r.eax = ax;
    r.ebx = bx;
    r.ecx = cx;
    r.es = SEG(buf);
    r.edi = OFF(buf);
    bios_int(0x10, &r);
    return (r.eax & 0xFFFF) == 0x004F;
}

// The screen's own resolution from its EDID, when the BIOS can read it.
static void preferred_size(uint32_t *w, uint32_t *h) {
    static const uint8_t header[8] = {0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0};
    *w = *h = 0;
    if (!vbe_call(0x4F15, 1, 0, edid) || !bytes_eq(edid, header, 8)) return;
    const uint8_t *d = edid + 54; // first detailed timing: the preferred mode
    if (!rd16(d)) return;
    *w = d[2] | (uint32_t)(d[4] & 0xF0) << 4;
    *h = d[5] | (uint32_t)(d[7] & 0xF0) << 4;
}

// A 32-bit direct colour mode with a linear framebuffer: the screen's own
// resolution if the BIOS has it, else 1280x800 (what OVMF gives the UEFI
// loader in QEMU), else 1024x768, else the largest up to 1920x1200.
static void setup_framebuffer(struct framebuffer64 *fb) {
    memcpy(vbe_info.signature, "VBE2", 4);
    if (!vbe_call(0x4F00, 0, 0, &vbe_info) || !bytes_eq(vbe_info.signature, "VESA", 4))
        fail("no VESA BIOS extensions (VBE) for graphics");
    uint16_t modes[256];
    int nmodes = 0;
    const uint16_t *list = (const uint16_t *)((vbe_info.modes >> 16) * 16 + (vbe_info.modes & 0xFFFF));
    while (nmodes < 256 && list[nmodes] != 0xFFFF) {
        modes[nmodes] = list[nmodes];
        nmodes++;
    }
    uint32_t want_w, want_h;
    preferred_size(&want_w, &want_h);

    int best = -1;
    uint32_t best_score = 0;
    for (int i = 0; i < nmodes; i++) {
        if (!vbe_call(0x4F01, 0, modes[i], mode_info)) continue;
        uint16_t attr = rd16(mode_info);
        if ((attr & 0x99) != 0x99) continue; // supported, colour, graphics, linear framebuffer
        if (mode_info[0x19] != 32 || mode_info[0x1B] != 6) continue; // 32 bpp, direct colour
        uint32_t w = rd16(mode_info + 0x12), h = rd16(mode_info + 0x14), score;
        if (w == want_w && h == want_h) score = 0xFFFFFFFF;
        else if (w == 1280 && h == 800) score = 0xFFFFFFFE;
        else if (w == 1024 && h == 768) score = 0xFFFFFFFD;
        else if (w <= 1920 && h <= 1200) score = w * h;
        else continue;
        if (score > best_score) {
            best_score = score;
            best = i;
        }
    }
    if (best < 0) fail("no 32-bit VESA graphics mode with a linear framebuffer");
    vbe_call(0x4F01, 0, modes[best], mode_info);
    fb->phys = rd32(mode_info + 0x28);
    fb->width = rd16(mode_info + 0x12);
    fb->height = rd16(mode_info + 0x14);
    fb->pitch = vbe_info.version >= 0x300 ? rd16(mode_info + 0x32) : rd16(mode_info + 0x10);
    fb->bpp = 32;
    fb->red_shift = mode_info[0x20];
    fb->green_shift = mode_info[0x22];
    fb->blue_shift = mode_info[0x24];
    if (!vbe_call(0x4F02, modes[best] | 0x4000, 0, mode_info)) fail("the VESA graphics mode could not be set");
    graphics = 1;
}

// Boot progress marks, as the UEFI loader draws them (top row, right to left):
// red (about to start the kernel), orange (memory map built), green (kernel
// page tables ready); the kernel adds blue on entry.
static void boot_mark(const struct framebuffer64 *fb, int slot, uint32_t rgb) {
    if (fb->phys + (uint64_t)fb->pitch * fb->height > 0xFFFFFFFFULL) return;
    uint32_t px = ((rgb >> 16 & 0xFF) << fb->red_shift) | ((rgb >> 8 & 0xFF) << fb->green_shift) |
                  ((rgb & 0xFF) << fb->blue_shift);
    uint32_t x0 = fb->width - 20 * (slot + 1);
    for (uint32_t y = 4; y < 20; y++) {
        uint32_t *line = (uint32_t *)(uint32_t)(fb->phys + y * fb->pitch);
        for (uint32_t x = x0; x < x0 + 16; x++) line[x] = px;
    }
}

// --- ACPI ------------------------------------------------------------------------

static uint32_t scan_rsdp(uint32_t from, uint32_t to) {
    for (uint32_t a = from; a + 20 <= to; a += 16) {
        const uint8_t *p = (const uint8_t *)a;
        if (!bytes_eq(p, "RSD PTR ", 8)) continue;
        uint8_t sum = 0;
        for (int i = 0; i < 20; i++) sum += p[i];
        if (!sum) return a;
    }
    return 0;
}

// The RSDP is in the first KiB of the EBDA or in the BIOS area at 0xE0000.
static uint32_t find_rsdp(void) {
    uint32_t ebda = (uint32_t)*(volatile uint16_t *)0x40E << 4, found = 0;
    if (ebda >= 0x80000 && ebda < 0xA0000) found = scan_rsdp(ebda, ebda + 1024);
    return found ? found : scan_rsdp(0xE0000, 0x100000);
}

// --- page tables (as boot/main.c builds them) ------------------------------------

static uint8_t *pt_pool;
static uint32_t pt_pool_left;

static uint64_t *pt_alloc(void) {
    if (!pt_pool_left) fail("page table pool exhausted");
    uint64_t *p = (uint64_t *)pt_pool;
    pt_pool += PAGE_SIZE;
    pt_pool_left--;
    return p; // pool is pre-zeroed
}

static uint64_t *pt_next(uint64_t *table, int idx) {
    if (!(table[idx] & PTE_P)) table[idx] = (uint32_t)pt_alloc() | PTE_P | PTE_RW;
    return (uint64_t *)(uint32_t)(table[idx] & PTE_ADDR);
}

static void map_2m(uint64_t *pml4, uint64_t virt, uint64_t phys) {
    uint64_t *pdpt = pt_next(pml4, (virt >> 39) & 511);
    uint64_t *pd = pt_next(pdpt, (virt >> 30) & 511);
    pd[(virt >> 21) & 511] = phys | PTE_P | PTE_RW | PTE_PS;
}

static void map_4k(uint64_t *pml4, uint64_t virt, uint64_t phys) {
    uint64_t *pdpt = pt_next(pml4, (virt >> 39) & 511);
    uint64_t *pd = pt_next(pdpt, (virt >> 30) & 511);
    uint64_t *pt = pt_next(pd, (virt >> 21) & 511);
    pt[(virt >> 12) & 511] = phys | PTE_P | PTE_RW;
}

// Highest physical address the direct map covers: all RAM-like memory and the
// framebuffer, and never less than 4 GiB (the local APIC, IOAPIC, low MMIO).
static uint64_t compute_phys_top(const struct framebuffer64 *fb) {
    uint64_t top = 4 * GiB;
    for (int i = 0; i < e820_count; i++) {
        uint32_t t = e820[i].type;
        if (t != 1 && t != 3 && t != 4 && t != 5) continue;
        uint64_t end = e820[i].base + e820[i].length;
        if (end > top) top = end;
    }
    uint64_t fb_end = fb->phys + (uint64_t)fb->pitch * fb->height;
    if (fb_end > top) top = fb_end;
    top = (top + GiB - 1) & ~(GiB - 1);
    if (top > 512 * GiB) top = 512 * GiB;
    return top;
}

static uint64_t *build_page_tables(uint64_t phys_top, uint64_t kphys, uint64_t kvbase, uint64_t kspan) {
    uint64_t gibs = phys_top >> 30;
    uint64_t kernel_pts = kspan / (512 * PAGE_SIZE) + 2;
    uint64_t pages = 1 + 2 * (1 + gibs) + 2 + kernel_pts + 4;
    pt_pool = alloc_pages(pages, 1);
    pt_pool_left = (uint32_t)pages;

    uint64_t *pml4 = pt_alloc();
    for (uint64_t a = 0; a < phys_top; a += MiB2) {
        map_2m(pml4, a, a);             // identity, so the loader survives the switch to long mode
        map_2m(pml4, HHDM_BASE + a, a); // direct map for the kernel
    }
    for (uint64_t off = 0; off < kspan; off += PAGE_SIZE) map_4k(pml4, kvbase + off, kphys + off);
    return pml4;
}

// --- the memory map for the kernel ------------------------------------------------

static uint32_t convert_type(uint32_t t) {
    switch (t) {
    case 1: return MEM_USABLE;
    case 3: return MEM_ACPI_RECLAIMABLE;
    case 4: return MEM_ACPI_NVS;
    case 5: return MEM_BAD;
    default: return MEM_RESERVED;
    }
}

static uint32_t add_region(struct mem_region *out, uint32_t n, uint32_t cap, uint64_t base, uint64_t end,
                           uint32_t type) {
    if (end <= base) return n;
    if (n && out[n - 1].type == type && out[n - 1].base + out[n - 1].length == base) {
        out[n - 1].length += end - base;
        return n;
    }
    if (n == cap) return n;
    out[n].base = base;
    out[n].length = end - base;
    out[n].type = type;
    out[n]._pad = 0;
    return n + 1;
}

// The BIOS map, with what the loader allocated (heap_start..heap_end)
// as bootloader-reclaimable and the kernel image in it as the kernel's.
// Usable memory is trimmed to whole pages.
static uint32_t build_mmap(struct mem_region *out, uint32_t cap, uint64_t kphys, uint64_t kspan,
                           uint64_t used_end) {
    uint32_t n = 0;
    for (int i = 0; i < e820_count; i++) {
        uint64_t base = e820[i].base, end = base + e820[i].length;
        uint32_t type = convert_type(e820[i].type);
        if (type != MEM_USABLE) {
            n = add_region(out, n, cap, base, end, type);
            continue;
        }
        base = (base + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
        end &= ~(PAGE_SIZE - 1);
        // cut points: the allocations and the kernel inside them
        uint64_t cuts[6] = {base, heap_start, kphys, kphys + kspan, used_end, end};
        for (int c = 1; c < 5; c++) {
            if (cuts[c] < base) cuts[c] = base;
            if (cuts[c] > end) cuts[c] = end;
        }
        for (int c = 0; c < 5; c++) {
            uint32_t t = type;
            if (cuts[c] >= kphys && cuts[c] < kphys + kspan) t = MEM_KERNEL;
            else if (cuts[c] >= heap_start && cuts[c] < used_end) t = MEM_BOOTLOADER_RECLAIMABLE;
            n = add_region(out, n, cap, cuts[c], cuts[c + 1], t);
        }
    }
    return n;
}

// --- main ---------------------------------------------------------------------------

void loader_main(uint32_t drive) {
    boot_drive_id = (uint8_t)drive;
    serial_init();
    con_puts("\nexs-boot: BIOS loader\n");
    con_puts("exs-boot: hold Shift for safe mode, Ctrl for the text console\n");
    keys_poll();

    read_e820();
    heap_init();
    detect_sector_size();
    if (drive_sector != SECTOR) con_puts("exs-boot: booted from a CD\n");
    fat_init(find_partition());

    con_puts("exs-boot: loading \\kernel.elf\n");
    uint32_t file_size;
    uint8_t *file = read_file("KERNEL  ELF", "\\kernel.elf", &file_size, 0);
    if (!file) fail("kernel.elf is empty");
    uint64_t entry, kvbase, kspan;
    uint64_t kphys = load_kernel(file, file_size, &entry, &kvbase, &kspan);

    keys_poll();
    con_puts("exs-boot: loading \\initrd.tar\n");
    uint32_t initrd_size = 0;
    uint8_t *initrd = read_file("INITRD  TAR", "\\initrd.tar", &initrd_size, 0);

    struct boot_info64 *bi = alloc_pages(1, 1);
    bi->initrd_phys = (uint32_t)initrd; // in the loader's memory: bootloader-reclaimable
    bi->initrd_size = initrd_size;
    bi->magic = BOOT_MAGIC;
    read_cmdline(bi->cmdline);
    keys_poll();
    if (safe_asked) {
        cmdline_add(bi->cmdline, "safe");
        con_puts("exs-boot: ");
        con_puts(safe_asked);
        con_puts(", starting in safe mode\n");
    }
    if (text_asked) {
        cmdline_add(bi->cmdline, "text");
        con_puts("exs-boot: ");
        con_puts(text_asked);
        con_puts(", starting on the text console\n");
    }

    setup_framebuffer(&bi->fb);
    bi->rsdp_phys = find_rsdp();
    bi->kernel_phys = kphys;
    bi->kernel_size = kspan;
    bi->phys_top = compute_phys_top(&bi->fb);
    bi->fb.virt = HHDM_BASE + bi->fb.phys;

    uint64_t *pml4 = build_page_tables(bi->phys_top, kphys, kvbase, kspan);
    con_puts("exs-boot: screen ");
    con_putdec(bi->fb.width);
    con_puts("x");
    con_putdec(bi->fb.height);
    con_puts(" at ");
    con_puthex(bi->fb.phys);
    con_puts(", memory top ");
    con_putdec((uint32_t)(bi->phys_top >> 30));
    con_puts(" GiB\n");

    uint32_t cap = (uint32_t)e820_count * 5 + 4;
    struct mem_region *regions = alloc_pages(PAGES(cap * sizeof(struct mem_region)), 1);
    bi->mmap_count = build_mmap(regions, cap, kphys, kspan, heap_next);
    bi->mmap = HHDM_BASE + (uint32_t)regions;

    con_puts("exs-boot: starting kernel\n");
    boot_mark(&bi->fb, 0, 0xE04040);
    boot_mark(&bi->fb, 1, 0xE08020);
    boot_mark(&bi->fb, 3, 0x40C040);
    enter_kernel((uint32_t)pml4, entry, HHDM_BASE + (uint32_t)bi);
}
