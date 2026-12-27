# HW-2 — A board identifies itself

## need

Vendor documentation for cheap ESP32 panels is thin and inconsistent,
and the specifications that matter — ESP32 variant, PSRAM, panel and
touch controller — are exactly the ones that decode ambiguously from a
part number. The device is the authority: a probe firmware reports its
own silicon and scans the common touch I2C pin pairs.

## accepts

- the probe reports chip, revision, flash size and PSRAM
- the probe names any touch controller it finds on a common pin pair
- its output is readable without a toolchain installed
- a quantity this build cannot measure is reported as unknown, never as a number
- a stated conclusion follows from what was measured in that run
- the probe image's header states the smallest flash it may run on, and a flash that can read the chip's size writes that size instead
