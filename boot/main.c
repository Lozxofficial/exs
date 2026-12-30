// exs UEFI loader.
//
// Loads \kernel.elf from the boot volume, sets up a framebuffer, builds the
// kernel's initial page tables, exits boot services and jumps to the kernel.
// The kernel command line is the first line of \cmdline, if that file is
// there, with "safe" added when Shift is held while it loads (safe mode) and
// "text" when Ctrl is (the text console instead of the desktop).
// See include/bootinfo.h for the memory layout handed to the kernel.
//
// The same loader is built for PCs (BOOTX64.EFI) and 64-bit ARM
// (BOOTAA64.EFI); what differs is the page table format and the final switch
// into the kernel's tables (the #if defined(__aarch64__) parts).
#include "efi.h"
#include "../include/bootinfo.h"
#include "../include/elf.h"

#if defined(__aarch64__)
#define HALT() __asm__ volatile("wfi")
#else
#define HALT() __asm__ volatile("hlt")
#endif

#define PAGE_SIZE 4096ULL
#define PAGES(n) (((n) + PAGE_SIZE - 1) / PAGE_SIZE)
#define GiB (1ULL << 30)
#define MiB2 (2ULL << 20)

#define PTE_P  (1ULL << 0)
#define PTE_RW (1ULL << 1)
#define PTE_PS (1ULL << 7)
#define PTE_ADDR 0x000FFFFFFFFFF000ULL

static EFI_SYSTEM_TABLE *ST;
static EFI_BOOT_SERVICES *BS;

// The compiler may emit calls to these even in freestanding code.
void *memset(void *d, int c, size_t n) {
    uint8_t *p = d;
    while (n--) *p++ = (uint8_t)c;
    return d;
}

void *memcpy(void *d, const void *s, size_t n) {
    uint8_t *dp = d;
    const uint8_t *sp = s;
    while (n--) *dp++ = *sp++;
    return d;
}

static int guid_eq(const EFI_GUID *a, const EFI_GUID *b) {
    const uint8_t *x = (const uint8_t *)a, *y = (const uint8_t *)b;
    for (int i = 0; i < 16; i++)
        if (x[i] != y[i]) return 0;
    return 1;
}

// --- console output (before ExitBootServices only) -------------------------

static void con_puts(const char *s) {
    CHAR16 buf[128];
    while (*s) {
        int n = 0;
        while (*s && n < 126) {
            if (*s == '\n') buf[n++] = '\r';
            buf[n++] = (CHAR16)*s++;
        }
        buf[n] = 0;
        ST->ConOut->OutputString(ST->ConOut, buf);
    }
}

static void con_puthex(uint64_t v) {
    char buf[19] = "0x";
    for (int i = 0; i < 16; i++) buf[2 + i] = "0123456789abcdef"[(v >> (60 - 4 * i)) & 0xF];
    buf[18] = 0;
    con_puts(buf);
}

static void con_putdec(uint64_t v) {
    char buf[21];
    int i = 20;
    buf[i] = 0;
    do buf[--i] = (char)('0' + v % 10);
    while (v /= 10);
    con_puts(buf + i);
}

static void fail(const char *what, EFI_STATUS st) {
    con_puts("exs-boot: error: ");
    con_puts(what);
    con_puts(" (status ");
    con_puthex(st);
    con_puts(")\nHalting.\n");
    for (;;) HALT();
}

#define CHECK(expr, what)                  \
    do {                                   \
        EFI_STATUS _s = (expr);            \
        if (EFI_ERROR(_s)) fail(what, _s); \
    } while (0)

static void *alloc_pages(uint64_t pages, uint32_t type) {
    EFI_PHYSICAL_ADDRESS addr = 0;
    CHECK(BS->AllocatePages(AllocateAnyPages, type, pages, &addr), "AllocatePages");
    memset((void *)addr, 0, pages * PAGE_SIZE);
    return (void *)addr;
}

// --- kernel loading ---------------------------------------------------------

// Reads a file from the boot volume into pool memory. A file that is not
// there stops the boot, unless it is optional: then the result is 0.
static void *read_file(EFI_HANDLE image, const CHAR16 *path, uint64_t *size_out, int optional) {
    EFI_GUID li_guid = EFI_LOADED_IMAGE_PROTOCOL_GUID;
    EFI_GUID fs_guid = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
    EFI_GUID info_guid = EFI_FILE_INFO_GUID;
    EFI_LOADED_IMAGE_PROTOCOL *li;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs;
    EFI_FILE_PROTOCOL *root, *file;

    CHECK(BS->HandleProtocol(image, &li_guid, (void **)&li), "loaded image protocol");
    CHECK(BS->HandleProtocol(li->DeviceHandle, &fs_guid, (void **)&fs), "boot volume filesystem");
    CHECK(fs->OpenVolume(fs, &root), "open boot volume");
    EFI_STATUS st = root->Open(root, &file, path, EFI_FILE_MODE_READ, 0);
    if (EFI_ERROR(st) && optional) {
        root->Close(root);
        return 0;
    }
    CHECK(st, "open file on boot volume");

    uint8_t info_buf[256];
    UINTN info_size = sizeof(info_buf);
    CHECK(file->GetInfo(file, &info_guid, &info_size, info_buf), "kernel file info");
    UINTN size = ((EFI_FILE_INFO *)info_buf)->FileSize;
    if (!size && optional) { // nothing to read (and firmware may refuse an empty allocation)
        file->Close(file);
        root->Close(root);
        return 0;
    }

    void *data;
    CHECK(BS->AllocatePool(EfiLoaderData, size, &data), "allocate kernel file buffer");
    CHECK(file->Read(file, &size, data), "read kernel");
    file->Close(file);
    root->Close(root);
    *size_out = size;
    return data;
}

// Copies the kernel's PT_LOAD segments into one physically contiguous block.
// Returns the block's physical address; *vbase/*span describe its virtual range.
static uint64_t load_kernel(const uint8_t *elf, uint64_t size, uint64_t *entry,
                            uint64_t *vbase, uint64_t *span) {
    const Elf64_Ehdr *eh = (const Elf64_Ehdr *)elf;
    if (size < sizeof(*eh) || eh->e_magic != ELF_MAGIC || eh->e_class != ELFCLASS64 ||
        eh->e_machine != EM_NATIVE)
#if defined(__aarch64__)
        fail("kernel.elf is not an AArch64 ELF64 file", 0);
#else
        fail("kernel.elf is not an x86_64 ELF64 file", 0);
#endif

    uint64_t lo = ~0ULL, hi = 0;
    for (int i = 0; i < eh->e_phnum; i++) {
        const Elf64_Phdr *ph = (const Elf64_Phdr *)(elf + eh->e_phoff + i * eh->e_phentsize);
        if (ph->p_type != PT_LOAD) continue;
        if (ph->p_vaddr < lo) lo = ph->p_vaddr;
        if (ph->p_vaddr + ph->p_memsz > hi) hi = ph->p_vaddr + ph->p_memsz;
    }
    if (hi == 0 || lo < KERNEL_VBASE) fail("kernel.elf has no loadable segments above KERNEL_VBASE", 0);
    lo &= ~(PAGE_SIZE - 1);

    uint64_t pages = PAGES(hi - lo);
    uint8_t *phys = alloc_pages(pages, EfiLoaderData);
    for (int i = 0; i < eh->e_phnum; i++) {
        const Elf64_Phdr *ph = (const Elf64_Phdr *)(elf + eh->e_phoff + i * eh->e_phentsize);
        if (ph->p_type != PT_LOAD) continue;
        memcpy(phys + (ph->p_vaddr - lo), elf + ph->p_offset, ph->p_filesz);
        // the rest (.bss) is already zeroed by alloc_pages
    }
    *entry = eh->e_entry;
    *vbase = lo;
    *span = pages * PAGE_SIZE;
    return (uint64_t)phys;
}

// --- command line and safe mode ------------------------------------------------

// The kernel command line (include/bootinfo.h): the first line of \cmdline on
// the boot volume, if there is one.
static void read_cmdline(EFI_HANDLE image, char *out) {
    uint64_t size, n = 0;
    uint8_t *text = read_file(image, u"\\cmdline", &size, 1);
    if (text) {
        while (n < size && n < BOOT_CMDLINE_MAX - 1 && text[n] >= ' ' && text[n] < 127) {
            out[n] = (char)text[n];
            n++;
        }
        BS->FreePool(text);
    }
    out[n] = 0;
}

static void cmdline_add(char *cmdline, const char *word) {
    uint64_t n = 0, w = 0;
    while (cmdline[n]) n++;
    while (word[w]) w++;
    if (n + 1 + w >= BOOT_CMDLINE_MAX) return;
    if (n) cmdline[n++] = ' ';
    memcpy(cmdline + n, word, w + 1);
}

// Safe mode is asked for by holding Shift while exs starts, and the text
// console instead of the desktop by holding Ctrl (both: safe mode on the text
// console). The firmware tells us which modifier keys are down with every
// read of the keyboard, key or no key, so the loader looks a few times while
// it loads the kernel and never has to wait. Firmware that does not say (no
// extended keyboard protocol, or one that never marks the Shift state valid)
// gets a prompt and a second to press S or T instead.
static EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL *keys_ex;
static int shift_known;        // the firmware reports the state of Shift and Ctrl
static const char *safe_asked; // "Shift held" or "S pressed", 0 when neither
static const char *text_asked; // "Ctrl held" or "T pressed", 0 when neither

// A typed key: S asks for safe mode and T for the text console.
static void key_typed(uint16_t ch) {
    if ((ch == 's' || ch == 'S') && !safe_asked) safe_asked = "S pressed";
    if ((ch == 't' || ch == 'T') && !text_asked) text_asked = "T pressed";
}

static void keys_init(void) {
    EFI_GUID ex_guid = EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_GUID;
    if (EFI_ERROR(BS->HandleProtocol(ST->ConsoleInHandle, &ex_guid, (void **)&keys_ex))) keys_ex = 0;
    if (keys_ex) {
        // some firmware only reports a held modifier once asked to
        uint8_t state = EFI_TOGGLE_STATE_VALID | EFI_KEY_STATE_EXPOSED;
        keys_ex->SetState(keys_ex, &state);
    }
}

// Reads what the keyboard has to say: every waiting key, and the Shift state.
static void keys_poll(void) {
    if (keys_ex) {
        for (int n = 0; n < 64; n++) {
            EFI_KEY_DATA k;
            memset(&k, 0, sizeof(k));
            EFI_STATUS st = keys_ex->ReadKeyStrokeEx(keys_ex, &k);
            uint32_t shift = k.KeyState.KeyShiftState;
            if (shift & EFI_SHIFT_STATE_VALID) {
                shift_known = 1;
                if (shift & (EFI_LEFT_SHIFT_PRESSED | EFI_RIGHT_SHIFT_PRESSED)) safe_asked = "Shift held";
                if (shift & (EFI_LEFT_CONTROL_PRESSED | EFI_RIGHT_CONTROL_PRESSED)) text_asked = "Ctrl held";
            }
            if (EFI_ERROR(st)) break;
            key_typed(k.Key.UnicodeChar);
        }
    } else if (ST->ConIn) {
        EFI_INPUT_KEY key;
        for (int n = 0; n < 64 && !EFI_ERROR(ST->ConIn->ReadKeyStroke(ST->ConIn, &key)); n++)
            key_typed(key.UnicodeChar);
    }
}

// The last look before the kernel starts; safe_asked and text_asked then say
// what was asked for. Where the firmware does not report held keys, this is
// the prompt and the wait for S and T: after one of the two there is a little
// longer for the other, so that both can be asked for without holding up a
// boot with one.
#define BOOT_KEY_WAIT_MS 1000
#define BOOT_KEY_MORE_MS 300
static void keys_last_look(void) {
    keys_poll();
    if (shift_known) return;
    con_puts("exs-boot: press S for safe mode, T for the text console\n");
    for (int left = BOOT_KEY_WAIT_MS; left > 0 && !(safe_asked && text_asked); left -= 10) {
        if ((safe_asked || text_asked) && left > BOOT_KEY_MORE_MS) left = BOOT_KEY_MORE_MS;
        BS->Stall(10 * 1000);
        keys_poll();
    }
}

// --- framebuffer -------------------------------------------------------------

static uint8_t mask_shift(uint32_t mask) {
    uint8_t s = 0;
    while (mask && !(mask & 1)) {
        mask >>= 1;
        s++;
    }
    return s;
}

static void setup_framebuffer(struct framebuffer *fb) {
    EFI_GUID gop_guid = EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;
    EFI_GRAPHICS_OUTPUT_PROTOCOL *gop;
    CHECK(BS->LocateProtocol(&gop_guid, 0, (void **)&gop), "no graphics output (GOP)");

    EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *info = gop->Mode->Info;
    fb->phys = gop->Mode->FrameBufferBase;
    fb->width = info->HorizontalResolution;
    fb->height = info->VerticalResolution;
    fb->pitch = info->PixelsPerScanLine * 4;
    fb->bpp = 32;
    switch (info->PixelFormat) {
    case PixelRedGreenBlueReserved8BitPerColor:
        fb->red_shift = 0, fb->green_shift = 8, fb->blue_shift = 16;
        break;
    case PixelBlueGreenRedReserved8BitPerColor:
        fb->red_shift = 16, fb->green_shift = 8, fb->blue_shift = 0;
        break;
    case PixelBitMask:
        fb->red_shift = mask_shift(info->PixelInformation.RedMask);
        fb->green_shift = mask_shift(info->PixelInformation.GreenMask);
        fb->blue_shift = mask_shift(info->PixelInformation.BlueMask);
        break;
    default:
        fail("display has no linear framebuffer", 0);
    }
}

// Boot progress marks: small squares along the top right of the screen, so a
// machine that stops after the text console is gone still shows how far it
// got. Top row, right to left: red (about to exit boot services), orange
// (memory map read), yellow (boot services exited), green (kernel page tables
// loaded); the kernel adds blue on entry. A second row gets a magenta square
// for each failed ExitBootServices and cyan if reading the memory map failed.
static void boot_mark_row(const struct framebuffer *fb, uint64_t base, int row, int slot, uint32_t rgb) {
    uint32_t px = ((rgb >> 16 & 0xFF) << fb->red_shift) | ((rgb >> 8 & 0xFF) << fb->green_shift) |
                  ((rgb & 0xFF) << fb->blue_shift);
    uint32_t x0 = fb->width - 20 * (slot + 1);
    for (uint32_t y = 4 + 20 * (uint32_t)row; y < 20 + 20 * (uint32_t)row; y++) {
        uint32_t *line = (uint32_t *)(base + (uint64_t)y * fb->pitch);
        for (uint32_t x = x0; x < x0 + 16; x++) line[x] = px;
    }
}

static void boot_mark(const struct framebuffer *fb, uint64_t base, int slot, uint32_t rgb) {
    boot_mark_row(fb, base, 0, slot, rgb);
}

static uint64_t find_rsdp(void) {
    EFI_GUID acpi2 = EFI_ACPI_20_TABLE_GUID, acpi1 = EFI_ACPI_10_TABLE_GUID;
    uint64_t found = 0;
    for (UINTN i = 0; i < ST->NumberOfTableEntries; i++) {
        EFI_CONFIGURATION_TABLE *t = &ST->ConfigurationTable[i];
        if (guid_eq(&t->VendorGuid, &acpi2)) return (uint64_t)t->VendorTable;
        if (guid_eq(&t->VendorGuid, &acpi1)) found = (uint64_t)t->VendorTable;
    }
    return found;
}

// --- page tables -------------------------------------------------------------

static uint8_t *pt_pool;
static uint64_t pt_pool_left;

static uint64_t *pt_alloc(void) {
    if (!pt_pool_left) fail("page table pool exhausted", 0);
    uint64_t *p = (uint64_t *)pt_pool;
    pt_pool += PAGE_SIZE;
    pt_pool_left--;
    return p; // pool is pre-zeroed
}

#if !defined(__aarch64__)
static uint64_t *pt_next(uint64_t *table, int idx) {
    if (!(table[idx] & PTE_P)) table[idx] = (uint64_t)pt_alloc() | PTE_P | PTE_RW;
    return (uint64_t *)(table[idx] & PTE_ADDR);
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
#endif

// Highest physical address that should be reachable through the HHDM:
// all RAM-like regions plus the framebuffer, and never less than 4 GiB so the
// local APIC, IOAPIC and other low MMIO are covered.
static uint64_t compute_phys_top(const struct framebuffer *fb) {
    UINTN size = 0, key, dsize;
    uint32_t dver;
    BS->GetMemoryMap(&size, 0, &key, &dsize, &dver);
    size += 4 * dsize;
    uint8_t *buf;
    CHECK(BS->AllocatePool(EfiLoaderData, size, (void **)&buf), "allocate memory map");
    CHECK(BS->GetMemoryMap(&size, (EFI_MEMORY_DESCRIPTOR *)buf, &key, &dsize, &dver), "GetMemoryMap");

    uint64_t top = 4 * GiB;
    for (UINTN off = 0; off < size; off += dsize) {
        EFI_MEMORY_DESCRIPTOR *d = (EFI_MEMORY_DESCRIPTOR *)(buf + off);
        if (d->Type == EfiMemoryMappedIO || d->Type == EfiMemoryMappedIOPortSpace ||
            d->Type == EfiReservedMemoryType)
            continue;
        uint64_t end = d->PhysicalStart + d->NumberOfPages * PAGE_SIZE;
        if (end > top) top = end;
    }
    BS->FreePool(buf);
    uint64_t fb_end = fb->phys + (uint64_t)fb->pitch * fb->height;
    if (fb_end > top) top = fb_end;
    top = (top + GiB - 1) & ~(GiB - 1);
    if (top > 512 * GiB) top = 512 * GiB; // one PDPT per mapping is enough for now
    return top;
}

#if defined(__aarch64__)
// ARM: the kernel half is a separate table (TTBR1). It gets the direct map of
// all memory the firmware reports (2 MiB blocks), the framebuffer and the
// kernel image; the loader keeps running on the firmware's identity map
// (TTBR0) until the kernel replaces it.
#define D_VALID 1ULL
#define D_TABLE 2ULL
#define D_AF (1ULL << 10)
#define D_SH_INNER (3ULL << 8)
#define D_ADDR 0x0000FFFFFFFFF000ULL
static uint64_t wb_attr; // the MAIR index the firmware uses for write-back memory

static uint64_t *arm_next(uint64_t *t, int idx) {
    if (!(t[idx] & D_VALID)) t[idx] = (uint64_t)pt_alloc() | D_VALID | D_TABLE;
    return (uint64_t *)(t[idx] & D_ADDR);
}

static void arm_map_2m(uint64_t *l0, uint64_t virt, uint64_t phys) {
    uint64_t *l1 = arm_next(l0, (virt >> 39) & 511);
    uint64_t *l2 = arm_next(l1, (virt >> 30) & 511);
    l2[(virt >> 21) & 511] = phys | D_VALID | D_AF | D_SH_INNER | (wb_attr << 2);
}

static void arm_map_4k(uint64_t *l0, uint64_t virt, uint64_t phys) {
    uint64_t *l1 = arm_next(l0, (virt >> 39) & 511);
    uint64_t *l2 = arm_next(l1, (virt >> 30) & 511);
    uint64_t *l3 = arm_next(l2, (virt >> 21) & 511);
    l3[(virt >> 12) & 511] = phys | D_VALID | D_TABLE | D_AF | D_SH_INNER | (wb_attr << 2);
}

static int ram_like(uint32_t type) {
    return type != EfiMemoryMappedIO && type != EfiMemoryMappedIOPortSpace && type != EfiReservedMemoryType &&
           type != EfiUnusableMemory;
}

static uint64_t *build_page_tables(uint64_t phys_top, uint64_t kphys, uint64_t kvbase, uint64_t kspan,
                                   const struct framebuffer *fb) {
    uint64_t mair;
    __asm__ volatile("mrs %0, mair_el1" : "=r"(mair));
    wb_attr = 8;
    for (uint64_t i = 0; i < 8; i++)
        if ((mair >> (8 * i) & 0xFF) == 0xFF) {
            wb_attr = i;
            break;
        }
    if (wb_attr == 8) fail("the firmware has no write-back memory type in MAIR_EL1", mair);

    UINTN size = 0, key, dsize;
    uint32_t dver;
    BS->GetMemoryMap(&size, 0, &key, &dsize, &dver);
    size += 8 * dsize;
    uint8_t *buf;
    CHECK(BS->AllocatePool(EfiLoaderData, size, (void **)&buf), "allocate memory map");
    CHECK(BS->GetMemoryMap(&size, (EFI_MEMORY_DESCRIPTOR *)buf, &key, &dsize, &dver), "GetMemoryMap");
    uint64_t ram = 0;
    for (UINTN off = 0; off < size; off += dsize) {
        EFI_MEMORY_DESCRIPTOR *d = (EFI_MEMORY_DESCRIPTOR *)(buf + off);
        if (ram_like(d->Type)) ram += d->NumberOfPages * PAGE_SIZE;
    }
    uint64_t fb_size = (uint64_t)fb->pitch * fb->height;
    uint64_t pages = 4 + 2 * ((ram + fb_size) / GiB + 8) + 2 * (kspan / (512 * PAGE_SIZE) + 2) + 16 +
                     (ram + fb_size) / (512 * MiB2) * 2;
    pt_pool = alloc_pages(pages, EfiLoaderData);
    pt_pool_left = pages;
    uint64_t *l0 = pt_alloc();

    // (the memory map is read again: allocating the pool may have changed it, and
    // what it added is mapped too, which does no harm)
    size += 8 * dsize;
    BS->FreePool(buf);
    CHECK(BS->AllocatePool(EfiLoaderData, size, (void **)&buf), "allocate memory map");
    CHECK(BS->GetMemoryMap(&size, (EFI_MEMORY_DESCRIPTOR *)buf, &key, &dsize, &dver), "GetMemoryMap");
    for (UINTN off = 0; off < size; off += dsize) {
        EFI_MEMORY_DESCRIPTOR *d = (EFI_MEMORY_DESCRIPTOR *)(buf + off);
        if (!ram_like(d->Type)) continue;
        uint64_t start = d->PhysicalStart & ~(MiB2 - 1), end = d->PhysicalStart + d->NumberOfPages * PAGE_SIZE;
        for (uint64_t a = start; a < end && a < phys_top; a += MiB2) arm_map_2m(l0, HHDM_BASE + a, a);
    }
    BS->FreePool(buf);
    for (uint64_t a = fb->phys & ~(MiB2 - 1); a < fb->phys + fb_size; a += MiB2) arm_map_2m(l0, HHDM_BASE + a, a);
    for (uint64_t off = 0; off < kspan; off += PAGE_SIZE) arm_map_4k(l0, kvbase + off, kphys + off);

    // The kernel was copied in through the data cache: make sure instruction
    // fetches see it.
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    uint64_t line = 4ULL << ((ctr >> 16) & 0xF);
    for (uint64_t a = kphys; a < kphys + kspan; a += line) __asm__ volatile("dc cvau, %0" ::"r"(a) : "memory");
    __asm__ volatile("dsb ish; ic iallu; dsb ish; isb" ::: "memory");
    return l0;
}

// After ExitBootServices: TTBR1 on, with 48-bit addresses and 4 KiB pages,
// leaving TTBR0 (the firmware's identity map, which this code runs on) alone.
static void enable_kernel_half(uint64_t *l0) {
    uint64_t tcr;
    __asm__ volatile("mrs %0, tcr_el1" : "=r"(tcr));
    tcr &= ~(0xFFFFULL << 16); // T1SZ, A1, EPD1, IRGN1, ORGN1, SH1, TG1
    tcr |= (16ULL << 16) | (1ULL << 24) | (1ULL << 26) | (3ULL << 28) | (2ULL << 30);
    __asm__ volatile("dsb ish; msr ttbr1_el1, %0; msr tcr_el1, %1; isb; tlbi vmalle1; dsb ish; isb"
                     ::"r"((uint64_t)l0), "r"(tcr) : "memory");
}
#else
static uint64_t *build_page_tables(uint64_t phys_top, uint64_t kphys, uint64_t kvbase, uint64_t kspan,
                                   const struct framebuffer *fb) {
    uint64_t gibs = phys_top / GiB;
    uint64_t kernel_pts = kspan / (512 * PAGE_SIZE) + 2;
    uint64_t pages = 1 + 2 * (1 + gibs) + 2 + kernel_pts + 4 + 3; // +3: a framebuffer above phys_top
    pt_pool = alloc_pages(pages, EfiLoaderData);
    pt_pool_left = pages;

    uint64_t *pml4 = pt_alloc();
    for (uint64_t a = 0; a < phys_top; a += MiB2) {
        map_2m(pml4, a, a);             // identity, so the loader survives the CR3 switch
        map_2m(pml4, HHDM_BASE + a, a); // direct map for the kernel
    }
    for (uint64_t off = 0; off < kspan; off += PAGE_SIZE) map_4k(pml4, kvbase + off, kphys + off);
    // Graphics cards with a large BAR can put the framebuffer above the 512 GiB
    // the direct map covers; map just the framebuffer there.
    uint64_t fb_end = fb->phys + (uint64_t)fb->pitch * fb->height;
    for (uint64_t a = fb->phys & ~(MiB2 - 1); a >= phys_top && a < fb_end; a += MiB2)
        map_2m(pml4, HHDM_BASE + a, a);
    return pml4;
}
#endif

// The firmware's clock, as seconds since 1970 (UTC); 0 if it has none.
static uint64_t read_clock(void) {
    struct {
        uint16_t year;
        uint8_t month, day, hour, minute, second, pad1;
        uint32_t nanosecond;
        int16_t time_zone; // minutes; 2047: local time, unspecified
        uint8_t daylight, pad2;
    } t;
    struct {
        uint8_t hdr[24];
        EFI_STATUS (*GetTime)(void *time, void *caps);
    } *rt = ST->RuntimeServices;
    if (!rt || EFI_ERROR(rt->GetTime(&t, 0)) || t.month < 1 || t.month > 12 || t.year < 1970) return 0;
    int y = t.year, m = t.month;
    y -= m <= 2;
    int era = y / 400, yoe = y - era * 400;
    int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + t.day - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = (int64_t)era * 146097 + doe - 719468;
    int64_t s = days * 86400 + t.hour * 3600 + t.minute * 60 + t.second;
    if (t.time_zone != 2047 && t.time_zone >= -1440 && t.time_zone <= 1440) s += (int64_t)t.time_zone * 60;
    return s > 0 ? (uint64_t)s : 0;
}

// --- memory map conversion ---------------------------------------------------

static uint32_t convert_type(uint32_t t) {
    switch (t) {
    case EfiConventionalMemory:
    case EfiBootServicesCode:
    case EfiBootServicesData:
    case EfiLoaderCode:
        return MEM_USABLE;
    case EfiLoaderData:
        return MEM_BOOTLOADER_RECLAIMABLE;
    case EfiACPIReclaimMemory:
        return MEM_ACPI_RECLAIMABLE;
    case EfiACPIMemoryNVS:
        return MEM_ACPI_NVS;
    case EfiUnusableMemory:
        return MEM_BAD;
    default:
        return MEM_RESERVED;
    }
}

static uint64_t add_region(struct mem_region *out, uint64_t n, uint64_t cap, uint64_t base, uint64_t len,
                           uint32_t type) {
    if (!len) return n;
    if (n && out[n - 1].type == type && out[n - 1].base + out[n - 1].length == base) {
        out[n - 1].length += len;
        return n;
    }
    if (n == cap) return n;
    out[n].base = base;
    out[n].length = len;
    out[n].type = type;
    out[n]._pad = 0;
    return n + 1;
}

// The kernel image is ordinary loader data to the firmware (some firmware
// mishandles OS-defined memory types), so its range is split out here.
static uint64_t convert_mmap(const uint8_t *map, UINTN size, UINTN dsize, struct mem_region *out,
                             uint64_t cap, uint64_t kphys, uint64_t kspan) {
    uint64_t n = 0, kend = kphys + kspan;
    for (UINTN off = 0; off < size; off += dsize) {
        const EFI_MEMORY_DESCRIPTOR *d = (const EFI_MEMORY_DESCRIPTOR *)(map + off);
        uint32_t type = convert_type(d->Type);
        uint64_t base = d->PhysicalStart, end = base + d->NumberOfPages * PAGE_SIZE;
        if (kend <= base || kphys >= end) {
            n = add_region(out, n, cap, base, end - base, type);
            continue;
        }
        uint64_t ks = kphys > base ? kphys : base, ke = kend < end ? kend : end;
        n = add_region(out, n, cap, base, ks - base, type);
        n = add_region(out, n, cap, ks, ke - ks, MEM_KERNEL);
        n = add_region(out, n, cap, ke, end - ke, type);
    }
    return n;
}

#if defined(__aarch64__)
typedef void (*kernel_entry_t)(struct boot_info *);
#else
typedef void (__attribute__((sysv_abi)) * kernel_entry_t)(struct boot_info *);
#endif

EFI_STATUS efi_main(EFI_HANDLE image, EFI_SYSTEM_TABLE *systab) {
    ST = systab;
    BS = systab->BootServices;
    BS->SetWatchdogTimer(0, 0, 0, 0);
    ST->ConOut->ClearScreen(ST->ConOut);
    keys_init();
    con_puts("exs-boot: hold Shift for safe mode, Ctrl for the text console\n");
    con_puts("exs-boot: loading \\kernel.elf\n");
    keys_poll();

    uint64_t file_size;
    uint8_t *file = read_file(image, u"\\kernel.elf", &file_size, 0);
    uint64_t entry, kvbase, kspan;
    uint64_t kphys = load_kernel(file, file_size, &entry, &kvbase, &kspan);
    BS->FreePool(file);

    keys_poll();
    con_puts("exs-boot: loading \\initrd.tar\n");
    uint64_t initrd_size;
    uint8_t *initrd = read_file(image, u"\\initrd.tar", &initrd_size, 0);

    struct boot_info *bi = alloc_pages(1, EfiLoaderData);
    bi->initrd_phys = (uint64_t)initrd; // pool memory: reported as bootloader-reclaimable
    bi->initrd_size = initrd_size;
    bi->magic = BOOT_MAGIC;
    read_cmdline(image, bi->cmdline);
    keys_last_look();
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
    bi->efi_runtime = (uint64_t)ST->RuntimeServices;
    bi->boot_time = read_clock();
    bi->kernel_phys = kphys;
    bi->kernel_size = kspan;
    bi->phys_top = compute_phys_top(&bi->fb);
    bi->fb.virt = HHDM_BASE + bi->fb.phys;

    uint64_t *pml4 = build_page_tables(bi->phys_top, kphys, kvbase, kspan, &bi->fb);

    con_puts("exs-boot: screen ");
    con_putdec(bi->fb.width);
    con_puts("x");
    con_putdec(bi->fb.height);
    con_puts(" at ");
    con_puthex(bi->fb.phys);
    con_puts(", memory top ");
    con_putdec(bi->phys_top / GiB);
    con_puts(" GiB\n");

#if defined(__aarch64__)
    uint64_t el;
    __asm__ volatile("mrs %0, CurrentEL" : "=r"(el));
    if ((el >> 2 & 3) != 1) fail("exs runs at EL1, but the firmware started it at another exception level", el >> 2 & 3);
#else
    uint64_t cr4;
    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    if (cr4 & (1ULL << 12)) fail("the firmware uses 5-level paging, which exs does not support yet", 0);
#endif

    // Size the buffers for the final memory map now: nothing may be allocated
    // between the last GetMemoryMap and ExitBootServices.
    UINTN map_size = 0, map_key, dsize;
    uint32_t dver;
    BS->GetMemoryMap(&map_size, 0, &map_key, &dsize, &dver);
    UINTN map_cap = map_size + 64 * dsize;
    uint64_t region_cap = map_cap / dsize;
    struct mem_region *regions = alloc_pages(PAGES(region_cap * sizeof(struct mem_region)),
                                             EfiLoaderData);
    uint8_t *map = alloc_pages(PAGES(map_cap), EfiLoaderData);

    con_puts("exs-boot: starting kernel\n");
    boot_mark(&bi->fb, bi->fb.phys, 0, 0xE04040);
    // Once ExitBootServices has been tried, only GetMemoryMap and
    // ExitBootServices may be called (the console may already be gone), so
    // failures from here on are reported with marks rather than text.
    EFI_STATUS st;
    for (int tries = 0;; tries++) {
        map_size = map_cap;
        st = BS->GetMemoryMap(&map_size, (EFI_MEMORY_DESCRIPTOR *)map, &map_key, &dsize, &dver);
        if (EFI_ERROR(st)) {
            if (tries == 0) fail("GetMemoryMap", st);
            boot_mark_row(&bi->fb, bi->fb.phys, 1, tries, 0x40E0E0);
            for (;;) HALT();
        }
        boot_mark(&bi->fb, bi->fb.phys, 1, 0xE08020);
        st = BS->ExitBootServices(image, map_key);
        if (!EFI_ERROR(st)) break;
        boot_mark_row(&bi->fb, bi->fb.phys, 1, tries, 0xE040E0);
        if (tries == 7)
            for (;;) HALT();
    }

    // Boot services are gone: no more firmware calls from here on.
#if defined(__aarch64__)
    __asm__ volatile("msr daifset, #0xf");
#else
    __asm__ volatile("cli");
#endif
    boot_mark(&bi->fb, bi->fb.phys, 2, 0xE0C040);
    bi->mmap_count = convert_mmap(map, map_size, dsize, regions, region_cap, kphys, kspan);
    bi->mmap = (struct mem_region *)(HHDM_BASE + (uint64_t)regions);

#if defined(__aarch64__)
    enable_kernel_half(pml4);
#else
    __asm__ volatile("mov %0, %%cr3" ::"r"(pml4) : "memory");
#endif
    boot_mark(&bi->fb, bi->fb.virt, 3, 0x40C040);
    kernel_entry_t kentry = (kernel_entry_t)entry;
    kentry((struct boot_info *)(HHDM_BASE + (uint64_t)bi));
    for (;;) HALT();
}
