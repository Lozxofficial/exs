# exs

**exs is an x86-64 operating system written from scratch.** Its bootloaders,
kernel, C library, shell, package manager, window manager and desktop apps are
all written for exs, mostly in C, with apps in Kotlin and a Java runtime on
top. One disk image boots on both UEFI and BIOS PCs, in QEMU or on real
hardware.

![The exs desktop: Files, System Monitor and the Kotlin Calculator](docs/screenshots/desktop.png)

- [Highlights](#highlights)
- [Quick start](#quick-start)
- [Using exs](#using-exs): shell, commands, disks, power, safe mode
- [The desktop](#the-desktop): windows, apps, the IDE
- [Packages](#packages): `pkg`, the package server, the bundled packages
- [Running other programs](#running-other-programs): Linux, Windows, Java, Kotlin
- [Building and testing](#building-and-testing)
- [Real hardware](#real-hardware)
- [Verification (DO-178C)](#verification-do-178c)
- [Layout](#layout)
- [Limits and plans](#limits-and-plans)

## Highlights

| | |
|---|---|
| **Boot** | Its own UEFI loader and BIOS loader, both in the one `exs.iso`, for CDs and USB sticks. Hold Shift for safe mode, Ctrl for the text console. |
| **ARM** | Also builds and runs on 64-bit ARM (`make ARCH=aarch64 run`): the same kernel, libc, shell, packages and desktop on QEMU's `virt` machine with UEFI. |
| **Kernel** | Preemptive scheduler, threads, virtual memory with NX, Linux x86-64 system call numbers, signals, `/proc`, ACPI power off and reset. |
| **Storage** | AHCI (SATA) and NVMe, GPT and MBR partitions, FAT16/FAT32 with long names, read and write. |
| **Input** | USB keyboards and mice on xHCI, also behind USB 2 hubs and hot plugged; PS/2 keyboard, mouse and touchpad; I2C (HID over I2C) laptop touchpads. |
| **Network** | IPv4 on Intel e1000/e1000e (including I217/I219), virtio-net, RTL8139 and RTL8168/8111 cards, plus loopback: DHCP or a static address, DNS, TCP (connecting and listening), UDP and ping sockets; `ping`, `ifconfig`, `netstat`, `wget`, `nslookup` and `nc`. |
| **Userland** | Its own libc with pthreads, a fish-style shell, over 60 commands. |
| **Desktop** | `exsd`, a compositing window server and window manager, the `exsui` toolkit and a dozen built-in apps, among them an IDE that builds and runs projects. |
| **Packages** | `pkg` with dependencies, checksums and HTTP repositories, plus a package server you can publish to. |
| **Compilers** | `cc` and `c++` for C and C++ with exs's own headers and C library, and `csc` for C#, which makes jars for exs's JVM. All three are written from scratch, run on exs and build from the IDE. |
| **Compatibility** | Unmodified Linux programs (static and dynamic), 64-bit Windows console programs (`exwin`), Java 8 to 25. |
| **Verification** | Host unit tests, an automated QEMU boot test, MC/DC coverage and DO-178C-style traceability. |

## Quick start

On CachyOS or Arch:

```sh
sudo pacman -S --needed clang lld llvm make qemu-desktop edk2-ovmf mtools python
make run
```

On Debian or Ubuntu:

```sh
sudo apt install clang lld llvm make qemu-system-x86 ovmf mtools python3
make run
```

`make run` builds everything and boots exs in a QEMU window, straight to the
desktop, with the serial log in your terminal. If OVMF is installed somewhere
unusual, pass `OVMF_CODE=... OVMF_VARS=...` to make.

Some parts need more tools and are left out of the build when those are
missing:

| For | Install |
|---|---|
| The `java` package | a JDK, 21 or newer (25 for the Java 25 tests) |
| Kotlin apps (`make kotlin`) | a JDK 17 or newer and the static C++ runtime (`gcc` on Arch, `libstdc++-13-dev` or similar on Debian/Ubuntu) |
| Windows test programs built with MinGW | `mingw-w64-gcc` (Arch) or `gcc-mingw-w64-x86-64` (Debian/Ubuntu) |
| Linux compatibility tests | a statically linked `busybox` (`busybox-static` on Debian/Ubuntu) |
| `make iso` | `xorriso` (`libisoburn` on Arch) |
| `make docker` | Docker (or Podman: `make docker DOCKER=podman`) |

## Using exs

### The shell

`sh` runs pipelines (`a | b`), `;`, `&&`, `||`, redirections (`>`, `>>`, `<`,
`2>`, `2>&1`), quotes, `$VAR`, `$?` and `~`, and runs scripts (`sh file`,
`sh -c '...'`). `cd`, `pwd`, `export`, `unset`, `history`, `exit` and `help`
are built in, and programs are found on `$PATH` (`/bin:/usr/bin`). Each
pipeline runs in its own process group, so Ctrl+C stops the running program.

Line editing works like fish: as you type, the newest earlier command that
starts the same way appears in grey, and Right, End or Ctrl+F accepts it. Up
and Down step through earlier commands that contain what you typed.
`history text` searches, `history clear` empties it, and a command starting
with a space is not saved.

Like fish's greeting, every new interactive shell (each terminal you open)
first runs a startup file: the first of `~/.shrc`, `/usr/etc/shrc` and
`/etc/shrc` that exists. The one exs ships runs `exfetch` when the exfetch
package is installed (`pkg install exfetch`). Put your own commands in
`/usr/etc/shrc`, which is kept on the data disk, or leave it empty to turn
the greeting off.

![A new terminal greets with exfetch](docs/screenshots/terminal-greeting.png)

![Shell history suggestions](docs/screenshots/shell-history.png)

### Commands

The base system in `/bin` has:

- **Files:** `ls`, `cat`, `cp`, `mv`, `rm`, `ln -s`, `mkdir`, `rmdir`,
  `touch`, `find`, `du`, `stat`, `realpath`, `basename`, `dirname`
- **Text:** `head`, `tail`, `tac`, `wc`, `sort`, `uniq`, `tr`, `cut`, `nl`,
  `rev`, `tee`, `diff`, `cmp`, `sha256sum`, `base64`
- **Editing:** `nano`
- **Development:** `as` (x86-64 assembler); `cc`, `c++` and `csc` come as packages
- **Shell helpers:** `echo`, `printf`, `seq`, `yes`, `expr`, `test`,
  `xargs`, `which`, `env`, `sleep`, `clear`, `true`, `false`
- **System:** `ps`, `kill`, `free`, `uptime`, `uname`, `date`, `hostname`,
  `whoami`, `strace`
- **Disks:** `lsblk`, `clone`, `sync`
- **Network:** `ifconfig`, `ping`, `netstat`, `wget`, `nslookup`, `nc`
- **Power:** `shutdown`, `poweroff`, `reboot`, `halt`
- **Desktop:** `exsd` (start the desktop), `wallpaper`
- **Packages:** `pkg`

Every FAT partition is mounted at `/mnt/<device>` when exs starts, and the disk
labelled `EXSDATA` is mounted as `/usr`, where packages and settings are kept.
`cat /proc/input`, `cat /proc/power`, `cat /dev/net`, `cat /proc/sockets` and
`cat /dev/cmdline` show what exs found on the machine, and `dmesg` the
kernel's messages.

### Editing text: `nano`

`nano file` edits a file right in the terminal, on the text console as well
as in the desktop Terminal. It works like GNU nano, with the same keys shown
in the two help lines at the bottom (`^` is Ctrl, `M-` is Alt, or Esc then
the key):

| Keys | |
|---|---|
| `^O` / `^S` | write the file (`^O` asks for the name) |
| `^X` | exit, asking first if there are unsaved changes |
| `^W`, `M-W`, `M-Q` | search, then the next or previous match |
| `^\` (or `M-R`) | search and replace, one match at a time or all |
| `^K` / `^U` | cut the line (several `^K` in a row cut several) / paste |
| `M-A`, `M-6` | set the mark to cut or copy a region |
| `M-U` / `M-E` | undo / redo |
| `^_` (or `M-G`) | go to a line, or `LINE,COLUMN` |
| `^C` | where the cursor is |
| `^G` | all the keys |

`nano +LINE file` starts at a line, `-l` shows line numbers (`M-N` toggles
them), `-v` opens a file read only and `-x` hides the help lines. Files with
Windows line endings are kept that way.

![nano in the desktop Terminal](docs/screenshots/nano.png)

### Disks: `lsblk` and `clone`

```
$ lsblk
NAME              SIZE TYPE MOUNTPOINT
nvme0              64M disk /mnt/nvme0
sata1              64M disk
`-sata1p1        62.9M part /mnt/sata1p1
sata2              64M disk /usr
```

`lsblk -f` shows filesystems (type, label, UUID), `-l` a flat list, `-d` disks
only, `-b` sizes in bytes and `-n` no header.

`clone` copies a disk or partition block for block, like `dd` or Clonezilla's
disk-to-disk mode. Either side can be an image file:

```sh
clone -l                                # disks and partitions, sizes, mount points
clone sata1 sata3                       # copy disk sata1 onto sata3 (asks first)
clone -v nvme0p2 sata1p1                # then read both back and compare
clone /dev/sata1 /mnt/nvme0/sata1.img   # save a disk to a file
clone -y /mnt/nvme0/sata1.img sata1     # write it back without asking
```

It refuses a target that is mounted, overlaps the source or is too small, and
asks for `yes` before writing unless given `-y`.

### Network: `ifconfig`, `ping`, `wget` and friends

```
$ ifconfig
eth0: e1000 82540EM, link up
        inet 10.0.2.15/24  gateway 10.0.2.2  dns 10.0.2.3  (dhcp)
        ether 52:54:00:12:34:56
        RX 251 packets, 323412 bytes
        TX 263 packets, 15296 bytes
        dropped 0 received, 0 sent
lo:     inet 127.0.0.1/8, 22 packets
```

```sh
ifconfig 192.168.1.50/24 gateway 192.168.1.1 dns 1.1.1.1   # a static address until the next boot
ifconfig dhcp                     # back to DHCP
ping -c 4 192.168.1.1             # Ctrl+C stops it without -c
wget http://192.168.1.20:8080/file.tar    # -O name, -O - for stdout, -q quiet
nslookup example.com              # A records; nslookup 1.2.3.4 asks for the name
nc -l 7000                        # listen; nc HOST 7000 connects; nc -z HOST PORT checks a port
netstat -tl                       # listening TCP sockets (-t TCP, -u UDP, -w ping, -l listening)
```

exs finds Intel e1000/e1000e cards (the 8254x and 8257x, 82583 and the
I217/I218/I219 built into Intel chipsets), virtio-net, Realtek RTL8139 and
RTL8169/8168/8111/8101; the first one found is `eth0`. `127.0.0.1` (and the
machine's own address) is loopback and works even without a card. Programs
can listen on TCP ports (`bind`, `listen`, `accept`) and send pings through
Linux-style ping sockets (`socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP)`).
`wget` speaks plain HTTP only: there is no TLS yet. The address set by
`ifconfig` lasts until the next boot; `NET_MODE` in `exs.conf` sets the one at
boot.

### Turning off and restarting

```sh
poweroff                  # off now (also: shutdown now)
reboot                    # restart now (also: shutdown -r now)
halt                      # stop the CPU, power stays on
shutdown +10 "back soon"  # in 10 minutes; shutdown 23:30 at a time
shutdown -c               # cancel a scheduled shutdown
```

The launcher has Restart and Shut down next to Log out. All of them ask
programs to end, flush every disk's cache, then turn the machine off with ACPI
S5 or restart it with the ACPI reset register. If those fail exs tries UEFI
`ResetSystem`, then the keyboard controller, port 0xCF9 and a triple fault.
There is no suspend yet.

### Safe mode and the text console

Hold **Shift** while exs starts for safe mode, or **Ctrl** to boot to the text
console instead of the desktop (both for safe mode on the text console). On
firmware that does not report held keys, the loader asks you to press **S** or
**T** instead. `make run SAFE=1` and `make run TEXT=1` do the same for every
boot by writing `safe` or `text` into the `cmdline` file on the boot disk.

In safe mode the `EXSDATA` disk is mounted at `/mnt/usr` instead of `/usr`, so
installed packages and saved settings are out of the way but can be repaired;
the shell only looks in `/bin`, the network card is not started, and the
desktop uses its default settings:

```sh
export PKG_ROOT=/mnt/usr
pkg remove badpackage               # take a broken package off the data disk
rm /mnt/usr/etc/desktop/settings    # back to the default desktop settings
```

![The desktop in safe mode](docs/screenshots/safe-mode.png)

## The desktop

exs boots to its desktop. The **exs** button (or the Super key) opens the
launcher, the taskbar switches between windows, and Log out (or
Ctrl+Alt+Backspace) drops to the shell, where `exsd` starts the desktop again.

**Welcome** opens over the desktop when exs starts: tiles to update the system
(`pkg update` and `pkg upgrade` in a terminal), find software, change the
wallpaper and colours, open Files, a terminal or About, and the keys worth
knowing. Untick *Open Welcome when exs starts* to stop it opening (the
`welcome` setting); it is still in the launcher. It doesn't open in safe mode
or when `exsd` is started with a command.

![Welcome](docs/screenshots/welcome.png)

| | |
|---|---|
| ![The launcher](docs/screenshots/launcher.png) | ![Restart and Shut down in the launcher](docs/screenshots/launcher-power.png) |

**The launcher** lists apps by category, with the three you used last at the
top. Start typing to search; if nothing matches, Enter runs what you typed as
a command. Packages add apps with a line in `/usr/share/desktop/apps.d/`
(`Name|command|category|description`).

**Window management:** move windows by the title bar (or anywhere with Alt
held), resize from any edge, and drag to a screen edge to snap to a half, a
quarter or full screen, with a preview of where it will go.

| Keys | |
|---|---|
| Super+Left / Super+Right | tile to the left or right half |
| Super+Up / Super+Down | maximize / restore, or move between halves and quarters |
| Super+D | show the desktop, and again to bring the windows back |
| Alt+Tab, Shift+Alt+Tab | the switcher, with window previews |
| Alt+F4 | close the window |
| Ctrl+Alt+T | open a terminal |
| Super | the launcher |

| | |
|---|---|
| ![Snap preview](docs/screenshots/wm-snap-preview.png) | ![The Alt+Tab switcher](docs/screenshots/wm-switcher.png) |

**Settings** changes the desktop live: wallpaper (Aurora, Sunset, Forest,
Ocean, Graphite or a picture) and accent colour, window snapping and
placement, key repeat, mouse speed, left-handed buttons and natural scrolling,
the time zone and the taskbar clock. Everything is saved at once to
`/usr/etc/desktop/settings`, so it survives reboots.

**Picture wallpapers:** pick *Picture* in Settings > Appearance, or use the
`wallpaper` command. BMP, PNG and PPM/PGM files work (decoders in
`desktop/exsd/image.c`), up to 8192 pixels a side, shown as Fill, Fit,
Stretch, Center or Tile.

```sh
wallpaper                      # what it is now
wallpaper /usr/photo.png       # a picture, filling the screen
wallpaper /picture.ppm fit     # fill, fit, stretch, center or tile
wallpaper aurora               # back to a built-in gradient
```

| | |
|---|---|
| ![Settings](docs/screenshots/settings.png) | ![A picture as the wallpaper](docs/screenshots/settings-picture.png) |

**Built-in apps** live in `/apps`, which the kernel protects from being
changed or removed: Terminal, Files, Text Editor, IDE, System Monitor, Settings,
Software (a front end for `pkg`), Welcome, Clock, Calendar, Paint, Mines,
Package Maker and Widget Gallery in C, and Calculator in Kotlin (after `make kotlin`).

![Software](docs/screenshots/software.png)

**How it works:** `exsd` is the window server and window manager in one
process. It owns the framebuffer and input devices, composites windows with
shadows, and only redraws what changed. Apps talk to it over a Unix socket
and draw into shared memory, so pixels never pass through the server (the
protocol is in `ui/include/exs_wire.h`). Apps are built on **exsui**
(`ui/`), a toolkit with layout boxes, buttons, text boxes, a multi-line
editor, lists, canvases and dialogs, with anti-aliased Inter and DejaVu Sans
Mono text.

### The IDE

**IDE** (in the launcher, where typing `ide folder` or `ide file` opens one) is a code editor for
projects. A project is a folder: its files are in a tree on the left and open
in tabs with syntax highlighting for C, Java, Kotlin, Python, shell, XML,
Makefiles, Markdown, JSON, SQL, MATLAB (`.m`) and config files, line numbers, bracket matching,
Makefiles, Markdown, JSON, SQL, PowerShell and config files, line numbers, bracket matching,
auto-indent and undo. Given a file, it opens the nearest folder above it with
a `.ide`, `build.sh`, `run.sh`, `Makefile` or `PKGINFO`.

**Build** (Ctrl+B) runs the project's build command and **Run** (F5) its run
command, in the project folder, after saving every open file. Their output
goes to the panel below the editor; F8, Enter or a double click on a
`file:line` in it opens that file at that line. The commands come from the
project's `.ide` file (the gear button writes it):

```
build = sh scripts/build.sh
run = sh run.sh
```

Without one, Build runs `build.sh` and Run runs `run.sh`, else the file in the
editor: a shell script with `sh`, a `.class`, `.java` (its compiled class) or
`.jar` with `java`, a `.m` file with `emat`, and a program as it is. exs has no C compiler yet, so C
code is edited here and built elsewhere.

Assembly files (`.s`, `.S`, `.asm`) are highlighted too, and with no build
command Build assembles the open file with `as -x` and Run also starts it.

### Assembly: as

`as` is an x86-64 assembler that reads GNU `as` syntax: AT&T by default and
Intel after `.intel_syntax noprefix`. It writes ELF64 relocatable `.o` files
that match what GNU `as` makes for the same source, or with `-x` a static
program that starts at `_start`:

```
as hello.s                 # hello.o
as -x hello.s -o hello     # a program
./hello
```

exs uses Linux system call numbers, so assembly programs call `syscall`
directly (`write` is 1, `exit` is 60). Examples are in `/share/examples/asm`.

![The IDE running an assembly program](docs/screenshots/ide-asm.png)

| Keys | |
|---|---|
| Ctrl+S, Ctrl+Shift+S | save, save all |
| Ctrl+N, Ctrl+O | new file, open a folder |
| Ctrl+W, Ctrl+Tab, Ctrl+Page Up/Down | close a tab, switch tabs |
| Ctrl+F, Ctrl+H, F3 | find, replace, find next |
| Ctrl+G | go to a line (`line:column`) |
| Ctrl+/ | comment lines out or back in |
| Ctrl+D, Ctrl+Shift+K, Alt+Up/Down | duplicate, delete, move lines |
| Tab, Shift+Tab | indent, unindent (the selected lines) |
| Ctrl+B, F5, Shift+F5 | build, run, stop |
| F8, Shift+F8 | next, previous `file:line` in the output |
| Ctrl+J, Ctrl+E | show or hide the output, go to the file tree |

![The IDE running a project](docs/screenshots/ide.png)

### C and C++: cc and c++

The `cc` package has a C compiler (C11 with the usual GNU extensions) and a
C++ compiler (classes, inheritance and virtual functions, templates,
overloading, references, lambdas, namespaces, constructors and destructors,
and the standard headers people reach for first: `<iostream>`, `<string>`,
`<vector>`, `<map>`, `<algorithm>`, `<memory>` and friends). Both make x86-64
assembly, assemble it with `as`'s library, and link it against exs's C library
with their own linker, so a program is one command away:

```
pkg install cc
cc hello.c -o hello && ./hello
c++ primes.cpp -o primes && ./primes 30
cc -S hello.c          # hello.s;  -c makes hello.o
```

`cc` builds every C program of exs, the JVM, and itself. It has no
optimiser yet, `long double` is `double`, and C++ has no exceptions or RTTI.
Examples are in `/usr/share/cc/examples`. In the IDE, Build and Run compile a
`.c` or `.cpp` file that is open on its own.

### C#: csc

The `csc` package (it pulls in `java`) compiles C# to class files for exs's
JVM and writes a jar with the runtime library it needs, so the jar also runs
on any Java 8 or later. It covers classes, structs, records and `with`,
interfaces, enums, generics with constraints, properties, indexers,
operators, delegates and events, lambdas and local functions, LINQ,
iterators (`yield`), pattern matching and `switch` expressions, nullable
types, `ref`/`out`, multidimensional arrays, string interpolation and
formats, exceptions, and the common parts of `System`,
`System.Collections.Generic`, `System.Linq` and `System.Text` (`System.IO` has files and streams, less tested).

```
pkg install csc
csc Hello.cs                  # Hello.jar
java -jar Hello.jar
csc -run Hello.cs -- exs      # compile and run, passing arguments
```

Not there yet: tuples, `async`/`await`, `dynamic`, unsafe code, and
attributes beyond being parsed. Examples are in `/usr/share/csc/examples`.

## Packages

### pkg

```sh
pkg list -a                  # everything in the repositories
pkg search text
pkg install fortune          # pulls in fortune-data, its dependency
pkg install /mnt/nvme0/hello-1.0.pkg
pkg update                   # refresh the package lists from http:// repositories
pkg upgrade
pkg remove fortune; pkg autoremove
pkg info grep; pkg files grep; pkg owner /usr/bin/grep
pkg repos                    # each repository and its package count
```

A package is a gzip-compressed tar with a `.PKGINFO` (name, version,
description, dependencies) and files laid out under `/usr`. A repository is a
directory or HTTP server with packages and an `INDEX`; `pkg` checks each
package's SHA-256 against it and refuses to overwrite another package's files.
Repositories are listed in `/etc/pkg/repos`, and `/mnt/*/repo` on any disk is
used too.

### Making and publishing packages

Add a directory to `packages/` and the build puts it in the repository on the
boot disk:

```
packages/mytool/PKGINFO       name: mytool
                              version: 1.0
                              description: What it does
                              depends: grep
packages/mytool/src/mytool.c  each .c becomes bin/<name>
packages/mytool/files/...     copied under /usr as they are
```

`make serve` builds the packages and serves them over HTTP with
`tools/pkgserver.py` (plain Python, no dependencies). exs in `make run` reaches
it at `10.0.2.2:8080`, which is the default repository. Start it with a token
to accept uploads:

```sh
# on the host
make serve PKG_TOKEN=secret
curl -T mytool-1.0.pkg -H "Authorization: Bearer secret" http://localhost:8080/

# on exs
pkg create /greet            # pack a folder with a PKGINFO and files/
pkg publish greet-1.0.pkg    # token from $PKG_TOKEN or /etc/pkg/token
```

The **Package Maker** app does the same in a window.

### The package server in Docker

The `Dockerfile` builds the bundled packages and packs them with the server
into one small image, for running a repository on a server or NAS:

```sh
make docker                         # or: docker build -t exs-pkgserver .
docker run -d --name exs-pkgserver --restart unless-stopped \
    -p 8080:8080 -v exs-repo:/repo -e EXS_PKG_TOKEN=secret exs-pkgserver
```

Packages live in the `/repo` volume. On start the bundled ones are copied in
where they're missing, so what you publish survives restarts and image
updates (`-e EXS_PKG_SEED=0` serves only what you publish). Leave out
`EXS_PKG_TOKEN` for a read-only repository. `make docker-run PKG_TOKEN=secret`
builds and starts it in the foreground; `make docker DOCKER_JAVA=0` skips the
JDK and the `java` package. Point exs at it in `/etc/pkg/repos`, for example
`http://192.168.1.20:8080`.

### Bundled packages

| Package | What it is |
|---|---|
| `exfetch` | system info beside the exs logo, in the desktop's accent colour (`-n` no logo, `-m` no colours) |
| `recover` | get deleted files back: `undelete` on FAT volumes, and `carve` to find JPEG, PNG, PDF, ZIP, ELF and more by their contents |
| `stress` | burn in the hardware: CPU work with known answers, memory patterns, disk reads (read only), an optional scratch-file write test, CPU temperature, and a pass/fail summary |
| `compat` | `exwin` and `exlinux`, for Windows and Linux programs (see below) |
| `java` | a Java runtime for programs built for Java 8 to 25 |
| `cc` | C and C++ compilers with exs's headers and C library (see above) |
| `csc` | a C# compiler making jars for the JVM (see above) |
| `sql` | a SQL database kept in a file (see below) |
| `sable` | a statistical data language: runs programs in the SAS language (see below) |
| `emat` | runs programs in the MATLAB language (see below) |
| `pwsh` | PowerShell 7: scripts, the object pipeline and about 90 cmdlets (see below) |
| `grep`, `hexdump`, `calc` | small command line tools |
| `hello`, `fortune`, `fortune-data` | samples, with a dependency between the last two |

```sh
recover list nvme0                            # deleted files on a FAT volume
recover undelete nvme0 /mnt/sata1p1/rescued   # restore them, with their folders
recover carve -F -t jpg,png nvme0p2 /mnt/sata1p1/pics   # carve pictures from free space
stress                                        # CPU, memory and every disk, 30 s each
stress -t 600 -c                              # ten minutes of CPU load
stress -D nvme0 -w /mnt/nvme0p1               # read one disk, write a scratch file on it
```

![exfetch in the desktop's terminal](docs/screenshots/exfetch.png)

### SQL: `sql`

`sql` (the `sql` package) is a SQL database written for exs. A database is
one file: `sql shop.db` opens it (and makes it on the first change), and
every statement that changes something is written back before the next one
runs, so nothing is lost if the machine stops. Without a file, or with
`:memory:`, the database only lives while `sql` runs.

```sh
sql shop.db                                   # type statements at the sql> prompt
sql shop.db 'CREATE TABLE items (id INTEGER PRIMARY KEY, name TEXT, price REAL)'
sql shop.db "INSERT INTO items (name, price) VALUES ('apple', 0.5), ('fig', 2)"
sql -header shop.db 'SELECT name, price FROM items ORDER BY price DESC'
sql shop.db < script.sql                      # run a file of statements
```

It speaks a large part of SQLite's SQL: `CREATE`/`DROP TABLE` and `INDEX`,
`ALTER TABLE` (rename, add and drop columns), `INSERT` (also `OR REPLACE`,
`OR IGNORE` and `INSERT ... SELECT`), `UPDATE`, `DELETE`, and `SELECT` with
inner and left joins, subqueries (also correlated ones and `EXISTS`), `GROUP
BY`/`HAVING`, `count`/`sum`/`avg`/`min`/`max`/`group_concat`, `DISTINCT`,
`UNION`/`INTERSECT`/`EXCEPT`, `ORDER BY`, `LIMIT` and `OFFSET`. Values are
NULL, integers, reals and text, with SQLite's column affinity; `PRIMARY KEY`,
`UNIQUE`, `NOT NULL`, `DEFAULT` and `CHECK` are kept; `BEGIN`, `COMMIT` and
`ROLLBACK` group changes. There are about 45 functions (text, math, `printf`,
`date`/`datetime`/`strftime`).

Each statement is compiled before it runs: expressions become bytecode for a
small stack machine, and `EXPLAIN` shows the plan and the bytecode instead of
running it. At the prompt, `.tables`, `.schema`, `.dump`, `.mode
list|table|csv|line`, `.headers on`, `.open FILE` and `.read FILE` work as in
`sqlite3`. In the IDE, Run (F5) on a `.sql` file runs it and shows the result
as tables.

![sql at its prompt on the text console](docs/screenshots/sql.png)

### PowerShell: `pwsh`

`pwsh` (the `pwsh` package) runs PowerShell scripts on exs. It was written
for exs from scratch in C and follows PowerShell 7.4: objects, not text, go
down a pipeline, and the console shows them as tables and lists the way
PowerShell does.

```powershell
pwsh                                          # the PS /path> prompt, with history and Tab
pwsh script.ps1 -Name value                   # run a script with parameters
pwsh -c 'Get-ChildItem /bin | Sort-Object Length -Descending | Select-Object -First 5 Name, Length'
pwsh -c 'Get-Process | Where-Object WorkingSet -gt 1mb | Format-Table Id, ProcessName'
pwsh /usr/share/pwsh/examples/demo.ps1        # a tour: classes, JSON, native programs
```

The language: variables and scopes, strings with `$(...)` and here-strings,
arrays, hashtables (`[ordered]` too), script blocks, `if`/`switch` (with
`-regex`/`-wildcard`)/`for`/`foreach`/`while`/`do`, functions and filters
with `param()` blocks, `[CmdletBinding()]`, `[Parameter()]` (mandatory,
pipeline input, by property name), validation, splatting, `begin`/`process`/
`end`, `try`/`catch`/`finally` and `throw`, classes with inheritance and
static members, enums, `-f` formatting, .NET-style regular expressions, the
`?:`, `??` and `??=` operators, casts, and members of strings, arrays,
dates and common .NET types (`[math]`, `[IO.File]`, `[Convert]`, `[regex]`,
`[datetime]`, `[guid]`, `StringBuilder`, `List[T]`...).

The cmdlets: `Get-ChildItem`, `Get-Item`, `Get-Content`, `Set-Content`,
`Add-Content`, `New-Item`, `Copy-Item`, `Move-Item`, `Rename-Item`,
`Remove-Item`, `Test-Path`, `Join-Path`, `Split-Path`, `Resolve-Path`,
`Set-Location`/`Push-Location`/`Pop-Location`, `Where-Object`,
`ForEach-Object`, `Select-Object`, `Sort-Object`, `Group-Object`,
`Measure-Object`, `Compare-Object`, `Select-String`, `Get-Member`,
`Format-Table`/`-List`/`-Wide`, `Out-String`/`-File`/`-Null`/`-Host`,
`ConvertTo-`/`ConvertFrom-Json`, `-Csv`, `Export-`/`Import-Csv`,
`Tee-Object`, `Join-String`, `New-Object`, `Add-Member`, `Get-Date`,
`New-TimeSpan`, `Get-Random`, `Start-Sleep`, `Measure-Command`,
`Get-Process`, `Stop-Process`, `Start-Process`, `Invoke-Expression`,
`Invoke-Command`, `Read-Host`, `Write-Host`/`-Output`/`-Error`/`-Warning`/
`-Verbose`, `Get-Command`, `Get-Help`, the alias and variable cmdlets, and
providers for `env:`, `variable:`, `function:` and `alias:`. Native programs
run in pipelines too: their lines become strings, and `$LASTEXITCODE` holds
their exit status. Errors look like PowerShell's (with the line and a
`~~~` marker), `$ErrorActionPreference` and `-ErrorAction` work, and
`$PROFILE` runs at the prompt. Not there: modules, remoting, jobs and
runspaces, and the rest of .NET.

On the host, `gcc -O2 packages/pwsh/src/pwsh.c -lm` builds the same
interpreter for comparing with Microsoft's `pwsh`. In the IDE, Run (F5) on a
`.ps1` file runs it with `pwsh`.

### Configuration

Machine-specific settings are in `exs.conf`, and the build writes them into
`/etc`. Override them in `local.conf` (ignored by git) or on the make command
line. `make config` shows the files they produce.

| Setting | Default | |
|---|---|---|
| `HOSTNAME` | `exs` | `/etc/hostname` |
| `PKG_REPOS` | `http://10.0.2.2:8080` | `/etc/pkg/repos`: http:// servers or directories |
| `HOSTS` | | extra `/etc/hosts` entries, `name=address` |
| `NET_MODE` | `dhcp` | or `static` with `NET_ADDRESS`, `NET_GATEWAY`, `NET_DNS` |
| `SERVE_PORT`, `SERVE_BIND` | `8080`, `0.0.0.0` | where `make serve` listens |

```sh
make iso PKG_REPOS=http://192.168.1.20:8080   # an ISO that installs from your LAN
```

## Running other programs

### Linux programs

exs speaks Linux's system call interface, so statically linked x86-64 Linux
programs run unchanged: Ubuntu's static `busybox` runs its shell, `awk`,
`sed`, `tar`, `top` and the rest. Dynamically linked programs work too with
their own `ld.so` and libraries copied from a Linux system: glibc programs
with `dlopen` and threads, C++ with `libstdc++`, Ubuntu's `bash` and `ls`.
`strace program` logs every system call a program makes.

`exlinux` from the `compat` package sets that up for you:

```sh
pkg install compat
exlinux --set-root /mnt/sata0p1/linux/root   # where the Linux files are
exlinux bash -c 'echo hi'
exlinux --info prog                          # static, dynamic, Windows, 32-bit...
```

### Windows programs

`exwin`, also in `compat`, runs 64-bit Windows console programs built with
MinGW-w64, clang or MSVC. Like Wine, it is a PE loader plus its own versions
of `kernel32`, `msvcrt`/`ucrtbase`, `ntdll`, `advapi32` and `user32`: files
and drive letters, the console, memory, threads and locks, TLS, `LoadLibrary`
and the C runtime. A `.exe` also starts by its name, because the kernel hands
files that begin with `MZ` to `exwin`.

```sh
exwin hello.exe              # or just ./hello.exe
exwin --imports app.exe      # what it imports, and what exwin has
```

Windows GUI programs, SEH exceptions, 32-bit programs, the registry and
sockets are not there yet.

### Java

`pkg install java` brings a JVM written for exs (`java/vm/`) and a compact
class library (`java/lib/`). One `java` runs class files from any release from
8 to 25, so compile anywhere with `javac --release N`:

```sh
java Hello
java -cp app.jar:lib com.example.Main
java -jar app.jar
```

It covers records, sealed types, pattern matching, lambdas, streams, text
blocks, Java 25's compact source files and `IO`, `java.util`, `regex`,
`java.math`, `java.io` and `java.nio.file`. Limits: one thread, no reflection
on methods and fields, no networking, `java.time`, AWT or Swing, and it is
interpreted, so slower than the JDK.

### Data analysis: `sable`

`pkg install sable` brings an interpreter for programs written in the SAS
language, written from scratch for exs (`packages/sable/`; not affiliated with
SAS Institute). The listing goes to stdout and the log to stderr:

```sh
sable /usr/share/sable/examples/class.sas   # a DATA step, PROC SORT, PRINT, MEANS, FREQ
sable -q report.sas                         # -q leaves the NOTE: lines out
echo 'data _null_; x = 6*7; put x=; run;' | sable
```

It covers DATA steps (DATALINES and INFILE with DLM/DSD, list, column and
formatted INPUT, SET, MERGE, BY with FIRST./LAST., IF/ELSE, DO loops, SELECT,
arrays, RETAIN, sum statements, OUTPUT, PUT, KEEP/DROP/RENAME, data set
options), about 90 functions (SUBSTR, SCAN, CATX, PUT, INPUT, LAG, MDY, INTNX
and more), formats (w.d, DOLLAR, COMMA, PERCENT, DATE9., MMDDYY10. ...), %LET,
%MACRO with parameters, CALL SYMPUTX, and PROC PRINT, SORT, MEANS, SUMMARY,
FREQ (with crosstabs and chi-square), CONTENTS, DATASETS, IMPORT, EXPORT (CSV),
TRANSPOSE and SQL (joins, GROUP BY, HAVING, ORDER BY, CASE, INTO :macro).
`LIBNAME name 'dir'` keeps data sets in that folder. Not there yet: %IF/%DO
inside macros, ODS, graphs, and the statistics procedures such as REG and GLM.
The IDE runs a `.sas` file with sable.

### MATLAB language

`pkg install emat` brings an interpreter for programs written in the MATLAB
language, written for exs (`packages/emat/src/emat.c`; not affiliated with
MathWorks). It runs scripts and function files, finds functions in other
`.m` files next to the script, and gives a `>>` prompt:

```sh
emat /usr/share/emat/examples/hello.m
emat -e 'x = magic(4); disp(sum(x))'
emat                                          # interactive
```

It covers matrices with implicit expansion, `end` and logical indexing, text
and "strings", cell arrays, structs, anonymous functions, `try`/`catch`,
`global`/`persistent`, `A\b` and about 280 functions (`sprintf`, `cellfun`,
`sort`, `unique`, `polyfit`, file I/O...). Not there: complex numbers, N-D
arrays, classes, regular expressions and plots. `packages/emat/tests/run.sh`
tests it on the host.

### Kotlin apps

Kotlin programs are built with Kotlin/Native for `linux_x64` and linked
against exs's libc by `tools/exs-ld`. `kotlin/exsui/` wraps the toolkit:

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

The Gradle plugin `exs.app` (`kotlin/gradle-plugin/`) builds a project with
`./gradlew installExs`, or packages it with `./gradlew packageExs`. Open
`kotlin/` in IntelliJ IDEA for completion. `make kotlin` builds the samples in
`kotlin/samples/` (including the Calculator app) and then the system with
them.

## Building and testing

| Command | What it does |
|---|---|
| `make` | build `build/esp` (loader, kernel, initrd, package repository) |
| `make run` | boot in QEMU (UEFI) to the desktop; `SAFE=1` and `TEXT=1` as above |
| `make run-nographic` | boot headless to the text console on the serial port |
| `make iso` | `build/exs.iso`, one image for CDs, USB sticks and VMs that boots on UEFI and BIOS |
| `make run-iso` | boot `exs.iso` in QEMU as a CD on UEFI |
| `make run-bios` | boot `exs.iso` in QEMU as a USB stick on SeaBIOS, through the exs BIOS loader |
| `make serve` | the package server for `make run` |
| `make docker` | the package server as a Docker image; `make docker-run` starts it |
| `make config` | show the `/etc` files `exs.conf` produces |
| `make kotlin` | build the Kotlin programs |
| `make clean` | remove `build/` |

Tests:

| Command | What it tests |
|---|---|
| `make test` | the full boot test: types commands on a USB keyboard, checks the output, installs packages over the network, clicks around the desktop, reboots, boots in safe mode, then turns the machine off |
| `make test-arm` | the boot test on 64-bit ARM (see below) |
| `make test-only GROUPS=a,b` | one boot running only the named check groups (for example `packages`, `sql`, `disk_clone`, `lsblk`, `nano`, `ide`, `assembler`, `power`) |
| `make test-ps2` | the boot test typing on a PS/2 keyboard, with an e1000e card |
| `make test-bios` | the boot test through the BIOS loader, from `exs.iso` as a USB stick |
| `make test-iso` | `exs.iso` booted the other three ways: a CD on BIOS and UEFI, a USB stick on UEFI |
| `make test-usb` | a USB hub with a mouse and keyboard, mice hot plugged, and I2C touchpads in ACPI |
| `make test-nics` | the virtio-net and RTL8139 cards (DHCP, ping, a 300 KiB download), and loopback on a machine with no card |
| `make test-safe` | safe mode and the text console from the `cmdline` file |
| `make test-native` | a boot without the developer tools, as on a real PC |
| `make test-config` | the configuration generator, and a boot with a static address |
| `make test-server` | the package server, without QEMU |
| `make as-test` | the assembler against GNU `as` on test files and on every C file of exs compiled by clang |
| `make cc-test` | C and C++ test programs built with a host build of `cc`, against gcc and g++ |
| `make cs-test` | C# test programs built with a host build of `csc`, on the host JVM and on the JDK |
| `make java-test` | Java test programs on the host build of the JVM against the JDK |
| `make win-test` | Windows test programs on a host build of `exwin` |
| `make sable-test` | the `tests/sable` programs on `sable`, against their expected output |
| `make verify-unit` | host unit tests of libc, pkg and kernel code |

The boot test (`tools/qemu_test.py`) needs QEMU and OVMF but no KVM; without
KVM most single check groups take under a minute, and the Java group about ten.

### 64-bit ARM

exs also runs on 64-bit ARM (aarch64). Add `ARCH=aarch64` to the make commands
above; the ARM build goes to `build/aarch64`, next to the PC build:

```sh
# CachyOS or Arch
sudo pacman -S --needed qemu-system-aarch64 edk2-aarch64
# Debian or Ubuntu
sudo apt install qemu-system-arm qemu-efi-aarch64

make ARCH=aarch64 run            # QEMU virt machine, Cortex-A72, to the desktop
make ARCH=aarch64 run-nographic  # the text console on the serial port
make test-arm                    # the boot test on ARM (about 10 minutes without KVM)
```

The loader is `EFI/BOOT/BOOTAA64.EFI` and needs UEFI (AAVMF, edk2's ARM build).
The kernel finds the hardware through ACPI as on a PC: GICv2 or GICv3
interrupt controller, the generic timer, a PL011 serial port, PSCI for power
off and reset, and PCIe, so the same AHCI, NVMe, xHCI (USB keyboard and
mouse) and network drivers work. Programs use the same system call numbers on
both machines; only the instruction (`svc` instead of `syscall`) differs.
Any ARMv8-A core works
(`ARM_CPU=max` picks QEMU's newest).

On ARM for now: one CPU core (as on PCs), no `compat` package (Linux and
Windows x86-64 programs), no Kotlin apps, and the desktop is 800x600 (the
size QEMU's `ramfb` screen offers), so `make test-arm` leaves out the desktop
click checks. Real ARM boards with UEFI and ACPI (servers, some laptops, a
Raspberry Pi 4 with the community UEFI firmware) should boot in principle but
are untested, and their own temperature sensors and on-board network chips
have no drivers.

## Real hardware

> exs on real hardware is experimental. Try it on a machine whose disks hold
> nothing you need.

```sh
make iso
sudo dd if=build/exs.iso of=/dev/sdX bs=4M conv=fsync   # sdX is the USB stick
```

Or burn `build/exs.iso` to a CD/DVD, or copy it onto a Ventoy stick. The ISO
boots on **UEFI** (turn Secure Boot off) and on **BIOS** PCs, or UEFI in
legacy/CSM mode, from a CD and from a USB stick. The BIOS loader needs a VESA mode with 32-bit
colour, which practically every graphics card since the 2000s has. A few old
BIOSes only boot disks with an active partition, which this GPT disk does not
have. To change the `cmdline` file, edit `build/esp/cmdline` and run `make iso`
again.

The developer tools (the test programs `crash`, `ipctest`, `memtest`,
`protecttest` and `threadtest`, `strace`, and the Widget Gallery app) are only
there when exs is started by `make run` or a boot test: QEMU passes the word
`dev` to the kernel through its fw_cfg device, not on the boot disk, so the
ISO boots on a real PC without them. Put `dev` in the `cmdline` file before
`make iso` to have them there too; `make run DEV=0` shows exs in QEMU as a
real PC does.

- **Keyboard and mouse:** USB on xHCI controllers, directly or through USB 2
  hubs, and PS/2. On Intel 7, 8 and 9 series chipsets exs moves the ports from
  EHCI to xHCI. Machines with only EHCI/UHCI/OHCI (before about 2012) have no
  USB input yet.
- **Touchpads:** PS/2 touchpads (Synaptics, ALPS, Elantech) work in basic
  mode: pointer, buttons and tap-to-click. Most laptops from about 2016 have
  I2C touchpads: exs finds them in ACPI and drives them through the Intel
  LPSS (or AMD) DesignWare I2C controller as a mouse (pointer, buttons,
  tap-to-click; no multi-touch gestures), reading them 100 times a second.
  This is new and untested on real laptops so far.
- **Network:** wired cards only: Intel e1000/e1000e (including the I217,
  I218 and I219 on Intel boards), Realtek RTL8168/8111/8101 (most other
  boards) and RTL8139, and virtio-net in VMs. The I219 and RTL8168 drivers
  have not been tried on real machines yet; `ifconfig` and `dmesg` show what
  was found. No Wi-Fi, no Realtek RTL8125 (2.5 GbE) and no Killer/Atheros
  cards yet.
- **USB sticks and CDs** are not readable from exs yet, so the ISO's own
  package repository can't be used after boot (only from a SATA or NVMe disk
  the ISO was written to).
- `cat /proc/input` and `cat /proc/power` show what exs found, and
  `cat /proc/sensors` the CPU temperature (Intel DTS, AMD Tctl). `dmesg`
  prints the kernel's messages, including why a touchpad it found does not
  work.
- **Burn-in:** `pkg install stress`, then `stress` (or `stress -t 600` for
  ten minutes a test). The CPU test loads one core, as exs doesn't start the
  others yet; disks are only read, and a test stops if the CPU nears TjMax.

For VirtualBox, VMware or GNOME Boxes, attach `build/exs.iso` as the VM's CD;
it boots with UEFI or BIOS firmware.

## Verification (DO-178C)

exs follows the shape of DO-178C, the standard for airborne software, as a
discipline: requirements, plans, tests traced to requirements, coverage and
problem reports live in [`cert/`](cert/README.md). exs is not certified, and
`cert/gap-analysis.md` says what that would still take.

```sh
make verify          # unit tests, boot test with coverage, static analysis, trace report
make verify-static   # the clang static analyzer against cert/static-baseline.toml
```

`make verify` builds an instrumented system (`make COVERAGE=1`), runs the boot
test with statement, decision and MC/DC coverage of the kernel and every
program, and writes `build/verify/report/index.html`.

## Layout

| Path | What |
|---|---|
| `boot/` | UEFI loader: loads `kernel.elf`, `initrd.tar` and `cmdline`, sets up the framebuffer and page tables |
| `boot/bios/` | BIOS loader: boot sector, CD boot stub and stage 2, same `boot_info` as the UEFI loader |
| `include/` | headers shared by the loaders and the kernel |
| `kernel/arch/` | GDT/IDT, interrupts, system call entry, ACPI, APIC, timer, power |
| `kernel/arch/aarch64/` | the ARM side: exception vectors, GIC, generic timer, PL011, PSCI, page tables |
| `kernel/mm/` | physical pages, page tables, heap |
| `kernel/proc/` | scheduler, processes and threads, ELF loader, signals, system calls |
| `kernel/fs/` | VFS, ramfs, initrd, FAT, pipes, shared memory, Unix sockets, `/proc` |
| `kernel/dev/` | console, ptys, framebuffer, input, PS/2, serial, PCI, AHCI, NVMe, xHCI and USB HID |
| `kernel/net/` | e1000, virtio-net, RTL8139 and RTL8169 drivers, Ethernet, ARP, IPv4, loopback, ICMP and ping sockets, UDP, TCP, DHCP |
| `libc/` | the C library |
| `user/bin/` | base commands, one `.c` file each |
| `user/as/` | the x86-64 assembler `as` |
| `cc/` | the C and C++ compilers and the linker |
| `csc/` | the C# compiler, and its runtime library in `csc/lib` |
| `user/pkg/` | the package manager |
| `packages/` | packages built into the repository |
| `ui/` | the exsui toolkit, drawing, the window protocol, fonts |
| `desktop/exsd/` | the window server and window manager |
| `desktop/apps/` | the built-in apps |
| `desktop/bin/` | desktop commands (`wallpaper`) |
| `compat/` | `win/` is exwin, `linux/` is exlinux |
| `java/` | the JVM (`vm/`), class library (`lib/`) and tests |
| `kotlin/` | Kotlin bindings, Gradle plugin and samples |
| `rootfs/` | files copied into the initrd; `apps/.list` lists the built-in apps |
| `exs.conf` | build settings |
| `tests/` | host unit tests, Linux and Windows test programs |
| `cert/` | DO-178C plans, requirements, records and problem reports |
| `cov/` | coverage support for `make COVERAGE=1` |
| `tools/` | image builders, the boot test, the package server, config generator, coverage and trace tools |
| `docs/screenshots/` | the pictures in this file |

The kernel runs at `0xFFFFFFFF80000000`, physical memory is mapped at
`0xFFFF800000000000`, device memory at `0xFFFFFF0000000000`, and programs live
below `0x0000800000000000`.

## Limits and plans

Not there yet: more than one CPU core, suspend, USB storage, EHCI/UHCI/OHCI
and USB 3 hubs, multi-touch gestures, Wi-Fi and network cards other than
e1000, virtio-net and Realtek's, TLS (https), IPv6, file permissions and
users, and stopping and continuing processes.

1. ~~Boot to a kernel in QEMU~~
2. ~~Memory, processes, filesystems, disk and USB drivers, a real shell~~
3. ~~libc and the `pkg` package manager~~
4. ~~The desktop, threads, and Kotlin apps~~
5. Linux compatibility: static and dynamic Linux programs (done), Windows
   console programs with exwin (started), then SMP, X11 on the desktop,
   audio and 3D

<details>
<summary>Where it started</summary>

| Step 1 | Step 2 | Step 3 |
|---|---|---|
| ![Step 1](docs/screenshots/step1.png) | ![Step 2](docs/screenshots/step2.png) | ![Step 3](docs/screenshots/step3.png) |

</details>
