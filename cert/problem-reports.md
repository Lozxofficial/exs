# Problem reports

DO-178C section 11.17. Every defect or deviation found by verification,
with its status. Closed reports stay here as the record.

| Id | Status | Found by | Summary |
|---|---|---|---|
| PR-001 | closed | unit test `gunzip_survives_corruption` | pkg: a truncated or corrupt package made gunzip produce output without end until memory ran out |
| PR-002 | closed | unit test `integers_match_host_printf` | printf `%#o` did not print a leading 0 for zero or with a precision |
| PR-003 | closed | unit test `scan_mismatch_and_end` | sscanf returned EOF instead of 0 on a matching failure at the end of the input |
| PR-004 | closed | unit test `aligned_allocation` | posix_memalign returned ENOMEM instead of EINVAL for an alignment that is not a power of two |
| PR-005 | closed | unit test `float_parse_range` | strtod and strtof did not set ERANGE for values out of double (float) range |
| PR-006 | open | analysis during unit testing | printf rounds exact decimal ties up instead of to even |
| PR-007 | open | unit test `floats_match_host_printf` | printf digits beyond the 17th significant digit are not exact |
| PR-008 | open | unit test `math_functions_match_host` | sin and cos lose accuracy for large arguments |
| PR-009 | open | review of gunzip during PR-001 | pkg sets no limit on the decompressed size of a package |
| PR-010 | open | analysis during unit testing | sscanf does not give back the characters of a failed numeric conversion |
| PR-011 | closed | boot test, while checking the permissions of `/apps/files` | `ls -l` of one file by an absolute path showed no permissions, size or date unless run from `/` |
| PR-012 | closed | static analysis (`make verify-static`) | sh waited for process ids that were never set when a pipe or fork in a pipeline failed |
| PR-013 | closed | static analysis | xHCI: a HID report field of size 0 made the driver shift by a negative amount (undefined behaviour) |
| PR-014 | closed | static analysis | JVM: `multianewarray` with 0 dimensions in a malformed class file read an uninitialised array length |
| PR-015 | open | static analysis | JVM: a lambda's arguments are read by the count in its descriptor, not yet shown bounded for malformed class files |

## PR-001: gunzip runs away on truncated input (closed)

**Found:** `gunzip_survives_corruption` truncates a valid gzip stream at
every length and flips random bits. The runner grew past 5 GB.
**Cause:** `decode()` in `user/pkg/inflate.c` checked for reading past the
end of the input only after a code failed to match. Past the end, `getbits`
returns zero bits, and a Huffman code made of zeros (in this stream, the
literal 'h') matched, so `codes()` produced that literal forever.
**Effect:** `pkg install` of a truncated download or damaged `.pkg` file
would hang and exhaust memory instead of reporting an error (HLR-PKG-007).
**Fix:** `decode()` fails as soon as it needs a bit past the end; `codes()`
also checks after reading length and distance bits.
**Verification:** LLR-PKG-GZ-003 unit tests; boot test check "pkg refuses a
damaged package file" installs a truncated package.

## PR-002: `%#o` (closed)

C11 7.21.6.1: for `o`, `#` increases the precision so the first digit is 0.
exs printed nothing for `%#.0o` of 0, and an extra 0 for `%#.5o`.
**Fix:** `libc/src/printf.c` raises the precision instead of adding a "0"
prefix, unless zero padding already supplies the 0.
**Verification:** LLR-LIBC-FMT-001, compared against glibc for every flag,
width, precision and conversion combination.

## PR-003: sscanf EOF (closed)

`sscanf("abc", "%d")` returned EOF (-1). C11 7.21.6.2: EOF only for an
input failure before the first conversion; this is a matching failure, so 0.
The number scanner had consumed the letters and then seen the end.
**Fix:** EOF only when no character was read. **Verification:** LLR-LIBC-SCAN-003.

## PR-004: posix_memalign errno (closed)

POSIX requires EINVAL for an alignment that is not a power of two times
sizeof(void *). **Fix:** `libc/src/malloc.c` passes EINVAL through.
**Verification:** LLR-LIBC-MEM-006.

## PR-005: strtod range (closed)

`strtod("1e400")` returned infinity without ERANGE, because the conversion
works in long double, where 1e400 fits. **Fix:** `strtod` and `strtof` check
the narrowing. **Verification:** LLR-LIBC-CONV-005.

## PR-006: rounding of exact ties (open)

`printf("%.2f", 0.125)` prints 0.13 and `%.0f` of 2.5 prints 3; glibc
prints 0.12 and 2 (round half to even, the default IEEE rounding mode).
Only values exactly halfway between two outputs are affected. **Assessment:**
cosmetic for exs's uses (calc, shell output). Fixing it needs exact decimal
conversion of binary floating point. Deferred.

## PR-007: digits beyond 17 (open)

`printf("%f", 6.02214076e23)` prints `602214075999999986967686.771422`;
the exact value is `602214075999999987023872`. The first 17 significant
digits, which identify any double, are right (unit test
`floats_seventeen_digits`). **Assessment:** C11 recommends correct rounding
up to DECIMAL_DIG (21) digits; exs gives 17. Deferred with PR-006.

## PR-008: sin and cos of large arguments (open)

`libc/src/math.c` uses the x87 `fsin`/`fcos` instructions, whose argument
reduction loses accuracy for large |x| (1e10 differs from glibc in the 9th
digit). LLR-LIBC-MATH-002 states the accuracy for |x| < 1000 only.
**Assessment:** acceptable for exs; would need a proper argument reduction.

## PR-009: no limit on decompressed size (open)

A small `.pkg` file can expand to any size (a "zip bomb"); `gunzip` grows
its buffer until `realloc` fails. exs then reports an error rather than
crashing (the out-of-memory path is tested), but the system may be short of
memory meanwhile. **Assessment:** packages come from configured repositories
and are checked against the repository's SHA-256 before decompression.
Deferred; a limit (for example from the INDEX's size field) would close it.

## PR-010: sscanf pushback (open)

After a failed numeric conversion, the characters already read are not
returned to the input (C requires at most one character of pushback, so
this matters only for `fscanf` on a stream). **Assessment:** minor; noted
in LLR-LIBC-SCAN-003's scope.

## PR-011: `ls -l` of a file by an absolute path (closed)

**Found:** the boot test's `ls -l /apps/files`, typed in `/work`, printed
`----------        0` instead of the file's permissions and size.
**Cause:** for a path that is a file, `ls` looked the file up again as
`./<path>`, which for an absolute path is only right in `/`; the failed
`stat` was not noticed. **Fix:** an absolute path is used as it is
(`user/bin/ls.c`). The boot test now checks the line.

## PR-012: sh waits for unset process ids (closed)

**Found:** the clang analyzer (`core.CallAndMessage` in `run_pipeline`).
**Cause:** when `pipe()` or `fork()` failed for command *k* of an *n*-command
pipeline, the loop stopped, but the shell still called `waitpid` for all *n*
entries of `pids`, of which *k* to *n*-1 were never set. An indeterminate value
of 0 or -1 means "any child", so the shell could block on, or reap, an
unrelated background job; the failed pipe's descriptors were also left open.
**Effect:** only under process or descriptor exhaustion (HLR-SH-002, HLR-SH-009).
**Fix:** `user/bin/sh.c` counts the processes it started and waits only for
those, and closes the pipe when the fork fails. **Verification:** static
analysis no longer reports it; the pipeline checks of the boot test pass. No
boot test forces a fork failure yet.

## PR-013: xHCI HID report size 0 (closed)

**Found:** the clang analyzer (`core.BitwiseShift` in `get_bits`).
**Cause:** `kernel/dev/xhci.c` sign-extends a HID report field with
`1u << (size - 1)`; the size comes from the device's report descriptor
(Report Size), and a descriptor giving 0 made the shift count -1.
**Effect:** undefined behaviour in the kernel from a malformed or hostile USB
device. **Fix:** fields of size 0 are not sign-extended. **Verification:**
static analysis; USB keyboard and tablet checks of the boot test pass.

## PR-014: `multianewarray` with 0 dimensions (closed)

**Found:** the clang analyzer (`core.CallAndMessage` in `multi_array`).
**Cause:** the dimension count is a byte of the instruction; JVMS 6.5 requires
it to be at least 1, but a malformed class file can give 0, and the JVM then
used `counts[0]`, which nothing had set, as an array length.
**Fix:** `java/vm/interp.c` throws `ClassFormatError`. **Verification:**
static analysis; `make java-test` passes.

## PR-015: lambda argument count (open)

The analyzer reports `lambda_invoke` (`java/vm/indy.c`) reading a slot that
may not be set. The number of arguments comes from the lambda's method
descriptor and the caller's stack; for a well-formed class file they agree,
but nothing has shown that a malformed one cannot make the JVM read past the
arguments. **Assessment:** the JVM runs programs the user chose to run, as that
user; deferred until the JVM checks descriptors at link time.


## PR-016: network drivers without a test model (open)

`kernel/net/rtl8169.c` (Realtek RTL8169/8168/8111/8101) and the I217/I218/I219
entries of `kernel/net/e1000.c` follow the chips' documented register
interfaces, but QEMU emulates none of these cards, so no test runs them.
The I219 in particular may need the PHY taken out of its low-power state
(ULP) after another operating system shut it down, which exs does not do.
**Assessment:** exs on real hardware is experimental; `ifconfig`, `/dev/net`
and `dmesg` report the card, link and packet counts so that a failure can be
seen. Deferred until the drivers have run on real machines.
