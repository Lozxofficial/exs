#!/usr/bin/env python3
"""Runs the R test programs in r/tests on exs's R (Rscript built for the host,
or the exs build, which runs natively on Linux) and compares what they print,
standard error included, with r/tests/<name>.out.

With --update, the .out files are first written by the real R (Rscript on
PATH, R 4.3), run with C collation and UTF-8 characters, as exs's R works.

Usage: r_test.py --r build/host/Rscript [--update] [name...]
"""
import argparse
import difflib
import glob
import os
import subprocess
import sys

TESTS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "r", "tests")


def run(cmd, path):
    env = dict(os.environ, LC_ALL="", LANG="C.UTF-8", LC_COLLATE="C")
    p = subprocess.run(cmd + [os.path.basename(path)], cwd=os.path.dirname(path), stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, env=env, timeout=120)
    return p.stdout.decode("utf-8", "replace")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--r", required=True, help="exs's Rscript")
    ap.add_argument("--update", action="store_true", help="write the .out files with the real Rscript first")
    ap.add_argument("names", nargs="*")
    args = ap.parse_args()
    names = args.names or sorted(os.path.basename(p)[:-2] for p in glob.glob(os.path.join(TESTS, "*.R")))
    failed = []
    for n in names:
        path = os.path.join(TESTS, n + ".R")
        out = os.path.join(TESTS, n + ".out")
        if args.update:
            with open(out, "w") as f:
                f.write(run(["Rscript"], path))
        want = open(out).read()
        got = run([os.path.abspath(args.r)], path)
        if got == want:
            print(f"PASS  {n}")
        else:
            failed.append(n)
            print(f"FAIL  {n}")
            sys.stdout.writelines(difflib.unified_diff(want.splitlines(True), got.splitlines(True), "R", "exs", n=1))
    print(f"{len(names) - len(failed)} of {len(names)} R programs print what R prints")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
