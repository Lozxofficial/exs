#!/usr/bin/env python3
"""Builds the Windows test programs in tests/windows for exwin (the compat
package) and puts them on the boot disk for the boot test
(tools/qemu_test.py --windows):

  hello.exe, greet.dll  clang and lld-link for the MSVC target, without any C
                        runtime: kernel32 and Universal CRT imports, a DLL
                        that has to be relocated, LoadLibrary/GetProcAddress.
                        Always built: exs's own build uses clang and lld-link.
  crt.exe               MinGW-w64's gcc (x86_64-w64-mingw32-gcc) against
                        msvcrt.dll, MinGW's C runtime startup and all: the
                        checks in crt.c. Left out with a note when the host
                        has no MinGW.

Usage: winbins.py --out DIR [--clang clang] [--lld-link lld-link] [--mingw x86_64-w64-mingw32-gcc]
       winbins.py --run HOST_EXWIN --out DIR    run them on exwin built for the host (make win-test)
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile

SRC = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tests", "windows")

# what hello.exe imports, for llvm-dlltool's import libraries
IMPORTS = {
    "kernel32": ("kernel32.dll", ["GetStdHandle", "WriteFile", "GetCommandLineA", "ExitProcess",
                                  "LoadLibraryA", "GetProcAddress"]),
    "ucrt_stdio": ("api-ms-win-crt-stdio-l1-1-0.dll", ["__acrt_iob_func", "__stdio_common_vfprintf"]),
}

CFLAGS = ["--target=x86_64-pc-windows-msvc", "-O2", "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
          "-mno-stack-arg-probe", "-Wall"]


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if r.returncode:
        sys.stderr.write(r.stdout + r.stderr)
        sys.exit(f"winbins: failed: {' '.join(cmd)}")


def dlltool(clang):
    """llvm-dlltool beside clang (clang-18 -> llvm-dlltool-18), or on PATH."""
    d = os.path.dirname(shutil.which(clang) or clang)
    suffix = clang.rsplit("clang", 1)[-1]
    for name in (f"llvm-dlltool{suffix}", "llvm-dlltool"):
        for cand in (os.path.join(d, name), shutil.which(name)):
            if cand and os.path.exists(cand):
                return cand
    sys.exit("winbins: llvm-dlltool not found (it comes with LLVM, beside clang)")


def build(args):
    os.makedirs(args.out, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        tool = dlltool(args.clang)
        libs = []
        for name, (dll, funcs) in IMPORTS.items():
            d = os.path.join(tmp, name + ".def")
            with open(d, "w") as f:
                f.write(f"LIBRARY {dll}\nEXPORTS\n" + "".join(fn + "\n" for fn in funcs))
            lib = os.path.join(tmp, name + ".lib")
            run([tool, "-m", "i386:x86-64", "-d", d, "-l", lib])
            libs.append(lib)
        # greet.dll wants the program's own base address, so exwin has to relocate it
        run([args.clang, *CFLAGS, "-c", os.path.join(SRC, "greet.c"), "-o", os.path.join(tmp, "greet.obj")])
        run([args.lld_link, "/dll", "/nodefaultlib", "/entry:_DllMainCRTStartup", "/base:0x140000000",
             f"/out:{os.path.join(args.out, 'greet.dll')}", f"/implib:{os.path.join(tmp, 'greet.lib')}",
             os.path.join(tmp, "greet.obj")])
        run([args.clang, *CFLAGS, "-c", os.path.join(SRC, "hello.c"), "-o", os.path.join(tmp, "hello.obj")])
        run([args.lld_link, "/subsystem:console", "/nodefaultlib", "/entry:mainCRTStartup",
             f"/out:{os.path.join(args.out, 'hello.exe')}", os.path.join(tmp, "hello.obj"),
             os.path.join(tmp, "greet.lib"), *libs])
    if shutil.which(args.mingw):
        run([args.mingw, "-O2", "-o", os.path.join(args.out, "crt.exe"), os.path.join(SRC, "crt.c")])
    else:
        print(f"note: no {args.mingw} (MinGW-w64) on the host; crt.exe and its checks are left out")
        try:
            os.remove(os.path.join(args.out, "crt.exe"))
        except FileNotFoundError:
            pass


# (program, arguments, text its output must contain, exit status)
RUNS = [
    ("hello.exe", ["x"], "Hello, exs! (from greet.dll)\nGetProcAddress: twice(21) = 42\n", 42),
    ("crt.exe", ["one", "two words"], "\ncrt: all passed\n", 0),
]


def run_tests(args):
    failed = 0
    for prog, argv, want, status in RUNS:
        path = os.path.join(args.out, prog)
        if not os.path.exists(path):
            print(f"skip  {prog} (not built)")
            continue
        r = subprocess.run([os.path.abspath(args.run), prog, *argv], capture_output=True, text=True, cwd=args.out, timeout=60)
        ok = want in r.stdout and r.returncode == status
        print(f"{'ok   ' if ok else 'FAIL '} {prog} (exit {r.returncode})")
        if not ok:
            failed += 1
            sys.stdout.write(r.stdout + r.stderr)
    sys.exit(1 if failed else 0)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--clang", default="clang")
    ap.add_argument("--lld-link", default="lld-link")
    ap.add_argument("--mingw", default="x86_64-w64-mingw32-gcc")
    ap.add_argument("--run", help="exwin built for the host: run the programs in --out on it")
    args = ap.parse_args()
    if args.run:
        run_tests(args)
    else:
        build(args)


if __name__ == "__main__":
    main()
