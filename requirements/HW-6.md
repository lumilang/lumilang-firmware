# HW-6 — Identity must be earned from published evidence

## need

A board's identity is the one thing about it with no experimental route: every other property can be established by driving a pin, but no measurement yields a name. So where an upstream project publishes a runtime test for a board, `boards/reference/` records it as a machine-evaluable predicate with the line it was read from. Predicates are transcribed, never inferred: a wrong porch value is a starting point the operator's eyes correct, while a wrong predicate names the wrong board and everything downstream inherits it. Where a source says no test exists, the entry stays undecided.

Two lists: `rules` are evidence and say what a pass proves; `before` are setup actions that prove nothing. Where two entries publish the same test on the same driven pins, both name the family rather than the board, computed after the fact (six Sunton boards share touch address, bus pins, interrupt and reset).

## accepts

- a published runtime test is recorded with the line it was transcribed from, on a pinned commit
- a predicate is never inferred, and an entry with no rule says why it has none
- evidence and setup are distinguishable, and a setup step among the rules is rejected
- two boards publishing the same test name the family rather than the board
