# exs build. Needs: clang, lld (ld.lld + lld-link), make, qemu-system-x86_64,
# OVMF firmware; mtools only for `make img`.
#
#   make          build build/esp (EFI/BOOT/BOOTX64.EFI + kernel.elf)
#   make run      boot in QEMU with a window, serial log in the terminal
#   make run-nographic   boot headless, serial only
#   make test     automated boot test (tools/qemu_test.py), USB keyboard
#   make test-ps2 the same test typing on the PS/2 keyboard
#   make img      FAT disk image for a USB stick: build/exs.img

CC      := clang
LD      := ld.lld
AR      := llvm-ar
EFILD   := lld-link
QEMU    := qemu-system-x86_64
BUILD   := build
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

WARN := -Wall -Wextra -Werror=implicit-function-declaration -Wno-unused-parameter

BOOT_CFLAGS := -target x86_64-unknown-windows -std=c11 -O2 $(WARN) \
    -ffreestanding -fno-stack-protector -fshort-wchar -mno-red-zone -mno-stack-arg-probe \
    -fno-builtin -I include

KERNEL_CFLAGS := -target x86_64-unknown-none-elf -std=gnu11 -O2 -g $(WARN) \
    -ffreestanding -fno-stack-protector -fno-pic -fno-pie -fno-builtin \
    -mcmodel=kernel -mno-red-zone -mno-mmx -mno-sse -mno-sse2 -mno-avx \
    -fno-omit-frame-pointer -MMD -MP -I include -I kernel

# The C library is built freestanding (it is the thing providing memcpy and
# friends); programs are built hosted against its headers.
LIBC_CFLAGS := -target x86_64-unknown-none-elf -std=gnu11 -O2 $(WARN) \
    -ffreestanding -fno-builtin -fno-stack-protector -fno-pic -fno-pie \
    -nostdlibinc -isystem libc/include -MMD -MP
USER_CFLAGS := -target x86_64-unknown-none-elf -std=gnu11 -O2 $(WARN) \
    -fno-stack-protector -fno-pic -fno-pie -nostdlibinc -isystem libc/include -MMD -MP
USER_LDFLAGS := -static -nostdlib -e _start --image-base=0x400000 -z max-page-size=0x1000

BOOT_SRCS   := $(wildcard boot/*.c)
KERNEL_SRCS := $(shell find kernel -name '*.c' -o -name '*.S')
BOOT_OBJS   := $(BOOT_SRCS:%.c=$(BUILD)/%.o)
KERNEL_OBJS := $(patsubst %,$(BUILD)/%.o,$(basename $(KERNEL_SRCS)))

QEMU_FLAGS := -machine q35 -m 512M -no-reboot \
    -drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) \
    -drive if=pflash,format=raw,file=$(BUILD)/ovmf_vars.fd \
    -drive format=raw,file=fat:rw:$(ESP)

# Extra hardware for `make test`: an NVMe disk formatted FAT32 without a
# partition table, a SATA disk with GPT and one FAT32 partition, and a USB
# keyboard. `make test` also removes the PS/2 controller, so typing has to go
# over USB; `make test-ps2` runs the same checks typing on PS/2 instead.
TEST_DISKS := $(BUILD)/disks/nvme.img $(BUILD)/disks/sata.img
TEST_DISK_FLAGS := \
    -drive file=$(BUILD)/disks/nvme.img,format=raw,if=none,id=nv -device nvme,serial=exs1,drive=nv \
    -drive file=$(BUILD)/disks/sata.img,format=raw,if=none,id=sd -device ide-hd,drive=sd,bus=ide.1
TEST_USB_FLAGS := -machine q35,i8042=off -device qemu-xhci,id=xhci -device usb-kbd,bus=xhci.0

.PHONY: all run run-nographic test test-ps2 img clean check-ovmf

LIBC_SRCS     := $(filter-out libc/src/crt0.S,$(wildcard libc/src/*.c libc/src/*.S))
LIBC_OBJS     := $(patsubst %,$(BUILD)/%.o,$(basename $(LIBC_SRCS)))
LIBC          := $(BUILD)/sysroot/lib/libc.a
CRT0          := $(BUILD)/sysroot/lib/crt0.o
USER_PROGS    := $(patsubst user/bin/%.c,$(BUILD)/rootfs/bin/%,$(wildcard user/bin/*.c))
ROOTFS_FILES  := $(patsubst rootfs/%,$(BUILD)/rootfs/%,$(shell find rootfs -type f))

all: $(ESP)/EFI/BOOT/BOOTX64.EFI $(ESP)/kernel.elf $(ESP)/initrd.tar

$(BUILD)/boot/%.o: boot/%.c boot/efi.h include/bootinfo.h include/elf.h
	@mkdir -p $(dir $@)
	$(CC) $(BOOT_CFLAGS) -c $< -o $@

$(ESP)/EFI/BOOT/BOOTX64.EFI: $(BOOT_OBJS)
	@mkdir -p $(dir $@)
	$(EFILD) -subsystem:efi_application -entry:efi_main -nodefaultlib -out:$@ $^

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

$(CRT0): $(BUILD)/libc/src/crt0.o
	@mkdir -p $(dir $@)
	cp $< $@

$(BUILD)/user/bin/%.o: user/bin/%.c
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(BUILD)/rootfs/bin/%: $(BUILD)/user/bin/%.o $(CRT0) $(LIBC)
	@mkdir -p $(dir $@)
	$(LD) $(USER_LDFLAGS) -o $@ $(CRT0) $< $(LIBC)

$(BUILD)/rootfs/%: rootfs/%
	@mkdir -p $(dir $@)
	cp $< $@

$(ESP)/initrd.tar: $(USER_PROGS) $(ROOTFS_FILES)
	@mkdir -p $(dir $@)
	tar --format=ustar --owner=0 --group=0 -cf $@ -C $(BUILD)/rootfs --exclude=./bin .
	tar --format=ustar --owner=0 --group=0 --mode=0755 -rf $@ -C $(BUILD)/rootfs ./bin

check-ovmf:
	@test -n "$(OVMF_CODE)" || { echo "OVMF not found: install edk2-ovmf (Arch/CachyOS) or ovmf (Debian/Ubuntu), or pass OVMF_CODE=... OVMF_VARS=..."; exit 1; }

$(BUILD)/ovmf_vars.fd: | check-ovmf
	@mkdir -p $(BUILD)
	cp $(OVMF_VARS) $@

run: all $(BUILD)/ovmf_vars.fd
	$(QEMU) $(QEMU_FLAGS) -serial stdio

run-nographic: all $(BUILD)/ovmf_vars.fd
	$(QEMU) $(QEMU_FLAGS) -nographic

$(BUILD)/disks/nvme.img: $(BUILD)/rootfs/bin/echo
	@mkdir -p $(dir $@)
	rm -f $@
	dd if=/dev/zero of=$@ bs=1M count=64 status=none
	mformat -i $@ -F -v NVMEDATA ::
	mmd -i $@ ::/bin
	mcopy -i $@ $(BUILD)/rootfs/bin/echo ::/bin/hello
	printf 'hello from the nvme disk\n' > $(BUILD)/disks/hello.txt
	mcopy -i $@ $(BUILD)/disks/hello.txt "::/Hello World.txt"

$(BUILD)/disks/sata.img: tools/mkgpt.py
	@mkdir -p $(dir $@)
	rm -f $@
	python3 tools/mkgpt.py $@ 64
	mformat -i $@@@1M -T 126976 -F -v SATADATA ::
	printf 'a file on a GPT partition\n' > $(BUILD)/disks/notes.txt
	mcopy -i $@@@1M $(BUILD)/disks/notes.txt ::/notes.txt

test: all $(BUILD)/ovmf_vars.fd $(TEST_DISKS)
	python3 tools/qemu_test.py --qemu "$(QEMU) $(QEMU_FLAGS) $(TEST_DISK_FLAGS) $(TEST_USB_FLAGS)" --out $(BUILD)/test

test-ps2: all $(BUILD)/ovmf_vars.fd $(TEST_DISKS)
	python3 tools/qemu_test.py --qemu "$(QEMU) $(QEMU_FLAGS) $(TEST_DISK_FLAGS)" --out $(BUILD)/test-ps2

# A GPT disk image with an EFI system partition, ready to dd onto a USB stick.
img: all
	rm -f $(BUILD)/exs.img
	python3 tools/mkgpt.py $(BUILD)/exs.img 128 --type esp --name "EFI system"
	mformat -i $(BUILD)/exs.img@@1M -T 258048 -F -v EXS ::
	mmd -i $(BUILD)/exs.img@@1M ::/EFI ::/EFI/BOOT
	mcopy -i $(BUILD)/exs.img@@1M $(ESP)/EFI/BOOT/BOOTX64.EFI ::/EFI/BOOT/
	mcopy -i $(BUILD)/exs.img@@1M $(ESP)/kernel.elf $(ESP)/initrd.tar ::/
	@echo "wrote $(BUILD)/exs.img"

-include $(KERNEL_OBJS:.o=.d) $(LIBC_OBJS:.o=.d) $(patsubst $(BUILD)/rootfs/bin/%,$(BUILD)/user/bin/%.d,$(USER_PROGS))

clean:
	rm -rf $(BUILD)
