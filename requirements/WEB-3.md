# WEB-3 — The flasher carries a board's configuration to the next image

## need

A probe run ends with values nobody else has: pin map, colour order,
orientation and touch transform. The panel application is then flashed over
the probe, and that configuration must survive. It is not handed over on the
device alone: the probe's image is written from offset 0 and blanks NVS, a new
install offers a full chip erase, and a board can be replaced by an identical
unit that never ran the probe.

So the order is inverted: the page keeps what the probe emitted, flashes the
next image first, and writes the configuration back over the terminal into a
device already running the application. A panel without one says so and waits,
instead of falling back to a board it was compiled to assume. The page keeps
it against the board's MAC, so a returning board is a lookup, not another
afternoon of bring-up.

## accepts

- a configuration established by a probe run survives the flashing of the next image
- it is written after the new image is flashed, not before, and the panel brings up its screen once it has one
- it is stored against the board's own identifier, not against the browser session
- a board whose configuration is already known can be brought up without running the probe again
- a pin map is carried under the role names of the bus it is on, never under another bus's
- a bus whose timing is its driver carries that timing with the pin map, and a configuration missing it is refused where somebody can be told
- the touch controller that answered is carried, so a working panel does not arrive with a dead touchscreen
- the operator is told which board a configuration is about to be written to, before it is written
- a board that restarts into a configuration it has just been given is not written to again
- a configuration refused because it belongs to another board is answered with the configuration that does belong to the board that answered, where the browser has it
- a board is restarted after a flash without the operator being asked to do it
- a reset the page sent is checked rather than assumed, and a board that did not come back is named as one instead of being sent commands
- a port that refuses the reset signals says so, whether the reset was asked for or sent automatically
- the detection can be run again on a board that has already answered, without reloading the page
- a configuration can be taken out of the browser and put into another one
- the probe writes the configuration it ends on - init bus and offset included - into the panel's own NVS keys, so the panel flashed without writing NVS boots configured with nothing sent

## note

The last two accepts cover how this goes wrong: a pin map written into another
board's storage drives pins wrongly, so identity must be shown, and
localStorage is one browser profile, so without an export an afternoon's
configuration is one cleared setting from gone. Found by building it:
esp-web-tools 10 raises no event for its own flash progress, so the page reads
the installer dialog and pins an exact version; and the panel could not say
who it was, so it now announces itself before anything is driven. 10.4.0
hard-resets by RTS after a write, so a board still in download mode afterwards
has lines reaching nothing. Both images announce at boot, so silence means the
chip is still in the ROM loader, and the operator is asked for the fix.

