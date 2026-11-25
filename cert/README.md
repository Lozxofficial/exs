# exs verification: DO-178C alignment

This directory holds what exs needs to follow the verification process of
RTCA DO-178C, *Software Considerations in Airborne Systems and Equipment
Certification*: plans, requirements, traceability, test and coverage
records, and problem reports. `make verify` regenerates the evidence.

exs is **not certified** and nothing here certifies it. Certification is
granted for a software item inside a specific aircraft system, by a
certification authority (FAA, EASA...), after a system safety assessment
assigns the software a Design Assurance Level, and after reviews and audits
by people independent of the developers. What the repository can do is make
the software life cycle *DO-178C-aligned*: produce the objective evidence
that process would ask for, and say plainly what is missing.
[gap-analysis.md](gap-analysis.md) goes through every DO-178C objective.

## Target: Design Assurance Level C

exs has no aircraft function, so no safety assessment can assign it a
level. We work to **DAL C** ("major" failure condition), because:

- Its structural coverage objective is **statement coverage**, which the
  toolchain measures on everything exs builds: the kernel and every program,
  running in QEMU, as well as the host unit tests.
- DAL B adds **decision coverage** and A adds **MC/DC**. clang measures both
  (`-fcoverage-mcdc`), so the reports carry them too, for information. We do
  not claim B or A: besides the coverage, they need independent
  verification of most objectives, which a solo project cannot provide.
- DAL C keeps low-level requirements, robustness tests and requirements-based
  coverage analysis, which is where the real work is.

## What `make verify` does

```
make verify          # all of it, a few minutes
make verify-unit     # host unit tests only (no QEMU), seconds
make COVERAGE=1 verify-system   # the boot test on an instrumented build
make verify-static   # clang static analyzer on all C code, kernel stack frames
make verify-report   # trace + report from whatever has run
```

1. **Unit tests** (`tests/unit`, LLR-based). The C library, pkg's integrity
   code (SHA-256, gzip, tar) and the kernel string library are compiled for
   the host with coverage instrumentation, every symbol renamed (`exs_strlen`)
   so they cannot mix with the host's C library, and tested against their
   low-level requirements, including robustness tests (overflow, truncated and
   corrupted input, random mutation of compressed packages, memory
   exhaustion). Results: `build/verify/unit/results.json`.
2. **System tests** (`tools/qemu_test.py`, HLR-based). The existing boot
   test, run on a `COVERAGE=1` build: kernel, libc, shell, pkg, desktop and
   every program instrumented. Each program hands its counters to the kernel
   (`/dev/cov`, `kernel/dev/cov.c`) when it exits; at the end the kernel
   prints them on the serial port and `tools/covreport.py` turns them back
   into LLVM profiles. Results: `build/verify/system/results.json`.
3. **Coverage** (`tools/covreport.py`): statement, decision and MC/DC
   coverage for unit, system and combined, per file, with an annotated HTML
   view of every line (`build/verify/*/coverage/html`). Programs that never
   ran count as uncovered.
4. **Static analysis** (`tools/static_check.py`): the clang static analyzer
   on every C file exs builds, each with the flags of its part of the build,
   and the stack frame of every kernel function (`-fstack-usage`). Each
   finding must be in [static-baseline.toml](static-baseline.toml), reviewed
   as a false positive, accepted with a reason, or open with a problem
   report; anything new fails the run. Results: `build/verify/static/results.json`.
5. **Trace and report** (`tools/trace.py`): joins requirements, tests,
   results, code and coverage into `build/verify/report/index.html`. It fails
   when a test names a requirement that does not exist, a requirement names a
   check that does not exist, a requirement points at code that does not
   exist, a test traces to nothing, or a test failed.

`make test` is unchanged and still tests the normal, uninstrumented build:
the instrumented build only adds counters, and both are run (see
[plans/SVP.md](plans/SVP.md) on why coverage measured on one stands for the
other).

## Layout

| Path | DO-178C data item |
|---|---|
| [plans/PSAC.md](plans/PSAC.md) | Plan for Software Aspects of Certification (11.1) |
| [plans/SVP.md](plans/SVP.md) | Software Verification Plan (11.3) |
| [plans/SCMP.md](plans/SCMP.md) | Software Configuration Management Plan (11.4) |
| [plans/SQAP.md](plans/SQAP.md) | Software Quality Assurance Plan (11.5) |
| [plans/standards.md](plans/standards.md) | Requirements, design and code standards (11.6-11.8) |
| [requirements/hlr.toml](requirements/hlr.toml) | High-level requirements (11.9) |
| [requirements/llr.toml](requirements/llr.toml) | Low-level requirements (11.10, part) |
| `tests/unit`, `tools/qemu_test.py` | Verification cases and procedures (11.13) |
| `build/verify/report` (generated), [records/](records/) | Verification results and trace data (11.14, 11.21) |
| [static-baseline.toml](static-baseline.toml) | Reviewed static analysis findings (part of 11.14) |
| [problem-reports.md](problem-reports.md) | Problem reports (11.17) |
| [gap-analysis.md](gap-analysis.md) | Compliance status against Annex A |

## Adding to it

- A new user-visible behaviour gets an HLR in `requirements/hlr.toml` that
  names the boot-test checks verifying it. A new check in `qemu_test.py`
  must be named by some HLR, or `make verify-report` fails.
- New unit tests name their LLRs: `TEST(name, "LLR-LIBC-STR-004")`.
- Something found by a test that is not fixed straight away gets an entry in
  `problem-reports.md`.
- A new static analysis finding is fixed, or added to `static-baseline.toml`
  with its status and reason (an open one also gets a problem report).
