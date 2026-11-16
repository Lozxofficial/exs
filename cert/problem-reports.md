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
