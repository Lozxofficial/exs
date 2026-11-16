# exs verification summary (2026-11-16 11:07 UTC)

Source: `d26ba13`. Target: DO-178C DAL C-aligned process (see cert/README.md).

- HLR: 80 requirements; 4 not run, 4 partly run, 69 verified, 3 verified elsewhere
- LLR: 86 requirements; 86 verified
- system tests: 166, 143 passed, 0 failed, 23 not run
- unit tests: 109, 109 passed, 0 failed, 0 not run

| Coverage | statements (lines) | decisions (branches) | MC/DC conditions | functions |
|---|---|---|---|---|
| unit | 2517/2762 (91.1%) | 2108/2408 (87.5%) | 372/497 (74.8%) | 227/276 (82.2%) |
| system | 21164/28833 (73.4%) | 11887/21372 (55.6%) | 912/3753 (24.3%) | 1830/2430 (75.3%) |
| combined | 21694/28833 (75.2%) | 12704/21372 (59.4%) | 1174/3753 (31.3%) | 1877/2430 (77.2%) |

Trace complete: no trace or test problems.

57 functions in LLR-covered files are named by no LLR (listed in the report).
