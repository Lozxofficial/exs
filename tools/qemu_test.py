#!/usr/bin/env python3
"""Automated boot test: boots exs in headless QEMU, types commands on the
emulated PS/2 keyboard through QMP and checks the serial log.

Usage: qemu_test.py --qemu "<qemu command and flags>" --out <dir>
Writes <dir>/serial.log and <dir>/screen.ppm (plus screen.png if Pillow is
installed). Exits non-zero on the first failed check.
"""
import argparse
import json
import re
import os
import shlex
import socket
import subprocess
import sys
import tempfile
import time

KEYS = {" ": "spc", "\n": "ret", "-": "minus", ".": "dot", "/": "slash", "'": "apostrophe"}


def qcode(ch):
    if ch.isalnum():
        return ch.lower()
    return KEYS[ch]


class QMP:
    def __init__(self, path):
        self.sock = socket.socket(socket.AF_UNIX)
        for _ in range(100):
            try:
                self.sock.connect(path)
                break
            except OSError:
                time.sleep(0.1)
        self.f = self.sock.makefile("rw")
        self.f.readline()  # greeting
        self.cmd("qmp_capabilities")

    def cmd(self, name, **args):
        self.f.write(json.dumps({"execute": name, "arguments": args}) + "\n")
        self.f.flush()
        while True:
            msg = json.loads(self.f.readline())
            if "return" in msg or "error" in msg:
                if "error" in msg:
                    raise RuntimeError(msg["error"])
                return msg["return"]

    def type(self, text):
        for ch in text:
            keys = [{"type": "qcode", "data": qcode(ch)}]
            if ch.isupper():
                keys.insert(0, {"type": "qcode", "data": "shift"})
            self.cmd("send-key", keys=keys)
            time.sleep(0.03)


def wait_for(log_path, needle, start, timeout=30):
    deadline = time.time() + timeout
    while time.time() < deadline:
        with open(log_path, errors="replace") as f:
            data = f.read()
        idx = data.find(needle, start)
        if idx >= 0:
            return idx + len(needle)
        time.sleep(0.1)
    with open(log_path, errors="replace") as f:
        tail = f.read()[-2000:]
    raise AssertionError(f"timed out waiting for {needle!r}; serial log tail:\n{tail}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--qemu", required=True)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    log = os.path.join(args.out, "serial.log")
    sock = os.path.join(tempfile.mkdtemp(), "qmp.sock")  # unix sockets need a local fs
    for p in (log, sock):
        if os.path.exists(p):
            os.remove(p)

    cmd = shlex.split(args.qemu) + [
        "-display", "none",
        "-serial", f"file:{log}",
        "-qmp", f"unix:{sock},server=on,wait=off",
    ]
    qemu = subprocess.Popen(cmd)
    passed = []
    try:
        for _ in range(100):
            if os.path.exists(sock):
                break
            time.sleep(0.1)
        qmp = QMP(sock)
        pos = wait_for(log, "exs> ", 0, timeout=60)
        passed.append("boots to the exs> prompt")

        checks = [
            ("echo hello from exs\n", "hello from exs\n"),
            ("help\n", "physical memory map"),
            ("mem\n", "usable RAM:"),
            ("uptime\n", "ticks)"),
            ("nonsense\n", "unknown command: nonsense"),
        ]
        for typed, expect in checks:
            qmp.type(typed)
            pos = wait_for(log, expect, pos)
            pos = wait_for(log, "exs> ", pos)
            passed.append(f"{typed.strip()!r} -> {expect.strip()!r}")

        # timer must actually advance
        def last_ticks():
            with open(log, errors="replace") as f:
                return int(re.findall(r"\((\d+) ticks\)", f.read())[-1])

        first = last_ticks()
        time.sleep(1)
        qmp.type("uptime\n")
        pos = wait_for(log, "ticks)", pos)
        second = last_ticks()
        assert second > first + 50, f"timer did not advance ({first} -> {second})"
        passed.append(f"timer advances ({first} -> {second} ticks)")

        ppm = os.path.join(args.out, "screen.ppm")
        qmp.cmd("screendump", filename=os.path.abspath(ppm))
        time.sleep(0.5)
        try:
            from PIL import Image
            Image.open(ppm).save(os.path.join(args.out, "screen.png"))
        except ImportError:
            pass

        qmp.type("fault\n")
        pos = wait_for(log, "CPU exception 14 (page fault)", pos)
        wait_for(log, "KERNEL PANIC", pos)
        passed.append("page fault is caught and reported")
    finally:
        qemu.kill()
        qemu.wait()

    for p in passed:
        print(f"PASS  {p}")
    print(f"all {len(passed)} checks passed")


if __name__ == "__main__":
    try:
        main()
    except AssertionError as e:
        print(f"FAIL  {e}")
        sys.exit(1)
