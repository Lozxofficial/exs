#!/usr/bin/env python3
"""Runs the Python test programs in python/tests on exs's Python (built for
the host) and on CPython, and compares what they print, exit status included.

Each python/tests/<name>.py runs as `python <name>.py` in python/tests, with
python/tests/<name>.in on standard input if there is one. CPython's traceback
marker lines (only ^ and ~) are left out, since exs's Python doesn't print
them. With --update, CPython's output is also written to
python/tests/<name>.out, which the boot test compares exs's output against
(no CPython runs there).

Usage: python_test.py --python build/host/python --lib python/lib
                      --out build/python-test [--update] [name...]
"""
import argparse
import glob
import os
import re
import subprocess
import sys

TESTS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "python", "tests")
MARKERS = re.compile(r"^ *[~^]+ *\n", re.M)


def run(cmd, name, env):
    src = os.path.join(TESTS, name + ".in")
    stdin = open(src, "rb") if os.path.exists(src) else subprocess.DEVNULL
    try:
        p = subprocess.run(cmd + [name + ".py"], cwd=TESTS, stdin=stdin, env=env,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
    except subprocess.TimeoutExpired:
        return "(timed out)\n", -1
    out = MARKERS.sub("", p.stdout.decode("utf-8", "replace"))
    # the tests' directory differs between machines: leave it out
    return out.replace(os.path.realpath(TESTS) + "/", ""), p.returncode


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--python", required=True)
    ap.add_argument("--lib", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--cpython", default=sys.executable)
    ap.add_argument("--update", action="store_true")
    ap.add_argument("names", nargs="*")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    names = a.names or sorted(os.path.basename(f)[:-3] for f in glob.glob(os.path.join(TESTS, "*.py")))
    ours = [os.path.abspath(a.python)]
    env = dict(os.environ, PYTHONPATH=os.path.abspath(a.lib), PYTHONHASHSEED="0",
               PYTHONDONTWRITEBYTECODE="1", PYTHONIOENCODING="utf-8")
    cenv = dict(os.environ, PYTHONHASHSEED="0", PYTHONDONTWRITEBYTECODE="1", PYTHONIOENCODING="utf-8")
    for k in ("PYTHONPATH", "PYTHONWARNDEFAULTENCODING", "PYTHONWARNINGS"):
        cenv.pop(k, None)
    failed = []
    for name in names:
        want, wstatus = run([a.cpython], name, cenv)
        got, gstatus = run(ours, name, env)
        if a.update:
            with open(os.path.join(TESTS, name + ".out"), "w") as f:
                f.write(want)
        with open(os.path.join(a.out, name + ".out"), "w") as f:
            f.write(got)
        ok = got == want and gstatus == wstatus
        print("%-12s %s" % (name, "ok" if ok else "FAILED"))
        if not ok:
            failed.append(name)
            if gstatus != wstatus:
                print("  exit status %d, CPython %d" % (gstatus, wstatus))
            wl, gl = want.splitlines(), got.splitlines()
            for i in range(max(len(wl), len(gl))):
                w = wl[i] if i < len(wl) else "(end)"
                g = gl[i] if i < len(gl) else "(end)"
                if w != g:
                    print("  line %d:\n    CPython: %s\n    exs:     %s" % (i + 1, w, g))
                    break
    print("%d of %d passed" % (len(names) - len(failed), len(names)))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
