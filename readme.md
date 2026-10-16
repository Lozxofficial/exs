# exs

A from-scratch x86_64 operating system: our own UEFI bootloader, kernel, C
library, package manager and desktop in C.

![The exs desktop](screenshot-desktop.png)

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
- User space: `init`, `sh`, and `ls`, `cat`, `cp`, `mv`, `rm`, `mkdir`,
  `rmdir`, `touch`, `wc`, `head`, `echo`, `date`, `env`, `ps`, `free`,
  `uptime`, `uname`, `sleep`, `clear`, `true`, `false`, `memtest`, `crash`.

**Step 3 done:** exs has its own C library and a package manager.

### libc

`libc/` is a C library written for exs: buffered `stdio` with the whole
`printf`/`scanf` family (floating point included), a `malloc` that merges
freed blocks and hands big allocations their own pages, `string.h`,
`ctype.h`, `stdlib.h` (`strtol`, `strtod`, `qsort`, `getenv`/`setenv`,
`system`, `realpath`, `mkstemp`), `time.h` (`gmtime`, `strftime`), `math.h`
(on the x87 unit), `getopt`, `setjmp`, `dirent.h`, `termios.h`, and POSIX
wrappers for every system call the kernel has. Programs are compiled
normally against its headers and linked statically with `libc.a`. Signals
can be set up but are not delivered yet.

The kernel gained what the library and `pkg` needed: pipes, `rename` (on
FAT too), `truncate`, `fcntl`, a real-time clock (dates on files and from
`date`), and the `EXSDATA` disk mounted as `/usr`.

### The shell

`sh` runs pipelines (`a | b`), `a ; b`, `a && b`, `a || b`, redirections
(`>`, `>>`, `<`, `2>`, `2>&1`), quotes, `$VAR`, `$?` and `~`, and has
`cd`, `pwd`, `export`, `unset`, `history`, `exit` and `help` built in. It
finds programs on `$PATH` (`/bin:/usr/bin`) and runs scripts (`sh file`,
`sh -c '...'`).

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

### pkg

```sh
pkg list -a              # everything in the repositories
pkg search text
pkg install fortune      # pulls in fortune-data, its dependency
pkg install /mnt/nvme0/hello-1.0.pkg   # a package file
pkg upgrade              # newer versions from the repositories
pkg remove fortune; pkg autoremove     # autoremove drops unneeded dependencies
pkg info grep; pkg files grep; pkg owner /usr/bin/grep
```

A package is a gzip-compressed tar archive with a `.PKGINFO` file (name,
version, description, dependencies) and files laid out relative to `/usr`.
A repository is a directory of packages plus an `INDEX` that lists each
package's version, dependencies and SHA-256; `pkg` refuses a package whose
checksum does not match. `pkg` looks for repositories in `/etc/pkg/repos`
and in `/mnt/*/repo`, unpacks with its own gzip decoder, refuses to
overwrite files that belong to another package, and records what it
installed in `/usr/lib/pkg/installed/`. Installs go to `/usr`, which is the
disk labelled `EXSDATA` when there is one (`make run` attaches
`build/disks/data.img`), so they survive reboots.

The build turns `packages/*` into a repository at `build/esp/repo` (seen in
exs as `/mnt/sata0p1/repo`). To make a package, add a directory there:

```
packages/mytool/PKGINFO       name: mytool
                              version: 1.0
                              description: What it does
                              depends: grep
packages/mytool/src/mytool.c  each .c becomes bin/<name>
packages/mytool/files/...     copied as-is under /usr (share/..., etc.)
```

There is no network stack yet, so repositories come from disks.
The sample packages are `hello`, `grep`, `hexdump`, `calc`, `fortune` and
`fortune-data`.

**Step 4 (in progress):** a desktop. The window server, the C UI toolkit and
the first apps are done; Kotlin/Native support is next.

### The desktop

Type `exsd` at the shell to start it (`exsd files` starts it with another
app). It opens with a terminal. The **exs** button (or the Meta key) opens
the app menu, the taskbar switches between windows, and Ctrl+Alt+Backspace
returns to the text console.

- **exsd** is the window server and window manager in one process. It takes
  over the framebuffer (`/dev/fb0`) and input (`/dev/events`), composites
  windows with drop shadows over the wallpaper, draws title bars, the
  taskbar and the cursor, and only redraws what changed. Windows move by
  their title bar, resize from any edge, maximize on a double click and
  minimize to the taskbar. Alt+Tab cycles windows, Alt+F4 closes one,
  Ctrl+Alt+T opens a terminal.
- **Apps** connect to it over a local socket (`exsd`). Each window's pixels
  live in shared memory (`/dev/shm`), so drawing never goes through the
  server; the app only says which part changed. The protocol is in
  `ui/include/exs_wire.h`.
- **exsui** (`ui/`, `libexsui.a`) is the toolkit apps use: windows, an event
  loop with timers and file watches, boxes that lay out their children,
  labels, buttons, checkboxes, text boxes, a multi-line editor with
  selection and clipboard, lists, progress bars, canvases you draw on, and
  message, question and text-entry dialogs. Text is anti-aliased Inter and
  DejaVu Sans Mono, pre-rendered into C files by `tools/genuifont.py`.
- **Apps:** Terminal (VT100/xterm, colours, scrollback, selection copies,
  middle click pastes), Files (browse, open, make, rename and delete), Text
  Editor (Ctrl+S, Ctrl+O, Ctrl+N), System Monitor (CPU and memory graphs,
  per-process CPU and memory, End process) and a Widget Gallery.
  Each is one file in `desktop/apps/`; `rootfs/etc/desktop/apps` lists
  what the menu shows.

The kernel gained what the desktop needed: a framebuffer device that apps
can map, an input event device for keyboards, mice (PS/2 with wheel, USB
boot mice and HID report parsing, so QEMU's USB tablet works) and their
buttons, shared memory, Unix domain sockets, `poll`/`select`, non-blocking
I/O, pseudo-terminals, shared `mmap`, per-process CPU and memory accounting,
and `kill` for other processes (fatal signals only; there are no handlers yet).

Known limits, to address as later steps need them: one CPU core; disk and USB
I/O are polled; no USB hubs or hot-plug; no USB storage, so on real hardware
the boot stick (and its repository) is not readable yet; no networking;
signals can end a process but not be handled (Ctrl+C only clears the line);
no threads yet; no file permissions or users; programs are linked statically.

## Build and run

On CachyOS / Arch:

```sh
sudo pacman -S --needed clang lld llvm make qemu-desktop edk2-ovmf mtools python
make run        # QEMU window, serial log in the terminal
make test       # headless boot test: types commands over a USB keyboard, checks the output, starts the desktop and clicks in it, reboots once
make test-ps2   # the same checks typing on the PS/2 keyboard
```

On Debian/Ubuntu the packages are `clang lld llvm make qemu-system-x86 ovmf mtools`.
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
| `kernel/fs/` | VFS, ramfs, initrd (tar) unpacker, FAT, pipes, shared memory, Unix sockets |
| `kernel/dev/` | console, terminals and ptys, framebuffer and input devices, PS/2, serial, PCI, block layer, AHCI, NVMe, xHCI |
| `libc/` | the C library: `include/` headers, `src/` implementation |
| `user/bin/` | base programs (one `.c` file each) |
| `user/pkg/` | the package manager |
| `packages/` | sample packages, built into the repository |
| `ui/` | the exsui toolkit (`include/exsui.h`), drawing (`exs_gfx.h`), the window protocol (`exs_wire.h`), fonts |
| `desktop/exsd/` | the window server: compositing, window management, taskbar, menu |
| `desktop/apps/` | desktop apps (one `.c` file each) |
| `rootfs/` | extra files copied into the initrd |
| `tools/` | font generator, GPT image maker, repository builder, QEMU boot test |

Memory layout after boot: the kernel runs at `0xFFFFFFFF80000000`, all physical
memory is mapped at `0xFFFF800000000000`, and low memory is still identity
mapped only until the kernel switches to its own page tables. Device memory is
mapped at `0xFFFFFF0000000000`; user programs live below `0x0000800000000000`.

## Plan

1. ~~Boot to a kernel in QEMU~~
2. ~~Core kernel: memory, processes, system calls, filesystems, disk and USB
   drivers; boot to a real shell~~
3. ~~libc and the `pkg` package manager~~
4. Desktop: compositor and window manager, a C UI toolkit, Kotlin/Native
   bindings and a Gradle plugin that builds and packages Kotlin apps
