# HW-7 — A refusal names the fact it rests on

## need

Refusing to guess was the right correction to a run that reported a 240x240 SPI panel on an 800x480 RGB board. It is not a destination. A refusal is right only for a board genuinely out of reach, and "out of reach" has to be a fact about the silicon or the evidence, never about which sources happened to be compiled. Forty-two of 259 boards were being called unreachable by an image that could drive them for about 22 kB of flash, and the refusal, being locally honest, gave nobody a reason to check. That is the failure worth guarding: a correct-sounding answer that removes the pressure to look further. So a refusal names what would have to change (a missing peripheral, a missing resolution, a pin something else is driving), because "this build does not do that" names a decision, not a constraint, and cannot be audited.

## accepts

- every refusal names a fact about the chip, the board or the evidence, not about the build
- a capability the silicon has and the corpus needs is measured for cost before it is declined
- a bus a refusal names is either driven or has a stated reason it cannot be
- where the same question can be answered on fewer pins, it is asked on the fewer, and a bigger commitment is spent only after a smaller one has earned it
