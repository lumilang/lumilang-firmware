# HW-8 — Drive safely, and check that it worked

## need

This firmware drives pins on unidentified hardware, and a pin measured as free
can still be wired to something that drives it. The weakest drive the silicon
has, about 5 mA, makes that mistake survivable, and lets the pad answer: a
line held by a short or a strong driver reads back as the other level. A
weaker driver may stay unseen. Winning a contest is the only outcome that
could damage something. A pin a peripheral clocks cannot be sampled at all.

A picture at 5 mA and a slow clock proves the wiring, not the panel firmware,
which runs the same pins harder and faster. Only a person's yes to it allows
that. A picture that then breaks up says nothing against the wiring, and one
that fails only at 5 mA may fail because of the 5 mA.

## accepts

- every output this firmware drives is driven at the weakest drive strength the silicon offers, except for an I2C line and for a picture at the panel firmware's settings after the person confirmed the screen
- an I2C line (the search, a chip's identification, an expander's bus, a touch part's bus) pulls low at 10 mA, set before the bus opens; a pad keeps it until something else sets its strength, and before the panel firmware is started
- a picture before that confirmation is clocked no faster than 10 MHz (16 MHz on RGB); when the person says it is broken up it is offered slower, at half of that, but on RGB never below 30 frames a second
- the confirmation is the ramps and all four full-screen colours answered as drawn at gentle or slow in any mix, this boot, on the same pins, controller and timing; any other wiring starts again
- the picture after the confirmation uses the drive and clock the panel firmware runs, taken from the one definition both are built from, and only when every pin passed the read-back in that same bring-up and none moved while it was let go; an e-paper is never drawn at them
- a picture that is right at the gentle settings and broken up at the panel firmware's never strikes the board out; the record names the drive and clock of each picture
- a board that stays dark or broken up at the gentle settings alone is never ruled out for it; it is reported undecided, with the settings tried
- a pin released after a picture, every pin at the probe's start and every pin before the panel firmware is started, is back at its reset drive strength
- a driven pin is read back at the pad rather than at the output register
- a pin that does not reach the level it was given is released at once, reported, and not driven again for the rest of the run
- a pin is given time to reach the level before it is called a failure, and one that arrives late is reported as late rather than silently accepted
- a contest is never answered by driving harder
- pins a peripheral will clock are checked before being handed to it, because nothing here can sample them afterwards
- a soft pull is never assumed to have moved what it was applied to; where it may not have, the same question is asked again with a line driven

## note

Tested on the host simulator and in QEMU (`probe/test/qemu_drive.py`); neither
has an electrical model, so only a board shows that 5 mA carries a picture or
that a contested pad reads back wrong.

I2C gets 10 mA, not 5: the AW9523B reads a low only under 0.4 V, which 5 mA
cannot be shown to reach. No board has run it.

Outside the first line: MIPI-DSI lanes have no such setting; a map naming a pin
the chip keeps (flash, PSRAM, console) is drawn gentle only, and a pad the chip
runs keeps its strength.
