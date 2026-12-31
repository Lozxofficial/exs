# exs build. Needs: clang, lld (ld.lld + lld-link), llvm-ar, llvm-objcopy, make, qemu-system-x86_64,
# OVMF firmware, python3 and mtools.
#
#   make          build build/esp (EFI/BOOT/BOOTX64.EFI + kernel.elf)
#   make run      boot in QEMU with a window, to the desktop; serial log in the terminal
#   make run-nographic   boot headless to the text console, serial only
#   make run SAFE=1      boot in safe mode (also: hold Shift while exs starts)
#   make run TEXT=1      boot to the shell on the text console, not the desktop (also: hold Ctrl)
#   make test     automated boot test (tools/qemu_test.py), USB keyboard; it holds Ctrl while
#                 exs starts to work at the shell, and boots once more to the desktop
#   make verify   unit tests, boot test with coverage, static analysis, traceability report (cert/)
#   make test-ps2 the same test typing on the PS/2 keyboard
#   make iso      build/exs.iso: burn it to a CD or dd it to a USB stick, boots on UEFI and BIOS PCs
#   make run-iso  boot build/exs.iso in QEMU on UEFI as a CD (run-bios: as a USB stick on SeaBIOS)
#   make test-bios the boot test on a BIOS: boots build/exs.iso as a disk through the BIOS loader
#   make test-iso boot build/exs.iso the other three ways: CD on UEFI and BIOS, USB stick on UEFI
#   make test-usb USB mice and keyboards behind a hub and plugged in while exs runs
#   make kotlin   build the Kotlin programs in kotlin/ (Gradle) and put them in /apps or /bin
#   make win-test run the Windows test programs (tests/windows) on exwin built for the host
#   make python-test run the Python test programs (python/tests) on a host
#                 build of exs's Python and compare with CPython's output
#   make java-test run the Java test programs (java/tests) on the host, on exs's
#                 JVM and on the JDK, and compare what they print (programs for
#                 Java 8 to 25; Java8.java is also compiled for every release)
#   make sable-test run tests/sable/*.sas on sable (packages/sable) on the host, compare with .out files
#   make serve    serve the packages over HTTP (tools/pkgserver.py) for exs to install from
#   make docker   the package server as a Docker image (Dockerfile); make docker-run starts it
#   make ARCH=aarch64 ...  the same for 64-bit ARM (build/aarch64): all, run, run-nographic,
#                 iso and test-arm, on QEMU's virt machine with AAVMF (UEFI for ARM)
#   make config   show the /etc files the settings in exs.conf produce
#   make test-config  tests of the build configuration, and a boot with non-default settings
#   make test-safe    a boot in safe mode on the text console, from the command line file
#   make test-native  a boot without the developer tools, as on a real PC (make run DEV=0 to look)
#
# Settings (host name, package repositories, network) are in exs.conf; put your
# own in local.conf or on the command line: make run PKG_REPOS=http://192.168.1.20:8080
#
# Packages (packages/*) are built into a repository at build/esp/repo, which
# exs sees on its boot disk as /mnt/<disk>/repo. `make run` also attaches
# build/disks/data.img (label EXSDATA), which exs mounts as /usr: installed
# packages live there and survive reboots.

# Build configuration: exs.conf, then local.conf (not committed), then make's
# command line. tools/genconfig.py checks the settings and writes them into /etc.
include exs.conf
-include local.conf
CONFIG_VARS := HOSTNAME PKG_REPOS HOSTS NET_MODE NET_ADDRESS NET_GATEWAY NET_DNS SERVE_PORT SERVE_BIND
CONFIG_ARGS  = $(foreach v,$(CONFIG_VARS),'$(v)=$(subst ','\'',$($(v)))')

CC      := clang
LD      := ld.lld
AR      := llvm-ar
OBJCOPY := llvm-objcopy
EFILD   := lld-link
# ARCH=x86_64 (PCs) or ARCH=aarch64 (64-bit ARM: QEMU's virt machine, UEFI).
# An ARM build goes to build/aarch64, so both can sit side by side.
ARCH    ?= x86_64
X86     := $(filter x86_64,$(ARCH))
ifeq ($(ARCH),aarch64)
QEMU    := qemu-system-aarch64
TRIPLE  := aarch64-unknown-none-elf
EFI_TRIPLE := aarch64-unknown-windows
EFI_BOOT_FILE := BOOTAA64.EFI
EFI_MACHINE := arm64
else ifeq ($(ARCH),x86_64)
QEMU    := qemu-system-x86_64
TRIPLE  := x86_64-unknown-none-elf
EFI_TRIPLE := x86_64-unknown-windows
EFI_BOOT_FILE := BOOTX64.EFI
EFI_MACHINE := x64
else
$(error ARCH must be x86_64 or aarch64)
endif
# COVERAGE=1 builds everything except the UEFI loader with coverage
# instrumentation into build/cov, for `make verify` (cert/README.md).
COVERAGE ?=
BUILD   := build$(if $(filter aarch64,$(ARCH)),/aarch64)$(if $(filter 1,$(COVERAGE)),/cov)
ESP     := $(BUILD)/esp

# OVMF lives in different places per distro (Arch/CachyOS first, then Debian/Ubuntu, Fedora).
OVMF_CODE ?= $(firstword $(wildcard \
    /usr/share/edk2/x64/OVMF_CODE.4m.fd \
    /usr/share/OVMF/OVMF_CODE_4M.fd \
    /usr/share/edk2/ovmf/OVMF_CODE.fd \
    /usr/share/OVMF/OVMF_CODE.fd))
OVMF_VARS ?= $(firstword $(wildcard \
    /usr/share/edk2/x64/OVMF_VARS.4m.fd \
    /usr/share/OVMF/OVMF_VARS_4M.fd \
    /usr/share/edk2/ovmf/OVMF_VARS.fd \
    /usr/share/OVMF/OVMF_VARS.fd))
# UEFI for ARM (AAVMF, edk2's ArmVirtQemu build), for ARCH=aarch64.
AAVMF_CODE ?= $(firstword $(wildcard \
    /usr/share/edk2/aarch64/QEMU_CODE.fd \
    /usr/share/AAVMF/AAVMF_CODE.no-secboot.fd \
    /usr/share/AAVMF/AAVMF_CODE.fd \
    /usr/share/edk2/aarch64/QEMU_EFI.pflash.raw))
AAVMF_VARS ?= $(firstword $(wildcard \
    /usr/share/edk2/aarch64/QEMU_VARS.fd \
    /usr/share/AAVMF/AAVMF_VARS.fd \
    /usr/share/edk2/aarch64/vars-template-pflash.raw))
ifeq ($(ARCH),aarch64)
OVMF_CODE := $(AAVMF_CODE)
OVMF_VARS := $(AAVMF_VARS)
endif

WARN := -Wall -Wextra -Werror=implicit-function-declaration -Wno-unused-parameter

BOOT_CFLAGS := -target $(EFI_TRIPLE) -std=c11 -O2 $(WARN) \
    -ffreestanding -fno-stack-protector -fshort-wchar -mno-stack-arg-probe \
    -fno-builtin -I include $(if $(filter x86_64,$(ARCH)),-mno-red-zone,-mgeneral-regs-only)

# The BIOS loader (boot/bios): a boot sector and a 32-bit stage 2 that calls
# the BIOS from real mode, both flat binaries (tools/mkbios.py installs them).
BIOS_CFLAGS := -target i386-unknown-none-elf -std=c11 -Os $(WARN) \
    -ffreestanding -fno-stack-protector -fno-pic -fno-pie -fno-builtin \
    -mno-sse -mno-mmx -mno-80387 -fno-asynchronous-unwind-tables -I include
BIOS     := $(BUILD)/bios
BIOS_BIN := $(BIOS)/mbr.bin $(BIOS)/stage2.bin $(BIOS)/cdboot.bin

# (no floating point or vector registers in the kernel: it does not save them on entry)
KERNEL_ARCH_FLAGS_x86_64  := -mcmodel=kernel -mno-red-zone -mno-mmx -mno-sse -mno-sse2 -mno-avx
KERNEL_ARCH_FLAGS_aarch64 := -mgeneral-regs-only
KERNEL_CFLAGS := -target $(TRIPLE) -std=gnu11 -O2 -g $(WARN) \
    -ffreestanding -fno-stack-protector -fno-pic -fno-pie -fno-builtin \
    $(KERNEL_ARCH_FLAGS_$(ARCH)) \
    -fno-omit-frame-pointer -MMD -MP -I include -I kernel

# The C library is built freestanding (it is the thing providing memcpy and
# friends); programs are built hosted against its headers.
LIBC_CFLAGS := -target $(TRIPLE) -std=gnu11 -O2 $(WARN) \
    -ffreestanding -fno-builtin -fno-stack-protector -fno-pic -fno-pie \
    -nostdlibinc -isystem libc/include -MD -MP
USER_CFLAGS := -target $(TRIPLE) -std=gnu11 -O2 $(WARN) \
    -fno-stack-protector -fno-pic -fno-pie -nostdlibinc -isystem libc/include -MD -MP
ifeq ($(COVERAGE),1)
COV_FLAGS := -fprofile-instr-generate -fcoverage-mapping -fcoverage-mcdc \
    -mllvm -enable-value-profiling=false -DEXS_COVERAGE -I cov
KERNEL_CFLAGS += $(COV_FLAGS)
LIBC_CFLAGS   += $(COV_FLAGS)
USER_CFLAGS   += $(COV_FLAGS)
endif
USER_LDFLAGS := -static -nostdlib -e _start --image-base=0x400000 -z max-page-size=0x1000

BOOT_SRCS   := $(wildcard boot/*.c)
# kernel/arch holds the PC code, kernel/arch/aarch64 the ARM code; ACPI table
# parsing (arch/acpi.c) is shared. On ARM there is no PS/2, legacy serial port
# or LPSS I2C either.
KERNEL_SRCS_x86_64  := $(shell find kernel -path kernel/arch/aarch64 -prune -o \( -name '*.c' -o -name '*.S' \) -print)
KERNEL_SRCS_aarch64 := $(filter-out $(wildcard kernel/arch/*.c kernel/arch/*.S) kernel/dev/keyboard.c \
    kernel/dev/serial.c kernel/dev/i2c_dw.c kernel/dev/i2c_hid.c kernel/mm/vmm.c,$(KERNEL_SRCS_x86_64)) \
    kernel/arch/acpi.c $(wildcard kernel/arch/aarch64/*.c kernel/arch/aarch64/*.S)
KERNEL_SRCS := $(KERNEL_SRCS_$(ARCH))
BOOT_OBJS   := $(BOOT_SRCS:%.c=$(BUILD)/%.o)
KERNEL_OBJS := $(patsubst %,$(BUILD)/%.o,$(basename $(KERNEL_SRCS)))

# The network card: QEMU's user networking puts exs at 10.0.2.15 and the host
# at 10.0.2.2, where `make serve` listens.
NET_FLAGS ?= -nic user,model=e1000

# Developer tools: test programs and debugging aids that only `make run` and
# the boot tests should see. They go into the initrd under devtools/, and the
# kernel unpacks them (to /bin and /apps) only when its command line has the
# word "dev". QEMU passes it in fw_cfg (kernel/arch/fwcfg.c), not on the boot
# disk, so a USB stick or ISO made from the same build boots without them on a
# real PC (write "dev" into its cmdline file to get them there too).
# DEV=0 boots QEMU like a real PC: make run DEV=0.
DEV_BINS  := crash ipctest memtest protecttest threadtest strace
DEV_APPS  := gallery
DEV_FILES := $(addprefix ./bin/,$(DEV_BINS)) $(addprefix ./apps/,$(DEV_APPS))
DEV ?= 1
DEV_FLAGS := $(if $(filter 0,$(DEV)),,-fw_cfg name=opt/exs/cmdline,string=dev)

ifeq ($(ARCH),aarch64)
# QEMU's virt board with a Cortex-A72 (a Raspberry Pi 4's core), a GICv3, a
# plain framebuffer (ramfb), USB keyboard and tablet on xHCI and an AHCI
# controller for the other disks. The boot disk is NVMe: AAVMF has no AHCI
# driver, so it can't boot from SATA.
ARM_CPU ?= cortex-a72
QEMU_FLAGS := -machine virt,gic-version=3 -cpu $(ARM_CPU) -m 512M -no-reboot $(NET_FLAGS) $(DEV_FLAGS) \
    -drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) \
    -drive if=pflash,format=raw,file=$(BUILD)/ovmf_vars.fd \
    -device ramfb -device qemu-xhci,id=xhci -device usb-kbd,bus=xhci.0 -device usb-tablet,bus=xhci.0 \
    -device ich9-ahci,id=ide \
    -drive format=raw,file=fat:rw:$(ESP),if=none,id=esp -device nvme,serial=esp,drive=esp,bootindex=0,addr=0x1f
else
QEMU_FLAGS := -machine q35 -m 512M -no-reboot $(NET_FLAGS) $(DEV_FLAGS) \
    -drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) \
    -drive if=pflash,format=raw,file=$(BUILD)/ovmf_vars.fd \
    -drive format=raw,file=fat:rw:$(ESP)
endif
DATA_DISK_FLAGS = -drive file=$(1),format=raw,if=none,id=data -device ide-hd,drive=data,bus=ide.2

# Extra hardware for `make test`: an NVMe disk formatted FAT32 without a
# partition table, a SATA disk with GPT and one FAT32 partition, a blank SATA
# disk for clone to copy the GPT disk onto (made with the data disk), and a USB
# keyboard. `make test` also removes the PS/2 controller, so typing has to go
# over USB; `make test-ps2` runs the same checks typing on PS/2 instead.
TEST_DISKS := $(BUILD)/disks/nvme.img $(BUILD)/disks/sata.img
# On ARM the ESP is NVMe in the last PCI slot (so the test disk is still nvme0,
# the ESP nvme1p1) and a blank disk stands in for it on the first SATA port, so
# the SATA disks have the same names as on x86.
ARM_TEST_DISK_FLAGS := -drive file=$(BUILD)/disks/blank.img,format=raw,if=none,id=bl -device ide-hd,drive=bl,bus=ide.0
TEST_DISK_FLAGS := $(if $(X86),,$(ARM_TEST_DISK_FLAGS)) \
    -drive file=$(BUILD)/disks/nvme.img,format=raw,if=none,id=nv -device nvme,serial=exs1,drive=nv \
    -drive file=$(BUILD)/disks/sata.img,format=raw,if=none,id=sd -device ide-hd,drive=sd,bus=ide.1 \
    -drive file=$(BUILD)/disks/clone.img,format=raw,if=none,id=cl -device ide-hd,drive=cl,bus=ide.3
TEST_USB_FLAGS := $(if $(X86),-machine q35,i8042=off -device qemu-xhci,id=xhci -device usb-kbd,bus=xhci.0 -device usb-tablet,bus=xhci.0)

# The kernel command line (include/bootinfo.h), which the loader reads from
# \cmdline on the boot disk: SAFE=1 puts "safe" there, for safe mode on every
# boot, TEXT=1 puts "text" there, for the text console instead of the desktop;
# CMDLINE="..." gives other words. Without any of them there is no file.
CMDLINE ?=
BOOT_CMDLINE = $(strip $(CMDLINE) $(if $(filter 1,$(SAFE)),safe) $(if $(filter 1,$(TEXT)),text))

.PHONY: all run run-nographic test test-ps2 test-only iso clean check-ovmf kotlin java-test python-test win-test cmdline as-test cc-test cs-test
.SECONDARY:

# (libc/src/*.S are the PC's; libc/src/aarch64 has ARM's, and the math the x87 does on a PC)
LIBC_SRCS_x86_64  := $(filter-out libc/src/crt0.S,$(wildcard libc/src/*.c libc/src/*.S))
LIBC_SRCS_aarch64 := $(wildcard libc/src/*.c) $(filter-out libc/src/aarch64/crt0.S,$(wildcard libc/src/aarch64/*.c libc/src/aarch64/*.S))
LIBC_SRCS     := $(LIBC_SRCS_$(ARCH))
LIBC_OBJS     := $(patsubst %,$(BUILD)/%.o,$(basename $(LIBC_SRCS)))
LIBC          := $(BUILD)/sysroot/lib/libc.a
CRT0          := $(BUILD)/sysroot/lib/crt0.o
USER_PROGS    := $(patsubst user/bin/%.c,$(BUILD)/rootfs/bin/%,$(wildcard user/bin/*.c)) $(BUILD)/rootfs/bin/pkg \
                 $(BUILD)/rootfs/bin/as
# as, the assembler (user/as): a library the compilers share, and a command
AS_OBJS       := $(patsubst user/as/%.c,$(BUILD)/user/as/%.o,$(wildcard user/as/*.c))
PKG_OBJS      := $(patsubst user/pkg/%.c,$(BUILD)/user/pkg/%.o,$(wildcard user/pkg/*.c))
# everything but pkg's main: what Package Maker shares with it
PKG_LIB_OBJS  := $(filter-out %/main.o,$(PKG_OBJS))
PKG_BINS      := $(patsubst packages/%.c,$(BUILD)/pkgbin/%,$(wildcard $(addsuffix /src/*.c,$(filter-out $(if $(filter aarch64,$(ARCH)),packages/compat),$(wildcard packages/*)))))
REPO_INDEX    := $(ESP)/repo/INDEX
# Java: the `java` package is built from java/ (see "Java" below) when the
# host has javac 21 or later, and left out of the repository otherwise
JAVAC      ?= javac
# the newest release javac compiles for (25 with JDK 25): the boot test runs
# the Java test programs written for that release or an earlier one
JAVAC_RELEASE := $(shell $(JAVAC) -version 2>&1 | awk '/^javac/ { split($$2, v, "."); print v[1] + 0 }')
HAVE_JAVAC := $(shell [ 0$(JAVAC_RELEASE) -ge 21 ] && echo yes)
# (compat runs x86-64 Linux and Windows programs and cc makes x86-64 code, so
# they are for PCs only; csc, the C# compiler, needs the java package)
PACKAGES   := $(filter-out $(if $(HAVE_JAVAC),,packages/java packages/csc) $(if $(filter aarch64,$(ARCH)),packages/compat packages/cc),$(wildcard packages/*))
JVM_OBJS   := $(patsubst %.c,$(BUILD)/%.o,$(wildcard java/vm/*.c)) $(BUILD)/user/pkg/inflate.o
JAVA_ROOT  := $(BUILD)/pkgbin/java/root
JAVA_PKG_FILES := $(if $(HAVE_JAVAC),$(JAVA_ROOT)/bin/java $(JAVA_ROOT)/lib/java/rt.jar)
JAVA_LIB_SRCS  := $(shell find java/lib -name '*.java')
# cc: the C and C++ compiler (cc/), which assembles with as's library and
# links itself. The package carries libc's headers and libraries too.
CC_ROOT      := $(BUILD)/pkgbin/cc/root
CC_OBJS      := $(patsubst cc/%.c,$(BUILD)/cc/%.o,$(wildcard cc/*.c))
CC_HEADERS   := $(shell find cc/include cc/include-fixed libc/include -type f)
CC_PKG_FILES := $(if $(filter x86_64,$(ARCH)),$(CC_ROOT)/bin/cc $(CC_ROOT)/bin/c++ $(CC_ROOT)/lib/crt0.o $(CC_ROOT)/lib/libc.a $(CC_ROOT)/include/.stamp)
# csc: the C# compiler (csc/), which makes jars for exs's JVM; its runtime
# library (csc/lib, Java source) is compiled against the java package's rt.jar
CSC_ROOT      := $(BUILD)/pkgbin/csc/root
CSC_OBJS      := $(patsubst %.c,$(BUILD)/%.o,$(wildcard csc/*.c)) $(BUILD)/user/pkg/inflate.o
CSC_LIB_SRCS  := $(shell find csc/lib -name '*.java')
CSC_PKG_FILES := $(if $(HAVE_JAVAC),$(CSC_ROOT)/bin/csc $(CSC_ROOT)/lib/csc/System.jar)
# Python: exs's Python 3 (python/vm compiles .py to bytecode and runs it) and
# its library (python/lib), for the `python` package
PY_OBJS        := $(patsubst %.c,$(BUILD)/%.o,$(wildcard python/vm/*.c))
PY_ROOT        := $(BUILD)/pkgbin/python/root
PY_LIB_SRCS    := $(shell find python/lib -name '*.py')
PY_PKG_FILES   := $(PY_ROOT)/bin/python $(patsubst python/lib/%,$(PY_ROOT)/lib/python/%,$(PY_LIB_SRCS))
# compat: running other systems' programs. exwin (compat/win) loads Windows
# .exe files, exlinux (compat/linux) Linux programs with their own Linux root.
COMPAT_ROOT      := $(BUILD)/pkgbin/compat/root
COMPAT_PKG_FILES := $(if $(filter x86_64,$(ARCH)),$(COMPAT_ROOT)/bin/exwin $(COMPAT_ROOT)/bin/exlinux)
EXWIN_OBJS       := $(patsubst %,$(BUILD)/%.o,$(basename $(wildcard compat/win/*.c compat/win/*.S)))
# the desktop: the UI toolkit library, the display server and the apps
UI_SRCS       := $(wildcard ui/src/*.c ui/fonts/*.c)
UI_OBJS       := $(patsubst %.c,$(BUILD)/%.o,$(UI_SRCS))
UI_LIB        := $(BUILD)/sysroot/lib/libexsui.a
UI_CFLAGS      = $(USER_CFLAGS) -I ui/include -I ui/fonts
EXSD_OBJS     := $(patsubst %.c,$(BUILD)/%.o,$(wildcard desktop/exsd/*.c))
# The built-in apps go to /apps, which the kernel protects: nothing there can
# be changed or removed. rootfs/apps/.list is the launcher's list of them.
DESKTOP_APPS  := $(patsubst desktop/apps/%.c,$(BUILD)/rootfs/apps/%,$(wildcard desktop/apps/*.c))
APP_COMMANDS  := $(shell sed -n 's/^[^\#|]*|[ 	]*\([^| 	]*\).*/\1/p' rootfs/apps/.list)
DESKTOP_PROGS := $(BUILD)/rootfs/bin/exsd $(BUILD)/rootfs/bin/wallpaper $(DESKTOP_APPS)
ROOTFS_FILES  := $(patsubst rootfs/%,$(BUILD)/rootfs/%,$(shell find rootfs -type f))
# /etc files written from the settings; the stamp changes only when they do
CONFIG_STAMP  := $(BUILD)/config.stamp
# Kotlin programs: `make kotlin` builds them with Gradle (kotlin/) into
# build/kotlin-apps, and from then on every build puts them in /apps if the
# list of built-in apps names them, and in /bin otherwise.
KOTLIN_BUILT  := $(notdir $(wildcard $(BUILD)/kotlin-apps/*))
KOTLIN_APPS   := $(foreach k,$(KOTLIN_BUILT),$(BUILD)/rootfs/$(if $(filter $(k),$(APP_COMMANDS)),apps,bin)/$(k))
GRADLE_FLAGS  ?=
# the boot test runs the Kotlin checks once the samples are built
KOTLIN_TEST    = $(if $(wildcard $(BUILD)/kotlin-apps/ktest),--kotlin)

all: $(ESP)/EFI/BOOT/$(EFI_BOOT_FILE) $(if $(filter x86_64,$(ARCH)),$(BIOS_BIN)) $(ESP)/kernel.elf $(ESP)/initrd.tar $(REPO_INDEX) cmdline

cmdline:
	@mkdir -p $(ESP)
	@$(if $(BOOT_CMDLINE),printf '%s\n' '$(subst ','\'',$(BOOT_CMDLINE))' > $(ESP)/cmdline,rm -f $(ESP)/cmdline)

$(BUILD)/boot/%.o: boot/%.c boot/efi.h include/bootinfo.h include/elf.h
	@mkdir -p $(dir $@)
	$(CC) $(BOOT_CFLAGS) -c $< -o $@

$(ESP)/EFI/BOOT/$(EFI_BOOT_FILE): $(BOOT_OBJS)
	@mkdir -p $(dir $@)
	$(EFILD) -machine:$(EFI_MACHINE) -subsystem:efi_application -entry:efi_main -nodefaultlib -out:$@ $^

$(BIOS)/%.o: boot/bios/%.c include/bootinfo.h include/elf.h
	@mkdir -p $(dir $@)
	$(CC) $(BIOS_CFLAGS) -c $< -o $@

$(BIOS)/%.o: boot/bios/%.S
	@mkdir -p $(dir $@)
	$(CC) $(BIOS_CFLAGS) -c $< -o $@

$(BIOS)/mbr.bin: $(BIOS)/mbr.o boot/bios/mbr.ld
	$(LD) -T boot/bios/mbr.ld --image-base=0 -nostdlib -static --oformat=binary -o $@ $<

# the El Torito boot file of the ISO: the CD stub, padded to one CD sector, then stage 2
$(BIOS)/cdboot.bin: $(BIOS)/cdboot.o boot/bios/cdboot.ld $(BIOS)/stage2.bin
	$(LD) -T boot/bios/cdboot.ld --image-base=0 -nostdlib -static --oformat=binary -o $(BIOS)/cdstub.bin $<
	cp $(BIOS)/cdstub.bin $@
	truncate -s 2048 $@
	cat $(BIOS)/stage2.bin >> $@

$(BIOS)/stage2.bin: $(BIOS)/entry.o $(BIOS)/main.o boot/bios/linker.ld
	$(LD) -T boot/bios/linker.ld --image-base=0 -nostdlib -static -o $(BIOS)/stage2.elf $(BIOS)/entry.o $(BIOS)/main.o
	$(OBJCOPY) -O binary $(BIOS)/stage2.elf $@

$(BUILD)/kernel/%.o: kernel/%.c
	@mkdir -p $(dir $@)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD)/kernel/%.o: kernel/%.S
	@mkdir -p $(dir $@)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(ESP)/kernel.elf: $(KERNEL_OBJS) kernel/linker.ld
	@mkdir -p $(dir $@)
	$(LD) -T kernel/linker.ld -nostdlib -static -z max-page-size=0x1000 -o $@ $(KERNEL_OBJS)

# --- user space and the initrd ---

$(BUILD)/libc/%.o: libc/%.c
	@mkdir -p $(dir $@)
	$(CC) $(LIBC_CFLAGS) -c $< -o $@

$(BUILD)/libc/%.o: libc/%.S
	@mkdir -p $(dir $@)
	$(CC) $(LIBC_CFLAGS) -c $< -o $@

$(LIBC): $(LIBC_OBJS)
	@mkdir -p $(dir $@)
	rm -f $@
	$(AR) rcs $@ $^

$(CRT0): $(BUILD)/libc/src/$(if $(X86),,aarch64/)crt0.o
	@mkdir -p $(dir $@)
	cp $< $@

$(BUILD)/user/bin/%.o: user/bin/%.c
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(BUILD)/rootfs/bin/%: $(BUILD)/user/bin/%.o $(CRT0) $(LIBC)
	@mkdir -p $(dir $@)
	$(LD) $(USER_LDFLAGS) -o $@ $(CRT0) $< $(LIBC)

$(BUILD)/user/pkg/%.o: user/pkg/%.c user/pkg/pkg.h
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(BUILD)/rootfs/bin/pkg: $(PKG_OBJS) $(CRT0) $(LIBC)
	@mkdir -p $(dir $@)
	$(LD) $(USER_LDFLAGS) -o $@ $(CRT0) $(PKG_OBJS) $(LIBC)

$(BUILD)/user/as/%.o: user/as/%.c user/as/as.h user/as/as_int.h
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(BUILD)/rootfs/bin/as: $(AS_OBJS) $(CRT0) $(LIBC)
	@mkdir -p $(dir $@)
	$(LD) $(USER_LDFLAGS) -o $@ $(CRT0) $(AS_OBJS) $(LIBC)

# The assembler built for the host, and as-test: it must make the same
# objects as GNU as, from tests/as/*.s and from clang's assembly for every C
# file in exs (needs GNU as, binutils)
HOST_AS := $(BUILD)/host/as
$(HOST_AS): $(wildcard user/as/*.c user/as/*.h)
	@mkdir -p $(dir $@)
	$(CC) -std=gnu11 -O2 -g $(WARN) -o $@ $(wildcard user/as/*.c)

as-test: $(HOST_AS)
	python3 tools/test_as.py --as $(HOST_AS) --clang

# --- the desktop ---

$(BUILD)/ui/%.o: ui/%.c
	@mkdir -p $(dir $@)
	$(CC) $(UI_CFLAGS) -c $< -o $@

$(UI_LIB): $(UI_OBJS)
	@mkdir -p $(dir $@)
	rm -f $@
	$(AR) rcs $@ $^

$(BUILD)/desktop/%.o: desktop/%.c
	@mkdir -p $(dir $@)
	$(CC) $(UI_CFLAGS) -c $< -o $@

# exsd decodes PNG wallpapers with pkg's inflate
$(BUILD)/rootfs/bin/exsd: $(EXSD_OBJS) $(BUILD)/user/pkg/inflate.o $(CRT0) $(UI_LIB) $(LIBC)
	@mkdir -p $(dir $@)
	$(LD) $(USER_LDFLAGS) -o $@ $(CRT0) $(EXSD_OBJS) $(BUILD)/user/pkg/inflate.o $(UI_LIB) $(LIBC)

$(DESKTOP_APPS): $(BUILD)/rootfs/apps/%: $(BUILD)/desktop/apps/%.o $(CRT0) $(UI_LIB) $(LIBC)
	@mkdir -p $(dir $@)
	$(LD) $(USER_LDFLAGS) -o $@ $(CRT0) $< $(filter $(PKG_LIB_OBJS) $(SETTINGS_OBJS),$^) $(UI_LIB) $(LIBC)

# Package Maker builds and uploads packages with pkg's own code
$(BUILD)/rootfs/apps/pkgmaker: $(PKG_LIB_OBJS)
$(BUILD)/desktop/apps/pkgmaker.o: user/pkg/pkg.h
# Settings reads and writes the settings files with exsd's own code, and
# shows the wallpaper picture with its decoders
SETTINGS_OBJS := $(BUILD)/desktop/exsd/settings.o $(BUILD)/desktop/exsd/settings_file.o \
                 $(BUILD)/desktop/exsd/image.o $(BUILD)/desktop/exsd/image_file.o $(BUILD)/user/pkg/inflate.o
$(BUILD)/rootfs/apps/settings: $(SETTINGS_OBJS)
# Welcome keeps its "open at startup" switch in the same file
$(BUILD)/rootfs/apps/welcome: $(SETTINGS_OBJS)
# wallpaper (in /bin, so the shell finds it) sets the picture from the command line the same way
$(BUILD)/rootfs/bin/wallpaper: $(BUILD)/desktop/bin/wallpaper.o $(SETTINGS_OBJS) $(CRT0) $(LIBC)
	@mkdir -p $(dir $@)
	$(LD) $(USER_LDFLAGS) -o $@ $(CRT0) $< $(SETTINGS_OBJS) $(LIBC)

# --- packages and the repository ---

$(BUILD)/pkgobj/%.o: packages/%.c
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(BUILD)/pkgbin/%: $(BUILD)/pkgobj/%.o $(CRT0) $(LIBC)
	@mkdir -p $(dir $@)
	$(LD) $(USER_LDFLAGS) -o $@ $(CRT0) $< $(LIBC)

$(REPO_INDEX): $(PKG_BINS) $(JAVA_PKG_FILES) $(CC_PKG_FILES) $(CSC_PKG_FILES) $(COMPAT_PKG_FILES) $(shell find packages -type f) tools/mkrepo.py
$(REPO_INDEX): $(PKG_BINS) $(JAVA_PKG_FILES) $(PY_PKG_FILES) $(COMPAT_PKG_FILES) $(shell find packages -type f) tools/mkrepo.py
	python3 tools/mkrepo.py --bins $(BUILD)/pkgbin --out $(ESP)/repo $(PACKAGES)

# --- compat: exwin and exlinux, for the compat package ---

$(BUILD)/compat/win/%.o: compat/win/%.c compat/win/win.h
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(BUILD)/compat/win/%.o: compat/win/%.S
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(COMPAT_ROOT)/bin/exwin: $(EXWIN_OBJS) $(CRT0) $(LIBC)
	@mkdir -p $(dir $@)
	$(LD) $(USER_LDFLAGS) -o $@ $(CRT0) $(EXWIN_OBJS) $(LIBC)

$(BUILD)/compat/linux/%.o: compat/linux/%.c
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(COMPAT_ROOT)/bin/exlinux: $(BUILD)/compat/linux/exlinux.o $(CRT0) $(LIBC)
	@mkdir -p $(dir $@)
	$(LD) $(USER_LDFLAGS) -o $@ $(CRT0) $< $(LIBC)

# exwin built for the host (Linux), and the Windows test programs run on it
HOST_EXWIN := $(BUILD)/host/exwin
$(HOST_EXWIN): $(wildcard compat/win/*.c compat/win/*.S compat/win/*.h)
	@mkdir -p $(dir $@)
	$(CC) -std=gnu11 -O2 -g -D_GNU_SOURCE $(WARN) -o $@ $(wildcard compat/win/*.c compat/win/*.S) -lm -lpthread

# --- Java: exs's JVM (java/vm) and its class library (java/lib) ---
# The `java` package installs bin/java and lib/java/rt.jar. The library is
# Java source, compiled by the host's javac (JDK 21 or later); without one,
# the package is left out of the repository.

$(BUILD)/java/vm/%.o: java/vm/%.c java/vm/jvm.h
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(JAVA_ROOT)/bin/java: $(JVM_OBJS) $(CRT0) $(LIBC)
	@mkdir -p $(dir $@)
	$(LD) $(USER_LDFLAGS) -o $@ $(CRT0) $(JVM_OBJS) $(LIBC)

# javac compiles the library as java.base, with string concatenation inlined
# (the library is where the bootstraps live)
$(JAVA_ROOT)/lib/java/rt.jar: $(JAVA_LIB_SRCS) tools/mkjar.py
	rm -rf $(BUILD)/java/classes
	@mkdir -p $(BUILD)/java
	$(file >$(BUILD)/java/sources.txt,$(JAVA_LIB_SRCS))
	$(JAVAC) --system none -XDstringConcat=inline -nowarn -Xlint:none --module-source-path java/lib \
	    -d $(BUILD)/java/classes @$(BUILD)/java/sources.txt
	@mkdir -p $(dir $@)
	python3 tools/mkjar.py $(BUILD)/java/classes/java.base $@

# --- cc: C and C++ (cc/) ---
# The package installs bin/cc and bin/c++ (the same program: the name picks the
# language), include/ (libc's headers), lib/cc/ (cc's own headers), and
# lib/crt0.o and lib/libc.a to link with.

$(BUILD)/cc/%.o: cc/%.c $(wildcard cc/*.h) user/as/as.h
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(CC_ROOT)/bin/cc: $(CC_OBJS) $(filter-out %/main.o,$(AS_OBJS)) $(CRT0) $(LIBC)
	@mkdir -p $(dir $@)
	$(LD) $(USER_LDFLAGS) -o $@ $(CRT0) $(CC_OBJS) $(filter-out %/main.o,$(AS_OBJS)) $(LIBC)

$(CC_ROOT)/bin/c++: $(CC_ROOT)/bin/cc
	cp $< $@

$(CC_ROOT)/lib/%: $(BUILD)/sysroot/lib/%
	@mkdir -p $(dir $@)
	cp $< $@

$(CC_ROOT)/include/.stamp: $(CC_HEADERS)
	rm -rf $(CC_ROOT)/include $(CC_ROOT)/lib/cc
	@mkdir -p $(CC_ROOT)/lib/cc
	cp -r libc/include $(CC_ROOT)/include
	cp -r cc/include cc/include-fixed $(CC_ROOT)/lib/cc/
	touch $@

# cc built for the host, with the same layout under build/host-cc/root, for
# cc-test (tools/test_cc.sh compares its programs' output with gcc's and g++'s)
HOST_CC_ROOT := $(BUILD)/host-cc/root
HOST_CC      := $(BUILD)/host-cc/cc
$(HOST_CC): $(wildcard cc/*.c cc/*.h) $(filter-out user/as/main.c,$(wildcard user/as/*.c)) user/as/as.h $(CRT0) $(LIBC) $(CC_HEADERS)
	rm -rf $(HOST_CC_ROOT)
	@mkdir -p $(HOST_CC_ROOT)/lib/cc
	ln -s $(CURDIR)/libc/include $(HOST_CC_ROOT)/include
	ln -s $(CURDIR)/cc/include $(HOST_CC_ROOT)/lib/cc/include
	ln -s $(CURDIR)/cc/include-fixed $(HOST_CC_ROOT)/lib/cc/include-fixed
	cp $(CRT0) $(LIBC) $(HOST_CC_ROOT)/lib/
	$(CC) -std=gnu11 -O2 -g -w -DCC_PREFIX='"$(CURDIR)/$(HOST_CC_ROOT)"' -o $@ $(wildcard cc/*.c) $(filter-out user/as/main.c,$(wildcard user/as/*.c))

cc-test: $(HOST_CC)
	CC=$(HOST_CC) OUT=$(BUILD)/cc-test sh tools/test_cc.sh

# --- csc: C# (csc/) ---
# The package installs bin/csc and lib/csc/System.jar, the C# runtime that
# csc copies into every jar it makes. csc finds it from its own path
# (<prefix>/bin/csc), and the JVM's rt.jar in <prefix>/lib/java.

$(BUILD)/csc/%.o: csc/%.c csc/csc.h csc/gen.h
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(CSC_ROOT)/bin/csc: $(CSC_OBJS) $(CRT0) $(LIBC)
	@mkdir -p $(dir $@)
	$(LD) $(USER_LDFLAGS) -o $@ $(CRT0) $(CSC_OBJS) $(LIBC)

# Java 8 class files (what csc reads), compiled against exs's class library
$(CSC_ROOT)/lib/csc/System.jar: $(CSC_LIB_SRCS) $(JAVA_ROOT)/lib/java/rt.jar tools/mkjar.py
	rm -rf $(BUILD)/csc/classes
	@mkdir -p $(BUILD)/csc
	$(file >$(BUILD)/csc/sources.txt,$(CSC_LIB_SRCS))
	env -u JAVA_TOOL_OPTIONS -u _JAVA_OPTIONS $(JAVAC) -source 8 -target 8 -bootclasspath $(JAVA_ROOT)/lib/java/rt.jar \
	    -nowarn -Xlint:none -d $(BUILD)/csc/classes @$(BUILD)/csc/sources.txt
	@mkdir -p $(dir $@)
	python3 tools/mkjar.py $(BUILD)/csc/classes $@

# csc for the host, laid out like the package, for cs-test (tools/test_cs.sh
# runs tests/cs/*.cs on the host JVM, and on the JDK's when there is one)
HOST_CSC_ROOT := $(BUILD)/host-csc/root
HOST_CSC      := $(HOST_CSC_ROOT)/bin/csc
$(HOST_CSC): $(wildcard csc/*.c csc/*.h) user/pkg/inflate.c
	@mkdir -p $(dir $@)
	$(CC) -std=gnu11 -O2 -g -w -o $@ $(wildcard csc/*.c) user/pkg/inflate.c -lm

$(HOST_CSC_ROOT)/lib/csc/System.jar: $(CSC_ROOT)/lib/csc/System.jar
	@mkdir -p $(dir $@)
	cp $< $@

$(HOST_CSC_ROOT)/lib/java/rt.jar: $(JAVA_ROOT)/lib/java/rt.jar
	@mkdir -p $(dir $@)
	cp $< $@

cs-test: $(HOST_CSC) $(HOST_CSC_ROOT)/lib/csc/System.jar $(HOST_CSC_ROOT)/lib/java/rt.jar $(HOST_JVM)
	CSC=$(HOST_CSC) JVM=$(HOST_JVM) RT=$(HOST_CSC_ROOT)/lib/java/rt.jar OUT=$(BUILD)/cs-test $(if $(UPDATE),UPDATE=1) sh tools/test_cs.sh

# The JVM built for the host, for java-test
HOST_JVM := $(BUILD)/host/java
$(HOST_JVM): $(wildcard java/vm/*.c java/vm/*.h) user/pkg/inflate.c
	@mkdir -p $(dir $@)
	$(CC) -std=gnu11 -O2 -g $(WARN) -o $@ $(wildcard java/vm/*.c) user/pkg/inflate.c -lm

java-test: $(HOST_JVM) $(JAVA_ROOT)/lib/java/rt.jar
	python3 tools/java_test.py --jvm $(HOST_JVM) --rt $(JAVA_ROOT)/lib/java/rt.jar --out $(BUILD)/java-test $(if $(UPDATE),--update)

# --- Python: exs's Python 3 (python/vm) and its library (python/lib) ---
# The `python` package installs bin/python and lib/python/*.py.

$(BUILD)/python/vm/%.o: python/vm/%.c $(wildcard python/vm/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(PY_ROOT)/bin/python: $(PY_OBJS) $(CRT0) $(LIBC)
	@mkdir -p $(dir $@)
	$(LD) $(USER_LDFLAGS) -o $@ $(CRT0) $(PY_OBJS) $(LIBC)

$(PY_ROOT)/lib/python/%.py: python/lib/%.py
	@mkdir -p $(dir $@)
	cp $< $@

# Python built for the host, for python-test: each python/tests/*.py must print
# what CPython prints (python/tests/*.out, written by `make python-test UPDATE=1`)
HOST_PYTHON := $(BUILD)/host/python
$(HOST_PYTHON): $(wildcard python/vm/*.c python/vm/*.h)
	@mkdir -p $(dir $@)
	$(CC) -std=gnu11 -O2 -g $(WARN) -o $@ $(wildcard python/vm/*.c) -lm -lpthread

python-test: $(HOST_PYTHON)
	python3 tools/python_test.py --python $(HOST_PYTHON) --lib python/lib --out $(BUILD)/python-test $(if $(UPDATE),--update)

# The Python test programs for the boot test, on the boot disk, with the
# output CPython gives (python/tests/*.out), its file names made the ones on exs
PY_TEST_DIR   := $(ESP)/python-tests
PY_TEST_SRCS  := $(wildcard python/tests/*.py python/tests/*.in)
PY_TEST_FILES := $(patsubst python/tests/%,$(PY_TEST_DIR)/%,$(PY_TEST_SRCS) $(wildcard python/tests/*.out))
$(PY_TEST_DIR)/%.py: python/tests/%.py
	@mkdir -p $(dir $@)
	cp $< $@
$(PY_TEST_DIR)/%.in: python/tests/%.in
	@mkdir -p $(dir $@)
	cp $< $@
$(PY_TEST_DIR)/%.out: python/tests/%.out
	@mkdir -p $(dir $@)
	sed 's|^  File "\([a-z_]*\.py\)"|  File "/mnt/sata0p1/python-tests/\1"|' $< > $@

# The test programs for the boot test, on the boot disk: compiled into a jar,
# with their input and the output the JDK gives (java/tests/*.out, written by
# `make java-test UPDATE=1`)
JAVA_TEST_DIR   := $(ESP)/java-tests
JAVA_TEST_FILES := $(if $(HAVE_JAVAC),$(JAVA_TEST_DIR)/tests.jar)
JAVA_TEST        = $(if $(HAVE_JAVAC),--java --java-release $(JAVAC_RELEASE))
# each program is compiled for the release its first line names (Java8.java
# for Java 8, and so on), so the boot test runs class files from Java 8 to 25
$(JAVA_TEST_DIR)/tests.jar: $(wildcard java/tests/*) tools/mkjar.py tools/java_test.py
	rm -rf $(BUILD)/java/test-classes $(JAVA_TEST_DIR)
	python3 tools/java_test.py --javac $(JAVAC) --compile $(BUILD)/java/test-classes
	@mkdir -p $(JAVA_TEST_DIR)
	cp $(wildcard java/tests/*.in java/tests/*.out) $(JAVA_TEST_DIR)/
	python3 tools/mkjar.py $(BUILD)/java/test-classes $@

# hello 1.0, an older release for testing upgrades
$(BUILD)/oldpkg/hello-1.0.pkg: packages/hello/src/hello.c packages/hello/PKGINFO $(CRT0) $(LIBC) tools/mkrepo.py
	@mkdir -p $(BUILD)/oldbin/hello/src $(dir $@)
	$(CC) $(USER_CFLAGS) -DVERSION='"1.0"' -c $< -o $(BUILD)/oldbin/hello/src/hello.o
	$(LD) $(USER_LDFLAGS) -o $(BUILD)/oldbin/hello/src/hello $(CRT0) $(BUILD)/oldbin/hello/src/hello.o $(LIBC)
	python3 tools/mkrepo.py --bins $(BUILD)/oldbin --out $(dir $@) --set-version 1.0 --no-index packages/hello

$(BUILD)/rootfs/%: rootfs/%
	@mkdir -p $(dir $@)
	cp $< $@

# Runs on every build, but rewrites files (and the stamp) only when a setting changed.
.PHONY: FORCE config
$(CONFIG_STAMP): FORCE
	@python3 tools/genconfig.py --out $(BUILD)/rootfs --stamp $@ $(CONFIG_ARGS)

config:
	@python3 tools/genconfig.py --show $(CONFIG_ARGS)

$(filter $(BUILD)/rootfs/bin/%,$(KOTLIN_APPS)): $(BUILD)/rootfs/bin/%: $(BUILD)/kotlin-apps/%
	@mkdir -p $(dir $@)
	cp $< $@

$(filter $(BUILD)/rootfs/apps/%,$(KOTLIN_APPS)): $(BUILD)/rootfs/apps/%: $(BUILD)/kotlin-apps/%
	@mkdir -p $(dir $@)
	cp $< $@

# Builds the Kotlin samples (and any project under kotlin/ using the exs Gradle
# plugin), then the system with them in /apps or /bin.
kotlin: $(CRT0) $(LIBC) $(UI_LIB)
	cd kotlin && sh ./gradlew installExs $(GRADLE_FLAGS)
	$(MAKE) all

$(ESP)/initrd.tar: $(USER_PROGS) $(DESKTOP_PROGS) $(ROOTFS_FILES) $(CONFIG_STAMP) $(KOTLIN_APPS)
	@mkdir -p $(dir $@)
	@rm -f $(addprefix $(BUILD)/rootfs/bin/,$(notdir $(filter $(BUILD)/rootfs/apps/%,$(DESKTOP_APPS) $(KOTLIN_APPS)))) # from builds before /apps
	tar --format=ustar --owner=0 --group=0 -cf $@ -C $(BUILD)/rootfs --exclude=./bin --exclude='./apps/[!.]*' .
	tar --format=ustar --owner=0 --group=0 --mode=0755 -rf $@ -C $(BUILD)/rootfs $(addprefix --exclude=,$(DEV_FILES)) ./bin
	tar --format=ustar --owner=0 --group=0 --mode=0755 -rf $@ -C $(BUILD)/rootfs --exclude='./apps/.*' $(addprefix --exclude=,$(DEV_FILES)) ./apps
	tar --format=ustar --owner=0 --group=0 --mode=0755 -rf $@ -C $(BUILD)/rootfs --transform='s,^\./,./devtools/,S' $(DEV_FILES)

check-ovmf:
	@test -n "$(OVMF_CODE)" || { echo "OVMF not found: install edk2-ovmf (Arch/CachyOS) or ovmf (Debian/Ubuntu), or pass OVMF_CODE=... OVMF_VARS=..."; exit 1; }

$(BUILD)/ovmf_vars.fd: | check-ovmf
	@mkdir -p $(BUILD)
	cp $(OVMF_VARS) $@

# The disk for /usr: created once, then kept so installed packages persist.
$(BUILD)/disks/data.img:
	@mkdir -p $(dir $@)
	dd if=/dev/zero of=$@ bs=1M count=128 status=none
	mformat -i $@ -F -v EXSDATA ::

run: all $(BUILD)/ovmf_vars.fd $(BUILD)/disks/data.img
	$(QEMU) $(QEMU_FLAGS) $(call DATA_DISK_FLAGS,$(BUILD)/disks/data.img) -serial stdio

# (the text console, which the serial port is part of: the desktop is not)
run-nographic: TEXT = 1
run-nographic: all $(BUILD)/ovmf_vars.fd $(BUILD)/disks/data.img
	$(QEMU) $(QEMU_FLAGS) $(call DATA_DISK_FLAGS,$(BUILD)/disks/data.img) -nographic

$(BUILD)/disks/nvme.img: $(BUILD)/rootfs/bin/echo $(BUILD)/oldpkg/hello-1.0.pkg
	@mkdir -p $(dir $@)
	rm -f $@
	dd if=/dev/zero of=$@ bs=1M count=64 status=none
	mformat -i $@ -F -v NVMEDATA ::
	mmd -i $@ ::/bin
	mcopy -i $@ $(BUILD)/rootfs/bin/echo ::/bin/hello
	printf 'hello from the nvme disk\n' > $(BUILD)/disks/hello.txt
	mcopy -i $@ $(BUILD)/disks/hello.txt "::/Hello World.txt"
	mcopy -i $@ $(BUILD)/oldpkg/hello-1.0.pkg ::/hello-1.0.pkg
	head -c 600 $(BUILD)/oldpkg/hello-1.0.pkg > $(BUILD)/disks/damaged.pkg
	mcopy -i $@ $(BUILD)/disks/damaged.pkg ::/damaged.pkg

$(BUILD)/disks/sata.img: tools/mkgpt.py
	@mkdir -p $(dir $@)
	rm -f $@
	python3 tools/mkgpt.py $@ 64
	mformat -i $@@@1M -T 126976 -F -v SATADATA ::
	printf 'a file on a GPT partition\n' > $(BUILD)/disks/notes.txt
	mcopy -i $@@@1M $(BUILD)/disks/notes.txt ::/notes.txt

# A blank /usr disk for each test run (the test reboots once to check persistence),
# and a blank disk (sata3) for clone to write to.
.PHONY: test-data-disk
test-data-disk:
	@mkdir -p $(BUILD)/disks
	dd if=/dev/zero of=$(BUILD)/disks/test-data.img bs=1M count=64 status=none
	mformat -i $(BUILD)/disks/test-data.img -F -v EXSDATA ::
	dd if=/dev/zero of=$(BUILD)/disks/clone.img bs=1M count=64 status=none
	$(if $(X86),,dd if=/dev/zero of=$(BUILD)/disks/blank.img bs=1M count=1 status=none)

# where the boot tests find the boot disk (the ESP) on exs
export EXS_PACKAGES := $(words $(PACKAGES))
export EXS_ARCH := $(ARCH)
export EXS_ESP := $(if $(X86),/mnt/sata0p1,/mnt/nvme1p1)
TEST_QEMU = $(QEMU) $(QEMU_FLAGS) $(TEST_DISK_FLAGS) $(call DATA_DISK_FLAGS,$(BUILD)/disks/test-data.img)

# Unmodified Linux programs for the boot test, on the boot disk in linux/: the
# host's busybox if it is statically linked (or BUSYBOX=/path/to/one), and
# tests/linux/*.c built with the host's compiler and -static, and in linux/root
# dynamically linked programs (tests/linux/dynamic, the host's bash and ls) with
# the host's ld.so and shared libraries. Checks for
# whatever the host can't provide are skipped.
HOST_CC   ?= cc
HOST_CXX  ?= c++
BUSYBOX   ?= $(shell command -v busybox 2>/dev/null)
LINUX_DIR := $(ESP)/linux
LINUX_TEST_FILES := $(LINUX_DIR)/.built
LINUX_TEST = --linux $(LINUX_DIR)
$(LINUX_DIR)/.built: $(wildcard tests/linux/* tests/linux/dynamic/*) tools/linuxbins.py $(BUSYBOX)
	python3 tools/linuxbins.py --out $(LINUX_DIR) --cc $(HOST_CC) --cxx $(HOST_CXX) $(if $(BUSYBOX),--busybox $(BUSYBOX)) $(wildcard tests/linux/* tests/linux/dynamic/*)
	@touch $@

# Windows programs for the boot test, on the boot disk in windows/: built by
# tools/winbins.py with clang and lld-link (always), and with MinGW-w64's
# x86_64-w64-mingw32-gcc when the host has it (the C runtime checks).
MINGW_CC  ?= x86_64-w64-mingw32-gcc
WINDOWS_DIR := $(ESP)/windows
WINDOWS_TEST_FILES := $(WINDOWS_DIR)/.built
$(WINDOWS_DIR)/.built: $(wildcard tests/windows/*) tools/winbins.py
	python3 tools/winbins.py --out $(WINDOWS_DIR) --clang $(CC) --lld-link $(EFILD) --mingw $(MINGW_CC)
	@touch $@
WINDOWS_TEST = --windows $(WINDOWS_DIR)

win-test: $(HOST_EXWIN) $(WINDOWS_TEST_FILES)
	python3 tools/winbins.py --run $(HOST_EXWIN) --out $(WINDOWS_DIR)

test: all $(BUILD)/ovmf_vars.fd $(TEST_DISKS) test-data-disk $(JAVA_TEST_FILES) $(PY_TEST_FILES) $(LINUX_TEST_FILES) $(WINDOWS_TEST_FILES)
	python3 tools/qemu_test.py --qemu "$(TEST_QEMU) $(TEST_USB_FLAGS)" --out $(BUILD)/test $(KOTLIN_TEST) $(JAVA_TEST) $(LINUX_TEST) $(WINDOWS_TEST)

# (with the e1000e card instead, so both network cards are covered)
test-ps2: all $(BUILD)/ovmf_vars.fd $(TEST_DISKS) test-data-disk $(JAVA_TEST_FILES) $(PY_TEST_FILES) $(LINUX_TEST_FILES) $(WINDOWS_TEST_FILES)
	python3 tools/qemu_test.py --qemu "$(subst model=e1000,model=e1000e,$(TEST_QEMU))" --out $(BUILD)/test-ps2 $(KOTLIN_TEST) $(JAVA_TEST) $(LINUX_TEST) $(WINDOWS_TEST)

# The boot test on 64-bit ARM (QEMU virt, AAVMF): one boot running the check
# groups that don't depend on the x86 desktop layout (the ARM firmware's screen
# is 800x600, the desktop checks click at 1280x800 positions) or on x86
# programs (compat, linux). Fresh test disks each time: some checks count files.
ARM_TEST_GROUPS := basics,history,libc_and_shell,commands,lsblk,disk_clone,config,ipc,threads,packages,disk_recover,robustness,interrupt,nano,stress,network_tools,ide
.PHONY: test-arm
test-arm:
	rm -f build/aarch64/disks/nvme.img build/aarch64/disks/sata.img
	$(MAKE) ARCH=aarch64 test-only GROUPS=$(ARM_TEST_GROUPS)

# One boot running only the named check groups: make test-only GROUPS=ipc
# (TEST_KEYS: the keys it holds while exs starts, Ctrl for the text console)
TEST_KEYS ?= ctrl
test-only: all $(BUILD)/ovmf_vars.fd $(TEST_DISKS) test-data-disk $(JAVA_TEST_FILES) $(PY_TEST_FILES) $(LINUX_TEST_FILES) $(WINDOWS_TEST_FILES)
	python3 tools/qemu_test.py --qemu "$(TEST_QEMU)" --out $(BUILD)/test-only --bins $(BUILD)/pkgbin --only $(GROUPS) --boot-hold "$(TEST_KEYS)" $(JAVA_TEST) $(LINUX_TEST) $(WINDOWS_TEST)

# --- verification (cert/README.md) ---
# make verify        everything below, then the traceability matrix and report
# make verify-unit   host unit tests of libc, pkg and kernel code, with coverage
#                    (and a check of the coverage tools against LLVM's runtime)
# make verify-system the boot test on a COVERAGE=1 build, with coverage
# make verify-static the clang static analyzer on every C file and the kernel's
#                    stack frames, against the reviewed findings in cert/static-baseline.toml
VERIFY := build/verify

.PHONY: verify verify-unit verify-system verify-report verify-static
verify:
	$(MAKE) verify-unit
	$(MAKE) COVERAGE=1 verify-system
	$(MAKE) verify-static
	$(MAKE) verify-report

verify-static:
	python3 tools/static_check.py --clang $(CC) --baseline cert/static-baseline.toml --out $(VERIFY)/static

verify-unit:
	python3 tools/test_covtools.py $(VERIFY)/covtools
	$(MAKE) -f tests/unit/unit.mk OUT=$(VERIFY)/unit

verify-system: all $(BUILD)/ovmf_vars.fd $(TEST_DISKS) test-data-disk $(JAVA_TEST_FILES) $(PY_TEST_FILES) $(LINUX_TEST_FILES) $(WINDOWS_TEST_FILES)
	@mkdir -p $(VERIFY)/system
	-python3 tools/qemu_test.py --qemu "$(TEST_QEMU) $(TEST_USB_FLAGS)" --out $(VERIFY)/system \
	    --bins $(BUILD)/pkgbin --results $(VERIFY)/system/results.json $(if $(GROUPS),--only $(GROUPS)) $(if $(filter 1,$(COVERAGE)),--coverage) $(KOTLIN_TEST) $(JAVA_TEST) $(LINUX_TEST) $(WINDOWS_TEST)
	$(if $(filter 1,$(COVERAGE)),-python3 tools/covreport.py --build $(BUILD) --logs $(VERIFY)/system --out $(VERIFY)/system/coverage)

# Unit and boot test coverage together, then the trace and the report.
verify-report:
	-python3 tools/covreport.py --build build/cov --out $(VERIFY)/coverage \
	    $(if $(wildcard $(VERIFY)/system/coverage/coverage.profdata),--profdata $(VERIFY)/system/coverage/coverage.profdata) \
	    $(if $(wildcard $(VERIFY)/unit/unit.profdata),--profdata $(VERIFY)/unit/unit.profdata --object $(VERIFY)/unit/unit-tests)
	python3 tools/trace.py --cert cert --results $(VERIFY) --out $(VERIFY)/report $(if $(RECORD),--record $(RECORD))

# The package repository server. Builds packages/* into $(SERVE_REPO) (keeping
# anything published there before) and serves it on SERVE_BIND:SERVE_PORT
# (exs.conf); exs in `make run` finds it at http://10.0.2.2:8080.
# PKG_TOKEN=secret allows uploads:
#   curl -T foo-1.0.pkg -H "Authorization: Bearer secret" http://localhost:8080/
SERVE_REPO ?= $(BUILD)/server-repo
.PHONY: serve server-repo docker docker-run
serve: server-repo
	@python3 tools/genconfig.py --show $(CONFIG_ARGS) > /dev/null
	python3 tools/pkgserver.py --repo $(SERVE_REPO) --bind $(SERVE_BIND) --port $(SERVE_PORT) $(if $(PKG_TOKEN),--token $(PKG_TOKEN))

# Just the packages, built into $(SERVE_REPO) without starting the server
# (the Docker image is made from this).
server-repo: $(PKG_BINS) $(JAVA_PKG_FILES) $(PY_PKG_FILES) $(COMPAT_PKG_FILES)
	python3 tools/mkrepo.py --bins $(BUILD)/pkgbin --out $(SERVE_REPO) --no-index $(PACKAGES)

# The repository server as a Docker image (Dockerfile): the bundled packages
# built inside it, served from a volume. DOCKER_JAVA=0 leaves the java package
# out (no JDK in the build stage).
DOCKER       ?= docker
DOCKER_IMAGE ?= exs-pkgserver
DOCKER_JAVA  ?= 1
docker:
	$(DOCKER) build --build-arg WITH_JAVA=$(DOCKER_JAVA) -t $(DOCKER_IMAGE) .
docker-run: docker
	$(DOCKER) run --rm -p $(SERVE_PORT):8080 -v exs-repo:/repo $(if $(PKG_TOKEN),-e EXS_PKG_TOKEN=$(PKG_TOKEN)) $(DOCKER_IMAGE)

# Tests of the build configuration: tools/genconfig.py on its own, then a
# build with settings unlike exs.conf's (static address, another host name,
# extra hosts) booted through the config_static checks of the boot test.
TEST_CONFIG := HOSTNAME=exs-test NET_MODE=static NET_ADDRESS=10.0.2.15/24 NET_GATEWAY=10.0.2.2 \
    NET_DNS=10.0.2.3 HOSTS=pkghost=10.0.2.2 'PKG_REPOS=http://pkghost:8080 /mnt/nvme0/repo'
.PHONY: test-config
test-config:
	python3 tools/test_genconfig.py
	$(MAKE) BUILD=build/config-test $(TEST_CONFIG) test-only GROUPS=config_static

# Safe mode and the text console asked for by the command line file instead
# of Shift and Ctrl (which `make test` holds): a build with SAFE=1 TEXT=1
# booted without a key through the safe_cmdline checks of the boot test.
.PHONY: test-safe
test-safe:
	$(MAKE) BUILD=build/safe-test SAFE=1 TEXT=1 TEST_KEYS= test-only GROUPS=safe_cmdline

# A boot in QEMU without the "dev" word, as on a real PC: the developer tools
# (DEV_BINS, DEV_APPS) are left out.
.PHONY: test-native
test-native:
	$(MAKE) DEV=0 test-only GROUPS=native

# Tests for the repository server (no QEMU needed).
.PHONY: test-server
test-server: $(PKG_BINS)
	python3 tools/test_pkgserver.py

# A GPT disk image with an EFI system partition, ready to dd onto a USB stick.
# It boots on UEFI (EFI/BOOT/BOOTX64.EFI) and on BIOS (the exs BIOS loader in
# the protective MBR and the gap before the partition, tools/mkbios.py).
# (Some old BIOSes only boot a disk with a partition marked active; the
# protective MBR has none, as UEFI wants it.)
# The ISO (make iso): one file for CDs, USB sticks and VMs, on UEFI and BIOS.
#  - UEFI: the ESP (BOOTX64.EFI, kernel, initrd, package repository) is a FAT
#    image that is both the El Torito EFI boot image (CDs) and a GPT partition
#    appended to the ISO (USB sticks).
#  - BIOS from a CD: El Torito boots boot/exs-bios.bin, the CD stub
#    (boot/bios/cdboot.S) with stage 2 after it.
#  - BIOS from a USB stick: tools/mkbios.py --eltorito puts the boot sector
#    (boot/bios/mbr.S) in front of the partition table and points it at the
#    same stage 2.
# Stage 2 then reads the files from the ESP partition, in 2048-byte sectors on
# a CD. Write it to a stick with dd. Once exs runs, the ESP's package
# repository is in /mnt when the ISO is on a disk exs reads (SATA, NVMe; not
# yet USB sticks or CDs).
iso: all
	rm -rf $(BUILD)/iso && mkdir -p $(BUILD)/iso/root/boot
	cp README.md $(BUILD)/iso/root/README.md
	$(if $(X86),cp $(BIOS)/cdboot.bin $(BUILD)/iso/root/boot/exs-bios.bin)
	# FAT16 (-c 1, one-sector clusters): the BIOS loader and the kernel do not read FAT12
	mb=$$(( $$(du -sm $(ESP) | cut -f1) + 4 )); \
	mformat -C -i $(BUILD)/iso/efiboot.img -T $$((mb * 2048)) -h 64 -s 32 -c 1 -v EXS ::
	mmd -i $(BUILD)/iso/efiboot.img ::/EFI ::/EFI/BOOT
	mcopy -i $(BUILD)/iso/efiboot.img $(ESP)/EFI/BOOT/$(EFI_BOOT_FILE) ::/EFI/BOOT/
	mcopy -i $(BUILD)/iso/efiboot.img $(ESP)/kernel.elf $(ESP)/initrd.tar $(wildcard $(ESP)/cmdline) ::/
	mcopy -s -i $(BUILD)/iso/efiboot.img $(ESP)/repo ::/
	rm -f $(BUILD)/exs.iso
	xorriso -as mkisofs -quiet -o $(BUILD)/exs.iso -V EXS -R -J \
	    -append_partition 2 0xef $(BUILD)/iso/efiboot.img -appended_part_as_gpt \
	    $(if $(X86),-b boot/exs-bios.bin -no-emul-boot -boot-load-size 4 -boot-info-table -c boot/boot.cat \
	    -eltorito-alt-boot) -e --interval:appended_partition_2:all:: -no-emul-boot \
	    $(BUILD)/iso/root
	$(if $(X86),python3 tools/mkbios.py --eltorito $(BUILD)/exs.iso $(BIOS)/mbr.bin $(BIOS)/stage2.bin)
	@echo "wrote $(BUILD)/exs.iso"

# Booting the ISO in QEMU: as a USB stick (a hard disk to the firmware and to
# exs, which has no USB storage driver) or a CD. bootindex: OVMF otherwise
# keeps the boot order the earlier boots in build/ovmf_vars.fd left.
ISO_DISK_FLAGS = -drive file=$(BUILD)/exs.iso,format=raw,if=none,id=stick \
    -device ide-hd,drive=stick,bus=ide.0,bootindex=0
ISO_CD_FLAGS = -drive file=$(BUILD)/exs.iso,format=raw,media=cdrom,readonly=on,if=none,id=cd \
    -device ide-cd,drive=cd,bus=ide.0,bootindex=0
ISO_UEFI_FLAGS = -drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) \
    -drive if=pflash,format=raw,file=$(BUILD)/ovmf_vars.fd
ISO_BASE_FLAGS = -machine q35 -m 512M -no-reboot $(NET_FLAGS) $(DEV_FLAGS)
BIOS_QEMU_FLAGS = $(ISO_BASE_FLAGS) $(ISO_DISK_FLAGS)
.PHONY: run-bios run-iso test-bios test-iso

# The ISO on a BIOS PC (SeaBIOS), as a USB stick, through the exs BIOS loader
run-bios: iso $(BUILD)/disks/data.img
	$(QEMU) $(BIOS_QEMU_FLAGS) $(call DATA_DISK_FLAGS,$(BUILD)/disks/data.img) -serial stdio

# The ISO on a UEFI PC as a CD, like a VM with the ISO attached
run-iso: iso $(BUILD)/ovmf_vars.fd $(BUILD)/disks/data.img
	$(QEMU) $(ISO_BASE_FLAGS) $(ISO_UEFI_FLAGS) $(ISO_CD_FLAGS) $(call DATA_DISK_FLAGS,$(BUILD)/disks/data.img) -serial stdio

# USB input on hardware like a real PC's: a hub with a mouse and a keyboard on
# it, mice plugged in and out while exs runs, and the PS/2 mouse next to them;
# and I2C touchpads described in ACPI the way laptops do (tests/acpi).
TEST_USB_HUB_FLAGS := -device qemu-xhci,id=xhci -device usb-hub,bus=xhci.0,port=1 \
    -device usb-mouse,bus=xhci.0,port=1.1 -device usb-kbd,bus=xhci.0,port=1.2 \
    -acpitable file=tests/acpi/touchpad.aml
# The network cards other than the default e1000: virtio-net and RTL8139
# each boot once (DHCP, ping, a 300 KiB download), then a machine with no
# card at all, where loopback must still work.
comma := ,
.PHONY: test-nics
test-nics: all $(BUILD)/ovmf_vars.fd $(TEST_DISKS) test-data-disk
	python3 tools/qemu_test.py --qemu "$(subst model=e1000,model=virtio-net-pci,$(TEST_QEMU))" --out $(BUILD)/test-nics/virtio --only nic_virtio
	python3 tools/qemu_test.py --qemu "$(subst model=e1000,model=rtl8139,$(TEST_QEMU))" --out $(BUILD)/test-nics/rtl8139 --only nic_rtl8139
	python3 tools/qemu_test.py --qemu "$(subst -nic user$(comma)model=e1000,-nic none,$(TEST_QEMU))" --out $(BUILD)/test-nics/none --only no_nic

.PHONY: test-usb
test-usb: all $(BUILD)/ovmf_vars.fd $(TEST_DISKS) test-data-disk
	python3 tools/qemu_test.py --qemu "$(TEST_QEMU) $(TEST_USB_HUB_FLAGS)" --out $(BUILD)/test-usb --only usb,i2c_hid

# The boot test's basic and safe mode checks, and the boot to the desktop,
# with exs started from the ISO as a USB stick by the BIOS loader (USB
# keyboard, no PS/2, as in make test)
test-bios: iso $(TEST_DISKS) test-data-disk
	python3 tools/qemu_test.py --qemu "$(QEMU) $(BIOS_QEMU_FLAGS) $(TEST_DISK_FLAGS) $(call DATA_DISK_FLAGS,$(BUILD)/disks/test-data.img) $(TEST_USB_FLAGS)" \
	    --out $(BUILD)/test-bios --only bios

# The ISO's other three boots, each to the shell: a CD on SeaBIOS (the CD stub)
# and on UEFI (El Torito EFI image), a USB stick on UEFI (the GPT's ESP)
ISO_TEST = python3 tools/qemu_test.py --qemu "$(QEMU) $(ISO_BASE_FLAGS) $(1) $(TEST_DISK_FLAGS) $(call DATA_DISK_FLAGS,$(BUILD)/disks/test-data.img) $(TEST_USB_FLAGS)"
test-iso: iso $(BUILD)/ovmf_vars.fd $(TEST_DISKS) test-data-disk
	$(call ISO_TEST,$(ISO_CD_FLAGS)) --out $(BUILD)/test-iso-bios-cd --only iso_bios_cd
	$(call ISO_TEST,$(ISO_UEFI_FLAGS) $(ISO_CD_FLAGS)) --out $(BUILD)/test-iso-uefi-cd --only iso_uefi_cd
	$(call ISO_TEST,$(ISO_UEFI_FLAGS) $(ISO_DISK_FLAGS)) --out $(BUILD)/test-iso-uefi-usb --only iso_uefi_usb

-include $(BUILD)/desktop/bin/wallpaper.d $(JVM_OBJS:.o=.d) $(KERNEL_OBJS:.o=.d) $(LIBC_OBJS:.o=.d) $(PKG_OBJS:.o=.d) $(UI_OBJS:.o=.d) $(EXSD_OBJS:.o=.d) $(patsubst $(BUILD)/rootfs/apps/%,$(BUILD)/desktop/apps/%.d,$(DESKTOP_APPS)) $(patsubst $(BUILD)/rootfs/bin/%,$(BUILD)/user/bin/%.d,$(USER_PROGS)) \
    $(patsubst $(BUILD)/pkgbin/%,$(BUILD)/pkgobj/%.d,$(PKG_BINS))

clean:
	rm -rf $(BUILD)

# sable, the statistical data language (packages/sable): exs programs are static
# Linux binaries, so the package's own binary runs the test programs on the host
.PHONY: sable-test
sable-test: $(BUILD)/pkgbin/sable/src/sable
	@mkdir -p $(BUILD)/sable-test/lib
	@for t in tests/sable/*.sas; do \
		(cd $(BUILD)/sable-test && $(CURDIR)/$(BUILD)/pkgbin/sable/src/sable -q $(CURDIR)/$$t 2>&1) | \
			diff -u $${t%.sas}.out - || { echo "sable-test: $$t differs"; exit 1; }; \
	done; echo "sable-test: $(words $(wildcard tests/sable/*.sas)) programs passed"
