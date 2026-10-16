# Requirements, design and code standards

DO-178C sections 11.6, 11.7 and 11.8.

## Requirements

- One behaviour per requirement, written with "shall", testable by a test
  whose pass/fail criterion follows from the text.
- Ids: `HLR-<AREA>-NNN` and `LLR-<UNIT>-NNN`, never reused or renumbered.
- HLRs describe what a user of exs observes and name the boot-test checks
  that verify them. `kind = "robustness"` for behaviour under abnormal
  inputs and conditions.
- LLRs describe a unit precisely enough to code and unit-test it, name their
  parent HLRs and the functions that implement them. An LLR without a parent
  is `derived = true` with a `rationale`.
- References to external standards are exact (C11 7.24.5, RFC 1951,
  FIPS 180-4, POSIX.1-2017).

## Design

- Each source file starts with a comment describing its purpose and design.
- The kernel/user boundary is the system call table in
  `kernel/proc/syscall.c` (Linux numbers and semantics where they exist).
- No dynamic memory in interrupt handlers; spinlocks disable interrupts
  (`kernel/lib/spinlock.h`).

## Code

- C11 with GNU extensions (`-std=gnu11`), freestanding where it must be.
- Warnings: `-Wall -Wextra`; implicit function declarations are errors.
- No floating point in the kernel (`-mno-sse -mno-mmx`).
- Defensive checks on all data from outside a component: user pointers
  (`kernel/lib/uaccess.c`), disk structures, network packets, package
  archives.
- Boolean expressions in new code keep to six conditions or fewer so their
  MC/DC can be measured (clang warns otherwise in `COVERAGE=1` builds).
