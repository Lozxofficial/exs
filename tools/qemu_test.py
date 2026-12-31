#!/usr/bin/env python3
"""Automated boot test: boots exs in headless QEMU, types commands on the
emulated PS/2 keyboard through QMP and checks the serial log.

exs starts its desktop at boot, and what a terminal on the desktop prints
does not reach the serial port, so the test holds Ctrl while the loader runs
for the shell on the text console. Two boots go without it: the one to the
desktop (autostart) and the one in safe mode.

Usage: qemu_test.py --qemu "<qemu command and flags>" --out <dir>
Writes <dir>/serial.log and <dir>/screen.ppm (plus screen.png if Pillow is
installed). Exits non-zero on the first failed check.

--results <file> also writes every check's outcome as JSON for the
verification records (tools/trace.py). --coverage, for a build made with
COVERAGE=1, has each boot print its coverage counters on the serial port
before QEMU stops (tools/covreport.py collects them).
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
import threading
import time
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mkrepo  # noqa: E402
import pkgserver  # noqa: E402

KEYS = {" ": "spc", "\n": "ret", "-": "minus", ".": "dot", "/": "slash", "'": "apostrophe",
        ",": "comma", ";": "semicolon", "=": "equal", "\\": "backslash",
        "[": "bracket_left", "]": "bracket_right", "`": "grave_accent"}
SHIFTED = {">": "dot", "<": "comma", '"': "apostrophe", "_": "minus", ":": "semicolon", "|": "backslash",
           "*": "8", "^": "6", "+": "equal", "(": "9", ")": "0", "&": "7", "%": "5", "$": "4",
           "!": "1", "@": "2", "#": "3", "?": "slash", "~": "grave_accent", "{": "bracket_left", "}": "bracket_right"}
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


def die_with_parent():
    """Ends QEMU when this script ends, even if it is killed (Linux only)."""
    try:
        import ctypes
        import signal
        ctypes.CDLL(None, use_errno=True).prctl(1, signal.SIGKILL)  # PR_SET_PDEATHSIG
    except (OSError, AttributeError):
        pass


# the boot disk on exs: sata0p1 on x86, nvme1p1 on ARM (the Makefile says which)
ESP = os.environ.get("EXS_ESP", "/mnt/sata0p1")
# the machine exs was built for (uname -m)
ARCH = os.environ.get("EXS_ARCH", "x86_64")


class Machine:
    """One QEMU run: serial log in a file, keyboard through QMP."""

    def __init__(self, qemu, out, name, coverage=False, boot_hold=("ctrl",), ready="exs:/$ "):
        """boot_hold: the keys to hold while the loader runs (ctrl: the text
        console, shift: safe mode). ready: what the serial log shows once the
        boot is over, the shell's prompt or a line of the desktop's."""
        self.coverage = coverage
        self.current = "boots to the shell prompt"
        self.log = os.path.join(out, f"{name}.log")
        sock = os.path.join(tempfile.mkdtemp(), "qmp.sock")  # unix sockets need a local fs
        if os.path.exists(self.log):
            os.remove(self.log)
        cmd = shlex.split(qemu) + [
            "-display", "none",
            "-serial", f"file:{self.log}",
            "-qmp", f"unix:{sock},server=on,wait=off",
        ]
        self.proc = subprocess.Popen(cmd, preexec_fn=die_with_parent)
        for _ in range(100):
            if os.path.exists(sock):
                break
            time.sleep(0.1)
        self.qmp = QMP(sock)
        if boot_hold:
            self.hold_at_boot(boot_hold)
        self.pos = wait_for(self.log, ready, 0, timeout=60)

    # what the loader says when it has seen a key held
    HELD = {"shift": "exs-boot: Shift held, starting in safe mode",
            "ctrl": "exs-boot: Ctrl held, starting on the text console"}

    def hold_at_boot(self, keys):
        """Holds the keys down from the moment the machine starts until the
        loader has seen them all or starts the kernel. (Starting only when the
        firmware starts the loader is too late on a fast machine: the loader
        can be done before the firmware has noticed the key.)"""
        events = [{"type": "key", "data": {"down": True, "key": {"type": "qcode", "data": k}}} for k in keys]
        for _ in range(1200):
            log = read_log(self.log)
            if all(self.HELD[k] in log for k in keys) or "exs-boot: starting kernel" in log:
                break
            self.qmp.cmd("input-send-event", events=events)  # again: the firmware may not have been listening yet
            time.sleep(0.05)
        for event in events:
            event["data"]["down"] = False
        self.qmp.cmd("input-send-event", events=events)
        log = read_log(self.log)
        for k in keys:
            assert self.HELD[k] in log, f"the loader did not see {k} held"

    def run(self, checks, passed):
        for check in checks:
            # (typed, expected output, label) and optionally seconds to wait
            typed, expect, label = check[:3]
            timeout = check[3] if len(check) > 3 else 30
            self.current = label or typed.strip()
            self.qmp.type(typed)
            if "{" not in typed:
                # the line followed by the newline of Enter: the redraw after the last
                # letter already shows the whole line and a prompt, so it is not enough
                nl = typed.endswith("\n")
                self.pos = wait_for(self.log, typed.rstrip("\n") + ("\n" if nl else ""), self.pos) - nl
            if expect:
                self.pos = wait_for(self.log, expect, self.pos, timeout)
            self.pos = wait_for(self.log, "$ ", self.pos)
            if label:
                passed.append(label)

    def point(self, x, y, width=1280, height=800):
        """Moves the USB tablet to (x, y)."""
        self.qmp.cmd("input-send-event", events=[
            {"type": "abs", "data": {"axis": "x", "value": x * 32767 // (width - 1)}},
            {"type": "abs", "data": {"axis": "y", "value": y * 32767 // (height - 1)}}])

    def button(self, down):
        self.qmp.cmd("input-send-event", events=[{"type": "btn", "data": {"down": down, "button": "left"}}])

    def click(self, x, y):
        """Moves the USB tablet to (x, y) and clicks the left button."""
        self.point(x, y)
        time.sleep(0.1)
        for down in (True, False):
            self.button(down)
            time.sleep(0.1)

    def drag(self, x0, y0, x1, y1, steps=10):
        """Presses the left button at (x0, y0), moves to (x1, y1) and lets go."""
        self.point(x0, y0)
        time.sleep(0.1)
        self.button(True)
        time.sleep(0.1)
        for i in range(1, steps + 1):
            self.point(x0 + (x1 - x0) * i // steps, y0 + (y1 - y0) * i // steps)
            time.sleep(0.05)
        time.sleep(0.2)
        self.button(False)
        time.sleep(0.1)

    def keys(self, *names):
        """Presses the keys together (QEMU key names), then lets them go."""
        self.qmp.cmd("send-key", keys=[{"type": "qcode", "data": k} for k in names])

    def screenshot(self, out, name="screen"):
        ppm = os.path.join(out, f"{name}.ppm")
        self.qmp.cmd("screendump", filename=os.path.abspath(ppm))
        time.sleep(0.5)
        try:
            from PIL import Image
            Image.open(ppm).save(os.path.join(out, f"{name}.png"))
        except ImportError:
            pass

    def dump_coverage(self):
        """Ends the shell so it hands in its counters, then has the kernel
        print everything collected on the serial port."""
        self.current = "coverage dump"
        self.qmp.type("exit\n")
        self.pos = wait_for(self.log, "starting a new one]", self.pos)
        self.pos = wait_for(self.log, "$ ", self.pos)
        self.qmp.type("echo dump > /dev/cov\n")
        self.pos = wait_for(self.log, "@@EXSCOV-END", self.pos, timeout=300)
        self.pos = wait_for(self.log, "$ ", self.pos, timeout=300)

    def stop(self):
        if self.coverage and self.proc.poll() is None:
            try:
                self.dump_coverage()
            except (AssertionError, OSError, RuntimeError) as e:
                print(f"coverage dump failed: {e}")
        self.proc.kill()
        self.proc.wait()


BASICS = [
    ("echo hello from exs\n", "hello from exs\n", "echo runs as a separate program"),
    ("ls /bin\n", "memtest\n", "ls lists /bin"),
    ("test -f /bin/crash && test -f /bin/strace && test -f /apps/gallery && echo dev tools here\n",
     "\ndev tools here\n", "booted with dev (make run, the boot tests), the developer tools are there"),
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
]

# clone copies the GPT disk (sata1) onto the blank one (sata3) and checks the
# copy; after the reboot of the whole test sata3's partition is mounted too.
DISK_CLONE = [
    ("clone -l\n", "\nsata3            64 MiB  \n", "clone -l lists the disks and their sizes"),
    ("clone -l\n", "\nnvme0            64 MiB  /mnt/nvme0\n", "clone -l shows where a disk is mounted"),
    ("clone sata1 nvme0\n", "\nclone: nvme0 is mounted at /mnt/nvme0", "clone refuses a mounted target"),
    ("clone sata1 sata1p1\n", "\nclone: sata1p1 is a partition of sata1\n", "clone refuses a target inside the source"),
    ("clone /dev/sata1 /mnt/sata1p1/disk.img\n", "\nclone: /mnt/sata1p1/disk.img is on sata1 itself",
     "clone refuses an image file on the disk it copies"),
    ("echo no | clone sata1 sata3\n", "\nclone: cancelled, nothing was written\n", "clone asks before overwriting a disk"),
    ("echo yes | clone -v sata1 sata3\n", "\nclone: verified, /dev/sata3 matches /dev/sata1\n",
     "clone copies a whole disk block for block and verifies the copy", 300),
    ("clone -y /mnt/nvme0/hello-1.0.pkg /hello.img && cmp /mnt/nvme0/hello-1.0.pkg /hello.img && echo same\n",
     "\nsame\n", "clone copies to and from image files"),
]

# lsblk lists the disks with their partitions under them. It runs before
# DISK_CLONE, while sata3 is still blank.
# as, the assembler: the examples in /share/examples/asm, assembled and run
ASM_DIR = "/share/examples/asm"
ASSEMBLER = [
    (f"as -x {ASM_DIR}/hello.s -o /mnt/nvme0/hello && /mnt/nvme0/hello\n", "\nHello from x86-64 assembly on exs!\n",
     "as assembles a program that runs"),
    (f"as -x {ASM_DIR}/fib.s -o /mnt/nvme0/fib && /mnt/nvme0/fib\n", "\n2584\n4181\n", "as reads Intel syntax"),
    (f"as {ASM_DIR}/hello.s -o /mnt/nvme0/hello.o && wc -c < /mnt/nvme0/hello.o\n", "1008",
     "as makes ELF object files"),
    ("echo 'movq %rax' | as -o /mnt/nvme0/bad.o\n", "<stdin>:1: error: movq takes 2 operands",
     "as reports errors with their line"),
    ("rm -f /mnt/nvme0/hello /mnt/nvme0/fib /mnt/nvme0/hello.o\n", None, None),
]

# cc (a package): C and C++ programs compiled, linked and run on exs. It is
# removed again so that the package counts of later checks stay as they were.
CC_EXAMPLES = "/usr/share/cc/examples"
CC = [
    ("pkg -y install cc\n", "installing cc 1.0...", None),
    (f"cc {CC_EXAMPLES}/hello.c -o /mnt/nvme0/hello && /mnt/nvme0/hello\n", "\nHello from C on exs!\n",
     "cc compiles and links a C program that runs", 120),
    (f"c++ {CC_EXAMPLES}/primes.cpp -o /mnt/nvme0/primes && /mnt/nvme0/primes 30\n", "\n2 3 5 7 11 13 17 19 23 29\n",
     "c++ compiles a C++ program that uses the standard library", 240),
    ("echo 'int main(void) { return x; }' > /mnt/nvme0/bad.c; cc /mnt/nvme0/bad.c\n",
     "/mnt/nvme0/bad.c:1:25: error: undefined variable 'x'", "cc reports errors with their file, line and column"),
    (f"cc -S {CC_EXAMPLES}/hello.c -o -\n", "  .globl main\n  .text\n  .type main, @function\nmain:\n",
     "cc -S writes the assembly it makes"),
    ("rm -f /mnt/nvme0/hello /mnt/nvme0/primes /mnt/nvme0/bad.c; pkg -y remove cc\n", "removing cc 1.0... done", None),
]

# csc (a package, with java): a C# program compiled to a jar and run on the JVM
CSC_EXAMPLES = "/usr/share/csc/examples"
CSHARP = [
    ("pkg -y install csc\n", "installing csc 1.0...", None),
    (f"csc -o /mnt/nvme0/Hello.jar -run {CSC_EXAMPLES}/Hello.cs -- exs\n", "\nHello, exs!\nEarth      1\n",
     "csc compiles a C# program and runs it", 240),
    ("java -jar /mnt/nvme0/Hello.jar\n", "Hello, world!\nEarth      1\nMars       2\nJupiter   95\nTotal moons: 98\n",
     "the jar csc makes runs on its own with java -jar", 120),
    ("echo 'class P { static void Main() { int x = \"a\"; } }' > /mnt/nvme0/bad.cs; csc /mnt/nvme0/bad.cs\n",
     "/mnt/nvme0/bad.cs(1): error: cannot implicitly convert type 'string' to 'int'",
     "csc reports type errors with their line"),
    ("rm -f /mnt/nvme0/Hello.jar /mnt/nvme0/bad.cs; pkg -y remove csc\n", "removing csc 1.0... done", None),
]

LSBLK = [
    ("lsblk\n", "\nNAME              SIZE TYPE MOUNTPOINT\n", "lsblk shows a header with the columns"),
    ("lsblk\n", "\nsata1              64M disk\n`-sata1p1        62.9M part /mnt/sata1p1\n",
     "lsblk shows each disk with its partitions under it"),
    ("lsblk\n", "\nnvme0              64M disk /mnt/nvme0\n", "lsblk shows where a disk is mounted"),
    ("lsblk -f\n", "\nnvme0          vfat   NVMEDATA", "lsblk -f shows the filesystem type and label of a disk"),
    ("lsblk -f sata1\n", "\n`-sata1p1      vfat   SATADATA", "lsblk -f shows the filesystem of a partition"),
    ("lsblk -b -d -n sata1\n", "\nsata1          67108864 disk\n", "lsblk -b -d shows a disk alone, size in bytes"),
    ("lsblk nosuch\n", "\nlsblk: nosuch: not a block device\n", "lsblk refuses a name that is not a disk"),
]

HISTORY = [
    ("echo fish style\n", "\nfish style\n", None),
    ("uname\n", "\nexs\n", None),
    ("{up}{up}\n", "\nfish style\n", "Up recalls earlier commands"),
    ("ech{right}\n", "\nfish style\n", "Right accepts the grey suggestion"),
    ("uname{left}{left}{left}{left}{left}{end} -s\n", "\nexs\n", "the cursor moves with the arrow keys"),
    ("hello{up}\n", "\nruns from disk\n", "Up searches history for what is typed"),
    ("history uname\n", "\nuname -s\nuname\n", "history lists matching commands, newest first"),
    ("cat /.sh_history\n", "\necho fish style\n", "history is saved to a file"),
]

LIBC_AND_SHELL = [
    ("echo one two three | wc -w\n", "\n      3 \n", "pipes connect programs"),
    ("false || echo fallback && echo chained\n", "\nfallback\nchained\n", "&& and || chain commands"),
    ("export GREETING=hi; echo $GREETING there\n", "\nhi there\n", "variables expand"),
    ("date +%Y\n", "\n20", "date reads the real-time clock"),
    ("cp /note.txt /mnt/nvme0/copy.txt; mv /mnt/nvme0/copy.txt /mnt/nvme0/moved.txt\n", None, None),
    ("cat /mnt/nvme0/moved.txt\n", "\nsaved text\n", "cp and mv (rename on FAT)"),
    ("head -n 1 /mnt/sata1p1/notes.txt\n", "\na file on a GPT partition\n", None),
]

COMMANDS = [
    ("printf 'pear\\napple\\nfig\\napple\\n' > /fruit.txt\n", None, None),
    ("sort /fruit.txt | uniq -c | sort -rn | head -n 1\n", "\n      2 apple\n", "printf, sort, uniq -c and sort -n"),
    ("tail -n 2 /fruit.txt | tac\n", "\napple\nfig\n", "tail and tac"),
    ("echo exs is fun | tr a-z A-Z | rev\n", "\nNUF SI SXE\n", "tr and rev"),
    ("echo a:b:c:d | cut -d : -f 2,4\n", "\nb:d\n", "cut fields"),
    ("seq -s , 1 3 10\n", "\n1,4,7,10\n", "seq"),
    ("seq 5 | xargs -n 2 echo n\n", "\nn 1 2\nn 3 4\nn 5\n", "xargs"),
    ("basename /usr/bin/grep.c .c; dirname /usr/bin/grep\n", "\ngrep\n/usr/bin\n", "basename and dirname"),
    ("expr 6 '*' 7 + 1\n", "\n43\n", "expr"),
    ("test -d /bin && test ! -f /nope && echo tested\n", "\ntested\n", "test"),
    ("which ls\n", "\n/bin/ls\n", "which"),
    ("mkdir -p /tree/a/b; echo x > /tree/a/b/leaf.txt; find /tree -name '*.txt'\n", "\n/tree/a/b/leaf.txt\n", "find -name"),
    ("echo abc | tee /tee.txt | wc -c; cat /tee.txt\n", "\n      4 \nabc\n", "tee"),
    ("printf abc | sha256sum\n", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad  -", "sha256sum"),
    ("echo hello exs | base64 | base64 -d\n", "\nhello exs\n", "base64 round trip"),
    ("printf 'a\\nb\\nc\\n' > /d1; printf 'a\\nB\\nc\\nd\\n' > /d2; diff /d1 /d2\n", "\n2c2\n< b\n---\n> B\n3a4\n> d\n", "diff"),
    ("cmp /d1 /d2\n", "differ: byte 3, line 2", "cmp"),
    ("stat /fruit.txt\n", "Size: 21", "stat"),
    ("du -s /tree\n", "/tree\n", "du"),
    ("nl /fruit.txt | head -n 1\n", "     1\tpear\n", "nl"),
    ("yes exs | head -n 2\n", "\nexs\nexs\n", "yes stops when the pipe closes"),
    ("realpath /tree/a/../a/b\n", "\n/tree/a/b\n", "realpath"),
]

# The settings from exs.conf (tools/genconfig.py) as the default build has them.
CONFIG = [
    ("hostname\n", "\nexs\n", "hostname prints the configured host name"),
    ("cat /etc/pkg/repos\n", "\nhttp://10.0.2.2:8080\n", "/etc/pkg/repos lists the configured repositories"),
    ("cat /etc/net.conf\n", "\nmode = dhcp\n", None),
    ("hostname renamed && uname -n\n", "\nrenamed\n", "hostname sets the host name"),
    ("hostname exs\n", None, None),
]

PACKAGES = [
    ("pkg repos\n", "(16 packages)", "pkg finds the repository on the boot disk"),
    ("pkg search fortune\n", "fortune-data", "pkg search"),
    ("pkg -y install fortune\n", "(2/2) installing fortune 1.0... done", "pkg installs a package and its dependency"),
    ("fortune | wc -l\n", None, None),
    ("pkg list\n", "fortune-data     1.0        Sayings for fortune (dependency)", "pkg list marks dependencies"),
    ("pkg -y install grep calc hexdump\n", "(3/3) installing hexdump 1.0... done", None),
    ("pkg -p list | grep fortune-data | cut -f 3\n", "\ndependency\n", None),
    ("pkg -p list -a | grep hello | cut -f 2,3 | tr '\\t' /\n", "\n1.1/available\n", "pkg -p lists packages for programs"),
    ("calc '2^10 + 3*4'\n", "\n1036\n", "calc (from a package) does arithmetic"),
    ("calc 'sqrt(2)'\n", "\n1.414213562\n", "libc math and float printing"),
    ("cat /mnt/sata1p1/notes.txt | grep -n GPT\n", "\n1:a file on a GPT partition\n", "grep (from a package) in a pipeline"),
    ("hexdump -n 4 /bin/sh\n", "7f 45 4c 46", "hexdump shows an ELF header"),
    ("pkg -y install exfetch\n", "(1/1) installing exfetch 1.0... done", None),
    ("exfetch -n | grep '^OS'; exfetch -n | grep '^Packages'\n", "OS: exs 0.3.0 " + ARCH + "\nPackages: 6 (pkg),",
     "exfetch shows the system and its packages"),
    ("exfetch | head -n 2\n", "  .--------------------.   root@exs\n  |    ___ __ __ ___   |   --------\n",
     "exfetch prints the logo beside the facts"),
    ("sh\n", "6 (pkg)", "a new interactive shell greets with exfetch"),
    ("exit\n", None, None),
    ("mkdir -p /usr/etc; echo echo own greeting > /usr/etc/shrc\n", None, None),
    ("sh\n", "\nown greeting\n", "/usr/etc/shrc replaces the greeting"),
    ("exit\n", None, None),
    ("rm /usr/etc/shrc\n", None, None),
    ("pkg owner /usr/bin/grep\n", "belongs to grep", "pkg owner"),
    ("pkg -y install /mnt/nvme0/hello-1.0.pkg\n", "installing hello 1.0... done", "pkg installs a package file"),
    ("hello\n", "(hello 1.0,", None),
    ("pkg -y upgrade\n", "upgrading hello 1.1... done", "pkg upgrade finds the newer version"),
    ("hello exs\n", "Hello, exs! (hello 1.1,", "the upgraded program runs"),
    ("pkg remove fortune-data\n", "needed by fortune", "pkg refuses to break dependencies"),
    ("pkg -y remove fortune; pkg autoremove\n", "removing fortune-data 1.0... done", "pkg autoremove"),
    ("ls /usr/bin\n", "hexdump", None),
]

# emat (a package): programs in the MATLAB language. The examples it installs
# use scripts, functions from other files, cell arrays, errors and A\b. The
# install waits for its own marker: keys typed while pkg runs are lost.
EMAT_EX = "/usr/share/emat/examples"
EMAT = [
    ("pkg -y install emat > /dev/null; echo emat-installed\n", "\nemat-installed\n", None),
    ("emat -e 'm = magic(3); disp(sum(m))'\n", "15   15   15", "emat runs MATLAB-language code"),
    (f"emat {EMAT_EX}/hello.m\n", "Every row, column and diagonal adds up to 34.", "emat runs a script file"),
    (f"emat {EMAT_EX}/stats.m\n", "The longest word is \"kernel\" (6 letters).\nCaught: describe needs",
     "emat calls functions in other files and catches errors"),
    (f"emat {EMAT_EX}/solve.m\n", "Best line: y = 1.990*x + 0.050", "emat solves linear systems"),
    ("echo 'y = 6 * 7' | emat\n", "y = 42", "emat reads statements from its input"),
    ("emat -e 'x = [1 2 3]; x(5)'\n", "Error: Index exceeds the number of array elements", "emat reports errors"),
]

# stress (a package): every test runs briefly and passes; the write test
# leaves no scratch file behind; it refuses to write to a device. QEMU sets
# CPUID's hypervisor bit, so /proc/sensors reads no temperature here.
STRESS = [
    ("pkg -y install stress grep\n", None, None),
    ("cat /proc/sensors\n", "source: none\ncpus: 1\n", "/proc/sensors reports the CPU temperature source"),
    ("stress -s\n", "cpus: 1 listed, 1 used by exs", "stress -s prints the sensors"),
    ("stress -t 2\n", "stress: PASS: ", "stress runs the CPU, memory and disk tests", 240),
    ("stress -t 2 -c -j 2 -M 32 -D /dev/sata1 -w /mnt/sata1p1 -W 4\n", "stress: PASS: 4 tests, 0 failed",
     "stress runs threads, a sized memory test, one disk and a scratch-file write test", 120),
    ("ls -a /mnt/sata1p1 | grep -c stress\n", "\n0\n", "stress removes its scratch file"),
    ("stress -w /dev\n", "not a device", "stress never writes to a device"),
    ("stress -x\n", "usage: stress", "stress explains its options"),
]

# sql (a package): a SQL database kept in a file. The NVMe disk is kept
# between runs, so the database of an earlier run goes first.
SQL_DB = "/mnt/nvme0/shop.db"
SQL = [
    ("pkg -y install sql\n", "installing sql 1.0... done", None),
    (f"rm -f {SQL_DB}\n", None, None),
    (f"sql {SQL_DB} 'CREATE TABLE items (id INTEGER PRIMARY KEY, name TEXT NOT NULL, price REAL, qty INT DEFAULT 1)'\n",
     None, None),
    (f"sql {SQL_DB} \"INSERT INTO items (name, price, qty) VALUES ('apple', 0.5, 10), ('pear', 0.75, 4)\" "
     f"\"INSERT INTO items (name, price) VALUES ('fig', 2)\"\n", None, None),
    (f"sql {SQL_DB} 'SELECT id, name, price * qty FROM items ORDER BY 3 DESC'\n", "\n1|apple|5.0\n2|pear|3.0\n3|fig|2.0\n",
     "sql keeps tables in a file and queries them"),
    (f"sql {SQL_DB} 'CREATE TABLE sales (item INT, day TEXT, n INT)' "
     f"\"INSERT INTO sales VALUES (1, 'mon', 3), (1, 'tue', 5), (2, 'mon', 2), (3, 'wed', 1)\"\n", None, None),
    (f"sql -header {SQL_DB} 'SELECT i.name, sum(s.n) AS sold FROM items i JOIN sales s ON s.item = i.id "
     f"GROUP BY i.name HAVING sold > 1 ORDER BY sold DESC'\n", "\nname|sold\napple|8\npear|2\n",
     "sql joins tables and groups rows"),
    (f"sql {SQL_DB} \"SELECT name FROM items WHERE id NOT IN (SELECT item FROM sales WHERE day = 'mon')\"\n", "\nfig\n",
     "sql runs subqueries"),
    (f"echo \"UPDATE items SET qty = qty - 1 WHERE name = 'apple'; SELECT qty FROM items WHERE id = 1;\" | sql {SQL_DB}\n",
     "\n9\n", "sql reads statements from standard input"),
    (f"sql {SQL_DB} \"INSERT INTO items (id, name) VALUES (1, 'kiwi')\"\n", "Error: UNIQUE constraint failed: items.id",
     "sql enforces constraints"),
    (f"sql {SQL_DB} BEGIN 'DELETE FROM items' ROLLBACK 'SELECT count(*) FROM items'\n", "\n3\n",
     "sql rolls back a transaction"),
    (f"sql -table -header {SQL_DB} 'SELECT name, price FROM items WHERE price < 1'\n",
     "| name  | price |\n+-------+-------+\n| apple |   0.5 |\n| pear  |  0.75 |\n", "sql draws a table"),
    (f"sql {SQL_DB} 'EXPLAIN SELECT name FROM items WHERE qty > 2'\n", "binary        gt\n",
     "sql compiles queries to bytecode"),
    (f"sql {SQL_DB} .tables\n", "\nitems  sales\n", None),
    (f"sql {SQL_DB} 'SELEC 1'\n", "Error: near \"SELEC\": syntax error", "sql reports syntax errors"),
]

# sable (a package): the statistical data language runs its example programs
# and a program from stdin, and reports an error without stopping. It is
# removed again so that the package counts of later checks stay as they were.
SABLE = [
    ("pkg -y install sable\n", "installing sable 1.0... done", None),
    ("sable -q /usr/share/sable/examples/class.sas\n", "sex=M total weight is 262",
     "sable runs a DATA step with BY groups, FIRST./LAST. and a sum statement"),
    ("sable -q /usr/share/sable/examples/class.sas\n", "Frank   M      15   17.8   teen",
     "sable sorts and prints a data set"),
    ("sable -q /usr/share/sable/examples/sales.sas\n", "There are 4 regions.",
     "sable runs PROC SQL and puts a result in a macro variable"),
    ("echo 'data _null_; x = 6*7; put x=; run;' | sable -q\n", "\nx=42\n", "sable reads a program from stdin"),
    ("echo 'proc nosuch; run;' | sable -q\n", "ERROR: Procedure nosuch not found", "sable reports an unknown procedure"),
    ("pkg -y remove sable\n", "removing sable 1.0... done", None),
]

# recover (a package): files deleted on the NVMe disk (FAT32) are listed,
# restored onto the SATA disk and found again by carving the free space. The
# test disks are kept between runs, so the outputs of an earlier run go first.
DISK_RECOVER = [
    ("pkg -y install recover grep\n", None, None),
    ("rm -r /mnt/sata1p1/rescued /mnt/sata1p1/carved; mkdir -p /mnt/nvme0/docs\n", None, None),
    ("echo dear diary > /mnt/nvme0/docs/letter.txt; cp /bin/sh '/mnt/nvme0/Old Shell Program'\n", None, None),
    ("rm /mnt/nvme0/docs/letter.txt '/mnt/nvme0/Old Shell Program'\n", None, None),
    ("recover list nvme0 | grep letter\n", f"\n{'ok':<11} {'11':>10}  ", "recover lists the deleted files of a FAT volume"),
    ("recover list nvme0 | grep Shell\n", "  /Old Shell Program\n", "recover keeps the long names of deleted files"),
    ("recover undelete nvme0 /mnt/nvme0/rescued\n", "\nrecover: /mnt/nvme0/rescued is on nvme0, the disk being recovered",
     "recover refuses to write onto the disk it recovers"),
    ("recover undelete nvme0 /mnt/sata1p1/rescued letter.txt 'Old Shell*'\n",
     "\nrecover: 2 recovered into /mnt/sata1p1/rescued\n", "recover undeletes files onto another disk"),
    ("cat /mnt/sata1p1/rescued/docs/letter.txt\n", "\ndear diary\n", "an undeleted file keeps its folder and contents"),
    ("cmp /bin/sh '/mnt/sata1p1/rescued/Old Shell Program' && echo same\n", "\nsame\n",
     "an undeleted program matches the original byte for byte"),
    ("recover carve -F -t elf nvme0 /mnt/sata1p1/carved\n", "\nrecover: 1 file carved into /mnt/sata1p1/carved: 1 elf\n",
     "recover carve finds a deleted program in the free space", 120),
    ("find /mnt/sata1p1/carved -type f | xargs cmp /bin/sh && echo same\n", "\nsame\n",
     "a carved program matches the original"),
    # a whole-disk image with a GPT: recover finds the FAT partition in it
    ("clone -y sata1 /sata1.img > /dev/null; recover list /sata1.img | head -n 1\n",
     "\nrecover: using partition 1 of /sata1.img\n", "recover reads a disk image and finds its FAT partition", 120),
    ("rm /sata1.img\n", None, None),
]

# Abnormal inputs (DO-178C robustness tests, cert/requirements/hlr.toml): each
# must be reported and leave the system working.
ROBUSTNESS = [
    ("cat /no/such/file\n", "cat: /no/such/file: No such file or directory", "a missing file is reported"),
    ("cd /no/such/dir\n", "cd: /no/such/dir: No such file or directory", "cd to a missing directory is reported"),
    ("pkg -y install no-such-package\n", "no package called no-such-package in any repository",
     "pkg reports an unknown package"),
    ("pkg -y install /mnt/nvme0/damaged.pkg\n", "damaged.pkg: corrupt compressed data",
     "pkg refuses a damaged package file"),
    ("pkg list\n", "hexdump", "the package database is intact after the refusals"),
    # The built-in apps in /apps (HLR-APPS): every way of changing or removing
    # them is refused, and they are still there afterwards.
    ("ls /apps && test -f /apps/terminal && test ! -f /bin/files && echo only in /apps\n", "\nonly in /apps\n",
     "the built-in apps are in /apps"),
    ("rm /apps/files\n", "rm: /apps/files: Operation not permitted", "a built-in app can't be removed"),
    ("rm -rf /apps 2> /dev/null; mv /apps /gone\n", "mv: /apps: Operation not permitted", None),
    ("rmdir /apps; test -f /apps/terminal && echo still there\n", "rmdir: /apps: Operation not permitted\nstill there\n",
     "the built-in apps folder can't be removed or renamed"),
    ("mv /apps/files /files\n", "mv: /apps/files: Operation not permitted", None),
    ("echo broken > /apps/files\n", "sh: /apps/files: Operation not permitted",
     "a built-in app can't be moved or overwritten"),
    ("touch /apps/extra\n", "touch: /apps/extra: Operation not permitted", None),
    ("mkdir /apps/more\n", "Operation not permitted", "nothing can be added to the built-in apps folder"),
    ("protecttest\n", "protecttest: all passed", "every call that would change a built-in app is refused"),
    ("pkg remove files\n", "files is a built-in app (/apps/files): it is part of exs and can't be removed",
     "pkg says that a built-in app can't be removed"),
    ("ls -l /apps/files\n", "\n-r-xr-xr-x", None),
]

# Java (make test passes --java when the host has javac 21): the java package
# from the boot disk's repository, then the programs in java/tests, compiled
# into java-tests/tests.jar on the boot disk, each compared with what the JDK
# printed for it (java/tests/*.out). exs runs them interpreted under QEMU's
# emulation, hence the long waits.
JT = ESP + "/java-tests"


def java_program(name, label, args="", stdin=None, timeout=300):
    feed = f" < {JT}/{name}.in" if stdin else ""
    return (f"java -cp {JT}/tests.jar {name}{args}{feed} 2>&1 | cmp - {JT}/{name}.out && echo same as JDK: {name}\n",
            f"\nsame as JDK: {name}\n", label, timeout)


# the Java test programs written for a release newer than 21 (the boot disk has
# them only when the host's javac can compile for that release)
JAVA_NEWER = {"Java25": 25}


JAVA = [
    ("pkg -y install java\n", "(1/1) installing java 25.0...", "pkg installs Java"),
    ("java -version\n", 'java version "25"', "java -version"),
    (f"java -cp {JT}/tests.jar Hello there\n", "Hello, there! (3)", "a Java 21 program runs on exs", 120),
    java_program("Hello", "Java: records, var and streams print what the JDK prints"),
    java_program("Lang", "Java: sealed types, pattern switches, text blocks and numbers"),
    java_program("Collect", "Java: collections, lambdas and streams"),
    java_program("Text", "Java: Formatter, regular expressions, Scanner and big numbers"),
    java_program("Objects2", "Java: classes, exceptions and garbage collection"),
    java_program("Io", "Java: standard input, files and an uncaught exception", stdin=True),
    java_program("Java8", "Java 8 class files: inner classes, enum and string switches, lambdas"),
    java_program("Java11", "Java 11 class files: private interface methods, nest mates, var"),
    java_program("Java17", "Java 17 class files: records, sealed types, switch expressions"),
    java_program("Java25", "Java 25: a compact source file, IO, gatherers, statements before super()",
                 stdin=True),
    ("java NoSuchClass\n", "Error: Could not find or load main class NoSuchClass",
     "java reports a missing main class", 60),
]

# Python: the python package from the boot disk's repository, then the
# programs in python/tests (python-tests on the boot disk), each compared with
# what CPython printed for them (python/tests/*.out).
PT = "/mnt/sata0p1/python-tests"


def python_program(name, label, stdin=False, timeout=300):
    # run from PT: the shell takes command lines of up to 160 characters
    feed = f" < {name}.in" if stdin else ""
    return (f"cd {PT}; python {name}.py{feed} 2>&1 | cmp - {name}.out && echo same as CPython: {name}; cd /\n",
            f"\nsame as CPython: {name}\n", label, timeout)


PYTHON = [
    ("pkg -y install python\n", "(1/1) installing python 3.12...", "pkg installs Python"),
    ("python --version\n", "Python 3.12.0", "python --version"),
    ("python -c 'import sys; print(sum(range(101)), 2 ** 100, sys.platform)'\n",
     "5050 1267650600228229401496703205376 exs", "python -c runs a one-line program", 60),
    ("echo 'print(6 * 7)' | python\n", "\n42\n", "python runs a program from standard input", 60),
    python_program("basics", "Python: numbers, strings, lists, dicts, sets and comprehensions print what CPython prints"),
    python_program("functions", "Python: closures, generators, decorators, keyword arguments"),
    python_program("classes", "Python: classes, inheritance, properties, dunder methods, built-in subclasses"),
    python_program("exceptions", "Python: exceptions, finally, context managers and an uncaught traceback"),
    python_program("library", "Python: collections, itertools, functools, json, random, dataclasses, enum"),
    python_program("regex", "Python: the re module"),
    # files.py makes, renames and deletes files in a folder next to it: on the NVMe
    # disk, since deleting in a folder of the boot disk (QEMU's fat:rw) hangs
    ("mkdir /mnt/nvme0/pyt; cd /mnt/sata0p1/python-tests; cp files.py files.in files.out /mnt/nvme0/pyt; cd /\n",
     "\n", None, 30),
    ("cd /mnt/nvme0/pyt; python files.py < files.in 2>&1 | cmp - files.out && echo same as CPython: files; cd /\n",
     "\nsame as CPython: files\n", "Python: standard input, files, directories and the exit status", 300),
    (f"python --dis {PT}/basics.py | head -n 3\n", "Disassembly of <code <module>, line 1>:",
     "python --dis lists the bytecode", 60),
    ("python /no/such.py\n", "python: can't open file '/no/such.py': [Errno 2] No such file or directory",
     "python reports a missing file", 60),
]

IPC = [
    ("ipctest\n", "ipctest: all passed", "shared memory, local sockets, poll and pseudo-terminals"),
]

THREADS = [
    ("threadtest\n", "threadtest: all passed", "threads, locks, condition variables and thread-local storage"),
]


# Unmodified Linux programs (make test passes --linux with the directory
# tools/linuxbins.py filled): a static busybox from the host and
# tests/linux/*.c built there with -static, run from the boot disk.
LD = ESP + "/linux"
BB = f"{LD}/busybox"
LINUX_SIGNALS = [
    (f"{LD}/signals | tail -n 1\n", "\nsignals: all passed\n",
     "Linux program: signal handlers, masks, SA_RESTART, sigaltstack, timers (18 checks)", 60),
]
LINUX_BUSYBOX = [
    (f"export B={BB}\n", None, None),  # keeps the lines short
    (f"$B sh {LD}/script.sh $B | tail -n 1\n", "\nscript: all passed\n",
     "Linux busybox sh runs a script: functions, loops, traps, background jobs", 60),
    ("$B id\n", "uid=0(root) gid=0(root)", "Linux busybox id reads /etc/passwd and /etc/group"),
    ("$B ps\n", "/bin/init", "Linux busybox ps reads /proc"),
    ("$B free | $B grep -c Mem:\n", "\n1\n", "Linux busybox free reads /proc/meminfo"),
    ("$B grep proc /proc/mounts\n", "proc /proc proc rw", "/proc/mounts lists the mounted filesystems"),
    ("$B readlink /proc/self/exe\n", f"\n{BB}\n", "/proc/self/exe names the running program"),
    ("$B date +%Y\n", "\n20", "Linux busybox date reads the clock"),
    ("$B awk 'BEGIN { printf \"%d\\n\", 6 * 7 }'\n", "\n42\n", "Linux busybox awk"),
    ("$B md5sum /etc/passwd\n", "6364768eaa4b516d0f90bc1c84f85433  /etc/passwd", "Linux busybox md5sum"),
    ("$B touch /mnt/nvme0/stamp && $B ls /mnt/nvme0/stamp\n", "\n/mnt/nvme0/stamp\n",
     "Linux busybox touch creates a file (utimensat)"),
    ("$B tar cf - /etc 2>/dev/null | $B gzip > /etc.tgz\n", None, None),
    ("$B gzip -dc /etc.tgz | $B tar tf - | $B grep passwd\n", "\netc/passwd\n", "Linux busybox tar and gzip"),
    ("$B timeout 1 $B sleep 5; echo status $?\n", "\nstatus 143\n", "Linux busybox timeout kills a slow program"),
    ("strace $B true\n", "] 231(0", "strace logs a program's system calls"),
]

# Dynamically linked programs in linux/root (tools/linuxbins.py): /lib64 and
# /lib become links to the root's, as on a Linux system, so that the kernel
# finds each program's interpreter (glibc's ld.so) and ld.so its libraries.
LR = f"{LD}/root"
LINUX_LINKS = [
    (f"export R={LR}\n", None, None),
    ("ln -s $R/lib64 /lib64; ln -s $R/lib /lib\n", None, None),
    ("ls -l /\n", f"lib64 -> {LR}/lib64", "ln -s makes a symbolic link and ls -l shows where it points"),
    ("ls /lib64/../bin\n", "\ncxx", "a path continues through a symbolic link, and .. goes up from where it points"),
    ("ln -s /loopb /loopa; ln -s /loopa /loopb; cat /loopa\n", "Too many levels of symbolic links",
     "a loop of symbolic links is refused (ELOOP)"),
    ("rm /loopa /loopb; ls /loopa\n", "No such file", "rm removes a link, not what it points to"),
]
LINUX_DYNAMIC = [
    ("$R/bin/dyn | tail -n 1\n", "\ndyn: all passed\n",
     "Linux dynamic C program: ld.so, auxv, dlopen, TLS and threads (13 checks)", 60),
    ("$R/bin/cxx | tail -n 1\n", "\ncxx: all passed\n",
     "Linux dynamic C++ program: libstdc++, exceptions, RTTI, std::thread (8 checks)", 60),
    ("$R/bin/ls -l $R/lib64\n", "ld-linux-x86-64.so.2", "the Linux system's own ls (coreutils) lists a directory", 60),
    ("$R/bin/bash -c 'for i in 1 2 3; do s=$((s+i*i)); done; echo sum=$s'\n", "\nsum=14\n",
     "the Linux system's own bash runs a loop", 60),
    ("printf '#!%s -e\\necho script got $1\\n' $R/bin/bash > /s.sh\n", None, None),
    ("/s.sh hi\n", "\nscript got hi\n", "a #! script runs under its interpreter", 60),
]

# Windows and Linux programs through the compat package (make test passes
# --windows with the directory tools/winbins.py filled): exwin runs Windows
# .exe files built on the host, the kernel hands .exe files to it, and
# exlinux runs a Linux program from its own Linux root.
WD = ESP + "/windows"
COMPAT = [
    ("pkg -y install compat\n", "installing compat 1.0", None),
    ("pkg owner /usr/bin/exwin\n", "belongs to compat", "pkg installs the compat package"),
    (f"exwin {WD}/hello.exe x; echo status $?\n",
     "relocated pointers, 20 + 22 = 42, cmdline \"" + WD + "/hello.exe x\"\nHello, exs! (from greet.dll)\n"
     "GetProcAddress: twice(21) = 42\nstatus 42\n",
     "exwin runs a Windows program: imports, relocations, a DLL beside it, LoadLibrary, exit code"),
    (f"{WD}/hello.exe; echo status $?\n", "hello from Windows\n", "a Windows program starts by its name, as a Linux one does"),
    ("exwin /bin/sh\n", "not a Windows program", "exwin refuses a file that is not a Windows program"),
    ("exlinux --info /bin/sh\n", "static Linux x86-64 program", "exlinux tells what kind of program a file is"),
    (f"exlinux --info {WD}/hello.exe\n", "Windows program (runs under exwin)", None),
]
COMPAT_CRT = [
    (f"cd /mnt/nvme0; exwin {WD}/crt.exe one 'two words' | tail -n 1; cd /\n", "\ncrt: all passed\n",
     "a MinGW-built Windows program: C runtime, files, threads, TLS, time, UTF-16 (20 checks)", 60),
    (f"exwin --imports {WD}/crt.exe | tail -n 1\n", " imports present", "exwin lists what a program imports"),
]
COMPAT_LINUX = [
    (f"exlinux -r {LR} dyn | tail -n 1\n", "\ndyn: all passed\n",
     "exlinux runs a dynamically linked Linux program from its Linux root", 60),
    (f"exlinux --set-root {LR}; exlinux bash -c 'echo root $EXLINUX_ROOT'\n", f"\nroot {LR}\n",
     "exlinux remembers the Linux root and finds programs in it", 60),
]


def compat(m, out, passed, windows_dir, linux_dir):
    """Windows programs on exwin, Linux programs on exlinux."""
    m.run(COMPAT, passed)
    have = set(os.listdir(windows_dir)) if windows_dir and os.path.isdir(windows_dir) else set()
    if "crt.exe" in have:
        m.run(COMPAT_CRT, passed)
    else:
        print("note: no MinGW-w64 on the host; the Windows C runtime checks skipped")
    if linux_dir and os.path.isdir(os.path.join(linux_dir, "root")):
        m.run(COMPAT_LINUX, passed)
    else:
        print("note: no Linux root on the boot disk; exlinux's dynamic program checks skipped")


def desktop(m, out, passed):
    """Starts the desktop with the widget gallery, types and clicks in it,
    manages its window, starts the other apps from the launcher, then leaves
    with Ctrl+Alt+Backspace."""
    m.run([("mkdir -p /usr/share/desktop/apps.d; echo 'Hello Package|echo apps.d-entry-works|Other|Added by a package'"
            " > /usr/share/desktop/apps.d/hello\n", None, None),
           # a package trying to stand in for a built-in app: its own program and launcher entry called Clock
           ("mkdir -p /usr/bin; cp /bin/echo /usr/bin/clock; echo 'Clock|echo not-the-clock|Other|An impostor'"
            " > /usr/share/desktop/apps.d/clock\n", None, None)], passed)
    m.qmp.type("exsd gallery\n")
    m.pos = wait_for(m.log, "gallery: window shown", m.pos)
    passed.append("the desktop starts and an app opens a window")
    m.qmp.type("exs\n")  # the name box has the focus
    m.pos = wait_for(m.log, "gallery: Hello, exs!", m.pos)
    passed.append("typing reaches the focused text box")
    if "tablet on port" in read_log(m.log):
        m.qmp.type("2")
        m.click(760, 182)  # the Say hello button
        m.pos = wait_for(m.log, "gallery: Hello, exs2!", m.pos)
        passed.append("a mouse click presses a button")
    window_management(m, out, passed)
    launcher_and_apps(m, out, passed)
    time.sleep(1)
    m.screenshot(out, "desktop")
    m.qmp.cmd("send-key", keys=[{"type": "qcode", "data": k} for k in ("ctrl", "alt", "backspace")])
    m.pos = wait_for(m.log, "$ ", m.pos)
    m.run([("echo back in the console\n", "\nback in the console\n", "Ctrl+Alt+Backspace leaves the desktop"),
           ("wc -c /picture.ppm\n", "806415", "Paint saves the picture as a PPM file"),
           ("date +%H:%M%Z\n", "UTC+01:00", "the time zone chosen in Settings applies to the local time"),
           ("rm /usr/etc/timezone; date +%Z\n", "\nUTC\n", None)], passed)


# The gallery's window is 560x440; the screen 1280x800 has a 42-pixel taskbar and
# window frames add a 32-pixel title bar and a 1-pixel border.
GALLERY_FREE = "gallery: size 560x440"
GALLERY_LEFT = "gallery: size 638x724"


def window_management(m, out, passed):
    """Tiles the gallery with Super+arrows, snaps it by dragging (with the
    tablet), then switches back to it with Alt+Tab from a new terminal."""
    m.keys("meta_l", "left")
    m.pos = wait_for(m.log, GALLERY_LEFT, m.pos)
    m.keys("meta_l", "right")  # back from the left half
    m.pos = wait_for(m.log, GALLERY_FREE, m.pos)
    m.keys("meta_l", "up")
    m.pos = wait_for(m.log, "gallery: size 1278x724", m.pos)
    m.keys("meta_l", "down")
    m.pos = wait_for(m.log, GALLERY_FREE, m.pos)
    passed.append("Super+arrow keys tile and maximize the focused window")
    if "tablet on port" in read_log(m.log):
        m.drag(420, 95, 0, 400)  # by the title bar to the left edge of the screen
        m.pos = wait_for(m.log, GALLERY_LEFT, m.pos)
        m.drag(300, 17, 640, 300)  # and away again
        m.pos = wait_for(m.log, GALLERY_FREE, m.pos)
        passed.append("dragging a window to a screen edge snaps it and dragging it away restores it")
    m.keys("ctrl", "alt", "t")  # a terminal opens and takes the focus
    time.sleep(4)
    m.screenshot(out, "desktop-two-windows")
    m.keys("alt", "tab")
    time.sleep(0.5)
    m.keys("meta_l", "left")  # tiles whichever window has the focus
    m.pos = wait_for(m.log, GALLERY_LEFT, m.pos)
    passed.append("Alt+Tab switches to another window")
    m.keys("meta_l", "right")
    m.pos = wait_for(m.log, GALLERY_FREE, m.pos)


MONTHS = ["January", "February", "March", "April", "May", "June", "July", "August", "September", "October",
          "November", "December"]


def launcher_and_apps(m, out, passed):
    """Starts apps from the launcher (Super alone opens it) by typing their
    name, with the arrow keys, with a click and as a typed command, then uses
    each new app a little."""
    def launcher(typed):
        m.keys("meta_l")
        time.sleep(0.7)
        m.qmp.type(typed)

    tablet = "tablet on port" in read_log(m.log)
    launcher("clock\n")
    m.pos = wait_for(m.log, "exsd: starting clock", m.pos)
    m.pos = wait_for(m.log, "clock: ready", m.pos)
    passed.append("the launcher finds an app by typing and starts it with Enter")
    if "\nnot-the-clock" in read_log(m.log):
        raise AssertionError("the launcher started a package's Clock instead of the built-in one")
    passed.append("a package can't stand in for a built-in app")
    time.sleep(0.5)
    m.keys("ctrl", "tab")  # the stopwatch
    time.sleep(0.3)
    m.keys("spc")
    m.pos = wait_for(m.log, "clock: stopwatch started", m.pos)
    time.sleep(0.5)
    m.keys("spc")
    m.pos = wait_for(m.log, "clock: stopwatch stopped", m.pos)
    passed.append("the Clock's stopwatch starts and stops with Space")

    launcher("c{down}\n")  # Clock, Calendar, ... : the second one
    m.pos = wait_for(m.log, "calendar: ready", m.pos)
    passed.append("the arrow keys move the launcher's highlight")
    time.sleep(0.5)
    now = time.gmtime()
    m.keys("pgdn")
    m.pos = wait_for(m.log, f"calendar: {MONTHS[now.tm_mon % 12]} {now.tm_year + (now.tm_mon == 12)}", m.pos)
    passed.append("the Calendar goes to the next month with Page Down")

    launcher("mines\n")
    m.pos = wait_for(m.log, "mines: ready", m.pos)
    time.sleep(0.5)
    m.keys("spc")
    m.pos = wait_for(m.log, " cells open", m.pos)
    passed.append("Mines opens cells from the keyboard")

    launcher("paint\n")
    m.pos = wait_for(m.log, "paint: ready", m.pos)
    time.sleep(0.5)
    if tablet:
        m.keys("meta_l", "up")  # maximized: the 640x420 picture is around the middle of the screen
        time.sleep(1)
        m.drag(500, 380, 780, 480)
        m.pos = wait_for(m.log, "paint: drew with the Brush", m.pos)
        passed.append("Paint draws with the mouse")
    m.keys("ctrl", "s")
    time.sleep(1)
    m.qmp.type("\n")  # the name it offers
    m.pos = wait_for(m.log, "paint: saved /picture.ppm", m.pos)
    m.screenshot(out, "paint")

    launcher("software\n")
    m.pos = wait_for(m.log, "software: loaded", m.pos)
    time.sleep(0.5)
    m.qmp.type("fortune\n")  # Enter in the search picks the first match...
    time.sleep(0.5)
    m.qmp.type("\n")  # ...and Enter on it installs it
    m.pos = wait_for(m.log, "software: install fortune done", m.pos, timeout=60)
    m.pos = wait_for(m.log, "software: loaded", m.pos)
    passed.append("Software installs a package")
    time.sleep(0.5)
    m.screenshot(out, "software")

    launcher("files /apps\n")  # as a command, to open the folder of built-in apps
    m.pos = wait_for(m.log, "files: ready", m.pos)
    time.sleep(0.5)
    m.keys("down")  # the first file
    time.sleep(0.3)
    m.keys("delete")
    time.sleep(0.7)
    m.qmp.type("\n")  # "Delete" in the question
    m.pos = wait_for(m.log, "files: Can't delete: this is part of exs and can't be changed or removed.", m.pos)
    passed.append("Files says that a built-in app can't be deleted")
    time.sleep(0.5)
    m.qmp.type("\n")  # OK
    time.sleep(0.5)
    m.keys("alt", "f4")
    time.sleep(0.5)

    launcher("echo launcher-run-ok | rev\n")  # no app called that: the Run row
    m.pos = wait_for(m.log, "ko-nur-rehcnual", m.pos)
    passed.append("the launcher runs a typed command")
    settings(m, out, passed, launcher)
    picture_wallpaper(m, out, passed, launcher)
    launcher("hello pack\n")
    m.pos = wait_for(m.log, "\napps.d-entry-works", m.pos)
    passed.append("the launcher lists apps that packages add")
    if tablet:
        launcher("gallery")
        time.sleep(0.5)
        m.click(150, 112)  # the first row: the launcher is as tall as the screen allows
        m.pos = wait_for(m.log, "gallery: window shown", m.pos)
        passed.append("a click on a launcher row starts its app")
    m.keys("meta_l")
    time.sleep(1)
    m.screenshot(out, "launcher")
    m.keys("esc")
    time.sleep(0.5)


def settings(m, out, passed, launcher):
    """Changes the wallpaper and the time zone in Settings from the keyboard.
    The wallpaper goes back to Aurora so later screenshots look the same; the
    time zone is checked with date once the desktop is closed."""
    launcher("settings\n")
    m.pos = wait_for(m.log, "settings: ready", m.pos)
    time.sleep(0.5)
    m.keys("right")  # the wallpaper picker has the keyboard: Aurora -> Sunset
    m.pos = wait_for(m.log, "settings: wallpaper sunset", m.pos)
    m.pos = wait_for(m.log, "exsd: settings: wallpaper sunset", m.pos)
    passed.append("Settings changes the wallpaper and the desktop redraws with it")
    time.sleep(1)
    m.screenshot(out, "settings")
    m.keys("left")
    m.pos = wait_for(m.log, "exsd: settings: wallpaper aurora", m.pos)
    for _ in range(3):  # Windows, Keyboard & Mouse, Date & Time
        m.keys("ctrl", "tab")
    m.pos = wait_for(m.log, "settings: page datetime", m.pos)
    time.sleep(0.3)
    m.keys("right")  # UTC -> UTC+01:00
    m.pos = wait_for(m.log, "settings: timezone UTC+01:00", m.pos)
    time.sleep(0.3)
    m.keys("alt", "f4")
    time.sleep(0.5)


def picture_wallpaper(m, out, passed, launcher):
    """The picture Paint saved (/picture.ppm, 640x420) as the wallpaper: set
    with the wallpaper command, refused or left out when it can't be read,
    and its fit changed in Settings. Back to Aurora at the end."""
    launcher("wallpaper /picture.ppm fit\n")
    m.pos = wait_for(m.log, "exsd: wallpaper: /picture.ppm (640x420, fit)", m.pos)
    passed.append("the wallpaper command sets a picture and the desktop shows it")
    time.sleep(1)
    m.screenshot(out, "wallpaper-picture")
    launcher("echo not a picture > /bad.png; wallpaper /bad.png\n")
    m.pos = wait_for(m.log, "wallpaper: /bad.png: not a BMP, PNG or PPM picture", m.pos)
    launcher("echo wallpaper_picture = /gone.png >> /usr/etc/desktop/settings\n")  # the launcher's 63 characters
    time.sleep(1)
    launcher("wallpaper picture\n")
    m.pos = wait_for(m.log, "exsd: wallpaper: /gone.png: the file can't be opened", m.pos)
    passed.append("a picture that can't be read leaves the default wallpaper")
    launcher("wallpaper /picture.ppm\n")
    m.pos = wait_for(m.log, "exsd: wallpaper: /picture.ppm (640x420, fit)", m.pos)
    launcher("settings\n")
    m.pos = wait_for(m.log, "settings: ready", m.pos)
    time.sleep(0.5)
    m.keys("tab")  # the picker -> the picture's file name
    time.sleep(0.3)
    m.keys("ctrl", "a")
    m.qmp.type("/nope.png\n")
    m.pos = wait_for(m.log, "settings: Can't use /nope.png: the file can't be opened.", m.pos)
    for _ in range(4):  # Use picture, Fill, Fit, Stretch
        m.keys("tab")
        time.sleep(0.2)
    m.keys("spc")
    m.pos = wait_for(m.log, "settings: wallpaper_fit stretch", m.pos)
    m.pos = wait_for(m.log, "exsd: wallpaper: /picture.ppm (640x420, stretch)", m.pos)
    passed.append("Settings shows the picture wallpaper and changes its fit")
    time.sleep(1)
    m.screenshot(out, "settings-picture")
    m.keys("alt", "f4")
    time.sleep(0.5)
    launcher("wallpaper aurora\n")
    m.pos = wait_for(m.log, "exsd: settings: wallpaper aurora", m.pos)
    time.sleep(0.5)


KOTLIN = [
    ("khello\n", "sum 385", "a Kotlin/Native program runs"),
    ("ktest one two\n", "ktest: all passed", "the Kotlin runtime: exceptions, garbage collection, workers"),
]


def kotlin_desktop(m, out, passed):
    """Runs the Kotlin calculator on the desktop and types a sum into it."""
    m.qmp.type("exsd calculator\n")
    m.pos = wait_for(m.log, "calculator: ready", m.pos)
    time.sleep(1)
    m.qmp.type("12+30=")
    m.pos = wait_for(m.log, "calculator: 42", m.pos)
    m.qmp.type("7*6-2=")
    m.pos = wait_for(m.log, "calculator: 40", m.pos)
    passed.append("a Kotlin desktop app (exs.ui) takes keyboard input")
    m.qmp.type("1234")
    time.sleep(1)
    m.screenshot(out, "kotlin")
    m.qmp.cmd("send-key", keys=[{"type": "qcode", "data": k} for k in ("ctrl", "alt", "backspace")])
    m.pos = wait_for(m.log, "$ ", m.pos)

class RepoServer:
    """tools/pkgserver.py on a free port, serving a fresh directory that
    starts with hello 2.0 (exs reaches the host as 10.0.2.2)."""

    TOKEN = "test-token"

    def __init__(self, out, bins):
        self.bins = bins
        self.dir = os.path.join(out, "netrepo")
        os.makedirs(self.dir, exist_ok=True)
        for f in os.listdir(self.dir):
            os.remove(os.path.join(self.dir, f))
        self.build("hello", "2.0", self.dir)
        self.server = pkgserver.make_server(self.dir, "127.0.0.1", 0, self.TOKEN)
        self.port = self.server.server_address[1]
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def build(self, name, version, out):
        mkrepo.build(os.path.join("packages", name), self.bins, out, version)
        return os.path.join(out, f"{name}-{version}.pkg")

    def publish(self, name, version):
        """Uploads a package the way `curl -T` would."""
        tmp = tempfile.mkdtemp()
        with open(self.build(name, version, tmp), "rb") as f:
            data = f.read()
        req = urllib.request.Request(f"http://127.0.0.1:{self.port}/", data=data, method="PUT",
                                     headers={"Authorization": f"Bearer {self.TOKEN}"})
        with urllib.request.urlopen(req) as r:
            assert r.status == 201, r.read()

    def stop(self):
        self.server.shutdown()


def interrupt(m, out, passed):
    """Ctrl+C ends the foreground program (in its own process group), not the shell."""
    m.current = "Ctrl+C interrupts the running program, not the shell"
    m.qmp.type("sleep 30\n")
    m.pos = wait_for(m.log, "sleep 30\n", m.pos)
    time.sleep(1)  # until sleep is running and owns the terminal
    m.qmp.cmd("send-key", keys=[{"type": "qcode", "data": "ctrl"}, {"type": "qcode", "data": "c"}])
    m.pos = wait_for(m.log, "^C\n", m.pos, timeout=10)
    m.pos = wait_for(m.log, "$ ", m.pos, timeout=10)
    m.run([("echo status $?\n", "\nstatus 130\n", "Ctrl+C interrupts the running program, not the shell")], passed)


def nano(m, out, passed):
    """nano, the full-screen editor, on the text console: its keys arrive as the
    control characters and escape sequences the console makes of them."""
    f = "/mnt/nvme0/nano.txt"
    m.run([(f"rm {f}\n", None, None)], passed)  # left over from an earlier run (the disk is kept)

    def step(label, expect, *actions, timeout=10):
        m.current = label
        for a in actions:
            if isinstance(a, tuple):
                m.keys(*a)
            else:
                m.qmp.type(a)
            time.sleep(0.2)
        m.pos = wait_for(m.log, expect, m.pos, timeout)
        if label:
            passed.append(label)

    step("nano opens a new file", "[ New File ]", f"nano {f}\n")
    step(None, "second line", "hello from nano\nsecond line")
    step(None, "File Name to Write: " + f, ("ctrl", "o"))
    step("nano writes the file with ^O", "[ Wrote 2 lines ]", "\n")
    step(None, "$ ", ("ctrl", "x"))
    m.run([(f"cat {f}\n", "\nhello from nano\nsecond line\n", "a file written by nano holds the typed text")], passed)

    step("nano reads an existing file", "[ Read 2 lines ]", f"nano {f}\n")
    step(None, "Search: ", ("ctrl", "w"))
    step(None, "line 2/3", "second\n", ("ctrl", "c"))
    step("nano finds text with ^W", "col 1/12")
    step(None, "second line", ("ctrl", "k"), "{up}", ("ctrl", "u"))  # ^K cuts the line, ^U pastes it above
    step(None, "Search (to replace) [second]: ", ("ctrl", "backslash"))
    step(None, "Replace with: ", "hello\n")
    step(None, "Replace this instance?", "goodbye\n")
    step("nano replaces text with ^\\", "[ Replaced 1 occurrence ]", "a")
    step(None, "Enter line number, column number: ", ("ctrl", "shift", "minus"))
    step("nano goes to a line with ^_", "line 3/3", "3\n", ("ctrl", "c"))
    step(None, "[ Wrote 2 lines ]", ("ctrl", "s"))
    step(None, "$ ", ("ctrl", "x"))
    m.run([(f"cat {f}\n", "\nsecond line\ngoodbye from nano\n", "nano cuts and pastes lines with ^K and ^U")],
          passed)

    step(None, "[ Read 2 lines ]", f"nano {f}\n")
    step(None, "zzz", "zzz")
    step("nano undoes typing with M-U", "[ Undid an action ]", ("alt", "u"))
    # undone back to the saved text: ^X leaves without asking
    step(None, "$ ", ("ctrl", "x"))
    m.run([(f"cat {f}\n", "\nsecond line\ngoodbye from nano\n", None)], passed)
    step(None, "[ Read 2 lines ]", f"nano {f}\n")
    step(None, "Save modified buffer?", "lost", ("ctrl", "x"))
    step("nano asks before leaving unsaved changes", "$ ", "n")
    m.run([(f"cat {f}\n", "\nsecond line\ngoodbye from nano\n", None),
           (f"rm {f}\n", None, None)], passed)


def ide(m, out, passed):
    """The IDE on the desktop: it opens a project with a file in the editor,
    Run (F5) saves the edited script and runs it, Build (Ctrl+B) runs build.sh,
    F8 goes to the file:line an error in the output names, Ctrl+/ comments a
    line out, and find and replace changes text. The files are checked from
    the shell afterwards."""
    d = "/idetest"
    m.run([(f"rm -r {d}; mkdir -p {d}/src\n", None, None),
           (f"printf 'echo hello from the ide > {d}/ran.txt\\n' > {d}/hello.sh\n", None, None),
           (f"printf 'echo building\\necho src/main.c:3: error: a made-up error\\ncat nothere.c\\n' > {d}/build.sh\n",
            None, None),
           (f"printf '#include <stdio.h>\\n\\nint main(void) {{\\n    return 0;\\n}}\\n' > {d}/src/main.c\n",
            None, None)], passed)

    def step(label, expect, *actions, timeout=15):
        m.current = label or expect
        for a in actions:
            if isinstance(a, tuple):
                m.keys(*a)
            else:
                m.qmp.type(a)
            time.sleep(0.3)
        m.pos = wait_for(m.log, expect, m.pos, timeout)
        if label:
            passed.append(label)

    step(None, f"ide: opened {d}/hello.sh", f"exsd 'ide {d}/hello.sh'\n", timeout=60)
    step("the IDE opens a project with a file in the editor", f"ide: ready {d}")
    time.sleep(1)
    step(None, "ide: run started: sh 'hello.sh'", ("ctrl", "end"), f"\necho second line >> {d}/ran.txt", ("f5",))
    step("Run (F5) saves the file and runs the script", "ide: run finished 0")
    step(None, "ide: build started: sh build.sh", ("ctrl", "b"))
    step("Build (Ctrl+B) runs the project's build.sh and tells how it ended", "ide: build finished 1")
    step(None, f"ide: opened {d}/src/main.c", ("f8",))
    step("F8 opens the file and line that an error in the output names", "ide: goto main.c:3")
    step("Ctrl+/ comments out a line", f"ide: saved {d}/src/main.c", ("ctrl", "slash"), ("ctrl", "s"))
    step(None, "ide: replaced 1", ("ctrl", "h"), "0;", ("tab",), ("tab",), ("tab",), "1;", ("ret",))
    step("the IDE finds and replaces text", f"ide: saved {d}/src/main.c", ("esc",), ("ctrl", "s"))
    time.sleep(1)
    m.screenshot(out, "ide")
    m.qmp.cmd("send-key", keys=[{"type": "qcode", "data": k} for k in ("ctrl", "alt", "backspace")])
    m.pos = wait_for(m.log, "$ ", m.pos)
    m.run([(f"cat {d}/ran.txt\n", "\nhello from the ide\nsecond line\n", "a script run from the IDE holds the typed line"),
           (f"cat {d}/src/main.c\n", "\n// int main(void) {\n    return 1;\n", None),
           (f"rm -r {d}\n", None, None)], passed)

    # an assembly file on its own: Run assembles it with as -x and runs the program
    a = "/asmtest"
    m.run([(f"rm -r {a}; mkdir -p {a}; cp {ASM_DIR}/hello.s {a}/\n", None, None)], passed)
    step(None, f"ide: opened {a}/hello.s", f"exsd 'ide {a}/hello.s'\n", timeout=60)
    step(None, f"ide: ready {a}")
    time.sleep(1)
    step(None, "ide: run started: as -x 'hello.s' -o 'hello' && './hello'", ("f5",))
    step("Run (F5) in the IDE assembles an assembly file and runs it", "ide: run finished 0")
    time.sleep(1)
    m.screenshot(out, "ide-asm")
    m.qmp.cmd("send-key", keys=[{"type": "qcode", "data": k} for k in ("ctrl", "alt", "backspace")])
    m.pos = wait_for(m.log, "$ ", m.pos)
    m.run([(f"{a}/hello\n", "\nHello from x86-64 assembly on exs!\n", None), (f"rm -r {a}\n", None, None)], passed)


def linux(m, out, passed, linux_dir):
    """The unmodified Linux programs tools/linuxbins.py could provide."""
    have = set(os.listdir(linux_dir)) if linux_dir and os.path.isdir(linux_dir) else set()
    if "signals" in have:
        m.run(LINUX_SIGNALS, passed)
    else:
        print("note: no static test programs (host cc -static); Linux signal checks skipped")
    if "busybox" in have:
        m.run(LINUX_BUSYBOX, passed)
    else:
        print("note: no static busybox on the host; Linux busybox checks skipped")
    if "root" in have:
        m.run(LINUX_LINKS + LINUX_DYNAMIC, passed)
    else:
        print("note: no dynamically linked glibc programs on the host; dynamic linking checks skipped")


def network(m, out, passed, bins):
    """Installs and upgrades packages from tools/pkgserver.py over the network."""
    srv = RepoServer(out, bins)
    url = f"http://10.0.2.2:{srv.port}"
    try:
        m.run([
            ("cat /dev/net\n", "address: 10.0.2.15/24", "DHCP gives the network card an address"),
            ("cat /etc/resolv.conf\n", "nameserver 10.0.2.3", "DHCP's DNS server goes to /etc/resolv.conf"),
            (f"echo {url} > /etc/pkg/repos\n", None, None),
            ("pkg update\n", f"{url}  1 packages", "pkg update fetches the INDEX from the server"),
            ("pkg -y upgrade\n", "upgrading hello 2.0... done", "pkg upgrades a package from the server"),
            ("pkg info hello\n", "Version:      2.0", None),
        ], passed)
        srv.publish("calc", "9.0")
        passed.append("a package is published to the server over HTTP")
        m.run([
            ("pkg search calc\n", "calc 1.0", "queries use the cached INDEX until pkg update"),
            ("pkg update; pkg -y upgrade\n", "upgrading calc 9.0... done",
             "pkg installs a newly published 77 KiB package"),
            ("calc 6*7\n", "\n42\n", "the program from the server runs"),
            (f"echo 10.0.2.2 pkghost >> /etc/hosts; echo http://pkghost:{srv.port}/ > /etc/pkg/repos\n", None, None),
            ("pkg update\n", f"http://pkghost:{srv.port}  2 packages", "repository host names resolve through /etc/hosts"),
            ("echo http://10.0.2.2:1 >> /etc/pkg/repos; pkg update\n", "Connection refused",
             "an unreachable server is reported"),
        ], passed)
    finally:
        srv.stop()


class ToolServers:
    """What the network commands talk to on the host (exs reaches it as
    10.0.2.2): an HTTP server with a small file, a 300 KiB one and a
    redirect, and a DNS server that knows one name."""

    DNS_NAME, DNS_ADDR = "test.exs.lan", "10.1.2.3"

    def __init__(self, out):
        import hashlib
        import http.server
        import socketserver
        self.dir = os.path.join(out, "nettools-www")
        os.makedirs(self.dir, exist_ok=True)
        with open(os.path.join(self.dir, "hello.txt"), "w") as f:
            f.write("hello from the host\n")
        big = bytes((i * 7 + (i >> 9)) & 0xFF for i in range(300 * 1024))
        with open(os.path.join(self.dir, "big.bin"), "wb") as f:
            f.write(big)
        self.big_sha = hashlib.sha256(big).hexdigest()
        root = self.dir

        class Handler(http.server.SimpleHTTPRequestHandler):
            def __init__(self, *a, **kw):
                super().__init__(*a, directory=root, **kw)

            def do_GET(self):
                if self.path == "/old":
                    self.send_response(302)
                    self.send_header("Location", "/hello.txt")
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    return
                super().do_GET()

            def log_message(self, *a):
                pass

        self.http = socketserver.ThreadingTCPServer(("127.0.0.1", 0), Handler)
        self.http.daemon_threads = True
        self.http_port = self.http.server_address[1]
        threading.Thread(target=self.http.serve_forever, daemon=True).start()

        self.dns = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.dns.bind(("127.0.0.1", 0))
        self.dns_port = self.dns.getsockname()[1]
        threading.Thread(target=self.serve_dns, daemon=True).start()

    def serve_dns(self):
        while True:
            try:
                q, addr = self.dns.recvfrom(512)
            except OSError:
                return
            if len(q) < 17:
                continue
            labels, i = [], 12
            while i < len(q) and q[i]:
                labels.append(q[i + 1:i + 1 + q[i]].decode(errors="replace"))
                i += 1 + q[i]
            qend = i + 5
            name = ".".join(labels).lower()
            qtype = q[i + 1] << 8 | q[i + 2]
            known = name == self.DNS_NAME and qtype == 1
            flags = 0x8180 if known else 0x8183  # NXDOMAIN otherwise
            head = q[:2] + flags.to_bytes(2, "big") + b"\x00\x01" + (b"\x00\x01" if known else b"\x00\x00") + b"\x00\x00\x00\x00"
            ans = b""
            if known:
                ans = b"\xc0\x0c\x00\x01\x00\x01\x00\x00\x00\x3c\x00\x04" + bytes(int(x) for x in self.DNS_ADDR.split("."))
            self.dns.sendto(head + q[12:qend] + ans, addr)

    def stop(self):
        self.http.shutdown()
        self.dns.close()


def network_tools(m, out, passed):
    """ifconfig, ping, nc (listening TCP sockets, over loopback and from the
    host), netstat, wget and nslookup."""
    srv = ToolServers(out)
    web = f"http://10.0.2.2:{srv.http_port}"
    try:
        m.run([
            ("sleep 3\n", None, None),  # DHCP, when this group runs alone right after the boot
            ("ifconfig\n", "inet 10.0.2.15/24  gateway 10.0.2.2  dns 10.0.2.3  (dhcp)", "ifconfig shows the address"),
            ("ifconfig lo\n", "lo:     inet 127.0.0.1/8", "ifconfig shows the loopback interface"),
            ("ping -c 2 10.0.2.2\n", "2 packets transmitted, 2 received", "ping gets replies from the gateway"),
            ("ping -c 1 127.0.0.1\n", "1 packets transmitted, 1 received", "ping gets replies over loopback"),
            ("ping -c 1 -W 1 10.0.2.99\n", "1 packets transmitted, 0 received", "ping reports a host that does not answer"),
            ('nc -l 7001 | sh -c "sleep 1; echo hello-lo | nc 127.0.0.1 7001; cat"\n', "\nhello-lo\n",
             "a TCP connection over loopback reaches a listening socket"),
            ('nc -l 7002 | sh -c "sleep 1; netstat -tl; echo x | nc 127.0.0.1 7002 > /dev/null"\n',
             ":7002  ", None),
        ], passed)
        log = read_log(m.log)[m.pos - 400:m.pos]
        assert "LISTEN" in log, "netstat -tl does not list the listening socket"
        passed.append("netstat lists a listening socket")
        m.run([
            ("nc 127.0.0.1 7999\n", "Connection refused", "connecting to a port nobody listens on is refused"),
            (f"wget {web}/hello.txt\n", "'hello.txt' saved [20 bytes", "wget downloads a file"),
            ("cat hello.txt\n", "\nhello from the host\n", None),
            (f"wget -O r.txt {web}/old\n", "[following]", "wget follows a redirect"),
            ("cat r.txt\n", "\nhello from the host\n", None),
            (f"wget -q {web}/big.bin; sha256sum big.bin\n", srv.big_sha, "wget downloads 300 KiB intact"),
            ("rm hello.txt big.bin r.txt\n", None, None),
            (f"wget {web}/missing\n", "server returned error 404", "wget reports an HTTP error"),
            (f"nslookup -port={srv.dns_port} {srv.DNS_NAME} 10.0.2.2\n", f"Name:    {srv.DNS_NAME}\nAddress: {srv.DNS_ADDR}",
             "nslookup asks a DNS server for an address"),
            (f"nslookup -port={srv.dns_port} nothing.exs.lan 10.0.2.2\n", "server can't find nothing.exs.lan: NXDOMAIN",
             "nslookup reports a name that does not exist"),
        ], passed)
        # a connection from the host to a socket listening in exs
        fwd = m.qmp.cmd("human-monitor-command", **{"command-line": "hostfwd_add tcp:127.0.0.1:0-:7003"})
        port = None
        hp = re.search(r"(\d+)", fwd or "")
        if not hp:  # older QEMU says nothing: pick a port ourselves
            with socket.socket() as probe:
                probe.bind(("127.0.0.1", 0))
                port = probe.getsockname()[1]
            m.qmp.cmd("human-monitor-command", **{"command-line": f"hostfwd_remove tcp:127.0.0.1:0-:7003"})
            m.qmp.cmd("human-monitor-command", **{"command-line": f"hostfwd_add tcp:127.0.0.1:{port}-:7003"})
        else:
            port = int(hp.group(1))
        m.current = "a program in exs accepts a connection from another machine"
        m.qmp.type("nc -l 7003\n")
        m.pos = wait_for(m.log, "nc -l 7003\n", m.pos)
        got = b""
        for _ in range(50):
            try:
                with socket.create_connection(("127.0.0.1", port), timeout=5) as c:
                    c.sendall(b"hello-from-host\n")
                    c.shutdown(socket.SHUT_WR)
                    c.settimeout(5)
                    try:
                        got = c.recv(100)
                    except OSError:
                        pass
                break
            except OSError:
                time.sleep(0.2)
        m.pos = wait_for(m.log, "hello-from-host", m.pos)
        m.pos = wait_for(m.log, "$ ", m.pos)
        passed.append("a program in exs accepts a connection from another machine")
        m.run([
            ("ifconfig 10.0.2.20/24\n", "inet 10.0.2.20/24  gateway 10.0.2.2  dns 10.0.2.3  (static)",
             "ifconfig sets a static address"),
            ("ping -c 1 10.0.2.2\n", "1 received", "the static address reaches the gateway"),
            ("ifconfig dhcp; sleep 4; ifconfig\n", "inet 10.0.2.15/24  gateway 10.0.2.2  dns 10.0.2.3  (dhcp)",
             "ifconfig dhcp asks DHCP for the address again"),
        ], passed)
    finally:
        srv.stop()


# a machine without a network card (make test-nics): loopback still works
NO_NIC = [
    ("cat /dev/net\n", "no network card\nloopback: lo 127.0.0.1/8", "without a network card /dev/net says so"),
    ("ping -c 1 127.0.0.1\n", "1 packets transmitted, 1 received", "loopback works without a network card"),
    ('nc -l 7001 | sh -c "sleep 1; echo hello-lo | nc 127.0.0.1 7001; cat"\n', "\nhello-lo\n",
     "TCP over loopback works without a network card"),
    ("ping -c 1 -W 1 10.0.2.2\n", "Network is unreachable", "other addresses are unreachable without a card"),
]


def nic(m, out, passed, driver):
    """The basics on the card QEMU was given (make test-nics): the driver
    that takes it, DHCP, ping and a 300 KiB download."""
    srv = ToolServers(out)
    web = f"http://10.0.2.2:{srv.http_port}"
    try:
        m.run([
            ("sleep 3\n", None, None),
            ("cat /dev/net\n", f"interface: eth0 ({driver}", None),
            ("cat /dev/net\n", "address: 10.0.2.15/24", None),
            ("ping -c 2 10.0.2.2\n", "2 packets transmitted, 2 received", None),
            (f"wget -q {web}/big.bin; sha256sum big.bin; rm big.bin\n", srv.big_sha, None),
        ], passed)
    finally:
        srv.stop()


def publishing(m, out, passed, bins):
    """Makes a package from a folder with pkg create and publishes it with pkg
    publish, then builds and uploads the next version with Package Maker on
    the desktop, and installs both from the server."""
    srv = RepoServer(out, bins)
    url = f"http://10.0.2.2:{srv.port}"
    try:
        m.run([
            ("mkdir -p /greet/files/bin; cp /bin/echo /greet/files/bin/greet\n", None, None),
            ("printf 'name: greet\\nversion: 1.0\\ndescription: Says what it is told\\n' > /greet/PKGINFO\n", None, None),
            ("pkg create /greet /greet.pkg\n", "created /greet.pkg: greet 1.0, 1 file",
             "pkg create makes a package from a folder"),
            ("pkg -y install /greet.pkg; greet made by pkg create\n", "\nmade by pkg create\n",
             "a package from pkg create installs and runs"),
            ("pkg -y remove greet\n", "removing greet 1.0... done", None),
            ("echo wrong > /etc/pkg/token\n", None, None),
            (f"pkg publish /greet.pkg {url}\n", "wrong or missing token", "the server refuses a wrong token"),
            (f"echo test-token > /etc/pkg/token; echo {url} > /etc/pkg/repos\n", None, None),
            ("pkg publish /greet.pkg\n", "published greet 1.0", "pkg publish uploads a package to the server"),
            ("pkg publish /greet.pkg\n", "greet-1.0.pkg is already published",
             "the server refuses to replace a published version"),
            ("pkg update; pkg -y install greet\n", "installing greet 1.0... done",
             "a published package installs from the server"),
            ("printf 'name: greet\\nversion: 2.0\\ndescription: Says what it is told\\n' > /greet/PKGINFO\n", None, None),
        ], passed)
        assert os.path.exists(os.path.join(srv.dir, "greet-1.0.pkg"))
        m.qmp.type("exsd 'pkgmaker /greet'\n")
        m.pos = wait_for(m.log, "pkgmaker: ready", m.pos)
        time.sleep(1)
        m.qmp.cmd("send-key", keys=[{"type": "qcode", "data": k} for k in ("ctrl", "u")])
        m.pos = wait_for(m.log, "pkgmaker: Published greet 2.0", m.pos)
        passed.append("Package Maker builds and uploads a package")
        time.sleep(1)
        m.screenshot(out, "pkgmaker")
        m.qmp.cmd("send-key", keys=[{"type": "qcode", "data": k} for k in ("ctrl", "alt", "backspace")])
        m.pos = wait_for(m.log, "$ ", m.pos)
        m.run([
            ("pkg update; pkg -y upgrade\n", "upgrading greet 2.0... done", None),
            ("ls /usr/packages\n", "greet-2.0.pkg", "Package Maker saves the package it builds"),
            ("pkg info greet; greet from package maker\n", "\nfrom package maker\n",
             "a package from Package Maker installs and runs"),
        ], passed)
    finally:
        srv.stop()


def config_static(m, out, passed, bins):
    """A build with the settings of `make test-config`: another host name, a
    static address, a host name for the package server and two repositories."""
    srv = RepoServer(out, bins)
    try:
        m.run([
            ("hostname\n", "\nexs-test\n", "the host name comes from the build configuration"),
            ("cat /dev/net\n", "config: static\naddress: 10.0.2.15/24\ngateway: 10.0.2.2",
             "a static address from the build configuration"),
            ("cat /etc/resolv.conf\n", "nameserver 10.0.2.3", "the configured DNS server goes to /etc/resolv.conf"),
            ("cat /etc/pkg/repos\n", "\nhttp://pkghost:8080\n/mnt/nvme0/repo\n",
             "/etc/pkg/repos lists the configured repositories in order"),
            ("cat /etc/hosts\n", "\n10.0.2.2 pkghost\n", "configured host names are in /etc/hosts"),
            (f"echo http://pkghost:{srv.port} > /etc/pkg/repos; pkg update\n", f"http://pkghost:{srv.port}  1 packages",
             "pkg reaches a server by name over the static address"),
        ], passed)
    finally:
        srv.stop()


AFTER_REBOOT = [
    ("cat /usr/etc/desktop/settings\n", "wallpaper = aurora", "the settings are kept across a reboot"),
    ("pkg list\n", "hexdump", "installed packages are still there after a reboot"),
    ("calc 6*7\n", "\n42\n", "installed programs still run after a reboot"),
    ("cat /mnt/sata3p1/notes.txt\n", "a file on a GPT partition", "a disk made by clone has its partition mounted after a reboot"),
]

# What safe mode has to leave out: installed programs, and settings of the
# user's own that differ from the defaults. SAFE_INSTALL is for a blank data
# disk (--only safe); after the whole test the packages are already there.
# (not "... done": this is the first command of its boot, and the kernel's line
# about the DHCP address can land in the middle of that)
SAFE_INSTALL = [("pkg -y install calc hexdump\n", "installing hexdump 1.0...", None),
                ("pkg list\n", "hexdump", None)]
SAFE_PREPARE = [
    ("mkdir -p /usr/etc/desktop; echo wallpaper = sunset > /usr/etc/desktop/settings\n", None, None),
    ("calc 6*7\n", "\n42\n", None),
]


# Turning off and restarting (kernel/arch/power.c, user/bin/shutdown.c). QEMU
# runs with -no-reboot, so a restart ends it as well as turning off does; the
# kernel's line says which way it went.
POWER = [
    ("echo power checks\n", None, None),  # the DHCP line can land in the first command of a boot
    ("cat /proc/power\n", "\ns5: yes\n", "the kernel finds the ACPI sleep state S5 to turn the computer off"),
    ("cat /proc/power\n", "\nreset_register: io 0xcf9 = 0x0f\n", "the kernel finds the ACPI reset register to restart"),
    ("shutdown -k now\n", "(warning only: nothing is scheduled)", "shutdown -k only prints the warning"),
    ("shutdown +5 back soon\n", "\nShutdown scheduled for ", "shutdown schedules turning off for later"),
    ("shutdown -c\n", "\nShutdown cancelled.\n", "shutdown -c cancels a scheduled shutdown"),
    ("shutdown -c\n", "\nshutdown: no shutdown is scheduled\n", "shutdown -c says when nothing is scheduled"),
    ("shutdown -r 25:00\n", "\nshutdown: bad time 25:00", "shutdown refuses a bad time"),
    ("sync && echo synced\n", "\nsynced\n", "sync writes out the disks' caches"),
]


def wait_exit(m, timeout=60):
    """Waits for QEMU to end by itself, as it does when exs turns the machine
    off or (with -no-reboot) restarts it."""
    try:
        m.proc.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        raise AssertionError(f"{m.current}: QEMU is still running; serial log tail:\n{read_log(m.log)[-2000:]}")


def power(args, passed):
    """Two boots: one to the shell that checks shutdown and then restarts with
    reboot, one to the desktop that turns off with Shut down in the launcher."""
    m = RUN["machine"] = Machine(args.qemu, args.out, "serial-power", args.coverage,
                                 tuple(k for k in args.boot_hold.split(",") if k))
    try:
        m.run(POWER, passed)
        m.current = "reboot restarts the computer"
        m.qmp.type("reboot\n")
        m.pos = wait_for(m.log, "power: restarting (ACPI reset register)", m.pos)
        wait_exit(m)
        assert "\nreboot: restarting the system" in read_log(m.log), "reboot did not say what it does"
        passed.append("reboot restarts the computer")
    finally:
        m.stop()
    m = RUN["machine"] = Machine(args.qemu, args.out, "serial-power-desktop", args.coverage, boot_hold=(),
                                 ready=DESKTOP_READY)
    try:
        tablet = "tablet on port" in read_log(m.log)
        m.current = "Shut down in the launcher turns the computer off" if tablet else "poweroff run from the launcher"
        m.pos = wait_for(m.log, "welcome: ready", m.pos, timeout=90)  # opens over the terminal at boot
        time.sleep(2)
        m.keys("meta_l")
        time.sleep(1)
        if tablet:
            # the launcher's footer, 6 pixels above the 42-pixel taskbar of the 800-pixel
            # screen: Restart, Shut down and Log out at its right end (desktop/exsd/menu.c)
            m.point(253, 728)
            time.sleep(0.5)
            m.screenshot(args.out, "launcher-power")
            m.click(253, 728)
        else:  # no pointer to click with (make test-only): its Run row
            m.qmp.type("poweroff\n")
        m.pos = wait_for(m.log, "exsd: starting poweroff", m.pos)
        m.pos = wait_for(m.log, "power: turning off (ACPI S5)", m.pos)
        wait_exit(m)
        assert "could not turn the computer off" not in read_log(m.log), "ACPI S5 did not turn QEMU off"
        if tablet:
            passed.append("Shut down in the launcher turns the computer off")
        else:
            passed.append("poweroff run from the launcher")
    finally:
        m.stop()


def in_desktop_terminal(m, command, expect, timeout=90):
    """Types a command into the terminal the desktop opens with, until what
    it writes to /dev/console shows in the serial log (the terminal takes a
    moment to open, and nothing says when it is ready for typing)."""
    deadline = time.time() + timeout
    while True:
        m.qmp.type("\n" + command + "\n")
        try:
            m.pos = wait_for(m.log, expect, m.pos, timeout=5)
            return
        except AssertionError:
            if time.time() > deadline:
                raise


def welcome(m, out, passed):
    """The Welcome app the desktop opens over its terminal at boot: its
    "open at startup" switch (Shift+Tab from Close, which has the keyboard)
    is turned off and on again, so later boots still see it, and the tile
    before it (About this PC) opens Settings. Then both are closed, leaving
    the terminal for what follows."""
    m.current = "the Welcome app opens over the desktop at boot"
    m.pos = wait_for(m.log, "exsd: starting welcome", m.pos, timeout=90)
    m.pos = wait_for(m.log, "welcome: ready", m.pos)
    passed.append("the Welcome app opens over the desktop at boot")
    time.sleep(1.5)
    m.screenshot(out, "welcome")
    m.current = "Welcome's switch saves whether it opens at startup"
    m.keys("shift", "tab")
    time.sleep(0.3)
    m.keys("spc")
    m.pos = wait_for(m.log, "welcome: show at startup off", m.pos)
    m.pos = wait_for(m.log, "exsd: settings:", m.pos)
    m.keys("spc")
    m.pos = wait_for(m.log, "welcome: show at startup on", m.pos)
    passed.append("Welcome's switch saves whether it opens at startup")
    m.current = "a Welcome tile opens its app"
    m.keys("shift", "tab")
    time.sleep(0.3)
    m.keys("ret")
    m.pos = wait_for(m.log, "welcome: open about", m.pos)
    m.pos = wait_for(m.log, "settings: ready", m.pos)
    passed.append("a Welcome tile opens its app")
    time.sleep(1)
    m.keys("alt", "f4")  # Settings
    time.sleep(0.7)
    m.keys("esc")  # Welcome, which has the keyboard again
    time.sleep(0.7)


def autostart(m, out, passed):
    """A boot with no key held: the desktop is there with a
    terminal, without anything typed at a shell. Then the desktop is killed,
    as if it had crashed: the shell on the text console takes over."""
    log = read_log(m.log)
    assert "exs:/$ " not in log, "a shell started on the text console before the desktop"
    welcome(m, out, passed)
    in_desktop_terminal(m, "echo typed on the desktop > /dev/console", "\ntyped on the desktop\n")
    passed.append("the desktop starts at boot with a terminal")
    time.sleep(1)
    m.screenshot(out, "autostart")
    m.current = "when the desktop stops unexpectedly, the shell starts on the text console"
    m.qmp.type("ps > /dev/console\n")
    m.pos = wait_for(m.log, " ps\n", m.pos)
    pid = re.search(r"^\s*(\d+)\s.*\sexsd$", read_log(m.log), re.M)
    assert pid, "ps does not list exsd"
    m.qmp.type(f"kill -9 {pid.group(1)}\n")
    m.pos = wait_for(m.log, "[init: the desktop stopped unexpectedly", m.pos)
    m.pos = wait_for(m.log, "exs:/$ ", m.pos)
    m.run([("echo on the text console\n", "\non the text console\n",
            "when the desktop stops unexpectedly, the shell starts on the text console")], passed)


def safe_mode(m, out, passed):
    """A boot with Shift held while the loader runs, on a data disk that has
    packages and settings (SAFE_PREPARE): the desktop starts with its
    defaults; after leaving it, none of them are used at the shell either,
    and the disk is at /mnt/usr to be repaired."""
    passed.append("holding Shift at boot starts safe mode")
    in_desktop_terminal(m, "echo $PATH $EXS_SAFE > /dev/console", "\n/apps:/bin 1\n")
    assert "exsd: starting welcome" not in read_log(m.log), "Welcome opened in safe mode"
    passed.append("the desktop starts with its default settings in safe mode")
    time.sleep(1)
    m.screenshot(out, "safe-mode")
    m.current = "Ctrl+Alt+Backspace leaves the desktop for the shell on the text console"
    m.keys("ctrl", "alt", "backspace")
    m.pos = wait_for(m.log, "[init: the desktop was closed", m.pos)
    m.pos = wait_for(m.log, "Safe mode. Installed packages", m.pos)
    m.pos = wait_for(m.log, "exs:/$ ", m.pos)
    passed.append("Ctrl+Alt+Backspace leaves the desktop for the shell on the text console")
    m.run([
        ("cat /dev/cmdline\n", "\nsafe dev\n", "the kernel command line is in /dev/cmdline"),
        ("echo $PATH $EXS_SAFE\n", "\n/bin 1\n", None),
        ("calc 6*7\n", "command not found", "installed programs are left out in safe mode"),
        ("test ! -d /usr && ls /mnt/usr/bin\n", "calc", "safe mode puts the data disk at /mnt/usr instead of /usr"),
        ("cat /dev/net\n", "\noff in safe mode\n", "the network is off in safe mode"),
        ("export PKG_ROOT=/mnt/usr; pkg list\n", "hexdump", None),
        ("pkg -y remove hexdump\n", "removing hexdump 1.0... done", None),
        ("test -f /mnt/usr/bin/hexdump || echo removed from the disk\n", "\nremoved from the disk\n",
         "pkg removes a package from the data disk in safe mode"),
        ("unset PKG_ROOT\n", None, None),
    ], passed)


# What the serial log shows when the desktop has started by itself, and in safe mode
DESKTOP_READY = "exsd: starting terminal"
SAFE_DESKTOP_READY = "exsd: safe mode, wallpaper aurora"

# A build with SAFE=1 TEXT=1 booted without a key (make test-safe): both words
# are in \cmdline on the boot disk.
SAFE_CMDLINE = [
    ("cat /dev/cmdline\n", "\nsafe text dev\n", "safe in the command line file starts safe mode"),
    ("echo $PATH $EXS_SAFE\n", "\n/bin 1\n", "text in the command line file starts on the text console"),
    ("test -d /mnt/usr && test ! -d /usr && cat /dev/net\n", "\noff in safe mode\n", None),
]


# QEMU booted without the "dev" word, as a real PC boots (make test-native):
# the developer tools are left out of /bin and /apps, and so of the launcher.
NATIVE = [
    ("cat /dev/cmdline\n", "\ntext\n", "QEMU without DEV passes nothing more on the command line"),
    ("test ! -e /bin/crash && test ! -e /bin/memtest && test ! -e /bin/strace && test ! -e /bin/ipctest"
     " && echo none in bin\n", "\nnone in bin\n", "booted without dev, the developer programs are not in /bin"),
    ("test ! -e /apps/gallery && test -f /apps/pkgmaker && echo no gallery\n", "\nno gallery\n",
     "booted without dev, the Widget Gallery is not in /apps or the launcher"),
    ("ls /bin\n", "uname\n", None),
]

# what main() is doing, for the results file when a check fails
RUN = {"args": None, "machine": None, "passed": []}


def usb_input(m, out, passed):
    """make test-usb: a USB mouse and keyboard behind a hub, mice plugged in and
    out while exs runs, and the PS/2 mouse, as listed in /proc/input. Typing
    goes over the keyboard behind the hub. (qemu-xhci puts QEMU's USB port n
    on the controller's port n + 4, after its four USB 3 ports.)"""
    hub = re.search(r"usb: hub with \d+ ports on port (\d+)\n", read_log(m.log))
    assert hub, "no USB hub found"
    passed.append("a USB hub is found")
    hub = hub.group(1)
    start = m.pos
    m.run([("cat /proc/input\n", f"usb mouse on port {hub}.1: 0 reports", None)], passed)
    typed = re.search(rf"usb keyboard on port {hub}\.2: (\d+) reports", read_log(m.log)[start:])
    assert typed and int(typed.group(1)) > 0, "typing did not go over the USB keyboard behind the hub"
    passed.append("a USB keyboard behind a hub works")
    assert "ps2 mouse" in read_log(m.log)[start:], "no PS/2 mouse listed"
    passed.append("a PS/2 mouse is found")
    for _ in range(5):
        m.qmp.cmd("input-send-event", events=[{"type": "rel", "data": {"axis": "x", "value": 10}},
                                               {"type": "rel", "data": {"axis": "y", "value": 5}}])
        time.sleep(0.1)
    start = m.pos
    m.run([("cat /proc/input\n", f"usb mouse on port {hub}.1: ", None)], passed)
    moved = re.search(rf"usb mouse on port {hub}\.1: (\d+) reports", read_log(m.log)[start:])
    assert moved and int(moved.group(1)) > 0, "the mouse behind the hub sent no reports"
    passed.append("a USB mouse behind a hub reports movement")

    m.qmp.cmd("device_add", driver="usb-mouse", bus="xhci.0", port="2", id="hotmouse")
    m.pos = wait_for(m.log, "usb: mouse on port ", m.pos)
    root = read_log(m.log)[m.pos:].split("\n", 1)[0]
    m.run([("cat /proc/input\n", f"usb mouse on port {root}: ", None)], passed)
    m.qmp.cmd("device_del", id="hotmouse")
    m.pos = wait_for(m.log, f"device on port {root} disconnected", m.pos)
    passed.append("a USB mouse plugged into a root port while exs runs works")
    m.qmp.cmd("device_add", driver="usb-mouse", bus="xhci.0", port="1.3", id="hubmouse")
    m.pos = wait_for(m.log, f"usb: mouse on port {hub}.3\n", m.pos)
    m.qmp.cmd("device_del", id="hubmouse")
    m.pos = wait_for(m.log, f"device on port {hub}.3 disconnected", m.pos)
    m.qmp.type("\n")
    m.pos = wait_for(m.log, "$ ", m.pos)
    passed.append("a USB mouse plugged into a hub while exs runs works")
    start = m.pos
    m.run([("cat /proc/input\n", f"usb mouse on port {hub}.1", None)], passed)
    listing = read_log(m.log)[start:m.pos]
    assert f"port {root}:" not in listing and f"port {hub}.3" not in listing, "an unplugged mouse is still listed"
    passed.append("unplugged USB devices leave /proc/input")


def i2c_hid(m, out, passed):
    """make test-usb: I2C HID touchpads in an extra SSDT (tests/acpi/touchpad.asl).
    QEMU has no I2C controller, so exs finds them in ACPI and says, in dmesg and
    /proc/input, that it cannot reach them."""
    m.run([("dmesg\n", "acpi: I2C HID device TPD0 (SYNA2393) at 0x2c on I2C1, 400 kHz, HID descriptor register 32",
            "the kernel log names an I2C touchpad found in ACPI"),
           ("dmesg\n", "acpi: I2C HID device TPL1 (ELAN0501) at 0x15 on I2C0, 400 kHz, HID descriptor register -1", None),
           ("cat /proc/input\n", "SYNA2393 (ACPI TPD0) at 0x2c: not found on any I2C controller\n",
            "/proc/input says why an I2C touchpad does not work")], passed)


def write_results(failed=None):
    args = RUN["args"]
    if not args or not args.results:
        return
    m = RUN["machine"]
    checks = [{"name": p, "result": "pass"} for p in RUN["passed"]]
    if failed is not None:
        checks.append({"name": m.current if m else "boots to the shell prompt", "result": "fail",
                       "detail": failed})
    with open(args.results, "w") as f:
        json.dump({"suite": "system", "qemu": args.qemu, "only": args.only,
                   "result": "fail" if failed is not None else "pass", "checks": checks}, f, indent=1)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--qemu", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--only", help="run just these check groups (comma separated), one boot "
                    "(safe: a boot to prepare the data disk, then one in safe mode; "
                    "autostart: a boot to the desktop; bios: the boots of make test-bios; "
                    "iso_bios_cd, iso_uefi_cd, iso_uefi_usb: the boots of make test-iso)")
    ap.add_argument("--kotlin", action="store_true", help="also run the Kotlin samples (make kotlin)")
    ap.add_argument("--java", action="store_true",
                    help="the repository has the java package; run the Java checks (java-tests on the boot disk)")
    ap.add_argument("--java-release", type=int, default=21,
                    help="the newest release the Java test programs on the boot disk were compiled for")
    ap.add_argument("--bins", default="build/pkgbin", help="built package programs (for the network test)")
    ap.add_argument("--linux", help="directory of unmodified Linux programs on the boot disk (tools/linuxbins.py)")
    ap.add_argument("--windows", help="directory of Windows test programs on the boot disk (tools/winbins.py)")
    ap.add_argument("--results", help="write each check's outcome to this JSON file")
    ap.add_argument("--coverage", action="store_true", help="collect coverage counters (COVERAGE=1 builds)")
    ap.add_argument("--boot-hold", default="ctrl", help="keys to hold while the loader runs on the boots to the "
                    "shell, comma separated (default ctrl, the text console; empty when the command line "
                    "file says text)")
    args = ap.parse_args()
    RUN["args"] = args
    os.makedirs(args.out, exist_ok=True)
    if args.java:
        PACKAGES[0] = ("pkg repos\n", "(17 packages)", PACKAGES[0][2])
    if os.environ.get("EXS_PACKAGES"):  # the Makefile's count (ARM has no compat package)
        PACKAGES[0] = ("pkg repos\n", f"({os.environ['EXS_PACKAGES']} packages)", PACKAGES[0][2])
        JAVA[:] = [c for c in JAVA if not any(c[0].startswith(f"java -cp {JT}/tests.jar {n} ")
                                               and r > args.java_release for n, r in JAVA_NEWER.items())]
    passed = RUN["passed"]
    boot_hold = tuple(k for k in args.boot_hold.split(",") if k)
    if args.only == "safe":
        m = RUN["machine"] = Machine(args.qemu, args.out, "serial", args.coverage, boot_hold)
        try:
            m.run(SAFE_INSTALL + SAFE_PREPARE, passed)
        finally:
            m.stop()
        m = RUN["machine"] = Machine(args.qemu, args.out, "serial-safe", args.coverage, boot_hold=("shift",),
                                     ready=SAFE_DESKTOP_READY)
        try:
            safe_mode(m, args.out, passed)
        finally:
            m.stop()
        for p in passed:
            print(f"PASS  {p}")
        write_results()
        return passed
    if args.only == "bios":
        # make test-bios: exs started from the ISO as a USB stick by the BIOS loader
        # (boot/bios): a boot to the shell with Ctrl held, one to the desktop
        # with no key held, and one in safe mode with Shift held
        m = RUN["machine"] = Machine(args.qemu, args.out, "serial", args.coverage, boot_hold)
        try:
            assert "exs-boot: BIOS loader" in read_log(m.log), "exs was not started by the BIOS loader"
            passed.append("the BIOS loader boots exs from the ISO on a USB stick")
            passed.append("boots to the shell prompt")
            m.run(BASICS + SAFE_INSTALL + SAFE_PREPARE, passed)
        finally:
            m.stop()
        m = RUN["machine"] = Machine(args.qemu, args.out, "serial-autostart", args.coverage, boot_hold=(),
                                     ready=DESKTOP_READY)
        try:
            autostart(m, args.out, passed)
        finally:
            m.stop()
        m = RUN["machine"] = Machine(args.qemu, args.out, "serial-safe", args.coverage, boot_hold=("shift",),
                                     ready=SAFE_DESKTOP_READY)
        try:
            safe_mode(m, args.out, passed)
        finally:
            m.stop()
        for p in passed:
            print(f"PASS  {p}")
        print(f"all {len(passed)} checks passed")
        write_results()
        return passed
    if args.only in ("iso_bios_cd", "iso_uefi_cd", "iso_uefi_usb"):
        # make test-iso: the ISO's boots other than make test-bios's (a USB
        # stick on a BIOS), each to the shell prompt
        m = RUN["machine"] = Machine(args.qemu, args.out, "serial", args.coverage, boot_hold)
        try:
            log = read_log(m.log)
            if args.only == "iso_bios_cd":
                assert "exs-boot: booted from a CD" in log, "exs was not started from the CD by the BIOS loader"
                passed.append("the BIOS loader boots exs from the ISO on a CD")
            else:
                assert "exs-boot: BIOS loader" not in log, "the BIOS loader started exs on UEFI"
                passed.append("the UEFI loader boots exs from the ISO on a CD" if args.only == "iso_uefi_cd"
                              else "the UEFI loader boots exs from the ISO on a USB stick")
            passed.append("boots to the shell prompt")
            checks = [("echo hello from exs\n", "hello from exs\n", "echo runs as a separate program")]
            if args.only == "iso_uefi_usb":
                checks.append(("pkg search hexdump\n", "hexdump", "pkg finds the package repository on the ISO's ESP"))
            m.run(checks, passed)
        finally:
            m.stop()
        for p in passed:
            print(f"PASS  {p}")
        print(f"all {len(passed)} checks passed")
        write_results()
        return passed
    if args.only == "power":
        power(args, passed)
        for p in passed:
            print(f"PASS  {p}")
        write_results()
        return passed
    if args.only == "autostart":
        m = RUN["machine"] = Machine(args.qemu, args.out, "serial-autostart", args.coverage, boot_hold=(),
                                     ready=DESKTOP_READY)
        try:
            autostart(m, args.out, passed)
        finally:
            m.stop()
        for p in passed:
            print(f"PASS  {p}")
        write_results()
        return passed
    if args.only:
        m = RUN["machine"] = Machine(args.qemu, args.out, "serial", args.coverage, boot_hold)
        try:
            for g in args.only.split(","):
                if g == "desktop":
                    desktop(m, args.out, passed)
                elif g == "kotlin_desktop":
                    kotlin_desktop(m, args.out, passed)
                elif g == "network":
                    network(m, args.out, passed, args.bins)
                elif g == "network_tools":
                    network_tools(m, args.out, passed)
                elif g == "nic_virtio":
                    nic(m, args.out, passed, "virtio-net")
                    passed.append("a virtio-net card gets an address, answers ping and downloads intact")
                elif g == "nic_rtl8139":
                    nic(m, args.out, passed, "rtl8139")
                    passed.append("an RTL8139 card gets an address, answers ping and downloads intact")
                elif g == "publishing":
                    publishing(m, args.out, passed, args.bins)
                elif g == "config_static":
                    config_static(m, args.out, passed, args.bins)
                elif g == "interrupt":
                    interrupt(m, args.out, passed)
                elif g == "nano":
                    nano(m, args.out, passed)
                elif g == "ide":
                    ide(m, args.out, passed)
                elif g == "linux":
                    linux(m, args.out, passed, args.linux)
                elif g == "compat":
                    compat(m, args.out, passed, args.windows, args.linux)
                elif g == "usb":
                    usb_input(m, args.out, passed)
                elif g == "i2c_hid":
                    i2c_hid(m, args.out, passed)
                else:
                    m.run(globals()[g.upper()], passed)
        finally:
            m.stop()
        for p in passed:
            print(f"PASS  {p}")
        write_results()
        return passed
    m = RUN["machine"] = Machine(args.qemu, args.out, "serial", args.coverage, boot_hold)
    try:
        passed.append("boots to the shell prompt")
        m.run(BASICS + HISTORY + LIBC_AND_SHELL + COMMANDS + LSBLK + DISK_CLONE + CONFIG + IPC + THREADS + PACKAGES + SQL + DISK_RECOVER + STRESS + SABLE + EMAT + ROBUSTNESS, passed)
        interrupt(m, args.out, passed)
        nano(m, args.out, passed)
        m.run(ASSEMBLER, passed)
        if ARCH == "x86_64":
            m.run(CC, passed)
        linux(m, args.out, passed, args.linux)
        compat(m, args.out, passed, args.windows, args.linux)
        network(m, args.out, passed, args.bins)
        network_tools(m, args.out, passed)
        publishing(m, args.out, passed, args.bins)
        ide(m, args.out, passed)
        desktop(m, args.out, passed)
        if args.kotlin:
            m.run(KOTLIN, passed)
            kotlin_desktop(m, args.out, passed)
        if args.java:
            m.run(JAVA, passed)
            m.run(CSHARP, passed)
        m.run(PYTHON, passed)
        m.qmp.type("pkg list -a")  # leave a listing on screen for the screenshot
        m.qmp.type("\n")
        time.sleep(2)
        m.screenshot(args.out)
    finally:
        m.stop()
    m = RUN["machine"] = Machine(args.qemu, args.out, "serial-reboot", args.coverage, boot_hold)
    try:
        m.run(AFTER_REBOOT + SAFE_PREPARE, passed)
    finally:
        m.stop()
    m = RUN["machine"] = Machine(args.qemu, args.out, "serial-autostart", args.coverage, boot_hold=(),
                                 ready=DESKTOP_READY)
    try:
        autostart(m, args.out, passed)
    finally:
        m.stop()
    m = RUN["machine"] = Machine(args.qemu, args.out, "serial-safe", args.coverage, boot_hold=("shift",),
                                 ready=SAFE_DESKTOP_READY)
    try:
        safe_mode(m, args.out, passed)
    finally:
        m.stop()
    power(args, passed)

    for p in passed:
        print(f"PASS  {p}")
    print(f"all {len(passed)} checks passed")
    write_results()
    return passed


if __name__ == "__main__":
    try:
        main()
    except AssertionError as e:
        print(f"FAIL  {e}")
        write_results(str(e)[:4000])
        sys.exit(1)
