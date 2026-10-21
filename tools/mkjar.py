#!/usr/bin/env python3
"""Packs a directory of compiled classes into a jar (a zip), the same bytes
every time: entries sorted, timestamps fixed, module-info.class left out.

Usage: mkjar.py <classes dir> <out.jar>
"""
import os
import sys
import zipfile


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    root, out = sys.argv[1], sys.argv[2]
    paths = []
    for d, _, names in os.walk(root):
        for n in names:
            if n != "module-info.class":
                paths.append(os.path.relpath(os.path.join(d, n), root))
    tmp = out + ".tmp"
    with zipfile.ZipFile(tmp, "w", zipfile.ZIP_DEFLATED) as z:
        for p in sorted(paths):
            info = zipfile.ZipInfo(p.replace(os.sep, "/"), date_time=(1980, 1, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_DEFLATED
            with open(os.path.join(root, p), "rb") as f:
                z.writestr(info, f.read())
    os.replace(tmp, out)


if __name__ == "__main__":
    main()
