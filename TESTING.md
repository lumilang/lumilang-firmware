# Testing

`MEASURING.md` is what a *number* has to carry before a decision may rest on
it. This is the same discipline for a *check*: what a test, a checker or a CI
attestation has to be able to say before its "green" is evidence rather than
an unexamined guess. Both exist because this project found the same failure
shape twice — a result that looked like a claim about the code and was
actually a claim about what nobody looked at.

Ten issues filed in one night (#258, #264, #267, #269, #271, #272, #273,
#278, #279, #281) share that one shape: a checker's "I looked and found
nothing" and "I didn't look" were indistinguishable from its output. Coverage
of *code paths* is not this project's gap — this tree already has an
unusually dense host-tier suite. Coverage of *what a check actually looked
at, compared to what it claims to have looked at* is. `CLAUDE.md`'s own
section on this applies to this file as much as to the code it describes:
add no paragraph past what the principle needs.

## The tier ladder is a testing ladder too

`CLAUDE.md`'s "The tier ladder" already states what each rung
compiles, links and boots. This is the same ladder read for what *kind* of
correctness claim it can back — not restated, extended:

- **Host unit tests** (the engine's `host/test/test_luminode.c`, `test_lumilang_drag.c`, …) prove a
  decision against a known oracle or a deliberate fake: given this input,
  the code chose this output, for a stated reason. The claim is about logic,
  and it is exactly as strong as the oracle it is checked against — a fake
  is a legitimate oracle for *behaviour* (what gets decided) and an
  illegitimate one for *cost* (what it costs), because it fakes away most of
  a render. A host test using one proves the first kind of claim; using it
  for the second produces a number with no denominator on the product.
- **A real esp32/esp32s3 build** proves the code compiles and links against
  the pinned toolchain — a claim host tests cannot make (2026-09-03's four
  IDF-v6.1 breakages were all invisible to a green tinylab).
- **QEMU** proves the image boots and runs on a real target. It is a claim
  about *whether the system comes up*, not about what is on screen.
- **Framebuffer-digest acceptance** (`panel/test/lvglcmp/`) proves the
  product's actual pixels are byte-identical to a previously-accepted
  render, or names exactly which scenario disagrees. See below — this is a
  different *kind* of claim from a unit test's, not a stronger or weaker
  version of the same one.
- **Conformance-across-implementations** (`test_wasm_conformance.py`,
  `calc-conformance/conformance.c`) proves two things that are supposed to
  behave alike actually agree, by running the *same* test file against
  both. It is only as strong as its weakest side: `test_wasm_conformance.py`
  is currently WAMR-for-x86-64 against itself, so it cannot see an esp-idf
  platform-layer build failure in either direction (#264).
- **Mutation-proof testing** (`redcheck_records.py`, below) proves that
  an assertion would notice a wrong answer, which is a claim none of the
  above make on their own — a check can execute every line of the code it
  is "testing" and still be checking nothing about it.
- **Glass** is the only tier that has ever caught a hardware-timing or DMA
  fault (HW-13, HW-14, both HW-15 attempts), and the only one that can: it
  is not a stronger unit test, it is the one tier with a real bus and real
  timing.

None of these substitutes for another. A green host suite is a true
statement about the tree's own logic and a silent statement about
everything below it that it cannot see.

## A digest is an acceptance criterion, not a unit test

`lvglcmp`'s framebuffer digests answer one question: *did the product's
actual output change from a version somebody already accepted.* That is an
acceptance criterion, and treating it as a functional or unit test is a
category error — the exact shape this project's ten failures are about.

A passing digest says the bytes match a prior accepted render. It says
nothing about *why* the code is correct: a bug that was already present when
the baseline was recorded reproduces it exactly and passes forever, and a
correct rewrite that draws the identical screen through different logic
also passes without exercising a single assertion about that logic. The
`ram_peak`/`ram_live`/`pool_used`/`pool_max` figures the same suite carries
are a budget check of the same acceptance kind — a bound was agreed
(CAP-3's 40,960 B), and the ratchet's job is to say when a change moves past
it, not to explain what about the change did it.

What actually tests `lumilang.c`'s logic is `test_lumilang_dev3.c`,
the engine's `host/test/test_lumilang_action.c` and the other records tests (`lumilang_records_rig.c`), against
a known-behaviour oracle (the real host LVGL on the records build, or luminode's
cJSON walk). `lvglcmp` cannot replace them and
they cannot replace it: a document could pass every one of those and still
regress the shipped pixels through a path none of them exercises, which is
what `lvglcmp`'s existence is for.

## A check needs a negative control, the same way a number does

`MEASURING.md`'s `negative_control` field states a principle this project
already enforces for one artifact class and nowhere else: *a harness must be
shown able to fail before a pass from it counts.* `benchcheck.py` requires
the field on every committed `benchmarks/*.yml` record; nothing requires it
of a test, a checker or a CI attestation, which is exactly where all ten of
this project's tonight-filed failures happened. `reqtrace` printing `ok`
with 104 markers dropped, `glyphcheck` losing 38 codepoints silently,
`test_lumilang.py` comparing property names rather than the values they must
agree on — each of these is a check that had never been shown able to go
red for the thing it claims to catch.

The principle extends without new machinery: **a check should be able to
say when, and how, it was last confirmed able to catch something.** Not a
new file format, not a new required field on every test in the tree — a
convention, the same shape `complexity-baseline.json` already uses for "may
only go down," recording which named assertions have been demonstrated able
to fail, against which commit, refreshed by re-running the confirmation
rather than by hand.

`panel/test/redcheck_records.py` is the existing proof this is buildable,
not a hypothetical. For each claim of a host test on the records build it
breaks the engine at the line that decides it, re-runs the test, and wants
that claim's own check to fail; the `... renders` checks are fixture guards, a
different kind of assertion. It distinguishes a mutation the checks caught
(`RED`) from one they missed (`NOT RED`, a real finding) from one that
simply failed to compile (`BROKEN MUTATION` — proof the compiler works, not
that any check is looking at anything). It is deliberately not in CI: it
rewrites working-tree source files and restores them itself, which is a
property CI's staged trees do not offer it yet.

Generalising this one script into a small library plus a convention for
recording confirmed-catchable assertions — applied to more of this tree's
suites than the one it started on — is real, specific, sized work. It is
not done here; naming it as the next step this document points at is as far
as a strategy document goes.

## Valgrind here means callgrind, not memcheck

Several PR reports the night these ten issues were filed claimed "0 leaks."
Checked rather than assumed: valgrind in this tree runs exclusively as
**callgrind**, for host-tier instruction-count profiling
(`panel/test/lvglcmp/suite.py`) — never
as **memcheck**, which is what actually detects a leak or a use-after-free.
A repository-wide search for `memcheck` or `--tool=memcheck` finds nothing.
Those "0 leaks" claims were true statements about something valgrind was
never asked to check, which is the same shape as this document's opening
paragraph in miniature: a green result read as covering ground it never
touched.

This is a real, open gap, stated plainly rather than left implied by
silence: leak and use-after-free detection via valgrind does not exist
anywhere in this tree today. `-Wall -Wextra -Werror` is enforced on
essentially every host-tier `cc` test build and catches a different class
of defect (unused values, implicit conversions, format-string mismatches),
not this one.

## What cannot be automated

Two of the catches behind these ten issues were a person's judgement, not a
rule a tool enforced, and a strategy that implies otherwise would repeat the
report's own diagnosis one level up.

- **#281** — a commit's own interpreter (`ci/lib/workflow.py`) was read from
  the caller's working tree while the code it was checking came from the
  commit, so a correct commit could be attested against a stale reader. It
  was caught because a person recognised an error message as impossible for
  that job, not because anything compared the two sources. A fix for *this*
  mismatch is landable; a general tool that would catch every future case
  of two inputs to one attestation coming from different places is not a
  thing to build once — it is a per-instance discipline.
- **#279** — a CI runner evicted itself over ephemeral storage, and the
  response that looked structural (sweeping lab disk) was aimed at the
  wrong disk. Which of several plausible disks is actually full is a
  diagnosis, not a rule; an `ephemeral-storage` limit on the runner
  container is a good mitigation for *this* resource and does not generalise
  to the next one.

Say the honest boundary plainly: a structural mechanism (a negative control,
a mutation harness, a required field) reduces how often a person has to
notice that a *test or checker* is wrong about itself, because that failure
shape is enumerable. It does not reduce how often a person has to notice
that an *operational system* — a runner's disk, a stacked-PR merge order, a
stale interpreter — is behaving unexpectedly, because each of those is a
different piece of infrastructure interacting in a way nobody has written a
rule for yet. Pretending otherwise would be the same dishonesty this
document exists to argue against.
