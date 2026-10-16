#!/usr/bin/env python3
"""Structural coverage of a COVERAGE=1 build, from the counters exs printed
on its serial port (kernel/dev/cov.c) during the boot test.

For each block of counters it finds the instrumented ELF file they belong to
(by the fingerprint of its __llvm_prf_names and __llvm_prf_data sections),
rebuilds the LLVM raw profile that compiler-rt would have written, merges
them with llvm-profdata and asks llvm-cov for statement (line), decision
(branch) and MC/DC coverage of every instrumented program, including the
ones that never ran.

Usage: covreport.py --build build/cov --logs <dir with *.log> --out <dir>
       [--profdata <more .profdata> --object <its binary> ...]
       covreport.py --profdata <.profdata> --object <binary> --out <dir>
Writes <out>/coverage.profdata, <out>/summary.json (per file and totals),
<out>/functions.json (execution count of every function, by file),
<out>/report.txt and <out>/html/.
"""
import argparse
import json
import os
import re
import struct
import subprocess
import sys

RAW_MAGIC = 0xFF6C70726F667281
RAW_VERSION = 9
DATA_SIZE = 64
IPVK_LAST = 1


def fnv(h, data):
    for b in data:
        h = ((h ^ b) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def elf_sections(path):
    """{name: (addr, bytes)} of an ELF64 little-endian file, or None."""
    with open(path, "rb") as f:
        data = f.read()
    if data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        return None
    shoff, = struct.unpack_from("<Q", data, 0x28)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", data, 0x3A)
    if not shoff or shstrndx >= shnum:
        return None
    hdrs = [struct.unpack_from("<IIQQQQIIQQ", data, shoff + i * shentsize) for i in range(shnum)]
    stroff = hdrs[shstrndx][4]
    out = {}
    for name, typ, _flags, addr, off, size, *_ in hdrs:
        end = data.index(b"\0", stroff + name)
        sname = data[stroff + name:end].decode()
        out[sname] = (addr, b"" if typ == 8 else data[off:off + size])  # SHT_NOBITS
    return out


class Program:
    def __init__(self, path, secs):
        self.path = path
        self.data_addr, self.data = secs["__llvm_prf_data"]
        self.cnts_addr, cnts = secs["__llvm_prf_cnts"]
        self.bits_addr, bits = secs.get("__llvm_prf_bits", (self.cnts_addr, b""))
        self.names_addr, self.names = secs["__llvm_prf_names"]
        self.ncounters = len(cnts) // 8
        self.nbits = len(bits)
        self.fingerprint = fnv(fnv(0xCBF29CE484222325, self.names), self.data)

    def profraw(self, counters, bits):
        def pad8(n):
            return (8 - n % 8) % 8
        cnts = struct.pack(f"<{self.ncounters}Q", *counters)
        bits = bytes(bits)
        header = struct.pack(
            "<14Q", RAW_MAGIC, RAW_VERSION, 0, len(self.data) // DATA_SIZE, 0, self.ncounters,
            pad8(len(cnts)), self.nbits, pad8(self.nbits), len(self.names),
            (self.cnts_addr - self.data_addr) & 0xFFFFFFFFFFFFFFFF,
            (self.bits_addr - self.data_addr) & 0xFFFFFFFFFFFFFFFF, self.names_addr, IPVK_LAST)
        return b"".join([header, self.data, cnts, b"\0" * pad8(len(cnts)), bits, b"\0" * pad8(len(bits)),
                         self.names, b"\0" * pad8(len(self.names))])


def find_programs(roots):
    """Every instrumented ELF file under the given directories, by fingerprint."""
    progs = {}
    for root in roots:
        for dirpath, _dirs, files in os.walk(root):
            for name in files:
                path = os.path.join(dirpath, name)
                if name.endswith((".o", ".a", ".d")) or os.path.islink(path):
                    continue
                try:
                    secs = elf_sections(path)
                except (OSError, ValueError, struct.error):
                    continue
                if not secs or "__llvm_prf_data" not in secs or "__llvm_covfun" not in secs:
                    continue
                p = Program(path, secs)
                progs.setdefault(p.fingerprint, p)
    return progs


BLOCK = re.compile(r"@@EXSCOV ([0-9a-f]+) ([0-9a-f]+) ([0-9a-f]+) ([0-9a-f]+)\n(.*?)@@EXSCOV-END", re.S)


def parse_logs(paths):
    """{fingerprint: [ncounters, nbits, runs, {index: count}, {index: byte}]} summed over all logs."""
    found = {}
    for path in paths:
        with open(path, errors="replace") as f:
            text = f.read().replace("\r", "")
        for m in BLOCK.finditer(text):
            fp, ncnt, nbits, runs = (int(x, 16) for x in m.groups()[:4])
            entry = found.setdefault((fp, ncnt, nbits), [0, {}, {}])
            entry[0] += runs
            for line in m.group(5).splitlines():
                kind, _, rest = line.partition(" ")
                if kind not in ("c", "b"):
                    continue
                for tok in rest.split():
                    i, _, v = tok.partition("=")
                    i, v = int(i, 16), int(v, 16)
                    if kind == "c":
                        entry[1][i] = entry[1].get(i, 0) + v
                    else:
                        entry[2][i] = entry[2].get(i, 0) | v
    return found


def run(cmd, **kw):
    return subprocess.run(cmd, check=True, **kw)


def llvm_tool(name):
    for cand in (name, f"{name}-18", f"{name}-19", f"{name}-20", f"{name}-21"):
        if subprocess.run(["sh", "-c", f"command -v {cand}"], capture_output=True).returncode == 0:
            return cand
    sys.exit(f"{name} not found (install llvm)")


def summarize(export, root):
    """Per-file and total coverage numbers from `llvm-cov export -summary-only`."""
    files = {}
    for d in export["data"]:
        for f in d["files"]:
            name = os.path.relpath(f["filename"], root) if os.path.isabs(f["filename"]) else f["filename"]
            s = f["summary"]
            files[name] = {k: {"count": s[k]["count"], "covered": s[k]["covered"]}
                           for k in ("lines", "regions", "branches", "functions", "mcdc") if k in s}
    totals = {}
    for k in ("lines", "regions", "branches", "functions", "mcdc"):
        c = sum(f[k]["count"] for f in files.values() if k in f)
        v = sum(f[k]["covered"] for f in files.values() if k in f)
        totals[k] = {"count": c, "covered": v, "percent": round(100.0 * v / c, 2) if c else 100.0}
    return {"files": files, "totals": totals}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--build", help="the COVERAGE=1 build directory")
    ap.add_argument("--logs", help="directory with the boot test's serial logs")
    ap.add_argument("--out", required=True)
    ap.add_argument("--profdata", action="append", default=[], help="more profiles to merge in")
    ap.add_argument("--object", action="append", default=[], help="their instrumented binaries")
    ap.add_argument("--no-html", action="store_true")
    args = ap.parse_args()
    root = os.getcwd()
    os.makedirs(os.path.join(args.out, "profraw"), exist_ok=True)

    progs, found = {}, {}
    if args.build:
        progs = find_programs([os.path.join(args.build, d)
                               for d in ("esp", "rootfs", "pkgbin", "oldbin", "kotlin-apps")])
    if args.logs:
        logs = sorted(os.path.join(args.logs, f) for f in os.listdir(args.logs) if f.endswith(".log"))
        found = parse_logs(logs)
        if not found:
            sys.exit(f"no coverage counters in {logs}: was the build made with COVERAGE=1 "
                     "and the test run with --coverage?")

    raws, unmatched, runs = [], [], {}
    for (fp, ncnt, nbits), (nruns, counters, bits) in sorted(found.items()):
        p = progs.get(fp)
        if not p or p.ncounters != ncnt or p.nbits != nbits:
            unmatched.append(f"{fp:016x}")
            continue
        c = [0] * ncnt
        for i, v in counters.items():
            c[i] = v
        b = [0] * nbits
        for i, v in bits.items():
            b[i] = v
        raw = os.path.join(args.out, "profraw", f"{os.path.basename(p.path)}-{fp:016x}.profraw")
        with open(raw, "wb") as f:
            f.write(p.profraw(c, b))
        raws.append(raw)
        runs[os.path.relpath(p.path, root)] = nruns

    profdata = os.path.join(args.out, "coverage.profdata")
    run([llvm_tool("llvm-profdata"), "merge", "-o", profdata] + raws + args.profdata)

    # every instrumented program, run or not, so code that never ran counts as missed
    objects = sorted({p.path for p in progs.values()}) + args.object
    objargs = [objects[0]] + [a for o in objects[1:] for a in ("-object", o)]
    cov = llvm_tool("llvm-cov")
    ignore = ["-ignore-filename-regex", r"^(/usr/|tests/)"]
    exported = run([cov, "export", "-summary-only", "-instr-profile", profdata] + ignore + objargs,
                   capture_output=True, text=True).stdout
    summary = summarize(json.loads(exported), root)
    summary["programs_run"] = runs
    summary["unmatched_fingerprints"] = unmatched
    summary["objects"] = [os.path.relpath(o, root) for o in objects]
    summary["layers"] = (["system"] if args.logs else []) + (["unit"] if args.profdata else [])
    with open(os.path.join(args.out, "summary.json"), "w") as f:
        json.dump(summary, f, indent=1, sort_keys=True)
    full = json.loads(run([cov, "export", "-skip-expansions", "-instr-profile", profdata] + ignore + objargs,
                          capture_output=True, text=True).stdout)
    functions = {}
    for d in full["data"]:
        for fn in d["functions"]:
            fname = fn["filenames"][0]
            fname = os.path.relpath(fname, root) if os.path.isabs(fname) else fname
            name = fn["name"].split(":", 1)[1] if ":" in fn["name"] else fn["name"]  # static: "file.c:name"
            per = functions.setdefault(fname, {})
            per[name] = per.get(name, 0) + fn["count"]
    with open(os.path.join(args.out, "functions.json"), "w") as f:
        json.dump(functions, f, indent=1, sort_keys=True)
    with open(os.path.join(args.out, "report.txt"), "w") as f:
        run([cov, "report", "-show-mcdc-summary", "-instr-profile", profdata] + ignore + objargs,
            stdout=f, stderr=subprocess.DEVNULL)
    if not args.no_html:
        run([cov, "show", "-format=html", "-show-mcdc", "-show-branches=count", "-show-line-counts-or-regions",
             "-output-dir", os.path.join(args.out, "html"), "-instr-profile", profdata] + ignore + objargs,
            stderr=subprocess.DEVNULL)
    t = summary["totals"]
    ran = f"{len(raws)} programs ran ({len(unmatched)} unmatched), " if args.logs else ""
    print(f"coverage: {ran}"
          f"lines {t['lines']['percent']}%, branches {t['branches']['percent']}%, "
          f"MC/DC {t['mcdc']['percent']}%  -> {args.out}")


if __name__ == "__main__":
    main()
