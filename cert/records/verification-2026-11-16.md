# exs verification summary (2026-11-16 09:30 UTC)

Source: `3e7570b`. Target: DO-178C DAL C-aligned process (see cert/README.md).

- HLR: 72 requirements; 1 not run, 3 partly run, 65 verified, 3 verified elsewhere
- LLR: 86 requirements; 86 verified
- system tests: 142, 132 passed, 0 failed, 10 not run
- unit tests: 109, 109 passed, 0 failed, 0 not run

| Coverage | statements (lines) | decisions (branches) | MC/DC conditions | functions |
|---|---|---|---|---|
| unit | 2517/2762 (91.1%) | 2108/2408 (87.5%) | 372/497 (74.8%) | 227/276 (82.2%) |
| system | 20050/27488 (72.9%) | 11194/20176 (55.5%) | 854/3535 (24.2%) | 1747/2336 (74.8%) |
| combined | 20583/27488 (74.9%) | 12014/20176 (59.5%) | 1117/3535 (31.6%) | 1794/2336 (76.8%) |

Trace complete: no trace or test problems.

57 functions in LLR-covered files are named by no LLR (listed in the report).
