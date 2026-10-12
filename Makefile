# exs build. Needs: clang, lld (ld.lld + lld-link), make, qemu-system-x86_64,
# OVMF firmware; mtools only for `make img`.
#
#   make          build build/esp (EFI/BOOT/BOOTX64.EFI + kernel.elf)
#   make run      boot in QEMU with a window, serial log in the terminal
#   make run-nographic   boot headless, serial only
#   make test     automated boot test (tools/qemu_test.py)
#   make img      FAT disk image for a USB stick: build/exs.img

CC      := clang
LD      := ld.lld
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
    -fno-omit-frame-pointer -I include

BOOT_SRCS   := $(wildcard boot/*.c)
KERNEL_SRCS := $(wildcard kernel/*.c) $(wildcard kernel/*.S)
BOOT_OBJS   := $(BOOT_SRCS:%.c=$(BUILD)/%.o)
KERNEL_OBJS := $(patsubst %,$(BUILD)/%.o,$(basename $(KERNEL_SRCS)))

QEMU_FLAGS := -machine q35 -m 512M -no-reboot \
    -drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) \
    -drive if=pflash,format=raw,file=$(BUILD)/ovmf_vars.fd \
    -drive format=raw,file=fat:rw:$(ESP)

.PHONY: all run run-nographic test img clean check-ovmf

all: $(ESP)/EFI/BOOT/BOOTX64.EFI $(ESP)/kernel.elf

$(BUILD)/boot/%.o: boot/%.c boot/efi.h include/bootinfo.h include/elf.h
	@mkdir -p $(dir $@)
	$(CC) $(BOOT_CFLAGS) -c $< -o $@

$(ESP)/EFI/BOOT/BOOTX64.EFI: $(BOOT_OBJS)
	@mkdir -p $(dir $@)
	$(EFILD) -subsystem:efi_application -entry:efi_main -nodefaultlib -out:$@ $^

$(BUILD)/kernel/%.o: kernel/%.c $(wildcard kernel/*.h) include/bootinfo.h
	@mkdir -p $(dir $@)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(BUILD)/kernel/%.o: kernel/%.S
	@mkdir -p $(dir $@)
	$(CC) $(KERNEL_CFLAGS) -c $< -o $@

$(ESP)/kernel.elf: $(KERNEL_OBJS) kernel/linker.ld
	@mkdir -p $(dir $@)
	$(LD) -T kernel/linker.ld -nostdlib -static -z max-page-size=0x1000 -o $@ $(KERNEL_OBJS)

check-ovmf:
	@test -n "$(OVMF_CODE)" || { echo "OVMF not found: install edk2-ovmf (Arch/CachyOS) or ovmf (Debian/Ubuntu), or pass OVMF_CODE=... OVMF_VARS=..."; exit 1; }

$(BUILD)/ovmf_vars.fd: | check-ovmf
	@mkdir -p $(BUILD)
	cp $(OVMF_VARS) $@

run: all $(BUILD)/ovmf_vars.fd
	$(QEMU) $(QEMU_FLAGS) -serial stdio

run-nographic: all $(BUILD)/ovmf_vars.fd
	$(QEMU) $(QEMU_FLAGS) -nographic

test: all $(BUILD)/ovmf_vars.fd
	python3 tools/qemu_test.py --qemu "$(QEMU) $(QEMU_FLAGS)" --out $(BUILD)/test

img: all
	rm -f $(BUILD)/exs.img
	dd if=/dev/zero of=$(BUILD)/exs.img bs=1M count=64 status=none
	mformat -i $(BUILD)/exs.img -F ::
	mmd -i $(BUILD)/exs.img ::/EFI ::/EFI/BOOT
	mcopy -i $(BUILD)/exs.img $(ESP)/EFI/BOOT/BOOTX64.EFI ::/EFI/BOOT/
	mcopy -i $(BUILD)/exs.img $(ESP)/kernel.elf ::/
	@echo "wrote $(BUILD)/exs.img"

clean:
	rm -rf $(BUILD)
