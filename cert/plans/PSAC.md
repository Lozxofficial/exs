# Plan for Software Aspects of Certification (PSAC)

DO-178C section 11.1. This plan describes how exs is developed and verified
so that its life cycle follows DO-178C. It is written for a reader assessing
that process; exs has not been submitted to a certification authority.

## System and software overview

exs is an x86-64 operating system written from scratch: a UEFI loader
(`boot/`), a kernel (`kernel/`: memory, processes, threads, VFS with ramfs,
FAT, pipes and shared memory, AHCI/NVMe/xHCI/e1000 drivers, TCP/IP), a C
library (`libc/`), a shell and commands (`user/bin`), a package manager
(`user/pkg`, `tools/pkgserver.py`), a desktop (`ui/`, `desktop/`) and
Kotlin/Native support (`kotlin/`). There is no aircraft system around it, so
there are no system requirements allocated to software; the high-level
requirements in `cert/requirements/hlr.toml` stand in for them.

## Software level

No system safety assessment exists, so the level is chosen, not assigned:
**DAL C**. The reasons are in [../README.md](../README.md). Decision and
MC/DC coverage are measured and reported for information.

## Certification considerations

- **Partitioning** (DO-178C 2.4.1): exs runs programs in separate address
  spaces with user/kernel privilege separation (HLR-PROC-002 is tested), but
  no partitioning analysis in the ARINC 653 sense exists. No partitioning
  credit is claimed.
- **Previously developed software**: none. exs uses no third-party code at
  run time. The Kotlin/Native runtime (`kotlin/`) is third-party and is
  outside the scope of this plan.
- **Tool qualification** (DO-330): see [SVP.md](SVP.md#tools). No tool is
  qualified; outputs of the coverage tools are cross-checked instead.
- **Derived requirements** (marked `derived = true` in llr.toml) would go to
  the safety assessment; here they are listed in the verification report.

## Life cycle

| Process | How exs does it |
|---|---|
| Planning | These plans; changes to them are reviewed like code. |
| Requirements | HLRs in `hlr.toml`, LLRs in `llr.toml`, per [standards.md](standards.md). |
| Design | The architecture is described in `README.md` and the comment at the top of each source file; LLRs carry the detailed design for the units they cover. |
| Coding | C11 (gnu11), clang `-Wall -Wextra`, per [standards.md](standards.md). |
| Integration | `make` builds the boot disk; `make iso` the media (CD and USB stick). |
| Verification | [SVP.md](SVP.md): `make verify`. |
| Configuration management | [SCMP.md](SCMP.md): git. |
| Quality assurance | [SQAP.md](SQAP.md). |
| Certification liaison | None: there is no authority involved. |

## Software life cycle data

Listed in [../README.md](../README.md#layout). The Software Accomplishment
Summary would be [../gap-analysis.md](../gap-analysis.md) plus the latest
record in [../records](../records).

## Schedule and organisation

exs is developed by its owner with Claude Code. DO-178C's independence
requirements cannot be met by that organisation; see the gap analysis.
