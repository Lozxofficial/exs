#!/usr/bin/env python3
"""Puts unmodified Linux programs on the boot disk for the Linux checks of
the boot test (tools/qemu_test.py --linux): a statically linked busybox
from the host, and the test programs in tests/linux built with the host's
C compiler and -static (so against the host's glibc or musl, not exs's
libc). Shell scripts there are copied as they are.

Dynamically linked programs go in DIR/root, a small Linux root: the
programs in tests/linux/dynamic built without -static (C and C++), and the
host's own bash and ls, in root/bin; their interpreter (glibc's ld.so) in
root/lib64 and the shared libraries they need, as ldd finds them on the
host, in root/lib/x86_64-linux-gnu. On exs, /lib64 and /lib are made links
to those, as on a Linux system.

Usage: linuxbins.py --out DIR [--cc CC] [--cxx CXX] [--busybox PATH] tests/linux/* tests/linux/dynamic/*

Whatever the host can't provide (no static C library, no static busybox, no
dynamic glibc programs) is left out with a note; the boot test then skips
those checks.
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


def interpreter(path):
    """The PT_INTERP of an x86-64 ELF program, or None for a static one."""
    try:
        with open(path, "rb") as f:
            data = f.read(1 << 16)
    except OSError:
        return None
    if data[:4] != b"\x7fELF" or data[4] != 2:
        return None
    phoff, = struct.unpack_from("<Q", data, 32)
    phentsize, phnum = struct.unpack_from("<HH", data, 54)
    for i in range(phnum):
        off = phoff + i * phentsize
        if off + 40 > len(data):
            return None
        typ, _, offset, _, _, filesz = struct.unpack_from("<IIQQQQ", data, off)
        if typ == PT_INTERP:
            return data[offset:offset + filesz].rstrip(b"\0").decode()
    return None


def shared_libs(path):
    """The shared libraries ldd finds for a program on the host."""
    r = subprocess.run(["ldd", path], capture_output=True, text=True)
    libs = []
    for line in r.stdout.splitlines():
        parts = line.split()
        if "=>" in parts and parts.index("=>") + 1 < len(parts):
            lib = parts[parts.index("=>") + 1]
            if lib.startswith("/"):
                libs.append(lib)
    return libs


# Libraries the test programs load with dlopen, which ldd can't see.
DLOPENED = ["libm.so.6"]


def dynamic_root(out, sources, cc, cxx):
    """Fills out/root with dynamically linked programs and what they need."""
    root = os.path.join(out, "root")
    shutil.rmtree(root, ignore_errors=True)
    bindir = os.path.join(root, "bin")
    libdir = os.path.join(root, "lib", "x86_64-linux-gnu")
    os.makedirs(bindir)
    os.makedirs(libdir)
    os.makedirs(os.path.join(root, "lib64"))
    progs = []
    for src in sources:
        name, ext = os.path.splitext(os.path.basename(src))
        if ext not in (".c", ".cpp"):
            continue
        dst = os.path.join(bindir, name)
        r = subprocess.run([cxx if ext == ".cpp" else cc, "-O2", "-pthread", "-o", dst, src],
                           capture_output=True, text=True)
        if r.returncode != 0 or not interpreter(dst):
            print(f"linuxbins: could not build {src} as a dynamic program; skipped")
            if r.stderr:
                print(r.stderr.strip()[-2000:])
            continue
        progs.append(dst)
    for name in ("bash", "ls"):
        host = shutil.which(name)
        if host and interpreter(host):
            shutil.copyfile(host, os.path.join(bindir, name))
            progs.append(os.path.join(bindir, name))
        else:
            print(f"linuxbins: no dynamically linked {name} on the host; its checks will be skipped")
    interps = {interpreter(p) for p in progs}
    if not progs or len(interps) != 1 or not os.path.basename(next(iter(interps))).startswith("ld-linux-x86-64"):
        print("linuxbins: no glibc dynamic programs; the dynamic linking checks will be skipped")
        shutil.rmtree(root)
        return
    interp = next(iter(interps))
    shutil.copyfile(os.path.realpath(interp), os.path.join(root, "lib64", os.path.basename(interp)))
    libs = set()
    for p in progs:
        libs.update(shared_libs(p))
    for lib in list(libs):
        for extra in DLOPENED:
            cand = os.path.join(os.path.dirname(lib), extra)
            if os.path.exists(cand):
                libs.add(cand)
    for lib in libs:
        shutil.copyfile(os.path.realpath(lib), os.path.join(libdir, os.path.basename(lib)))
    for p in progs:
        os.chmod(p, 0o755)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--cc", default="cc")
    ap.add_argument("--cxx", default="c++")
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

    dynamic = [s for s in args.sources if os.path.basename(os.path.dirname(s)) == "dynamic"]
    dynamic_root(args.out, dynamic, args.cc, args.cxx)

    for src in args.sources:
        if src in dynamic or os.path.isdir(src):
            continue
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
