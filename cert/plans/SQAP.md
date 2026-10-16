# Software Quality Assurance Plan (SQAP)

DO-178C section 11.5 and 8.

Quality assurance checks that the plans are followed. In this project most
of it is automated, and the rest is a pull request review:

- `make verify-report` refuses a change whose tests or traces are broken
  (see SVP transition criteria).
- The reviewer of a pull request checks that new behaviour has a
  requirement, that requirements follow [standards.md](standards.md), that
  new code is covered or its lack of coverage is explained, and that
  problem reports are opened or closed as needed.
- Before a release, the conformity review (8.3) is: the verification record
  for the tagged commit shows no problems, every open problem report has been
  assessed, and the gap analysis is current.

DO-178C wants quality assurance done with independence from development.
That is not available in this project (gap analysis, A-9).
