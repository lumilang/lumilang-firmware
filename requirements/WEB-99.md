# WEB-99 — What the probe and the flashing page must be able to do is a numbered list of assertions, and a check fails when a corpus board's controller has no probe test

## need

A GT911 board the probe cannot touch-test, a manual pick that opens empty sessions and a fast flash that is never retried slowly were
found by hand, because nothing listed what the install path must be able to do or which test asserts it. The list is
one document with each assertion tied to its requirement, its test and its tier, and a check reads the corpus so that a controller the
probe cannot test is a named, owned gap and never a surprise.

## accepts

- probe/CAPABILITIES.md numbers the install path's assertions (identify, display test, touch test, flash, setup line, session); each row names its requirements, the test that asserts it, its tier and its status covered, partly or gap, and a row that is not covered names an open issue or pull request
- `python3 tools/probecoverage.py check` (host, under 10 s, in CI's probe job) fails on a corpus board whose touch family or display bus the probe cannot test and probe/coverage_gaps.yml does not name with an open issue, on an entry the probe has closed, and on a contract row naming no real test, requirement or issue
- removing a touch family from the probe's touch test, or a display driver from its build, turns the check red and names the boards (`tools/test_probecoverage.py`)
- the contract is linked from tools/PAGE-SPEC.md and both CLAUDE.md indexes
