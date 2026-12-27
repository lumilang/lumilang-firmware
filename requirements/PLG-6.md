# PLG-6 — A composed image is asserted in the emulator, in pixels

## need

"It booted and did not crash" is the weak version of this test and this
tree has already paid for it three times. Each case asserts the
composition on the console, the live widget tree by name including names
that must not be present, and the framebuffer at coordinates in colour —
because a widget can exist, report the right geometry, and still be
invisible.

## accepts

- a case names widgets that must be absent as well as present
- at least one assertion reads the framebuffer back
- opening the next app transfers the screen completely, in both directions
- one compose-boot-assert cycle is under two minutes
