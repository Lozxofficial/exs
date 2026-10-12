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

KEYS = {" ": "spc", "\n": "ret", "-": "minus", ".": "dot", "/": "slash", "'": "apostrophe",
        ",": "comma", ";": "semicolon", "=": "equal"}
SHIFTED = {">": "dot", "<": "comma", '"': "apostrophe", "_": "minus", ":": "semicolon", "|": "backslash"}
ANSI = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]")


def keys_for(ch):
    if ch.isalnum():
        return ch.isupper(), ch.lower()
    if ch in SHIFTED:
        return True, SHIFTED[ch]
    return False, KEYS[ch]


def read_log(path):
    with open(path, errors="replace") as f:
        return ANSI.sub("", f.read()).replace("\r", "")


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
        # {up}, {right}... press keys that have no character
        for part in re.split(r"(\{[a-z]+\})", text):
            if part.startswith("{"):
                self.cmd("send-key", keys=[{"type": "qcode", "data": part[1:-1]}])
                time.sleep(0.05)
                continue
            self.type_chars(part)

    def type_chars(self, text):
        for ch in text:
            shift, code = keys_for(ch)
            keys = [{"type": "qcode", "data": code}]
            if shift:
                keys.insert(0, {"type": "qcode", "data": "shift"})
            self.cmd("send-key", keys=keys)
            time.sleep(0.03)


def wait_for(log_path, needle, start, timeout=30):
    deadline = time.time() + timeout
    while time.time() < deadline:
        data = read_log(log_path)
        idx = data.find(needle, start)
        if idx >= 0:
            return idx + len(needle)
        time.sleep(0.1)
    tail = read_log(log_path)[-2000:]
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
        prompt = "$ "
        pos = wait_for(log, "exs:/$ ", 0, timeout=60)
        passed.append("boots to the shell prompt")

        checks = [
            ("echo hello from exs\n", "hello from exs\n", "echo runs as a separate program"),
            ("ls /bin\n", "memtest\n", "ls lists /bin"),
            ("echo saved text > /note.txt\n", None, None),
            ("cat /note.txt\n", "saved text\n", "redirect to a file and read it back"),
            ("mkdir /work\n", None, None),
            ("cd /work\n", None, None),
            ("pwd\n", "/work\n", "mkdir, cd and pwd"),
            ("ps\n", " init\n", "ps lists processes"),
            ("free\n", "Mem:", "free reports memory"),
            ("memtest 8\n", "memtest: 8 MiB ok", "a program can allocate and use 8 MiB"),
            ("sleep 1\n", None, None),
            ("crash\n", "killed: page fault", "a crashing program is killed, not the kernel"),
            ("uname -a\n", "exs exs", "the shell still works after the crash"),
            ("nonsense\n", "command not found", "unknown commands are reported"),
            ("ls /mnt\n", "nvme0/", None),
            ('cat "/mnt/nvme0/Hello World.txt"\n', "hello from the nvme disk", "NVMe disk: FAT32 long file names read"),
            ("/mnt/nvme0/bin/hello runs from disk\n", "runs from disk\n", "a program runs from the NVMe disk"),
            ("echo written by exs > /mnt/nvme0/out.txt\n", None, None),
            ("cat /mnt/nvme0/out.txt\n", "written by exs\n", "NVMe disk: file written and read back"),
            ("cat /mnt/sata1p1/notes.txt\n", "a file on a GPT partition", "SATA disk: GPT partition mounted"),
            ("mkdir /mnt/sata1p1/A_Long_Directory_Name\n", None, None),
            ("ls /mnt/sata1p1\n", "A_Long_Directory_Name/", "SATA disk: directory with a long name created"),
            # fish-style history
            ("echo fish style\n", "\nfish style\n", None),
            ("uname\n", "\nexs\n", None),
            ("{up}{up}\n", "\nfish style\n", "Up recalls earlier commands"),
            ("ech{right}\n", "\nfish style\n", "Right accepts the grey suggestion"),
            ("uname{left}{left}{left}{left}{left}{end} -s\n", "\nexs\n", "the cursor moves with the arrow keys"),
            ("hello{up}\n", "\nruns from disk\n", "Up searches history for what is typed"),
            ("history uname\n", "\nuname -s\nuname\n", "history lists matching commands, newest first"),
            ("cat /.sh_history\n", "\necho fish style\n", "history is saved to a file"),
        ]
        for typed, expect, label in checks:
            qmp.type(typed)
            if "{" not in typed:
                pos = wait_for(log, typed.rstrip("\n"), pos)  # the shell has drawn the whole line
            if expect:
                pos = wait_for(log, expect, pos)
            pos = wait_for(log, prompt, pos)
            if label:
                passed.append(label)

        qmp.type("echo f")  # leave a grey suggestion on screen for the screenshot
        time.sleep(0.5)
        ppm = os.path.join(args.out, "screen.ppm")
        qmp.cmd("screendump", filename=os.path.abspath(ppm))
        time.sleep(0.5)
        try:
            from PIL import Image
            Image.open(ppm).save(os.path.join(args.out, "screen.png"))
        except ImportError:
            pass

    finally:
        qemu.kill()
        qemu.wait()

    for p in passed:
        print(f"PASS  {p}")
    print(f"all {len(passed)} checks passed")
    return passed


if __name__ == "__main__":
    try:
        main()
    except AssertionError as e:
        print(f"FAIL  {e}")
        sys.exit(1)
