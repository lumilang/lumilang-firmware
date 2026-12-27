# HW-8 — Drive safely, and check that it worked

## need

This firmware drives pins on unidentified hardware. Every drive goes out at
the weakest strength the silicon has, about 5 mA, which makes a mistake
survivable, not unlikely. At this strength the pad itself answers: 5 mA across
whatever holds a line does not reach a logic high, so a pin that loses a
contest reads back as the level it was not given, and a short reads low.

Two follow. A pin that fails is released and struck off for the run, never
retried harder, since winning the contest is the only outcome that could
damage something. And a pin is given time to arrive before it is accused: a
long flex or a series resistor is slower than a read microseconds later, while
a pad something else holds never arrives. A pin a peripheral clocks cannot be
sampled, so it is checked before handover.

## accepts

- every pin this firmware drives is driven at the weakest drive strength the silicon offers
- a driven pin is read back at the pad rather than at the output register
- a pin that does not reach the level it was given is released at once, reported, and not driven again for the rest of the run
- a pin is given time to reach the level before it is called a failure, and one that arrives late is reported as late rather than silently accepted
- a contest is never answered by driving harder
- pins a peripheral will clock are checked before being handed to it, because nothing here can sample them afterwards
- a soft pull is never assumed to have moved what it was applied to; where it may not have, the same question is asked again with a line driven

## note

Not covered by a test, and that is a real gap rather than an oversight
about this constraint in particular. logic.c is the only probe source
any test compiles, because it is the layer with no IDF in it; everything
that touches a pin — pins.c, discover.c, display.c — is verified on a
bench and nowhere else. A fake GPIO and ADC behind a header would bring
this within reach of the host tests, and this is the constraint that
most wants it: every accepts line above is about what happens when a
measurement was wrong, which is exactly the case a bench session does
not reliably produce.
