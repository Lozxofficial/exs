#!/usr/bin/env python3
"""Turns lib/boot.pl into vm/lib.h, a C string the prolog binary loads at
startup. Run it after changing lib/boot.pl (tests/run.py checks it's current)."""
import os
import sys

here = os.path.dirname(os.path.abspath(__file__))


def render(src):
    out = ["// Made by mklib.py from lib/boot.pl: do not edit.", "const char *pl_library ="]
    for line in src.split("\n"):
        esc = line.replace("\\", "\\\\").replace('"', '\\"')
        out.append(f'    "{esc}\\n"')
    out.append(";")
    return "\n".join(out) + "\n"


def main():
    with open(os.path.join(here, "lib", "boot.pl")) as f:
        text = render(f.read())
    dst = os.path.join(here, "vm", "lib.h")
    if "--check" in sys.argv:
        with open(dst) as f:
            if f.read() != text:
                sys.exit("vm/lib.h is out of date: run packages/prolog/mklib.py")
        return
    with open(dst, "w") as f:
        f.write(text)


main()
