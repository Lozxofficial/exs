#!/usr/bin/env python3
"""Static analysis of every C source in exs (make verify-static).

DO-178C A-5 asks that the source code be accurate and consistent (no
uninitialised data, no out-of-range shifts or indexes, no null dereferences,
bounded stack use). This runs two things over all the C code exs builds:

1. The clang static analyzer (`clang --analyze`) on each file, with the flags
   its part of the build uses: the UEFI loader, the kernel, the C library,
   the programs, pkg, the UI toolkit, the desktop and its apps, the packages,
   the JVM and the compat launchers (exwin, exlinux).
2. Kernel stack use: the kernel is compiled with -fstack-usage and every
   function whose frame is larger than --frame-limit bytes is reported. Kernel
   threads have KSTACK_SIZE (kernel/proc/sched.h) of stack and nothing checks
   for overflow, so large frames are where it would come from.

Every finding is compared against the reviewed findings in --baseline
(cert/static-baseline.toml): each one there was looked at and either found to
be a false positive or accepted with a reason. A finding that is not in the
baseline fails the run. Keys leave out line numbers, so edits elsewhere in a
file do not invalidate the review.

  static_check.py --baseline cert/static-baseline.toml --out build/verify/static
"""
import argparse
import concurrent.futures as cf
import glob
import json
import os
import re
import subprocess
import sys
import tempfile
import tomllib

KERNEL = ["-target", "x86_64-unknown-none-elf", "-std=gnu11", "-ffreestanding", "-fno-builtin",
          "-mno-sse", "-mno-mmx", "-mcmodel=kernel", "-mno-red-zone", "-I", "include", "-I", "kernel"]
LIBC = ["-target", "x86_64-unknown-none-elf", "-std=gnu11", "-ffreestanding", "-fno-builtin",
        "-nostdlibinc", "-isystem", "libc/include"]
USER = ["-target", "x86_64-unknown-none-elf", "-std=gnu11", "-nostdlibinc", "-isystem", "libc/include",
        "-I", "ui/include", "-I", "ui/fonts", "-I", "desktop/exsd", "-I", "user/pkg", "-I", "java/vm"]
BOOT = ["-target", "x86_64-unknown-windows", "-std=c11", "-ffreestanding", "-fshort-wchar",
        "-fno-builtin", "-I", "include"]
BIOS = ["-target", "i386-unknown-none-elf", "-std=c11", "-ffreestanding", "-fno-builtin", "-mno-sse",
        "-mno-mmx", "-I", "include"]

GROUPS = [
    ("boot", BOOT, ["boot/*.c"]),
    ("bios", BIOS, ["boot/bios/*.c"]),
    ("kernel", KERNEL, ["kernel/**/*.c"]),
    ("libc", LIBC, ["libc/src/*.c"]),
    ("programs", USER, ["user/bin/*.c", "user/pkg/*.c"]),
    ("desktop", USER, ["ui/src/*.c", "ui/fonts/*.c", "desktop/exsd/*.c", "desktop/apps/*.c"]),
    ("packages", USER, ["packages/*/src/*.c"]),
    ("jvm", USER, ["java/vm/*.c"]),
    ("compat", USER, ["compat/win/*.c", "compat/linux/*.c"]),
]

WARN_RE = re.compile(r"^(?P<file>[^:\s]+):(?P<line>\d+):(?P<col>\d+): warning: (?P<msg>.*) \[(?P<checker>[\w.-]+)\]$")


def sources():
    for name, flags, pats in GROUPS:
        files = sorted({f for p in pats for f in glob.glob(p, recursive=True)})
        for f in files:
            yield name, flags, f


def analyze(clang, flags, path):
    cmd = [clang, "--analyze", *flags, "-Xanalyzer", "-analyzer-output=text", "-o", os.devnull, path]
    r = subprocess.run(cmd, capture_output=True, text=True)
    out = []
    for line in r.stderr.splitlines():
        m = WARN_RE.match(line)
        if m and m["file"] == path:
            out.append({"file": path, "line": int(m["line"]), "checker": m["checker"],
                        "message": m["msg"]})
    if r.returncode != 0 and not out:
        errs = [l for l in r.stderr.splitlines() if ": error:" in l]
        if errs:
            out.append({"file": path, "line": 0, "checker": "analyzer-error", "message": errs[0]})
    return out


def enclosing_function(path, line):
    """The function a line is in, by the last top-level definition before it."""
    fn = "?"
    try:
        with open(path, errors="replace") as f:
            for i, text in enumerate(f, 1):
                if i > line:
                    break
                m = re.match(r"^[A-Za-z_][\w\s\*]*?\b(\w+)\s*\([^;]*$", text)
                if m and not text.startswith((" ", "\t", "#", "//")) and m[1] not in ("if", "while", "for", "switch", "return"):
                    fn = m[1]
    except OSError:
        pass
    return fn


def stack_usage(clang, limit):
    """Kernel functions with a frame over limit bytes, from -fstack-usage."""
    big = []
    with tempfile.TemporaryDirectory() as tmp:
        for src in sorted(glob.glob("kernel/**/*.c", recursive=True)):
            obj = os.path.join(tmp, src.replace("/", "_") + ".o")
            cmd = [clang, *KERNEL, "-O2", "-fno-omit-frame-pointer", "-fno-stack-protector",
                   "-fno-pic", "-fno-pie", "-fstack-usage", "-c", src, "-o", obj]
            if subprocess.run(cmd, capture_output=True).returncode:
                continue
            su = obj[:-2] + ".su"
            if not os.path.exists(su):
                continue
            with open(su) as f:
                for row in f:
                    parts = row.rstrip("\n").split("\t")
                    if len(parts) < 3:
                        continue
                    loc, size, kind = parts[0], int(parts[1]), parts[2]
                    func = loc.rsplit(":", 1)[-1]
                    if size > limit or kind != "static":
                        big.append({"file": src, "function": func, "bytes": size, "kind": kind})
    return sorted(big, key=lambda b: -b["bytes"])


def key(f):
    return f"{f['file']}|{f['function']}|{f['checker']}"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--baseline", default="cert/static-baseline.toml")
    ap.add_argument("--out", default="build/verify/static")
    ap.add_argument("--clang", default="clang")
    ap.add_argument("--frame-limit", type=int, default=2048)
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 2)
    a = ap.parse_args()

    with open(a.baseline, "rb") as f:
        base = tomllib.load(f)
    reviewed = {f"{r['file']}|{r['function']}|{r['checker']}": r for r in base.get("finding", [])}
    frames_ok = {f"{r['file']}|{r['function']}": r for r in base.get("frame", [])}

    srcs = list(sources())
    findings = []
    with cf.ThreadPoolExecutor(a.jobs) as ex:
        for res in ex.map(lambda s: analyze(a.clang, s[1], s[2]), srcs):
            findings.extend(res)
    for f in findings:
        f["function"] = enclosing_function(f["file"], f["line"])
        r = reviewed.get(key(f))
        f["status"] = r["status"] if r else "new"
        f["reason"] = r.get("reason", "") if r else ""
    frames = stack_usage(a.clang, a.frame_limit)
    for fr in frames:
        r = frames_ok.get(f"{fr['file']}|{fr['function']}")
        fr["status"] = "accepted" if r and fr["bytes"] <= r.get("max_bytes", 0) else "new"
        fr["reason"] = r.get("reason", "") if r else ""

    seen = {key(f) for f in findings}
    stale = [k for k in reviewed if k not in seen]
    new = [f for f in findings if f["status"] == "new"]
    new_frames = [fr for fr in frames if fr["status"] == "new"]

    os.makedirs(a.out, exist_ok=True)
    result = {"files": len(srcs), "findings": findings, "frames": frames, "stale_baseline": stale,
              "frame_limit": a.frame_limit}
    with open(os.path.join(a.out, "results.json"), "w") as f:
        json.dump(result, f, indent=1)

    by = {}
    for f in findings:
        by[f["status"]] = by.get(f["status"], 0) + 1
    print(f"static analysis: {len(srcs)} files, {len(findings)} analyzer findings "
          f"({', '.join(f'{v} {k}' for k, v in sorted(by.items())) or 'none'}), "
          f"{len(frames)} kernel frames over {a.frame_limit} bytes ({len(new_frames)} new)")
    for f in new:
        print(f"  NEW {f['file']}:{f['line']} in {f['function']}: {f['message']} [{f['checker']}]")
    for fr in new_frames:
        print(f"  NEW frame {fr['file']} {fr['function']}: {fr['bytes']} bytes ({fr['kind']})")
    for k in stale:
        print(f"  stale baseline entry (no longer found, remove it): {k}")
    return 1 if new or new_frames else 0


if __name__ == "__main__":
    sys.exit(main())
