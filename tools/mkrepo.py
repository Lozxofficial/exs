#!/usr/bin/env python3
"""Builds exs packages and a repository index.

Each packages/<name>/ directory holds:
  PKGINFO   name, version, description, depends ("key: value" lines)
  src/*.c   programs, compiled by make into <bins>/<name>/ and installed to bin/
  files/    anything else, installed as-is relative to /usr
and make may put files it built for a package in <bins>/<name>/root/, also
installed as-is relative to /usr (the java package's bin/java and rt.jar).

Usage: mkrepo.py --bins build/pkgbin --out build/esp/repo packages/*
       mkrepo.py --bins ... --out dir --set-version 1.0 --no-index packages/hello
Writes <out>/<name>-<version>.pkg (gzip-compressed ustar) and <out>/INDEX.
tools/pkgserver.py serves such a directory over HTTP.
"""
import argparse
import gzip
import hashlib
import io
import os
import sys
import tarfile
import zlib


def read_info(path):
    with open(path) as f:
        info = parse_info(f.read())
    for key in ("name", "version", "description"):
        if key not in info:
            sys.exit(f"{path}: missing '{key}'")
    info.setdefault("depends", "")
    return info


INDEX_KEYS = ("name", "version", "description", "depends", "file", "size", "sha256")


def parse_info(text):
    """'key: value' lines (a .PKGINFO or one INDEX record) as a dict."""
    info = {}
    for line in text.splitlines():
        if ":" in line:
            k, v = line.split(":", 1)
            info[k.strip()] = v.strip()
    return info


def read_package(path):
    """The INDEX entry for a package file, from its .PKGINFO. Raises ValueError
    if it is not a valid package."""
    with open(path, "rb") as f:
        data = f.read()
    try:
        raw = gzip.decompress(data)
        with tarfile.open(fileobj=io.BytesIO(raw), mode="r:") as tar:
            member = tar.getmember(".PKGINFO")
            info = parse_info(tar.extractfile(member).read().decode())
            for m in tar.getmembers():
                name = m.name
                if name.startswith("/") or ".." in name.split("/") or name.startswith("lib/pkg/"):
                    raise ValueError(f"unsafe path in package: {name}")
    except (OSError, EOFError, KeyError, zlib.error, tarfile.TarError, UnicodeDecodeError) as e:
        raise ValueError(f"not a valid package ({e})") from None
    for key in ("name", "version", "description"):
        if not info.get(key):
            raise ValueError(f".PKGINFO has no '{key}'")
    info.setdefault("depends", "")
    info.setdefault("size", "0")
    info["file"] = os.path.basename(path)
    info["sha256"] = hashlib.sha256(data).hexdigest()
    return info


def write_index(out, entries):
    """Writes <out>/INDEX (atomically) for the given entries."""
    tmp = os.path.join(out, "INDEX.tmp")
    with open(tmp, "w") as f:
        for e in entries:
            for k in INDEX_KEYS:
                f.write(f"{k}: {e[k]}\n")
            f.write("\n")
    os.replace(tmp, os.path.join(out, "INDEX"))


def add_file(tar, arcname, data, mode):
    ti = tarfile.TarInfo(arcname)
    ti.size = len(data)
    ti.mode = mode
    ti.mtime = 0
    ti.uname = ti.gname = "root"
    tar.addfile(ti, io.BytesIO(data))


def add_dir(tar, arcname):
    ti = tarfile.TarInfo(arcname)
    ti.type = tarfile.DIRTYPE
    ti.mode = 0o755
    ti.mtime = 0
    tar.addfile(ti)


def build(pkgdir, bins, out, version=None):
    info = read_info(os.path.join(pkgdir, "PKGINFO"))
    if version:
        info["version"] = version
    name = info["name"]
    payload = {}  # archive path -> (data, mode)
    bindir = os.path.join(bins, os.path.basename(pkgdir.rstrip("/")), "src")
    if os.path.isdir(os.path.join(pkgdir, "src")):
        for src in sorted(os.listdir(os.path.join(pkgdir, "src"))):
            if not src.endswith(".c"):
                continue
            prog = src[:-2]
            path = os.path.join(bindir, prog)
            if not os.path.exists(path):
                sys.exit(f"{name}: {path} is not built")
            payload[f"bin/{prog}"] = (open(path, "rb").read(), 0o755)
    files = os.path.join(pkgdir, "files")
    for dirpath, _, names in os.walk(files):
        for n in sorted(names):
            full = os.path.join(dirpath, n)
            rel = os.path.relpath(full, files)
            text = open(full, "rb").read().replace(b"@VERSION@", info["version"].encode())
            payload[rel] = (text, 0o755 if os.access(full, os.X_OK) else 0o644)
    built = os.path.join(bins, os.path.basename(pkgdir.rstrip("/")), "root")
    for dirpath, _, names in os.walk(built):
        for n in sorted(names):
            full = os.path.join(dirpath, n)
            rel = os.path.relpath(full, built)
            payload[rel] = (open(full, "rb").read(), 0o755 if os.access(full, os.X_OK) else 0o644)
    size = sum(len(d) for d, _ in payload.values())
    pkginfo = "".join(f"{k}: {info[k]}\n" for k in ("name", "version", "description", "depends"))
    pkginfo += f"size: {size}\n"

    raw = io.BytesIO()
    with tarfile.open(fileobj=raw, mode="w", format=tarfile.USTAR_FORMAT) as tar:
        add_file(tar, ".PKGINFO", pkginfo.encode(), 0o644)
        dirs = sorted({os.path.dirname(p) for p in payload} - {""})
        for d in dirs:
            parts = d.split("/")
            for i in range(1, len(parts) + 1):
                sub = "/".join(parts[:i])
                if sub not in getattr(tar, "_exs_dirs", set()):
                    tar._exs_dirs = getattr(tar, "_exs_dirs", set()) | {sub}
                    add_dir(tar, sub)
        for path in sorted(payload):
            data, mode = payload[path]
            add_file(tar, path, data, mode)
    packed = gzip.compress(raw.getvalue(), compresslevel=9, mtime=0)
    fname = f"{name}-{info['version']}.pkg"
    with open(os.path.join(out, fname), "wb") as f:
        f.write(packed)
    return {**info, "file": fname, "size": str(size), "sha256": hashlib.sha256(packed).hexdigest()}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bins", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--set-version")
    ap.add_argument("--no-index", action="store_true")
    ap.add_argument("packages", nargs="+")
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    if not args.no_index:  # a fresh repository: drop packages from earlier builds
        for old in os.listdir(args.out):
            if old.endswith(".pkg") or old == "INDEX":
                os.remove(os.path.join(args.out, old))
    entries = [build(p, args.bins, args.out, args.set_version) for p in sorted(args.packages)]
    if args.no_index:
        return
    write_index(args.out, entries)
    print(f"repository {args.out}: {len(entries)} packages")


if __name__ == "__main__":
    main()
