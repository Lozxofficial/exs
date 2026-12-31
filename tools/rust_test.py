#!/usr/bin/env python3
"""Runs the Rust test programs in rust/tests with exs's rustc (built for the
host) and compares what they do with what the real rustc's build does.

Each rust/tests/<name>.rs is compiled with exs's rustc (an exs executable,
which also runs on Linux) and run with rust/tests/<name>.in on standard input
if there is one. Its standard output must equal <name>.out, its standard error
<name>.err (empty without one), and its exit status the number in <name>.code
(0 without one). The expected files are recorded from the real rustc's build
of the program with --update (rustc on PATH); panic messages are compared
without the thread id that newer rustc prints ("thread 'main' (1234)").

Usage: rust_test.py --rustc build/host/rustc --lib build/pkgbin/rust/root/lib/rust
                    --out build/rust-test [--update] [--only a,b] [name...]
"""
import argparse
import glob
import os
import re
import subprocess
import sys

TESTS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "rust", "tests")


def run(exe, name):
    """stdout, stderr and the exit status of a test program."""
    inp = os.path.join(TESTS, name + ".in")
    with open(inp if os.path.exists(inp) else os.devnull, "rb") as stdin:
        p = subprocess.run([exe], stdin=stdin, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=120)
    return p.stdout.decode("utf-8", "replace"), normalize(p.stderr.decode("utf-8", "replace")), p.returncode


def normalize(err):
    return re.sub(r"thread '([^']*)' \(\d+\) panicked", r"thread '\1' panicked", err)


def expected(name):
    def read(ext, default):
        path = os.path.join(TESTS, name + ext)
        if not os.path.exists(path):
            return default
        with open(path, encoding="utf-8") as f:
            return f.read()
    return read(".out", ""), read(".err", ""), int(read(".code", "0").strip() or 0)


def update(name, out):
    """Records the real rustc's results for one program."""
    exe = os.path.abspath(os.path.join(out, name + ".host"))
    src = os.path.join(TESTS, name + ".rs")
    # the test programs are written for rustc's own location in panic messages
    subprocess.run(["rustc", "-o", exe, os.path.relpath(src, TESTS)], cwd=TESTS, check=True)
    so, se, code = run(exe, name)
    for ext, text in ((".out", so), (".err", se), (".code", "%d\n" % code if code else "")):
        path = os.path.join(TESTS, name + ext)
        if text:
            with open(path, "w", encoding="utf-8") as f:
                f.write(text)
        elif os.path.exists(path):
            os.remove(path)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--rustc", required=True)
    ap.add_argument("--lib", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--update", action="store_true")
    ap.add_argument("--only", default="")
    ap.add_argument("names", nargs="*")
    a = ap.parse_args()
    names = a.names + [n for n in a.only.split(",") if n]
    if not names:
        names = sorted(os.path.basename(p)[:-3] for p in glob.glob(os.path.join(TESTS, "*.rs")))
    os.makedirs(a.out, exist_ok=True)
    env = dict(os.environ, EXS_RUST_LIB=os.path.abspath(a.lib))
    failed = []
    for name in names:
        if a.update:
            update(name, a.out)
        exe = os.path.abspath(os.path.join(a.out, name))
        # compiled from rust/tests so panic locations read "<name>.rs:line:col"
        c = subprocess.run([os.path.abspath(a.rustc), name + ".rs", "-o", exe], cwd=TESTS, env=env,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if c.returncode != 0:
            print("FAIL %s: does not compile\n%s" % (name, c.stdout.decode("utf-8", "replace")))
            failed.append(name)
            continue
        got = run(exe, name)
        want = expected(name)
        if got == want:
            print("ok   %s" % name)
            continue
        failed.append(name)
        print("FAIL %s" % name)
        for label, g, w in (("stdout", got[0], want[0]), ("stderr", got[1], want[1])):
            if g != w:
                gl, wl = g.splitlines(), w.splitlines()
                for i in range(max(len(gl), len(wl))):
                    gi = gl[i] if i < len(gl) else "<end>"
                    wi = wl[i] if i < len(wl) else "<end>"
                    if gi != wi:
                        print("  %s line %d:\n    got:  %s\n    want: %s" % (label, i + 1, gi, wi))
                        break
        if got[2] != want[2]:
            print("  exit status %d, want %d" % (got[2], want[2]))
    print("%d of %d Rust test programs passed" % (len(names) - len(failed), len(names)))
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
