#!/usr/bin/env python3
"""Host tests for exs Prolog: builds the interpreter with the host's C
compiler, runs every tests/*.pl (input from the matching .in, if any) and
compares what it prints with the .out file. Also compiles programs.pl with
`prolog -c` and checks the compiled program prints the same.

  python3 packages/prolog/tests/run.py            run the tests
  python3 packages/prolog/tests/run.py --update   rewrite the .out files
  python3 packages/prolog/tests/run.py --swi      compare with SWI-Prolog instead (if swipl is installed)
"""
import glob
import os
import subprocess
import sys

here = os.path.dirname(os.path.abspath(__file__))
pkg = os.path.dirname(here)
build = os.path.join(os.environ.get("BUILD", os.path.join(pkg, "..", "..", "build")), "host", "prolog")
update = "--update" in sys.argv
swi = "--swi" in sys.argv


def run(cmd, stdin_path=None):
    with open(stdin_path or os.devnull, "rb") as f:
        p = subprocess.run(cmd, stdin=f, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, cwd=here, timeout=120)
    return p.stdout.decode(errors="replace").replace(here + "/", "")


def main():
    subprocess.check_call([sys.executable, os.path.join(pkg, "mklib.py"), "--check"])
    os.makedirs(os.path.dirname(build), exist_ok=True)
    exe = os.path.join(os.path.dirname(build), "prolog")
    cc = os.environ.get("CC", "cc")
    subprocess.check_call([cc, "-std=gnu11", "-O2", "-g", "-Wall", "-Wno-unused-function", "-o", exe,
                           os.path.join(pkg, "src", "prolog.c"), "-lm"])
    failed = 0
    tests = sorted(glob.glob(os.path.join(here, "*.pl")))
    for t in tests:
        name = os.path.basename(t)[:-3]
        inp = os.path.join(here, name + ".in")
        inp = inp if os.path.exists(inp) else None
        cmd = ["swipl", name + ".pl"] if swi else [exe, "-q", name + ".pl"]
        out = run(cmd, inp)
        exp_path = os.path.join(here, name + ".out")
        if update and not swi:
            with open(exp_path, "w") as f:
                f.write(out)
            continue
        with open(exp_path) as f:
            exp = f.read()
        if out != exp:
            failed += 1
            print(f"FAIL {name}")
            import difflib
            sys.stdout.writelines(difflib.unified_diff(exp.splitlines(True), out.splitlines(True), "expected", "got"))
        else:
            print(f"ok   {name}")
    if not swi and not update:
        # the compiler: a compiled program behaves the same
        prog = os.path.join(os.path.dirname(build), "programs")
        subprocess.check_call([exe, "-c", os.path.join(here, "programs.pl"), "-o", prog])
        out = run([exe, "-x", prog])
        with open(os.path.join(here, "programs.out")) as f:
            if out != f.read():
                failed += 1
                print("FAIL compiled programs.pl")
            else:
                print("ok   compiled programs.pl")
    if failed:
        print(f"{failed} failed")
        sys.exit(1)
    print("all passed")


main()
