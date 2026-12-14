# exs

A from-scratch x86_64 operating system: our own UEFI and BIOS bootloaders, kernel, C
library, package manager and desktop in C, with apps in C, Kotlin or Java.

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
  GPT/MBR partitions, USB (xHCI) keyboards and mice, also behind hubs and
  plugged in while running, PS/2 keyboard, mouse and touchpad, serial console.
- User space: `init`, `sh`, and `ls`, `cat`, `cp`, `mv`, `rm`, `ln -s`, `mkdir`,
  `rmdir`, `touch`, `wc`, `head`, `echo`, `date`, `env`, `ps`, `free`,
  `uptime`, `uname`, `sleep`, `clear`, `true`, `false`, `memtest`, `crash`.
- More commands: `tail`, `tac`, `sort`, `uniq`, `tr`, `cut`, `nl`, `rev`,
  `tee`, `seq`, `yes`, `printf`, `expr`, `test`, `xargs`, `find`, `which`,
  `du`, `stat`, `cmp`, `diff`, `sha256sum`, `base64`, `basename`, `dirname`,
  `realpath`, `hostname`, `whoami`, `lsblk`, `clone`, `sync` (see below).
- Power: `shutdown`, `poweroff`, `reboot`, `halt`, and Restart / Shut down in
  the launcher (see Turning off and restarting).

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
work as on Linux (`sigaction`, `signal`, masks, `sigsuspend`, `alarm`).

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

### Listing disks

`lsblk` lists the disks with their partitions under them, like Linux's
`lsblk`:

```
$ lsblk
NAME              SIZE TYPE MOUNTPOINT
nvme0              64M disk /mnt/nvme0
sata1              64M disk
`-sata1p1        62.9M part /mnt/sata1p1
sata2              64M disk /usr
```

`-f` shows the filesystems instead (type, label and UUID), `-l` a plain list,
`-d` only the disks, `-b` sizes in bytes and `-n` no header. Name devices to
show only those: `lsblk -f sata1`.

### Cloning a disk

`clone` copies a whole disk or partition onto another, block for block, like
`dd` or Clonezilla's disk-to-disk mode. Either side can also be an image file,
to save a disk to a file or write one back.

```
clone -l                        # the disks and partitions, sizes, mount points
clone sata1 sata3               # copy disk sata1 onto sata3 (asks first)
clone -v nvme0p2 sata1p1        # a partition, then read both back and compare
clone /dev/sata1 /mnt/nvme0/sata1.img   # save a disk to an image file
clone -y /mnt/nvme0/sata1.img sata1     # write it back without asking
```

Before writing to a disk, `clone` refuses one that is mounted (or has a mounted
partition), that is the source or overlaps it, or that is smaller than the
source, and then asks for `yes` (`-y` skips the question). It shows the
progress and speed as it goes. The kernel finds partitions when it starts, so
the partitions of a disk made by `clone` show up, and are mounted, after a
reboot.

### Turning off and restarting

```
poweroff                  # turn the computer off now (also: shutdown now)
reboot                    # restart it now (also: shutdown -r now)
halt                      # stop the CPU, leaving the power on
shutdown                  # turn off in a minute, as on Linux
shutdown +10 "back soon"  # in 10 minutes (shutdown -r +10 to restart)
shutdown 23:30            # at 23:30
shutdown -c               # cancel what is scheduled
cat /proc/power           # how this computer gets turned off and restarted
```

The launcher has Restart and Shut down next to Log out. All of them ask the
other programs to end (SIGTERM, half a second; `-f` skips this), have every
disk write out its own cache (`sync`: SATA FLUSH CACHE and STANDBY IMMEDIATE,
NVMe Flush and its shutdown notification), then the kernel turns the computer
off with ACPI sleep state S5 (from the FADT and the `\_S5` package in the
DSDT/SSDTs) or restarts it with the ACPI reset register. When that does not
work it tries UEFI `ResetSystem`, then for a restart the keyboard controller,
the PCI reset register (0xCF9) and a triple fault; under a hypervisor also
the QEMU, Bochs and VirtualBox power-off ports. If nothing turns the computer
off, the console says it is safe to press the power button. `reboot(2)` takes
Linux's numbers, so Linux programs can call it too. There is no sleep
(suspend to RAM) yet: waking up needs every driver to restore its device.

### Safe mode

When an installed package or a setting keeps exs from working, start it in
safe mode: hold **Shift** while it starts, from the moment the machine is
switched on until the kernel's messages appear. The loader (`exs-boot: hold
Shift for safe mode, Ctrl for the text console`) looks at the keyboard while
it loads the kernel, so a normal boot waits for nothing. On firmware that
does not tell the loader which keys are held, it shows `exs-boot: press S for
safe mode, T for the text console` instead and waits a second for **S**.
`make run SAFE=1` asks for safe mode on every boot
by writing the word `safe` into `\cmdline` on the boot disk, the kernel
command line; on a USB stick, a text file named `cmdline` holding `safe` next
to `kernel.elf` works too, for machines whose firmware keyboard does not.

In safe mode nothing that was installed or changed is used:

- The `EXSDATA` disk is mounted as `/mnt/usr` instead of `/usr`, so installed
  packages and saved settings are out of the way but can be reached and
  repaired.
- The shell looks for programs in `/bin` only, the ones on the boot image.
- The network card is not started (`cat /dev/net` says so).
- The desktop (`exsd`) starts with its default settings and shows
  **Safe mode** in the corners of the screen.

Repairs are done at a shell, in the desktop's terminal or, with **Ctrl** held
as well as Shift, on the text console:

```sh
export PKG_ROOT=/mnt/usr
pkg list                              # what is installed on the data disk
pkg remove badpackage                 # take a package off it
rm /mnt/usr/etc/desktop/settings      # back to the default desktop settings
```

Then restart without Shift. `cat /dev/cmdline` shows the kernel command
line, and programs started in safe mode have `EXS_SAFE=1` in their
environment.

![The desktop in safe mode](screenshot-safe-mode.png)

### pkg

```sh
pkg list -a              # everything in the repositories
pkg search text
pkg install fortune      # pulls in fortune-data, its dependency
pkg install /mnt/nvme0/hello-1.0.pkg   # a package file
pkg upgrade              # newer versions from the repositories
pkg remove fortune; pkg autoremove     # autoremove drops unneeded dependencies
pkg info grep; pkg files grep; pkg owner /usr/bin/grep
pkg -p list -a           # tab-separated name, version, state, description (for programs)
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

The sample packages are `hello`, `grep`, `hexdump`, `calc`, `exfetch`,
`recover`, `fortune` and `fortune-data`.

`exfetch` shows the exs logo beside facts about the running system: OS,
kernel, the machine it runs on (bare metal or which hypervisor), uptime,
installed packages, shell, window manager, desktop theme, terminal, CPU,
memory and processes. `-n` leaves the logo out and `-m` the colours; the logo
and labels take the desktop's accent colour.

```sh
pkg install exfetch
exfetch
```

![exfetch in the desktop's terminal](screenshot-exfetch.png)

### Recovering deleted files

The `recover` package gets deleted files back, in two ways, like
extundelete and PhotoRec on Linux:

```sh
pkg install recover
recover list nvme0                              # the deleted files on a FAT volume
recover undelete nvme0 /mnt/sata1p1/rescued     # restore all of them, with their folders
recover undelete nvme0 /mnt/sata1p1/rescued 'docs/*.txt' photo.png   # or just some
recover carve sata1 /mnt/nvme0/carved           # find files by what they look like inside
recover carve -F -t jpg,png nvme0p2 /mnt/sata1p1/pics   # only pictures, only in free space
```

`undelete` reads the directory entries that FAT keeps after a delete: the
size, the first cluster and the long name are still there, only the first
letter of the short name is lost (a `_` stands in for it when a file had no
long name). The data is read from the clusters that are still free. `list`
says which files can still be recovered and which were overwritten by newer
files (`-a` recovers those anyway, as they are now), and `-d` also searches
the free space for deleted folders whose own entries were reused.

`carve` works without a filesystem at all, so it also finds files after a
format or on a damaged disk: it reads the disk sector by sector looking for
JPEG, PNG, GIF, BMP, PDF, ZIP (and `.jar`, `.docx`), ELF, tar, RIFF (WAV, AVI,
WebP) and SQLite files, and works out where each ends from its own structure.
`-F` looks only at the free space of a FAT volume, so live files are not found
again.

The source can be a disk, a partition or an image file (`clone` makes one).
`recover` opens it read-only and refuses to write the recovered files onto the
same disk, where they could land on the clusters of the files still to be
recovered.

### The package server

Repositories can also be served over the network. `tools/pkgserver.py` (plain
Python, no dependencies) serves a directory of `.pkg` files over HTTP and
writes its `INDEX` from the packages themselves, rebuilding it whenever a file
is added, replaced or removed. On exs, `/etc/pkg/repos` lists it by address:

```sh
# on the host
make serve                  # builds packages/* into build/server-repo and serves it on port 8080
make run                    # exs reaches the host at 10.0.2.2, which /etc/pkg/repos lists by default

# on exs
pkg update                  # fetch the package lists
pkg install hello
pkg repos                   # each repository, its package count and where its INDEX came from
```

`pkg install` and `pkg upgrade` fetch the `INDEX` of every http:// repository
first; other commands use the copy cached in `/usr/lib/pkg/cache/`, which
`pkg update` refreshes. Packages are checked against the index's SHA-256 like
packages from a disk. `pkg install http://host:8080/hello-1.1.pkg` installs
one package straight from a URL.

To publish, start the server with a token; it accepts a package by HTTP PUT,
checks it the way `pkg` would (a `.PKGINFO` with a name and version, no paths
outside `/usr`), stores it as `name-version.pkg` and refuses to replace a
version that is already there:

```sh
make serve PKG_TOKEN=secret
curl -T build/exs/calculator-1.0.pkg -H "Authorization: Bearer secret" http://localhost:8080/
curl -X DELETE -H "Authorization: Bearer secret" http://localhost:8080/calculator-1.0.pkg
```

Packages can be made and published on exs itself. `pkg create` packs a folder
holding a `PKGINFO` (the same `key: value` lines as `.PKGINFO`) and the files
to install, laid out under `files/` as they go under `/usr`; `pkg publish`
uploads the package to the first http:// repository in `/etc/pkg/repos` (or
the URL given), with the token from `$PKG_TOKEN` or `/etc/pkg/token`:

```sh
# on exs
mkdir -p /greet/files/bin
cp /bin/echo /greet/files/bin/greet
printf 'name: greet\nversion: 1.0\ndescription: Says what it is told\n' > /greet/PKGINFO
pkg create /greet           # writes greet-1.0.pkg
echo secret > /etc/pkg/token
pkg publish greet-1.0.pkg   # to http://10.0.2.2:8080 by default
```

Package Maker on the desktop does the same in a window: fill in the name,
version, description and dependencies, add files with their install paths
(it suggests `bin/` for programs), then Build (saves to `/usr/packages`) or
Build and upload (Ctrl+U). Open... (Ctrl+O) fills the form from a folder in the
`pkg create` layout, and `pkgmaker DIR` starts with one. Packages are checked the
way `pkg install` checks them before they are uploaded, and the same input
always gives the same package.

Without a token the server is read-only. Opening `http://localhost:8080/` in a
browser lists the packages. For exs on a real network, run
`python3 tools/pkgserver.py --repo DIR` on any machine and set `PKG_REPOS` to
`http://<its address>:8080` (see "Configuration" below); host names work too,
through `HOSTS`, `/etc/hosts` or DNS. `make test-server` runs the server's own
tests.

### Configuration

Settings that differ from machine to machine are in `exs.conf`, and the build
writes them into exs's `/etc` (`tools/genconfig.py`):

| Setting | Default | Goes to |
| --- | --- | --- |
| `HOSTNAME` | `exs` | `/etc/hostname`: `hostname`, `uname -n`, and the name DHCP is told |
| `PKG_REPOS` | `http://10.0.2.2:8080` | `/etc/pkg/repos`, one per line: http:// servers or directories |
| `HOSTS` | (none) | extra `/etc/hosts` entries, `name=address` |
| `NET_MODE` | `dhcp` | `/etc/net.conf`: `dhcp`, or `static` with `NET_ADDRESS` (a.b.c.d/prefix), `NET_GATEWAY`, `NET_DNS` |
| `SERVE_PORT`, `SERVE_BIND` | `8080`, `0.0.0.0` | where `make serve` listens |

Keep your own settings in `local.conf` (same format, ignored by git), or give
them to make, which beats both:

```sh
# local.conf: a package server on the LAN, and a fixed address
PKG_REPOS = http://pkghost:8080
HOSTS = pkghost=192.168.1.20
NET_MODE = static
NET_ADDRESS = 192.168.1.50/24
NET_GATEWAY = 192.168.1.1
NET_DNS = 192.168.1.1
```

```sh
make config                                  # show the /etc files the settings produce
make img PKG_REPOS=http://192.168.1.20:8080  # a USB stick that installs from that server
```

A setting that is not valid (a misspelt host name, an `https://` repository,
`static` without an address) stops the build with a message naming it.
Changing a setting rebuilds only the initrd. On exs, `hostname NAME` renames
the machine and editing `/etc/pkg/repos` changes the repositories, both until
the next boot. `make test-config` tests the configuration: the generator on
its own, then a boot of a build with a static address and a different host
name.

### Networking

The kernel has an IPv4 stack (`kernel/net/`) for the network card QEMU,
VirtualBox and VMware emulate, Intel's e1000 family (82540EM, 82545EM, 82574L
and relatives). It gets an address by DHCP at boot, or uses the static one set in `exs.conf`
(`cat /dev/net` shows it),
answers ping, and gives programs TCP and UDP sockets through the usual
`socket`/`connect`/`read`/`write`/`poll` calls. libc adds `<netinet/in.h>`,
`<arpa/inet.h>` and `<netdb.h>`: `getaddrinfo` and `gethostbyname` look names
up in `/etc/hosts`, then ask the DNS server in `/etc/resolv.conf` (from DHCP or `NET_DNS`).
TCP has a 64 KiB window each way, resends after a timeout (doubling) or three
duplicate ACKs, and fails a connection after 15 seconds without an answer, or
after 3 when nothing on the local network has the address.

**Step 4 done:** a desktop, threads, and Kotlin apps.

### The desktop

exs starts its desktop when it boots. It opens with a terminal. The **exs**
button (or the Meta key) opens the launcher and the taskbar switches between
windows.

Log out in the launcher or Ctrl+Alt+Backspace leaves the desktop for the
shell on the text console, where `exsd` starts it again (`exsd files` starts
it with another app). The same shell is what you get if the desktop can't
start or stops by itself, with a line saying which. To boot straight to the
text console, hold **Ctrl** while exs starts, the way Shift is held for safe
mode (both together give safe mode on the text console; where the loader
shows `press S for safe mode, T for the text console` instead, press **T**).
`make run TEXT=1` does it for every boot by
writing the word `text` into `\cmdline` on the boot disk, as a text file
named `cmdline` holding `text` next to `kernel.elf` does on a USB stick.

- **The launcher** lists the apps by category, with a line on what each
  does and the three you started last at the top. Just start typing to
  search: names match first, then (from two letters) commands, categories
  and descriptions. The arrow keys, Page Up/Down, Home and End move the
  highlight, Enter or a click starts it, and if nothing matches, Enter runs
  what you typed as a command (the **Run** row). Esc clears the search, then
  closes it. The list is the built-in apps (`/apps/.list`), then
  `/etc/desktop/apps` and every file in `/usr/share/desktop/apps.d/`, so a
  package can add its own app with a file there
  (`Name|command|category|description`); apps whose program is not installed
  are left out. The matching, rows and scrolling are in
  `desktop/exsd/launcher.c`, unit-tested on the host.

- **The built-in apps** are in their own folder, `/apps`, and can't be
  removed. The kernel protects the folder and everything in it: files there
  can be read and run, but writing to them, deleting, renaming, replacing
  them or adding new ones fails with "Operation not permitted", whichever
  program tries (`rm -rf /apps`, `mv`, `>`, Files, a package's install
  script). `ls -l /apps` shows them without write permission. They are not
  packages, so Software does not list them, and `pkg remove files` says that
  Files is a built-in app. The desktop looks in `/apps` first, and the
  launcher leaves out any other app with the name of a built-in one, so an
  installed package can add apps but not stand in for these. To add an app
  to the folder, put its source in `desktop/apps/` and a line in
  `rootfs/apps/.list`; a Kotlin app named in that list goes to `/apps` too.

- **Settings** changes the desktop while you watch: the wallpaper (Aurora,
  Sunset, Forest, Ocean, Graphite) and accent colour, window snapping, what
  a double click on a title bar does and where new windows open, key repeat
  and the Super key, mouse speed, left-handed buttons and natural scrolling,
  the time zone and the taskbar clock (24-hour, seconds, date); Display and
  About show the screen, the system, memory and uptime. Every change is
  saved at once to `/usr/etc/desktop/settings` (on the EXSDATA disk, so it
  survives reboots; the defaults are in `/etc/desktop/settings`) and exsd
  reads it again. The time zone goes to `/usr/etc/timezone`, which libc's
  `localtime` follows, so `date`, `ls -l`, the Clock and the Calendar show
  local time too (`date -u` for UTC). Ctrl+Tab moves between the pages.

  ![Settings](screenshot-settings.png)

- **A picture as the wallpaper:** the sixth swatch on Settings > Appearance
  is *Picture*. Type the name of a BMP, PNG or PPM file (Paint's pictures
  work) and press Enter, then pick how it covers the screen: *Fill* (the
  default, cropping what sticks out), *Fit*, *Stretch*, *Center* or *Tile*.
  The swatch shows a thumbnail, and the choice is kept across reboots like
  every other setting (`wallpaper = picture`, `wallpaper_picture`,
  `wallpaper_fit`). From the shell, `wallpaper` does the same:

  ```
  wallpaper                          # what it is now
  wallpaper /usr/photo.png           # a picture, filling the screen
  wallpaper /picture.ppm fit         # ... or fitted, stretched, centred, tiled
  wallpaper tile                     # another fit for the same picture
  wallpaper aurora                   # back to a gradient (picture: back again)
  ```

  The decoders are written for exs (`desktop/exsd/image.c`, PNG inflated
  with pkg's own `inflate`): BMP at 1 to 32 bits a pixel (uncompressed or
  bit fields, with alpha), PNG of every colour type and depth, interlaced
  or not, with transparency, and PPM/PGM. Pictures are scaled smoothly
  (bilinear up, averaged down) and can be up to 8192 pixels a side. A file
  that can't be read leaves the Aurora wallpaper, and exsd says why on its
  log.

- **exsd** is the window server and window manager in one process. It takes
  over the framebuffer (`/dev/fb0`) and input (`/dev/events`), composites
  windows with drop shadows over the wallpaper, draws title bars, the
  taskbar and the cursor, and only redraws what changed.
- **Window management:** windows move by their title bar (or anywhere with
  Alt held), resize from every edge and corner, maximize on a double click
  and minimize to the taskbar. Drag a window to the left or right edge of
  the screen to fill that half, to a corner for a quarter, or to the top to
  maximize; a preview shows where it will go, and dragging it away gives it
  back its size. Windows stick to the screen edges as they come close, and
  can't be lost off screen.

  | Keys | |
  |---|---|
  | Super+Left / Super+Right | tile to the left or right half (again from the other side: back to normal) |
  | Super+Up / Super+Down | maximize / restore; on a tiled window, move between halves and quarters |
  | Super+Down on a normal window | minimize |
  | Super+D | show the desktop, and again to bring the windows back |
  | Alt+Tab, Shift+Alt+Tab | switcher with window previews, most recent first; let go of Alt to switch, Esc to stay |
  | Alt+F4 | close the window |
  | Ctrl+Alt+T | open a terminal |
  | Super (alone) | the launcher |

  Middle-clicking a taskbar button closes that window. The geometry
  (hit testing, snap zones, tiling, resizing and placement) is in
  `desktop/exsd/layout.c`, unit-tested on the host by `make verify-unit`.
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
  per-process CPU and memory, End process), Settings (above), Software (browse, search,
  install, update and remove packages with `pkg`), Clock (clock face,
  stopwatch with laps, countdown timer), Calendar (month view, ISO weeks,
  keyboard navigation), Paint (brush, line, rectangle, ellipse, fill and
  eraser, undo, PPM files), Mines (three sizes, first click always safe,
  playable from the keyboard), Package Maker (build packages and upload
  them to a package server) and a Widget Gallery.
  Each is one file in `desktop/apps/`, installed in `/apps`;
  `rootfs/apps/.list` lists what the launcher shows.

The kernel gained what the desktop needed: a framebuffer device that apps
can map, an input event device for keyboards, mice (PS/2 with wheel, USB
boot mice and HID report parsing, so QEMU's USB tablet works) and their
buttons, shared memory, Unix domain sockets, `poll`/`select`, non-blocking
I/O, pseudo-terminals, shared `mmap`, per-process CPU and memory accounting,
and `kill` for other processes.

### Threads

The kernel runs several threads per process: `clone` with the flags pthreads
use, `futex` (wait, wake, timeouts), `set_tid_address` so `pthread_join` can
sleep until a thread is gone, and `exit` (one thread) versus `exit_group`
(the process). `kill`, `exit` and `execve` end every thread of a process.

libc has pthreads on top: threads with their own stacks, joinable or
detached; mutexes (normal, recursive, error-checking), condition variables
(with `CLOCK_MONOTONIC` timeouts), read-write locks, spinlocks, `pthread_once`
and thread-specific keys with destructors. Thread-local storage works
(`_Thread_local`, `errno` per thread), using the x86-64 TLS layout compilers
expect, and `malloc` is thread safe. `threadtest` checks all of it.

### Kotlin

Kotlin programs for exs are built with Kotlin/Native for its `linux_x64`
target, which already speaks the Linux system call conventions exs uses.
Only the last step differs: `tools/exs-ld` links the program statically
against exs's crt0 and libc (which carry the few glibc entry points the
Kotlin runtime calls, such as `__cxa_atexit` and `_dl_find_object`) and the
C++ runtime from your system compiler. The whole Kotlin runtime works:
garbage collection, exceptions, `Worker` threads, `platform.posix`.

**exs.ui** (`kotlin/exsui/`) wraps the toolkit for Kotlin:

```kotlin
import exs.ui.*

fun main() = app {
    window("Hello", 320, 160) {
        vbox(spacing = 8, padding = 16) {
            val name = textbox("Your name")
            val greeting = label("")
            button("Say hello", primary = true) { greeting.text = "Hello, ${name.text}!" }
        }
    }
}
```

It has windows (close and key handlers, dialogs), every widget, canvases
with a `Gfx` drawing API, timers, file descriptor watches and the
clipboard. Callbacks are released when their widget or window is destroyed.

**The Gradle plugin** (`kotlin/gradle-plugin/`, id `exs.app`) sets this up for
a project:

```kotlin
// build.gradle.kts
plugins { id("exs.app") }

exs {
    programName = "calculator"
    version = "1.0"
    description = "A calculator written in Kotlin"
}
```

Sources go in `src/exsMain/kotlin`. `./gradlew installExs` builds the program
and puts it where `make` adds it to `/bin` (or `/apps`, for a built-in app); `./gradlew packageExs` writes
`build/exs/calculator-1.0.pkg` for `pkg install`. It finds the exs tree by
looking upwards from the project (or `exs.root` in `gradle.properties`, or
`$EXS_ROOT`), and needs `make` to have been run there first. Open `kotlin/`
in IntelliJ IDEA to get completion for both the Kotlin and the exs.ui API.

The samples in `kotlin/samples/` are `calculator` (a desktop app), `khello`
and `ktest` (which checks the runtime). `make kotlin` builds them all and
then the system with them.

### Java

exs has its own Java runtime, which runs programs compiled for any release
from Java 8 to Java 25: `pkg install java`, then

```
exs:/$ java Hello            # Hello.class in the current directory
exs:/$ java -cp app.jar:lib com.example.Main
exs:/$ java -jar app.jar     # runs the manifest's Main-Class
```

Compile on any machine with `javac --release N` for any N from 8 to 25 (an old
JDK's own javac works too) and copy the class files or jar over. One `java`
runs them all, the way JDK 25 runs a Java 8 jar, so there is nothing to switch
between. It is not the JDK but a JVM written for exs
(`java/vm/`, about 5,000 lines of C) and a compact class library written in
Java (`java/lib/`). Programs using the language and these parts of the library
print what they print on the JDK, to the digit:

- The language: records, sealed types, pattern matching in `switch` and
  `instanceof`, enums, lambdas and method references, text blocks, `var`,
  generics, inner, local and anonymous classes, try-with-resources, and from
  Java 22 to 25 unnamed variables (`_`), statements before `super()`, module
  imports and compact source files: a file with just `void main() { ... }`,
  run with the Java 25 launch protocol (an instance `main`, or one without
  `String[]`).
- What javac makes for older releases: Java 8's `StringBuilder` concatenation,
  synthetic accessors and `$SwitchMap$` classes, and Java 9 and 10's private
  interface methods.
- `java.lang` (strings, boxes, `Math`, `StringBuilder`, exceptions with stack
  traces), `java.util` (the collections with the JDK's iteration order,
  `Formatter`/`printf`, `Scanner`, `Random`, `Optional`, `BitSet`), streams and
  collectors and Java 24's gatherers (`Stream.gather`, `Gatherers`),
  `java.util.regex`, `java.math`, `java.io` and `java.nio.file` (files,
  directories, standard input), and Java 25's `IO` (`IO.println`,
  `IO.readln`).
- Uncaught exceptions and their stack traces, including the JDK's helpful
  `NullPointerException` messages (`Cannot invoke "String.length()" because
  "name" is null`).

The JVM interprets bytecode. It has a mark-and-sweep garbage collector that
finds roots conservatively, loads classes lazily from directories and jars,
and implements the `invokedynamic` bootstraps javac uses (string concatenation,
lambdas, record methods, pattern switches, including the primitive type labels
javac 23 and later use for record components) natively. Options: `-cp`, `-jar`,
`-D`, `-Xmx` (128 MB by default), `-Xss`, `-verbose:class|gc`, `-version`.

Limits: one thread (`Thread.start` throws `UnsupportedOperationException`);
`Class` has names, `forName` and type tests but no `Method` or `Field` reflection; no networking, no `java.time`, AWT or
Swing; `Gatherers.mapConcurrent` maps one element at a time; preview features
(`--enable-preview`) are not supported; interpreted, so programs run several
times slower than on the JDK.

The class library is compiled by the host's `javac` (JDK 21 or later). Without
one, the build leaves the `java` package out. Each program in `java/tests/` is
compiled for the release its first line names (`// release: 8`, 21 without
one): `Java8`, `Java11`, `Java17` and `Java25` cover what is new in each, and
the Java 25 one needs JDK 25 to compile (an older javac leaves it out).
`make java-test` runs them on the host build of the JVM and on the JDK and
compares their output, and also compiles `Java8.java` for every release from 9
to 25 and checks each build. The boot test runs them on exs as well.

Known limits, to address as later steps need them: one CPU core; disk and USB
I/O are polled; no USB 3 hubs (USB 2 hubs work, and a USB 3 hub's keyboards
and mice are on its USB 2 half); no EHCI/UHCI/OHCI (USB 2 and 1.1 only)
controllers; no I2C touchpads; no USB storage, so on real hardware
the boot stick (and its repository) is not readable yet; networking is
IPv4 on e1000-family cards only, TCP connects out but cannot listen yet, and
IP fragments are dropped;
signals can't stop and continue a process (no job stopping);
no file permissions or users; programs are linked statically; Kotlin
programs are about 0.5 to 1.5 MB each, since every one carries the runtime.

**Step 5 started:** Linux programs run on exs unmodified. The long-term aim
is to run real Linux applications (up to games such as War Thunder's Linux
client) by speaking Linux's system call interface, rather than porting them.

### Linux compatibility

Statically linked x86-64 Linux programs, built against glibc or musl on a
Linux machine, run on exs as they are: Ubuntu's static `busybox` runs its
shell (scripts, traps, background jobs), `ps`, `top`, `free`, `awk`, `sed`,
`tar`, `gzip`, `find`, `timeout` and the rest. What made that possible:

- **Signals**, as Linux delivers them: handlers run in a signal frame laid
  out like Linux's `rt_sigframe` (so glibc's and musl's `sa_restorer` and
  `ucontext_t` work), on the alternate stack if asked, with the interrupted
  registers and FPU state restored by `rt_sigreturn`. Masks and pending
  signals per thread and process, `SA_RESTART`/`EINTR` for every blocking
  call, `sigsuspend`, `sigtimedwait`, `pause`, `alarm`, `setitimer`,
  `SIGCHLD`, `SIGPIPE`, CPU faults as `SIGSEGV`/`SIGILL`/`SIGFPE`/`SIGBUS` to
  their handlers, and default actions. `kernel/proc/signal.c`.
- **Process groups and sessions**, and a foreground group per terminal:
  Ctrl+C sends `SIGINT` to it. exs's shell runs each pipeline in its own
  group, so Ctrl+C now stops the running program instead of being ignored.
- **More system calls**: the `*at()` family with real directory descriptors
  (`AT_EMPTY_PATH` too), close-on-exec everywhere, `dup3`, `pread64`/`pwrite64`,
  `clock_nanosleep`, `utimensat`, `readlinkat`, `fchdir`, `prlimit64`,
  `getrusage`, `times`, `statfs`, uid/gid calls, `time`.
- **`/proc`**: `meminfo`, `uptime`, `mounts`, `cpuinfo`, `stat`, `loadavg`,
  and a directory per process with `stat`, `status`, `cmdline`, `comm` and
  `statm`. `/proc/self/exe` works for `readlink`, `open` and `execve`.
  `kernel/fs/procfs.c`.
- **`strace program`** logs every system call a program (and what it
  starts) makes, as `[tid] number(arguments) = result`, which is how the
  missing calls were found.

**Dynamically linked programs** run too, with their own `ld.so` and shared
libraries copied from a Linux system: a glibc C program using `dlopen`,
threads and thread-local storage, a C++ program with `libstdc++`
(exceptions, RTTI, `std::thread`), and Ubuntu's own `bash` and coreutils `ls`.
For that:

- **The ELF loader** loads position-independent (`ET_DYN`) programs at
  `0x555555554000` as Linux does, and for a program with a `PT_INTERP` it
  loads that interpreter (glibc's `ld-linux-x86-64.so.2`) beside it and starts
  there, with the full auxiliary vector (`AT_BASE`, `AT_PHDR`, `AT_ENTRY`,
  `AT_PLATFORM`, `AT_HWCAP`, `AT_EXECFN`...). `ld.so` maps the libraries
  itself with `mmap`. `kernel/proc/elf.c`.
- **`#!` scripts** run under the interpreter (and one argument) their first
  line names.
- **`mprotect`** really changes page protection (`PROT_NONE` too), which
  glibc needs for thread stacks' guard pages and `ld.so` for read-only
  relocations.
- **Symbolic links** in the root filesystem: `ln -s`, `symlink`, `readlink`,
  `lstat`, links followed in every part of a path (`ELOOP` after 40), and
  `ls -l` shows `name -> target`. So a Linux root can be put anywhere and
  `/lib64` and `/lib` pointed at it:

```
exs:/$ export R=/mnt/sata0p1/linux/root
exs:/$ ln -s $R/lib64 /lib64; ln -s $R/lib /lib
exs:/$ $R/bin/bash -c 'echo $BASH_VERSION'
5.2.21(1)-release
```

The boot test runs the host's `busybox` if it is statically linked
(`BUSYBOX=/path` to pick one; `file $(which busybox)` says which it is) and the
programs in `tests/linux/`, which it builds with the host's `cc -static`, from
the boot disk. `tools/linuxbins.py` also builds `tests/linux/dynamic/` with the
host's `cc` and `c++` and copies them, the host's `bash` and `ls`, its `ld.so`
and every library they need (as `ldd` finds them) into a small Linux root on
the boot disk (`linux/root`). Checks for whatever the host can't provide are
skipped.

Not there yet: private file mappings are copies made at `mmap` time (a
large program is read in whole when it starts), `vfork`
copies like `fork`, stopping and continuing processes, `epoll`, `eventfd`,
`memfd`, file-backed `mmap` that stays in sync with the file, more than one
CPU.

### Windows and Linux programs: the compat package

`pkg install compat` brings two launchers, in the spirit of Wine and Proton:

- **`exwin`** runs 64-bit Windows console programs (`.exe` files built for
  x64 with MinGW-w64, clang or MSVC). Like Wine it is a loader plus its own
  versions of the Windows DLLs: it maps the program and the DLLs that come
  with it, relocates them, points their imports at its `kernel32.dll`,
  `msvcrt.dll`/`ucrtbase.dll` (and the `api-ms-win-crt-*` API sets),
  `ntdll.dll`, `advapi32.dll` and `user32.dll`, gives each thread a TEB
  (`gs:[0x30]`, with the kernel keeping a GS base per thread), runs DLL
  entry points and TLS callbacks, and starts the program on a stack of the
  size it asks for. Windows code calls the Microsoft x64 convention, so each
  function there is declared `ms_abi` and written on exs's C library and
  system calls. What is there: files (`CreateFile`, `FindFirstFile`...,
  `C:\` and every drive letter are exs's `/`), the console (colors become
  ANSI codes), memory (`VirtualAlloc`, heaps), threads, critical sections,
  SRW locks, condition variables, events, mutexes, semaphores, TLS slots,
  time, UTF-8/UTF-16 conversion, `LoadLibrary`/`GetProcAddress`, and the C
  runtime with Windows' own `printf` formats, 32-bit `long`, UTF-16
  `wchar_t`, `setjmp`/`longjmp` and MinGW's and MSVC's startup code. A
  Windows program also starts by its name, as a Linux one does: the kernel
  hands files that begin with `MZ` to `/usr/bin/exwin`.
- **`exlinux`** runs Linux programs with the Linux system they came from.
  Static ones need nothing (exs already speaks Linux's system calls);
  dynamically linked ones need their `ld.so` and libraries, so exlinux
  points `/lib64` and `/lib` at a Linux root, sets `LD_LIBRARY_PATH` and
  `PATH` to look there, and finds the program in the root's `bin`
  directories.

```
exs:/$ pkg install compat
exs:/$ exwin hello.exe            # or just ./hello.exe
exs:/$ exwin --imports app.exe    # what it imports, and what exwin has
exs:/$ exlinux --set-root /mnt/sata0p1/linux/root
exs:/$ exlinux bash -c 'echo hi'  # the Linux root's own bash
exs:/$ exlinux --info prog        # static, dynamic, Windows, 32-bit...
```

A function exwin doesn't have yet stops the program with its name
(`exwin: the program called KERNEL32.dll!Foo, which exwin does not have
yet`) only when it is called, so programs run as far as they can. Not there
yet: windows and graphics (`user32`/`gdi32` beyond a message box printed to
the console, DirectX, Vulkan), C++ and structured exceptions (SEH unwinding),
32-bit Windows and 32-bit Linux programs, Windows services, the registry,
sockets (`ws2_32`), and running a real Wine or Proton (those need Linux's
graphics and audio stacks). `make win-test` runs the Windows test programs
on exwin built for the Linux host; the boot test runs them on exs.

## Build and run

On CachyOS / Arch:

```sh
sudo pacman -S --needed clang lld llvm make qemu-desktop edk2-ovmf mtools python
make run        # QEMU window, serial log in the terminal
make run SAFE=1 # the same, in safe mode (see "Safe mode")
make test-usb   # USB mouse and keyboard behind a hub, mice plugged in and out, PS/2 mouse
make test       # headless boot test: types commands over a USB keyboard, checks the output, installs packages from the package server over the network, starts the desktop and clicks in it, reboots once, then boots in safe mode
make test-safe  # safe mode from the command line file instead of holding Shift
make test-native # a boot without the developer tools, as on a real PC
make test-ps2   # the same checks typing on the PS/2 keyboard, with the e1000e network card
make run-bios   # boot build/exs.img on a BIOS (QEMU's SeaBIOS) with the exs BIOS loader
make test-bios  # boot test on a BIOS: the shell, the desktop and safe mode, from build/exs.img
make serve      # the package server for `make run` (see "The package server")
make config     # the settings from exs.conf (see "Configuration")
```

On Debian/Ubuntu the packages are `clang lld llvm make qemu-system-x86 ovmf mtools`.
If OVMF is somewhere unusual, pass `OVMF_CODE=... OVMF_VARS=...` to make.

For the Kotlin apps you also need a JDK (17 or newer; the one bundled with
IntelliJ IDEA works through `JAVA_HOME`) and the static C++ runtime
(`gcc` on Arch, `libstdc++-13-dev` or similar on Debian/Ubuntu):

```sh
make kotlin     # Gradle downloads Kotlin/Native into ~/.konan the first time
make run        # then try: exsd calculator
```

`make test` and `make test-ps2` include the Kotlin checks once `make kotlin`
has been run.

### Verification (DO-178C-aligned)

```sh
make verify     # unit tests, the boot test with coverage, traceability report
```

`make verify` runs the host unit tests (`tests/unit`), boots an instrumented
build (`make COVERAGE=1`) through the boot test with statement, decision and
MC/DC coverage of the kernel and every program, and writes
`build/verify/report/index.html`: requirements, tests, results, coverage and
every trace problem. The requirements, plans, gap analysis and problem
reports are in `cert/` ([cert/README.md](cert/README.md)); exs is not
certified, and the gap analysis says what that would still take.

## Real hardware (experimental)

The developer tools (the test programs `crash`, `ipctest`, `memtest`,
`protecttest` and `threadtest`, `strace`, and the Widget Gallery app) are only
there when exs is started by `make run` or a boot test: QEMU passes the word
`dev` to the kernel (through its fw_cfg device, not on the boot disk), so a
stick or ISO boots on a real PC without them. To have them there too, put
`dev` in the stick's `cmdline` file; to see exs in QEMU as a real PC shows it,
`make run DEV=0`.

`make img` writes `build/exs.img`: a GPT disk with an EFI system partition.
Write it to a USB stick (`sudo dd if=build/exs.img of=/dev/sdX bs=4M
conv=fsync`), turn Secure Boot off and boot it. The same stick boots on PCs
that start the old way (BIOS, or UEFI in legacy/CSM mode): the exs BIOS
loader is in its boot sector, and does what the UEFI loader does (Shift for
safe mode, Ctrl for the text console, the `cmdline` file). It needs a VESA
graphics mode with 32-bit colour, which practically every graphics card since
the 2000s has. A few old BIOSes only boot a disk with a partition marked
active, which this GPT disk does not have.

Keyboards and mice: USB keyboards and mice work on the machine's xHCI (USB 3)
controller, plugged in directly or through USB 2 hubs, also when plugged in
after exs has started. On Intel 7, 8 and 9 series chipsets exs moves the USB
ports from the EHCI controller to xHCI; machines with only EHCI/UHCI/OHCI
USB (from before about 2012) have no USB input yet. Laptop touchpads on the
PS/2 port (Synaptics, ALPS, Elantech) work in their basic mode: pointer,
buttons and tap-to-click as the touchpad's firmware does it, no two-finger
scrolling. Most laptops from about 2016 on have an I2C touchpad instead,
which exs has no driver for yet; it says so at boot, and some firmware setups
have an option to switch the touchpad to PS/2 ("Basic" or "Legacy" mode).
`cat /proc/input` lists the keyboards and mice exs found, with a count of
reports from each: a quick way to see what works on a machine.

`make iso` writes `build/exs.iso` for VMs and CDs (VirtualBox, VMware,
GNOME Boxes, Ventoy). It needs `xorriso` (`libisoburn` on Arch). The VM must
use UEFI firmware, not BIOS. The ISO can be written to a USB stick the same
way as `exs.img`.

## Layout

| Path | What |
| --- | --- |
| `boot/` | UEFI loader: reads `\kernel.elf`, `\initrd.tar` and the command line (`\cmdline`, Shift held for safe mode), sets up the framebuffer and page tables |
| `boot/bios/` | BIOS loader: a boot sector and a stage 2 that reads the same files from the FAT partition through the BIOS, sets a VESA mode and starts the kernel with the same `boot_info` (`tools/mkbios.py` installs it on `exs.img`) |
| `include/` | headers shared by loader and kernel (`bootinfo.h`, `elf.h`) |
| `kernel/arch/` | GDT/IDT, interrupt and syscall entry, ACPI, APIC, PIC/PIT, timer |
| `kernel/mm/` | physical pages, page tables, heap |
| `kernel/proc/` | scheduler, processes, ELF loader, system calls |
| `kernel/fs/` | VFS, ramfs, initrd (tar) unpacker, FAT, pipes, shared memory, Unix sockets |
| `kernel/dev/` | console, terminals and ptys, framebuffer and input devices, PS/2, serial, PCI, block layer, AHCI, NVMe, xHCI |
| `kernel/net/` | the e1000 driver, Ethernet, ARP, IPv4, ICMP echo, UDP, TCP, DHCP, /etc/net.conf and /etc/hostname |
| `libc/` | the C library: `include/` headers, `src/` implementation |
| `user/bin/` | base programs (one `.c` file each) |
| `user/pkg/` | the package manager |
| `packages/` | sample packages, built into the repository |
| `ui/` | the exsui toolkit (`include/exsui.h`), drawing (`exs_gfx.h`), the window protocol (`exs_wire.h`), fonts |
| `desktop/exsd/` | the window server: compositing, window management, taskbar, menu, settings, wallpaper pictures (`image.c`) |
| `desktop/bin/` | desktop commands in `/bin` (`wallpaper`) |
| `desktop/apps/` | desktop apps (one `.c` file each) |
| `kotlin/` | Kotlin: the `exs.ui` bindings, the Gradle plugin, sample apps |
| `java/` | Java: the JVM (`vm/`), the class library (`lib/`) and test programs (`tests/`) |
| `compat/` | other systems' programs: `win/` is exwin (Windows PE loader and DLLs), `linux/` is exlinux |
| `exs.conf` | build settings: host name, package repositories, network (see "Configuration") |
| `rootfs/` | extra files copied into the initrd (the build adds the `/etc` files from `exs.conf`); `apps/.list` is the list of built-in apps |
| `cert/` | DO-178C life cycle data: plans, requirements, gap analysis, problem reports, verification records |
| `tests/unit/` | host unit tests of libc, pkg and kernel code, by low-level requirement |
| `cov/` | coverage support for `make COVERAGE=1` builds (`/dev/cov` record format, raw profile writer) |
| `tools/` | font generator, GPT image maker, configuration writer (`genconfig.py`) and its tests, repository builder (`mkrepo.py`), the package server (`pkgserver.py`) and its tests, QEMU boot test, `exs-ld` (links Kotlin/Native programs), `mkjar.py` and `java_test.py` (Java), coverage and traceability reports (`covreport.py`, `trace.py`) |

Memory layout after boot: the kernel runs at `0xFFFFFFFF80000000`, all physical
memory is mapped at `0xFFFF800000000000`, and low memory is still identity
mapped only until the kernel switches to its own page tables. Device memory is
mapped at `0xFFFFFF0000000000`; user programs live below `0x0000800000000000`.

## Plan

1. ~~Boot to a kernel in QEMU~~
2. ~~Core kernel: memory, processes, system calls, filesystems, disk and USB
   drivers; boot to a real shell~~
3. ~~libc and the `pkg` package manager~~
4. ~~Desktop: compositor and window manager, a C UI toolkit, Kotlin/Native
   bindings and a Gradle plugin that builds and packages Kotlin apps~~
5. Linux compatibility: static Linux programs and dynamic linking with
   glibc's `ld.so` (done), Windows console programs with exwin (started), then a real Linux
   userland, SMP, X11 on the desktop, audio, and 3D
