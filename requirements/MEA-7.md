# MEA-7 — How a renderer function's cost grows with a document size is measured, not guessed

## need

A `@cost` line (CI-26) is a claim; a loop nested through a callee or a list
walked per call can make it wrong without any loop being visible. #1649's
pool intern was linear per call and quadratic per build, and only callgrind
on growing documents showed it. The same sweep ranks what is called often
and dear enough to keep (#1713's trig memo, #1601, #1691).

## accepts

- `python3 tools/patsweep.py PATTERN --event build|patch|frame|drag` runs a
  patbench pattern (MEA-5) at 4 or more doubling sizes under callgrind and
  prints, per function, the log-log slope of inclusive Ir and of calls
  against n, its declared `@cost` degree, and FINDING where the slope it
  declares is over that degree + 0.5.
- It names call edges whose count grows at least 0.6 faster than the
  caller's (hidden nesting), and with `--memo` ranks memoisation candidates
  by inclusive Ir × calls with the hit rate each must beat.
- At 0f652d80c (before #1687) `points_expr` build shows
  `expr_pool_find_same` at slope ≈ 2 and its memcmp edge as hidden nesting;
  at main the same function is at ≈ 1 and not a finding.
- A refused size ends the sweep at the size before; fewer than 4 measured
  sizes is an error, never a slope.
- `python3 tools/stresscorpus.py run OUT.json` measures every example, every pattern at its largest size and the stress documents (at the declared limits: each names what it covers) per event; `compare` exits 1 when a document's event grew past `--worse` %.
- A render whose output carries a `"refused":0` counter (the `@@PHASES` line) is not a refused document; only a refusal message is (`test_patsweep.py`).

## note

Labs only: CI runners have no valgrind. A per-commit CI slope check on the
meter tier is not built (CI-12: the job holding the meter is over budget); #1732.
