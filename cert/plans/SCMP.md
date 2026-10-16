# Software Configuration Management Plan (SCMP)

DO-178C section 11.4 and 7.

- **Configuration identification.** Everything that makes up exs, its tests,
  tools and life cycle data lives in one git repository; a commit hash
  identifies a configuration. The verification report records the commit,
  whether the tree had uncommitted changes, the tool versions and the SHA-256
  of the built loader, kernel and initrd (the Software Configuration Index,
  11.16, for that build).
- **Baselines.** A release is an annotated git tag; its verification record
  is committed to `cert/records/` with `make verify-report RECORD=...`.
- **Problem reporting.** Defects found by verification go in
  `cert/problem-reports.md` (11.17) with their status, until fixed and
  re-verified.
- **Change control.** Changes go through pull requests on a branch; the
  commit history is the change history (7.2.5). Merges keep history; no
  rewriting of published history.
- **Archive and retrieval.** The git remote and its clones; `git bundle`
  files for transfer.
- **Environment control** (Software Life Cycle Environment Configuration
  Index, 11.15): the build needs clang, lld, llvm (llvm-objcopy,
  llvm-profdata, llvm-cov), make, QEMU, OVMF, mtools and Python 3.11 or
  newer; the versions used are recorded in each verification report.
