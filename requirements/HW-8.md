# HW-8 — Drive safely, and check that it worked

## need

This firmware drives pins on unidentified hardware. Every drive goes out at
the weakest strength the silicon has, about 5 mA, and a picture's bus runs no
faster than that strength carries, until the person has confirmed what the
screen shows. That makes a mistake survivable, not unlikely. At this strength
the pad itself answers: 5 mA across whatever holds a line does not reach a
logic high, so a pin that loses a contest reads back as the level it was not
given, and a short reads low.

Two follow. A pin that fails is released and struck off for the run, never
retried harder, since winning the contest is the only outcome that could
damage something. And a pin is given time to arrive before it is accused: a
long flex or a series resistor is slower than a read microseconds later, while
a pad something else holds never arrives. A pin a peripheral clocks cannot be
sampled, so it is checked before handover.

A gentle picture proves the wiring, not the panel firmware, which runs the
same pins at the pads' reset strength and a faster clock. So once the person
has confirmed the screen, the picture is shown again at exactly those
settings, on pins that have just passed the read-back. The confirmation is
what makes it safe: by then the pins are known to be this screen's. If that
picture breaks up, the wiring is still right and the board is not called
wrong; both settings are reported.

## accepts

- every output this firmware drives is driven at the weakest drive strength the silicon offers, except for a picture at the panel firmware's settings after the person confirmed the screen
- a picture before that confirmation is clocked no faster than 8 MHz (16 MHz on RGB), and at half of that when the person says it is broken up
- the confirmation is the ramps and all four full-screen colours answered as drawn, this boot, on the same pins, controller and timing; any other wiring starts again
- the picture after the confirmation uses the drive and clock the panel firmware runs, taken from the one definition both are built from, and only when every pin passed the read-back in that same bring-up
- a picture that is right at the gentle settings and broken up at the panel firmware's never strikes the board out; the record names the drive and clock of each picture
- a pin released after a picture, and every pin before the panel firmware is started, is back at its reset drive strength
- a driven pin is read back at the pad rather than at the output register
- a pin that does not reach the level it was given is released at once, reported, and not driven again for the rest of the run
- a pin is given time to reach the level before it is called a failure, and one that arrives late is reported as late rather than silently accepted
- a contest is never answered by driving harder
- pins a peripheral will clock are checked before being handed to it, because nothing here can sample them afterwards
- a soft pull is never assumed to have moved what it was applied to; where it may not have, the same question is asked again with a line driven

## note

Tested on the host simulator, where a fake GPIO keeps each pad's strength
(`probe/test/host/drive_cases.sh`), and in `probe/test/test_logic.c`; QEMU
runs ESP-IDF's own bus drivers and reads the drive fields they leave
(`probe/test/qemu_drive.py`; it has no pad registers, so the test image keeps
them in memory). None of them has an electrical model: that 5 mA and 8 MHz
carry a picture over a real flex, and that a contested pad reads back wrong,
only a board can show.

Three things stay outside the first line. I2C lines are open-drain and pull
low at the pads' reset strength. MIPI-DSI lanes are a PHY with no such
setting. A pin the chip keeps for flash, PSRAM or the console cannot be read
back, so a map that names one is drawn at the gentle clock only, never at the
panel firmware's settings; a pad the chip already runs keeps its strength.
