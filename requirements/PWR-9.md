# PWR-9 — A sleep mode arms the wake sources its board declares, and a wake names the source that caused it

## need

Wake sources are hard-coded: power_wake_keys reads the chip alone, a wake reports only key or timer, light sleep is stored and ignored, and a touch, a key and the WAKE verb reach the display-off machine by three separate calls. A board cannot say that a key wakes only light sleep, and nobody can see which source woke a panel. Each sleep mode needs its own set of sources, armed and disarmed in one place, a named cause, and one table of what a wake does.

## accepts

- the modes are active, display off, light sleep, deep sleep, hibernate and power off with an alarm; a source arms only in a mode its board lists and the chip can wake from, disarms on leaving it, and a refused one is reported with its reason (host test over fake timer, GPIO, touch, control, serial and network sources)
- a deep sleep with no armed source but the timer arms the timer at the interval cap, and a sleep with nothing armed does not happen (host test)
- a wake's hardware cause resolves to one declared source by board order, other sources that fired are logged, and the source's name is in the boot log and in `up/power` as `wake_src` (host test with fake causes; the key that woke a TRMNL only on a board)
- a key or touch wake from display off or sleep is consumed and presses nothing, a timer wake is a check-in, a network or keepalive wake services the link and draws nothing, the `WAKE` verb wakes a display that is off only, and the display-off scenarios of UI-13 pass unchanged (host test)
- below the battery floor only keys and the long timer are armed in any mode, and the battery is read again at every wake before the radio, so a HOLD is judged on the cell now (host test)
- the display-stall watchdog is fed at the first pass of every wake and the agent-control lapse counts awake time only (host test of the lapse rule)
- a voice source arms only when its owner turned it on, defaults off, and arms in no mode that stops the microphone path (host test of the gate)
- on trmnl-og-75 and nm-epd-420 the ordered sleep and GPIO calls and the wake classification equal the present firmware, and the esp32s3, esp32c3 and esp32p4 images link (host golden trace of the calls; real builds)
- no fake source is linked into a published image (symbol check of the image)

## note

2026-10-20: the maintainer decided that wake is pluggable per sleep mode, the common sources are built first behind fakes and the other classes are issues (display-fleet#2806). Design: reports/architecture/wake-sources/design.md. Decision DEC-184. HW-172 carries the parts these sources read; PWR-8 is the power monitor and is not a wake source.
