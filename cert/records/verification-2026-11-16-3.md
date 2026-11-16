# exs verification summary (2026-11-16 11:00 UTC)

Source: `96a778c`. Target: DO-178C DAL C-aligned process (see cert/README.md).

- HLR: 80 requirements; 4 not run, 4 partly run, 69 verified, 3 verified elsewhere
- LLR: 86 requirements; 86 verified
- system tests: 166, 143 passed, 0 failed, 23 not run
- unit tests: 109, 109 passed, 0 failed, 0 not run

| Coverage | statements (lines) | decisions (branches) | MC/DC conditions | functions |
|---|---|---|---|---|
| unit | 2517/2765 (91.0%) | 2108/2408 (87.5%) | 372/497 (74.8%) | 227/277 (81.9%) |
| system | 21205/28859 (73.5%) | 11899/21386 (55.6%) | 906/3756 (24.1%) | 1832/2431 (75.4%) |
| combined | 21735/28859 (75.3%) | 12716/21386 (59.5%) | 1168/3756 (31.1%) | 1879/2431 (77.3%) |

Trace complete: no trace or test problems.

57 functions in LLR-covered files are named by no LLR (listed in the report).
