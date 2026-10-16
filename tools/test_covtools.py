#!/usr/bin/env python3
"""Checks the coverage tools against LLVM's own runtime (cert/plans/SVP.md#tools).

Builds a small instrumented program three ways and compares the profiles:
  1. compiler-rt writes the profile (skipped if its profile runtime is missing),
  2. cov/covprof.c writes it (what the unit tests use),
  3. tools/covreport.py rebuilds it from the program's ELF file and the
     counters in the serial-port format of kernel/dev/cov.c (what the boot
     test uses).
All must give the same counts for every function. Usage: test_covtools.py <dir>
"""
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import covreport  # noqa: E402

SAMPLE = r"""
#include <stdio.h>
static int classify(int a, int b, int c) {
    if ((a > 0 && b > 0) || c > 0) return 1;
    return a < 0 ? -1 : 0;
}
int sum(int n) { int s = 0; for (int i = 0; i < n; i++) s += classify(i - 3, i % 2, i == 7); return s; }
void dump(void) __attribute__((weak));
int main(int argc, char **argv) {
    printf("%d\n", sum(argc * 10));
    if (dump) dump();
    return 0;
}
"""

# Not instrumented, so both outputs see the same counters.
DUMP = r"""
#include <stdio.h>
#include <stdint.h>
#include "covprof.h"
#include "covdev.h"
extern char __start___llvm_prf_cnts[], __stop___llvm_prf_cnts[], __start___llvm_prf_bits[], __stop___llvm_prf_bits[];
extern char __start___llvm_prf_names[], __stop___llvm_prf_names[], __start___llvm_prf_data[], __stop___llvm_prf_data[];
static void put(const void *d, size_t n, void *f) { fwrite(d, 1, n, f); }
void dump(void) {
    FILE *f = fopen("covprof.profraw", "wb");
    covprof_write(put, f);
    fclose(f);
    /* the counters as kernel/dev/cov.c prints them */
    uint64_t *c = (uint64_t *)__start___llvm_prf_cnts;
    uint64_t nc = (__stop___llvm_prf_cnts - __start___llvm_prf_cnts) / 8;
    uint64_t nb = __stop___llvm_prf_bits - __start___llvm_prf_bits;
    uint64_t fp = cov_fingerprint(__start___llvm_prf_names, __stop___llvm_prf_names - __start___llvm_prf_names,
                                  __start___llvm_prf_data, __stop___llvm_prf_data - __start___llvm_prf_data);
    f = fopen("serial.log", "w");
    fprintf(f, "noise\n@@EXSCOV %llx %llx %llx 1\nc", (unsigned long long)fp, (unsigned long long)nc,
            (unsigned long long)nb);
    for (uint64_t i = 0; i < nc; i++) if (c[i]) fprintf(f, " %llx=%llx", (unsigned long long)i, (unsigned long long)c[i]);
    fprintf(f, "\nb");
    for (uint64_t i = 0; i < nb; i++)
        if (__start___llvm_prf_bits[i]) fprintf(f, " %llx=%x", (unsigned long long)i, (uint8_t)__start___llvm_prf_bits[i]);
    fprintf(f, "\n@@EXSCOV-END\n");
    fclose(f);
}
"""


def sh(cmd, **kw):
    return subprocess.run(cmd, check=True, capture_output=True, text=True, **kw).stdout


def counts(profdata_tool, raw, out):
    sh([profdata_tool, "merge", "-o", out, raw])
    return sh([profdata_tool, "show", "--all-functions", "--counts", out])


def main():
    out = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "build/verify/covtools")
    os.makedirs(out, exist_ok=True)
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    src, dump = os.path.join(out, "sample.c"), os.path.join(out, "dump.c")
    with open(src, "w") as f:
        f.write(SAMPLE)
    with open(dump, "w") as f:
        f.write(DUMP)
    cov = ["-fprofile-instr-generate", "-fcoverage-mapping", "-fcoverage-mcdc", "-mllvm",
           "-enable-value-profiling=false"]
    inc = ["-I", os.path.join(root, "cov")]
    sh(["clang", "-O1", "-fno-pie", "-c", src, "-o", os.path.join(out, "sample.o")] + cov + inc)
    sh(["clang", "-O1", "-fno-pie", "-c", os.path.join(root, "cov", "covprof.c"), "-o",
        os.path.join(out, "covprof.o")] + inc)
    sh(["clang", "-O1", "-fno-pie", "-c", dump, "-o", os.path.join(out, "dump.o")] + inc)
    exe = os.path.join(out, "sample")
    sh(["clang", "-no-pie", "-fuse-ld=lld", "-o", exe, os.path.join(out, "sample.o"), os.path.join(out, "dump.o"),
        os.path.join(out, "covprof.o")])
    sh([exe], cwd=out)
    pd = covreport.llvm_tool("llvm-profdata")
    mine = counts(pd, os.path.join(out, "covprof.profraw"), os.path.join(out, "covprof.profdata"))

    # covreport.py's reconstruction from the ELF file and the serial format
    progs = covreport.find_programs([out])
    found = covreport.parse_logs([os.path.join(out, "serial.log")])
    assert len(found) == 1, f"expected one counter block, got {len(found)}"
    (fp, ncnt, nbits), (_runs, cmap, bmap) = next(iter(found.items()))
    prog = progs[fp]
    c = [cmap.get(i, 0) for i in range(ncnt)]
    b = [bmap.get(i, 0) for i in range(nbits)]
    raw = os.path.join(out, "rebuilt.profraw")
    with open(raw, "wb") as f:
        f.write(prog.profraw(c, b))
    rebuilt = counts(pd, raw, os.path.join(out, "rebuilt.profdata"))
    ok = True
    if rebuilt != mine:
        print("FAIL  covreport.py's rebuilt profile differs from covprof.c's")
        ok = False
    else:
        print("PASS  covreport.py rebuilds the profile covprof.c writes")

    # compiler-rt, when its profile runtime is installed
    ref_exe = os.path.join(out, "sample-rt")
    try:
        nodump = os.path.join(out, "nodump.c")  # same paths through main as the covprof build
        with open(nodump, "w") as f:
            f.write("void dump(void) {}\n")
        sh(["clang", "-O1", "-fno-pie", "-c", nodump, "-o", nodump + ".o"])
        sh(["clang", "-no-pie", "-fprofile-instr-generate", "-o", ref_exe, os.path.join(out, "sample.o"), nodump + ".o"])
    except subprocess.CalledProcessError:
        print("SKIP  compiler-rt comparison (no clang profile runtime installed)")
    else:
        env = dict(os.environ, LLVM_PROFILE_FILE=os.path.join(out, "rt.profraw"))
        sh([ref_exe], cwd=out, env=env)
        ref = counts(pd, os.path.join(out, "rt.profraw"), os.path.join(out, "rt.profdata"))
        if ref != mine:
            print("FAIL  covprof.c's profile differs from compiler-rt's")
            ok = False
        else:
            print("PASS  covprof.c writes the same profile as compiler-rt")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
