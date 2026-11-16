#!/usr/bin/env python3
"""Puts unmodified Linux programs on the boot disk for the Linux checks of
the boot test (tools/qemu_test.py --linux): a statically linked busybox
from the host, and the test programs in tests/linux built with the host's
C compiler and -static (so against the host's glibc or musl, not exs's
libc). Shell scripts there are copied as they are.

Usage: linuxbins.py --out DIR [--cc CC] [--busybox PATH] tests/linux/*

Whatever the host can't provide (no static C library, no static busybox) is
left out with a note; the boot test then skips those checks.
"""
import argparse
import os
import shutil
import struct
import subprocess
import sys

PT_INTERP = 3


def is_static_elf(path):
    """An x86-64 ELF executable without a program interpreter."""
    try:
        with open(path, "rb") as f:
            data = f.read(1 << 16)
    except OSError:
        return False
    if data[:4] != b"\x7fELF" or data[4] != 2 or struct.unpack_from("<H", data, 18)[0] != 62:
        return False
    phoff, = struct.unpack_from("<Q", data, 32)
    phentsize, phnum = struct.unpack_from("<HH", data, 54)
    for i in range(phnum):
        off = phoff + i * phentsize
        if off + 4 > len(data):
            return False
        if struct.unpack_from("<I", data, off)[0] == PT_INTERP:
            return False
    return True


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--cc", default="cc")
    ap.add_argument("--busybox", default=shutil.which("busybox") or "")
    ap.add_argument("sources", nargs="*")
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)

    bb = os.path.join(args.out, "busybox")
    if args.busybox and is_static_elf(args.busybox):
        shutil.copyfile(args.busybox, bb)
        os.chmod(bb, 0o755)
    else:
        if os.path.exists(bb):
            os.remove(bb)
        why = f"{args.busybox} is not statically linked" if args.busybox else "no busybox on the host"
        print(f"linuxbins: {why}; the busybox checks will be skipped (BUSYBOX=/path/to/static/busybox)")

    for src in args.sources:
        name, ext = os.path.splitext(os.path.basename(src))
        dst = os.path.join(args.out, name)
        if ext == ".sh":
            shutil.copyfile(src, os.path.join(args.out, os.path.basename(src)))
            continue
        if ext != ".c":
            continue
        r = subprocess.run([args.cc, "-static", "-O2", "-o", dst, src], capture_output=True, text=True)
        if r.returncode != 0 or not is_static_elf(dst):
            if os.path.exists(dst):
                os.remove(dst)
            print(f"linuxbins: {args.cc} -static failed for {src} (is a static C library installed?); skipped")
            if r.stderr:
                print(r.stderr.strip()[-2000:])
    return 0


if __name__ == "__main__":
    sys.exit(main())
