# LAB-7 — Deterministic UI tests on virtual time

## need

Wall-clock timing is the largest source of flake in UI suites. LVGL can
advance its own clock, removing real time from the test entirely.

## accepts

- UI tests produce identical results independent of machine load
- the test advances LVGL's clock itself; no test waits on wall-clock time

## note

True of the host tiers and untrue of the emulator, which is the whole of
the remaining gap.

On the host the clock is the harness's: host_clock_advance_us() moves it
a frame at a time and nothing sleeps, so the OTA watch task's minute
costs about a tenth of a second and two runs of one scenario produce
byte-identical PNGs and tree dumps - checked by running it twice and
comparing the directories, not asserted. `harness.py render --tick` fixes
the millisecond a picture is taken at and `--seed` fixes the renderer's
PRNG, so an animation is photographed at a stated point rather than
after a while.

Under espsim the clock is QEMU's and a screenshot is taken when a sleep
ends. Every timing flake left in this tree is there.
