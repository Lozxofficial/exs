#!/usr/bin/env python3
"""Create a disk image with a GPT holding one partition.

Usage: mkgpt.py <image> <size-MiB> [--type esp|data]

The partition starts at 1 MiB and fills the disk. Format and fill it with
mtools using the image@@offset syntax, e.g.:
    mformat -i disk.img@@1M -F ::
Only Python's standard library is needed (no sgdisk or root).
"""
import argparse
import os
import struct
import uuid
import zlib

SECTOR = 512
TYPES = {
    "esp": uuid.UUID("C12A7328-F81F-11D2-BA4B-00A0C93EC93B"),
    "data": uuid.UUID("EBD0A0A2-B9E5-4433-87C0-68B6B72699C7"),  # Microsoft basic data
}


def header(my_lba, alt_lba, entries_lba, first, last, disk_guid, entries_crc):
    fields = struct.pack(
        "<8sIIIIQQQQ16sQIII",
        b"EFI PART", 0x00010000, 92, 0, 0, my_lba, alt_lba, first, last,
        disk_guid.bytes_le, entries_lba, 128, 128, entries_crc,
    )
    crc = zlib.crc32(fields)
    fields = fields[:16] + struct.pack("<I", crc) + fields[20:]
    return fields.ljust(SECTOR, b"\0")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("image")
    ap.add_argument("size_mib", type=int)
    ap.add_argument("--type", choices=TYPES, default="data")
    ap.add_argument("--name", default="exs")
    args = ap.parse_args()

    total = args.size_mib * 1024 * 1024 // SECTOR
    first, last = 2048, total - 34
    with open(args.image, "wb") as f:
        f.truncate(total * SECTOR)

        mbr = bytearray(SECTOR)
        mbr[446:462] = struct.pack("<BBBBBBBBII", 0, 0, 2, 0, 0xEE, 0xFF, 0xFF, 0xFF, 1, min(total - 1, 0xFFFFFFFF))
        mbr[510:512] = b"\x55\xAA"
        f.seek(0)
        f.write(mbr)

        name = args.name.encode("utf-16-le").ljust(72, b"\0")[:72]
        entry = struct.pack("<16s16sQQQ72s", TYPES[args.type].bytes_le, uuid.uuid4().bytes_le, first, last, 0, name)
        entries = entry.ljust(128 * 128, b"\0")
        crc = zlib.crc32(entries)
        disk = uuid.uuid4()

        f.seek(1 * SECTOR)
        f.write(header(1, total - 1, 2, first, last, disk, crc))
        f.write(entries)
        f.seek((total - 33) * SECTOR)
        f.write(entries)
        f.seek((total - 1) * SECTOR)
        f.write(header(total - 1, 1, total - 33, first, last, disk, crc))
    print(f"{args.image}: {args.size_mib} MiB, GPT, one {args.type} partition at 1 MiB")


if __name__ == "__main__":
    main()
