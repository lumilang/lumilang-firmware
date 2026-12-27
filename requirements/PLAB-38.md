# PLAB-38 — The pre-push gate and quick print failures and one summary line, with the full report in a file

## need

A passing push printed about forty lines, among them a PASS line for every
step and a two-kilobyte list of every step left to CI, and 17 % of the
hook's output was noise lines (2026-10-15 measurement). An agent reads
that output and carries it through every later call, though all it needed
was a failure or a verdict.

## accepts

- a passing hook prints its grading line, one summary line naming the report file, and the verdict; a failing step prints all of its output
- GATE_VERBOSE=1 for the hook and --verbose for tools/localgate.py and tools/quick.py print every step and what is left to CI; the report file holds the same text either way
