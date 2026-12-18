#!/usr/bin/env python3
"""Install exs's BIOS loader on a disk image that already has a partition
table (GPT or MBR) with the FAT boot partition on it.

Usage: mkbios.py <image> <mbr.bin> <stage2.bin> [--lba N | --eltorito]

The boot sector code (boot/bios/mbr.S, the first 440 bytes of sector 0) goes
in front of the disk signature and partition table, which are kept, and
stage 2 (boot/bios/stage2) goes in the unused sectors between the partition
table and the first partition, from LBA 64 by default. Sector 0 notes where
stage 2 is. On a GPT disk, sector 0 is the protective MBR and UEFI firmware
ignores its boot code, so the same image boots on BIOS and on UEFI.

With --eltorito the image is the ISO from make iso, written to a USB stick:
stage 2 is not written again but used where it already is, after the CD boot
stub in the El Torito boot file (boot/exs-bios.bin), and only sector 0's boot
code changes. The ISO then boots from a CD and from a USB stick on a BIOS.
"""
import argparse
import struct
import sys

SECTOR = 512
CODE_SIZE = 440      # boot code; the disk signature and partition table follow
FIELDS = 0x1B0       # stage2_lba (u32), stage2_sectors (u16) in mbr.S


def first_partition_lba(img):
    """The first sector any partition (or the GPT's entry array) uses."""
    img.seek(0)
    mbr = img.read(SECTOR)
    if mbr[510:512] != b"\x55\xAA":
        sys.exit("mkbios: the image has no partition table (write it first, e.g. with mkgpt.py)")
    starts = []
    gpt = False
    for i in range(4):
        e = mbr[446 + 16 * i:462 + 16 * i]
        if e[4] == 0xEE:
            gpt = True
        elif e[4] and struct.unpack_from("<I", e, 8)[0]:
            starts.append(struct.unpack_from("<I", e, 8)[0])
    reserved_end = 1
    if gpt:
        img.seek(SECTOR)
        hdr = img.read(SECTOR)
        if hdr[:8] != b"EFI PART":
            sys.exit("mkbios: protective MBR without a GPT header")
        first_usable, = struct.unpack_from("<Q", hdr, 40)
        entries_lba, count, size = struct.unpack_from("<QII", hdr, 72)
        reserved_end = entries_lba + (count * size + SECTOR - 1) // SECTOR
        starts.append(first_usable)
        img.seek(entries_lba * SECTOR)
        table = img.read(count * size)
        for i in range(count):
            e = table[i * size:(i + 1) * size]
            if any(e[:16]):
                starts.append(struct.unpack_from("<Q", e, 32)[0])
    if not starts:
        sys.exit("mkbios: no partitions on the image")
    return reserved_end, min(starts)


def eltorito_stage2(img, stage2):
    """The 512-byte sector where stage 2 starts in an ISO's El Torito BIOS boot
    file: the file is the CD boot stub (one 2048-byte CD sector) then stage 2."""
    img.seek(17 * 2048)
    brvd = img.read(2048)
    if brvd[:7] != b"\0CD001\1" or not brvd[7:39].startswith(b"EL TORITO SPECIFICATION"):
        sys.exit("mkbios: the image is not an El Torito bootable ISO")
    catalog, = struct.unpack_from("<I", brvd, 0x47)
    img.seek(catalog * 2048)
    cat = img.read(64)
    if cat[0] != 1 or cat[30:32] != b"\x55\xAA" or cat[32] != 0x88 or cat[33] != 0:
        sys.exit("mkbios: the ISO's first El Torito entry is not a bootable no-emulation BIOS image")
    rba, = struct.unpack_from("<I", cat, 40)
    lba = rba * 4 + 4
    img.seek(lba * SECTOR)
    if img.read(len(stage2)) != stage2:
        sys.exit("mkbios: the El Torito boot file does not end with this stage 2")
    return lba


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("image")
    ap.add_argument("mbr")
    ap.add_argument("stage2")
    ap.add_argument("--lba", type=int, default=64, help="where stage 2 goes (default 64)")
    ap.add_argument("--eltorito", action="store_true",
                    help="the image is an ISO: use stage 2 in its El Torito boot file")
    args = ap.parse_args()

    code = open(args.mbr, "rb").read()
    if len(code) > CODE_SIZE:
        sys.exit(f"mkbios: {args.mbr} is {len(code)} bytes, more than the {CODE_SIZE} of boot code")
    stage2 = open(args.stage2, "rb").read()
    sectors = (len(stage2) + SECTOR - 1) // SECTOR

    with open(args.image, "r+b") as img:
        if args.eltorito:
            lba = eltorito_stage2(img, stage2)
            img.seek(0)
            sector0 = bytearray(img.read(SECTOR))
            if sector0[510:512] != b"\x55\xAA":
                sys.exit("mkbios: the ISO has no partition table (make it with xorriso -appended_part_as_gpt)")
            if any(sector0[:CODE_SIZE]):
                sys.exit("mkbios: the ISO's sector 0 already has boot code")
            sector0[:CODE_SIZE] = code.ljust(CODE_SIZE, b"\0")
            struct.pack_into("<IH", sector0, FIELDS, lba, sectors)
            img.seek(0)
            img.write(sector0)
            print(f"{args.image}: BIOS loader installed for USB sticks (stage 2: {sectors} sectors at LBA {lba})")
            return
        reserved_end, first = first_partition_lba(img)
        if args.lba < reserved_end or args.lba + sectors > first:
            sys.exit(f"mkbios: stage 2 ({sectors} sectors at {args.lba}) does not fit between the "
                     f"partition table (ends at {reserved_end}) and the first partition ({first})")
        img.seek(0)
        sector0 = bytearray(img.read(SECTOR))
        sector0[:CODE_SIZE] = code.ljust(CODE_SIZE, b"\0")
        struct.pack_into("<IH", sector0, FIELDS, args.lba, sectors)
        img.seek(0)
        img.write(sector0)
        img.seek(args.lba * SECTOR)
        img.write(stage2.ljust(sectors * SECTOR, b"\0"))
    print(f"{args.image}: BIOS loader installed (stage 2: {sectors} sectors at LBA {args.lba})")


if __name__ == "__main__":
    main()
