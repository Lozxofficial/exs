# exs

A from-scratch x86_64 operating system: our own UEFI bootloader and kernel in C,
with a package manager and a window manager to come.

## Status

**Step 1 done:** boots under UEFI in QEMU, prints to the screen and serial port,
handles CPU exceptions, runs a 100 Hz timer and reads the PS/2 keyboard into a
small built-in monitor (`help`, `mem`, `uptime`, `echo`, `clear`, `fault`, `reboot`).

## Build and run

On CachyOS / Arch:

```sh
sudo pacman -S --needed clang lld make qemu-desktop edk2-ovmf mtools python
make run        # QEMU window, serial log in the terminal
make test       # headless boot test that types commands and checks the output
```

On Debian/Ubuntu the packages are `clang lld make qemu-system-x86 ovmf mtools`.
If OVMF is somewhere unusual, pass `OVMF_CODE=... OVMF_VARS=...` to make.

## Real hardware (experimental)

`make img` writes `build/exs.img`, a FAT disk image with the loader at
`EFI/BOOT/BOOTX64.EFI`. Write it to a USB stick (`sudo dd if=build/exs.img
of=/dev/sdX bs=4M conv=fsync`), turn Secure Boot off and boot it. Expect the
screen output to work; the keyboard only works on machines with a real PS/2 port
or PS/2 emulation, until the USB driver lands in step 2.

## Layout

| Path | What |
| --- | --- |
| `boot/` | UEFI loader: reads `\kernel.elf`, sets up the framebuffer and page tables, exits boot services |
| `include/bootinfo.h` | the loader to kernel contract (memory layout, `struct boot_info`) |
| `kernel/` | the kernel: entry, GDT/TSS, IDT and interrupt stubs, PIC/PIT, PS/2 keyboard, console, printf |
| `tools/genfont.py` | regenerates `kernel/font8x16.c` from a TTF |
| `tools/qemu_test.py` | the automated boot test behind `make test` |

Memory layout after boot: the kernel runs at `0xFFFFFFFF80000000`, all physical
memory is mapped at `0xFFFF800000000000`, and low memory is still identity
mapped (the kernel drops that in step 2).

## Plan

1. ~~Boot to a kernel in QEMU~~
2. Core kernel: physical/virtual memory, heap, processes and scheduler, system
   calls, ELF loader, filesystem, disk and USB drivers; boot to a real shell
3. libc and the `pkg` package manager
4. Desktop: compositor and window manager, a C UI toolkit, Kotlin/Native
   bindings and a Gradle plugin that builds and packages Kotlin apps
