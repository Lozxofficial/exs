# Gap analysis against DO-178C Annex A (target: DAL C)

Status of each group of DO-178C objectives for exs, what the repository
provides as evidence, and what is still missing. "Outside the repository"
means the objective needs people, an organisation or an aircraft system
rather than code. Figures are from the verification record in
[records/](records/) for the commit it names.

Legend: **Met** — evidence exists and is produced by `make verify`.
**Partly** — some evidence, gaps listed. **Not met** — nothing yet.
**Outside** — cannot be met by the repository.

## Summary

| Area | Status | Main gap |
|---|---|---|
| A-1 Planning | Partly | Plans exist; not agreed with an authority; no independent review |
| A-2 Development | Partly | HLRs cover user-visible behaviour; LLRs exist only for libc, pkg integrity code and the kernel string library |
| A-3 HLR verification | Partly | Traceability and verifiability checked by tool; compliance with system requirements is Outside (there are none) |
| A-4 LLR and architecture verification | Partly | No architecture document beyond file headers; no LLRs for the kernel, drivers, shell, pkg logic, or the desktop beyond exsd's window geometry, launcher and settings |
| A-5 Source code verification | Partly | Code→LLR trace for LLR-covered units only; static analysis of all C code, but no coding-standard checker and no worst-case stack or timing analysis |
| A-6 Testing of the executable | Partly | HLR normal and robustness tests on emulated hardware; LLR tests for covered units |
| A-7 Verification of verification | Partly | Statement coverage below 100% with no resolution of the rest; data and control coupling not analysed |
| A-8 Configuration management | Met (technically) | git, configuration index in each report; no formal baselines or change board yet |
| A-9 Quality assurance | Outside | Needs a QA function independent of development |
| A-10 Certification liaison | Outside | Needs a certification authority and an aircraft project |

## A-1 Software planning

| Objective | Status | Evidence / gap |
|---|---|---|
| Activities, transition criteria, life cycle environment defined | Partly | [plans/PSAC.md](plans/PSAC.md), [plans/SVP.md](plans/SVP.md), [plans/SCMP.md](plans/SCMP.md), [plans/SQAP.md](plans/SQAP.md). No Software Development Plan beyond the PSAC table. |
| Additional considerations (tools, PDS, partitioning) | Partly | PSAC and SVP tool table; no DO-330 tool qualification. |
| Standards defined | Partly | [plans/standards.md](plans/standards.md); not enforced by a checker. |
| Plans comply with DO-178C, coordinated | Outside | Needs review by the authority. |

## A-2 Development

| Objective | Status | Evidence / gap |
|---|---|---|
| HLRs developed | Met for present features | 82 HLRs in [requirements/hlr.toml](requirements/hlr.toml), each traced to boot-test checks. |
| Derived HLRs to safety assessment | Outside | No safety assessment exists. |
| Architecture developed | Partly | `readme.md` and the design comment at the top of each source file; no architecture document with data and control flows. |
| LLRs developed | Partly | 86 LLRs ([requirements/llr.toml](requirements/llr.toml)) for libc (string, stdlib, printf, scanf, malloc, math, time and time zones), pkg (sha256, inflate including raw DEFLATE for jars, tar), kernel/lib, kernel/net/netconf, exsd's window geometry (desktop/exsd/layout.c), the launcher's model (desktop/exsd/launcher.c) and the desktop settings (desktop/exsd/settings.c). **Missing for:** the kernel proper (memory, scheduler, processes, syscalls, VFS, FAT, drivers, network stack), the shell, pkg's command logic and HTTP client, the UI toolkit, the rest of exsd (input handling, focus, compositing, the launcher menu's drawing) and the apps, the UEFI loader, the JVM (java/vm) and the Java class library (java/lib), which are verified against the JDK by `make java-test` and the boot test. |
| Source code developed | Met | The repository. |
| Executable object code and parameter data | Met | `make`, `make img`, `make iso`; no parameter data items. |

## A-3 Verification of the HLRs

| Objective | Status | Evidence / gap |
|---|---|---|
| Comply with system requirements | Outside | There are no system requirements: exs is not part of an aircraft system. |
| Accurate and consistent; verifiable | Partly | Each HLR has a test with a pass/fail criterion (`make verify-report` fails if not). Accuracy needs review. |
| Compatible with target computer | Partly | Tested on QEMU's q35 PC; real hardware only by manual boots. |
| Conform to standards | Partly | Format checked by `tools/trace.py` (ids, fields); content needs review. |
| Traceable to system requirements | Outside | As above. |
| Algorithms accurate | Partly | Algorithms with external definitions (SHA-256, DEFLATE, ustar, printf/scanf, calendar) are tested against reference implementations or published vectors. |

## A-4 Verification of LLRs and architecture

| Objective | Status | Evidence / gap |
|---|---|---|
| LLRs comply with HLRs, are traceable, verifiable, consistent | Partly | Every LLR has parent HLRs or is marked derived; `trace.py` checks the links and that each LLR has passing tests. Review not done. Only the units listed under A-2 have LLRs. |
| Architecture compatible with HLRs, consistent, partitioning integrity | Not met | No architecture document; no partitioning analysis (PSAC claims no partitioning credit). |

## A-5 Verification of source code

| Objective | Status | Evidence / gap |
|---|---|---|
| Complies with LLRs; traceable to LLRs | Partly | LLRs name their functions (`code = [...]`); `trace.py` checks that every named function exists and lists the functions in those files that no LLR names. Everything outside the LLR-covered units traces only to HLRs through tests. |
| Complies with architecture | Not met | No architecture document. |
| Verifiable; conforms to standards | Partly | Builds warning-clean with `-Wall -Wextra`; `make verify-static` runs the clang static analyzer on every C file (loader, kernel, libc, programs, pkg, UI toolkit, desktop and apps, packages, JVM). No coding-standard checker (for example clang-tidy with a MISRA-like profile). |
| Accurate and consistent (stack use, overflow, timing, uninitialised data...) | Partly | `make verify-static`: every clang analyzer finding (uninitialised data, null dereference, bad shifts, use after free, leaks) is fixed or reviewed in [static-baseline.toml](static-baseline.toml), and new ones fail the run; kernel functions with stack frames over 2 KiB are listed and reviewed. Missing: whole call-chain stack depth (the kernel has 32 KiB stacks with no guard page), worst-case execution time. |

## A-6 Testing of the executable object code

| Objective | Status | Evidence / gap |
|---|---|---|
| Complies with HLRs | Met for present HLRs | 170 boot-test checks across `make verify`, `make test-config` and `make test-safe`; all that ran pass (the 3 Kotlin checks need `make kotlin`); requirement-based. `make test-ps2` (155 checks) also passes. |
| Robust with HLRs | Partly | Robustness HLRs: faulting program, unknown command, missing file and directory, closed pipe, unknown package, damaged package, unreachable server. Missing: full disks, corrupt filesystems, malformed network packets, resource exhaustion in the kernel. |
| Complies with LLRs | Met for LLR-covered units | 109 unit tests. |
| Robust with LLRs | Met for LLR-covered units | Overflow, truncation, corruption fuzzing, allocation failure. |
| Compatible with target computer | Partly | Executable tested on emulated hardware only (deviation recorded in the SVP); unit tests run the same source on the host. |

## A-7 Verification of verification

| Objective | Applies at | Status | Evidence / gap |
|---|---|---|---|
| Test procedures correct | A-D | Partly | Test procedures are code; reviewed through pull requests only. |
| Test results correct, discrepancies explained | A-D | Met | Results JSON per run; failures fail `make verify`; defects become [problem reports](problem-reports.md). |
| HLR coverage achieved | A-D | Met | Every HLR has passing tests except HLR-BOOT-003 (PS/2, run by `make test-ps2`), HLR-NET-004 (run by `make test-server`), HLR-KT-001 (needs `make kotlin`), HLR-JAVA-001 and -002 (need javac 21 or later on the host, which builds the class library; the JVM is also checked against the JDK by `make java-test`), and HLR-NET-005 and HLR-CFG-001 to -003, whose non-default settings are booted by `make test-config` (the default settings are in the `make verify` boot). |
| LLR coverage achieved | A-C | Met for existing LLRs | Every LLR has passing unit tests. |
| **Statement coverage** | A-C | **Not met** | Combined unit + system statement coverage 76.0% (21965 of 28915 lines; unit tests alone 91.1% of the units they test, boot test alone 74.1%) (see the record). DAL C needs 100% or each uncovered statement resolved (missing test, missing requirement, dead or deactivated code). The UEFI loader is not instrumented. |
| Decision coverage | A-B | Not required at C | Measured: 60.4%. |
| MC/DC | A | Not required at C | Measured: 31.9%; expressions with more than six conditions are not measured by clang. |
| Data and control coupling | A-C | Not met | No analysis of coupling between components (syscall interface, VFS operations, driver interfaces); the boot test exercises them but nothing measures it. |

## A-8 Configuration management

| Objective | Status | Evidence / gap |
|---|---|---|
| Configuration items identified; baselines; traceability | Met (technically) | git commits; each verification report records commit, uncommitted changes, tool versions and artifact hashes ([plans/SCMP.md](plans/SCMP.md)). |
| Problem reporting, change control, review | Partly | [problem-reports.md](problem-reports.md); pull requests. No change control board. |
| Archive, retrieval, release | Partly | git remote and bundles; release tagging is defined but not yet used. |
| Software load control, life cycle environment control | Partly | Tool versions recorded per run; no locked toolchain (for example a container image). |

## A-9 Quality assurance and A-10 certification liaison

Both are about the organisation, not the code: an independent QA function
that audits the process, and an agreed plan with a certification authority
for a specific aircraft installation. Neither exists. The automated gates
in `make verify` support QA but do not replace it.

## Suggested next steps, in order of value

1. **Close the statement coverage gap** using `build/verify/coverage/html`:
   add HLR tests for uncovered features (each shell builtin and option,
   pkg commands such as `info`, `files`, `repos`, error paths) and mark
   genuinely unreachable defensive code.
2. **LLRs for the kernel**, starting with the system call layer (the
   contract between programs and kernel) and the FAT driver, with host unit
   tests in the style of `tests/unit` (FAT on an image file).
3. **Kernel robustness tests**: corrupt FAT and GPT images, full disks,
   malformed packets, fork and memory exhaustion.
4. **Coding standard checker** (clang-tidy with a MISRA-like profile) and
   whole call-chain kernel stack depth; the clang analyzer and per-function
   frame sizes already run in `make verify-static`.
5. **Data and control coupling**: list the interfaces between components
   and show each is exercised (the coverage data already records which
   syscalls and VFS operations ran).
6. **Hardware tests**: a recorded run of the boot test on at least one real
   machine.
7. **Independent review**: a second reviewer for requirements, tests and
   coverage resolutions.
