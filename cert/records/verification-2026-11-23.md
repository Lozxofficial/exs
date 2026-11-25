# exs verification summary (2026-11-23 12:34 UTC)

Source: `aebed3b` (results measured on the same code before commit; Kotlin checks not run: Kotlin/Native download blocked on the test host). Target: DO-178C DAL C-aligned process (see cert/README.md).

- HLR: 82 requirements; 1 not run, 4 partly run, 74 verified, 3 verified elsewhere
- LLR: 86 requirements; 86 verified
- system tests: 170, 159 passed, 0 failed, 11 not run
- unit tests: 109, 109 passed, 0 failed, 0 not run

| Coverage | statements (lines) | decisions (branches) | MC/DC conditions | functions |
|---|---|---|---|---|
| unit | 2517/2762 (91.1%) | 2108/2408 (87.5%) | 372/497 (74.8%) | 227/276 (82.2%) |
| system | 21435/28915 (74.1%) | 12116/21424 (56.6%) | 939/3759 (25.0%) | 1847/2434 (75.9%) |
| combined | 21965/28915 (76.0%) | 12932/21424 (60.4%) | 1200/3759 (31.9%) | 1894/2434 (77.8%) |

Trace complete: no trace or test problems.

57 functions in LLR-covered files are named by no LLR (listed in the report).

Static analysis (make verify-static): 179 C files, 44 analyzer findings (19 accepted, 23 false-positive, 2 open); 3 kernel stack frames over 2048 bytes, 0 not reviewed.

Also run on this code: `make test-config` (6 checks) and `make test-safe` (2 checks), all
passed, covering the 8 non-Kotlin checks `make verify` does not run; `make test-ps2` (155
checks) passed; `make test-server` (20 tests) passed; `make java-test` 7 of 7 match the JDK.
