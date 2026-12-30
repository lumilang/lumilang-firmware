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

- every output this firmware drives is driven at the weakest drive strength the silicon offers, except for a picture at the panel firmware's settings after the person confirmed the screen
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

Tested on the host simulator (`probe/test/host/drive_cases.sh`,
`probe/test/test_logic.c`); QEMU runs ESP-IDF's bus drivers and reads the
drive fields they leave (`probe/test/qemu_drive.py`). Neither has an
electrical model: that 5 mA and 10 MHz carry a picture over a real flex, and
that a contested pad reads back wrong, only a board can show.

10 MHz is the clock the probe used on SPI and i80 before, now at 5 mA on QSPI
too (decided 2026-12-30, to be tried on boards). It is beyond the calculated
worst case on SPI: with 50 pF of load and only the pad's rated current, the
ILI9341's clock would be high for about 37 ns where its datasheet asks 40. With
the pad taken as a resistor from the same rating it is about 44 ns. Neither
figure is measured; 8 MHz would give about 49 ns in the worst case.

Three things stay outside the first line. I2C lines are open-drain and pull
low at the pads' reset strength. MIPI-DSI lanes are a PHY with no such
setting. A pin the chip keeps for flash, PSRAM or the console cannot be read
back, so a map that names one is drawn at the gentle clock only; a pad the
chip already runs keeps its strength.

An e-paper stops at the gentle picture: five pictures do not fit its three
refreshes a session. RGB below a controller's rated minimum clock is unproven.
