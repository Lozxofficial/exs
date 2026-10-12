# exs

A from-scratch x86_64 operating system: our own UEFI bootloader and kernel in C,
with a package manager and a window manager to come.

## Status

**Step 1 done:** UEFI boot in QEMU, screen and serial output, exceptions, timer, keyboard.

**Step 2 done:** exs boots to its own shell, which runs programs as separate
processes, from the initrd or from disk.

- Memory: physical page allocator, per-process page tables, NX and write
  protection, kernel heap
- Processes: preemptive scheduler, user mode, `fork`/`execve`/`wait4`/`exit`,
  ELF loader. System calls use Linux x86_64 numbers and conventions so a real
  libc (step 3) and Kotlin/Native can sit on top later.
- Files: VFS with an in-memory root filesystem (unpacked from `initrd.tar`),
  FAT16/FAT32 on disk with long names, read and write. Every FAT partition is
  mounted at `/mnt/<device>` on boot.
- Hardware: ACPI, local APIC + IOAPIC, PCI, AHCI (SATA) and NVMe disks with
  GPT/MBR partitions, USB 3 (xHCI) keyboards, PS/2 keyboard, serial console.
- User space: `init`, `sh` (quotes, `>`, `>>`, `<`, `cd`, fish-style
  history), `ls`, `cat`,
  `echo`, `mkdir`, `rm`, `ps`, `free`, `uptime`, `uname`, `sleep`, `clear`,
  `memtest`, `crash`. They use `ulib`, a tiny stand-in C library that step 3
  replaces.

### Shell history

The shell edits lines like fish. As you type, the newest earlier command that
starts with the same text appears in grey; Right, End or Ctrl+F accepts it.
Up and Down step through earlier commands containing what you typed (with
nothing typed, through all of them). Left, Right, Home, End, Delete and
Ctrl+A/E/K/U/W/L edit the line. `history` lists past commands newest first,
`history text` only those containing `text`, and `history clear` empties it.
Commands starting with a space are not saved. History lives in
`$HOME/.sh_history` (`/.sh_history` for now), so it survives the shell
restarting but not a reboot until there is a disk to keep it on.

The terminal supports this with a raw mode (`termios`: `ICANON`/`ECHO` off)
and sends the usual VT100 sequences for arrow and editing keys, on both USB
and PS/2 keyboards.

Known limits, to address as later steps need them: one CPU core; disk and USB
I/O are polled; no USB hubs or hot-plug; no signals (Ctrl+C only clears the
line); no file permissions or users; `mmap` is anonymous only.

## Build and run

On CachyOS / Arch:

```sh
sudo pacman -S --needed clang lld make qemu-desktop edk2-ovmf mtools python
make run        # QEMU window, serial log in the terminal
make test       # headless boot test: types commands over a USB keyboard and checks the output
make test-ps2   # the same checks typing on the PS/2 keyboard
```

On Debian/Ubuntu the packages are `clang lld make qemu-system-x86 ovmf mtools`.
If OVMF is somewhere unusual, pass `OVMF_CODE=... OVMF_VARS=...` to make.

## Real hardware (experimental)

`make img` writes `build/exs.img`: a GPT disk with an EFI system partition.
Write it to a USB stick (`sudo dd if=build/exs.img of=/dev/sdX bs=4M
conv=fsync`), turn Secure Boot off and boot it. USB keyboards plugged directly
into the machine work; keyboards behind a USB hub (including some internal
hubs on motherboards) do not yet.

## Layout

| Path | What |
| --- | --- |
| `boot/` | UEFI loader: reads `\kernel.elf` and `\initrd.tar`, sets up the framebuffer and page tables |
| `include/` | headers shared by loader and kernel (`bootinfo.h`, `elf.h`) |
| `kernel/arch/` | GDT/IDT, interrupt and syscall entry, ACPI, APIC, PIC/PIT, timer |
| `kernel/mm/` | physical pages, page tables, heap |
| `kernel/proc/` | scheduler, processes, ELF loader, system calls |
| `kernel/fs/` | VFS, ramfs, initrd (tar) unpacker, FAT |
| `kernel/dev/` | console, terminal, PS/2, serial, PCI, block layer, AHCI, NVMe, xHCI |
| `user/` | `ulib` and the user programs |
| `rootfs/` | extra files copied into the initrd |
| `tools/` | font generator, GPT image maker, QEMU boot test |

Memory layout after boot: the kernel runs at `0xFFFFFFFF80000000`, all physical
memory is mapped at `0xFFFF800000000000`, and low memory is still identity
mapped only until the kernel switches to its own page tables. Device memory is
mapped at `0xFFFFFF0000000000`; user programs live below `0x0000800000000000`.

## Plan

1. ~~Boot to a kernel in QEMU~~
2. ~~Core kernel: memory, processes, system calls, filesystems, disk and USB
   drivers; boot to a real shell~~
3. libc and the `pkg` package manager
4. Desktop: compositor and window manager, a C UI toolkit, Kotlin/Native
   bindings and a Gradle plugin that builds and packages Kotlin apps
