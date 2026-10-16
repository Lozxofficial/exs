# Software Verification Plan (SVP)

DO-178C section 11.3.

## Verification methods

| Method | Used for | Where |
|---|---|---|
| Requirements-based system tests | HLRs, normal and robustness cases | `tools/qemu_test.py` in QEMU (q35, OVMF, NVMe + SATA + USB, e1000) |
| Requirements-based unit tests | LLRs, normal and robustness cases | `tests/unit/test_*.c` on the host |
| Structural coverage analysis | Completeness of the tests | `tools/covreport.py` (clang source-based coverage) |
| Traceability analysis | HLR ↔ LLR ↔ code ↔ tests ↔ results | `tools/trace.py` |
| Review | Requirements, plans, test cases | Pull request review (see SQAP) |

## Test environment

- **System tests** run the real exs binaries on an emulated PC. QEMU emulates
  the target processor, chipset and devices; real hardware is covered only by
  manual boots (USB stick, ISO). DO-178C 6.4.1 asks for tests on the target
  computer: emulation is a documented deviation (gap analysis, A-6.5).
- **Unit tests** compile the exs source for the host (same compiler, same
  architecture, x86-64 System V ABI) with exs's own headers. Every symbol of
  the code under test is renamed with `llvm-objcopy --redefine-syms`, so the
  exs functions run instead of the host C library's. System calls the units
  need are stubbed in `tests/unit/stubs.c`: memory comes from a 64 MiB arena
  (brk) and the host's mmap, with switches to make them fail; the rest fail
  with ENOSYS.

## Normal and robustness cases

Each requirement's tests cover its normal range and, per DO-178C 6.4.2.2,
abnormal inputs: out-of-range numbers (integer and float overflow), truncated
output buffers, malformed format strings, empty and missing input, memory
exhaustion, corrupted and truncated package archives (every truncation of a
gzip stream, 3000 random bit flips, 2000 random tar header corruptions),
missing files and directories, unknown packages, unreachable servers, a
program that faults. Robustness HLRs have `kind = "robustness"`.

## Structural coverage

- `make COVERAGE=1` builds everything except the UEFI loader with
  `-fprofile-instr-generate -fcoverage-mapping -fcoverage-mcdc`.
  The kernel keeps its counters in its own data segment; programs hand theirs
  to `/dev/cov` at exit; the shell, which never exits, is ended on purpose
  before the kernel prints all counters on the serial port.
- `tools/covreport.py` rebuilds the raw profile each program would have
  written (LLVM raw profile version 9) from the counters and the program's
  ELF file, matched by a fingerprint of its function records, then runs
  `llvm-profdata` and `llvm-cov`. Programs that never ran are included with
  zero counts.
- Statement coverage is reported as line coverage; decision coverage as
  branch coverage; MC/DC as clang's MC/DC (boolean expressions of up to six
  conditions; clang warns about the others at build time).
- **Instrumented and released code.** Coverage is measured on the
  instrumented build, while `make test` runs the same checks on the release
  build. The instrumentation adds counter increments and the `/dev/cov`
  device, nothing else (`EXS_COVERAGE` guards both); passing the same tests
  on both builds is the evidence that they behave alike.
- **Uncovered code** must be resolved per DO-178C 6.4.4.3: add a test (the
  requirement was not fully tested), add a requirement (the code has no
  requirement), remove the code (dead code), or justify it (deactivated
  code, defensive code that cannot be reached). The gap analysis records the
  current state.

## Tools

Neither tool below is qualified under DO-330. Their outputs are checked:

| Tool | Could it insert an error? | Could it fail to detect one? | Check |
|---|---|---|---|
| clang, ld.lld | yes | — | Verification of the output by test (DO-178C 12.2 does not require qualifying compilers when the object code is verified) |
| clang coverage, llvm-cov | — | yes | `cov/covprof.c` writes raw profiles that `llvm-profdata` accepts; its output was compared byte for byte with compiler-rt's on a sample program. Coverage claims are spot-checked against the HTML annotation. |
| tools/covreport.py | — | yes | Unmatched counter blocks are reported; programs that did not run are counted as uncovered, so a lost dump lowers coverage rather than raising it. |
| tools/trace.py | — | yes | Fails closed: unknown ids, missing checks and missing code are errors. |
| tools/qemu_test.py | — | yes | Each check waits for exact expected text; a check that cannot find it fails. |

## Independence

DO-178C requires independence for some DAL C objectives (A-3, A-4, A-5,
A-6 and A-7 items marked with a filled circle in Annex A). The project has
one developer; pull request review by a second person would supply it.

## Transition criteria

A change is ready to merge when `make test` passes and `make verify-report`
reports no trace or test problems. Coverage must not fall without a reason
recorded in the pull request.
