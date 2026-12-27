# LAB-23 — An injected stroke owns the pointer until LVGL has read its release

## need

TAP, DOWN..UP and SWIPE on the control channel must work whatever the touch
controller reports. On lab-board the controller reported a held press
for about 30 minutes, so LVGL never saw a release and every injected tap was
swallowed. A tap must also survive an LVGL that is busy: a held-for-150-ms
press that LVGL never read is lost.

## accepts

- with the hardware touch read reporting a held press, an injected TAP reaches LVGL as a press at the given point and then a release, and the reads after the stroke see no press until the hardware has lifted
- while a stroke is injected, a hardware press does not change what LVGL reads
- a TAP is held from the first read that carried its press, so an LVGL that reads late still sees the press and the release; strokes sent while one is running wait their turn in order
- `@@TAPEND` is sent after the release was read, and says whether LVGL read the press and the release (`press=1 release=1`)
- a stroke whose UP never arrives is released after 30 s
- a full queue answers `@@ERR`, never drops a stroke silently. On glass, not yet: rest a finger on an empty area, send TAP on a button; it fires.
