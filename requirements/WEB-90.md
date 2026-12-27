# WEB-90 — The lamp question names what it tests and tells a flash, a lit screen that does not change and a dark screen apart

## need

A board whose backlight is on from boot is lit when the lamp test starts, so "is it lit?" is true of a black picture and
"do you see nothing?" is true of the same screen. The question must be answered by a change or by a named state, not by a
level, and each question says which thing it tests: the picture, or the backlight.

## accepts

- the blinking lamp question has the answers `lit` (it flashes), `steady` (it does not change, even a dark glow), `dark` (completely dark), then `again`, with "I don't know" as its link; no answer is worded as nothing seen
- a step with no pins says the picture is tested, one with pins that the backlight is tested, and both say for how many seconds, up to the command's hold, in English and German
- a step that drives nothing says the backlight alone is tested and no picture is shown, offers lit (dark grey or blue) and completely dark, and previews a glowing and a black swatch
- a step of a probe older than HW-108 keeps its two answers, worded lit and completely dark
- on the frame test `lit` and `steady` both go to the check with nothing driven, then to the colour pictures, where a black answer shows an undriven picture; `dark` starts the backlight ladder (pins held high, then low, then halved) (lumilang-tools `rail.js`)
- on a pin group `lit` is the lamp and `steady` is not; with nothing driven `lit` or `steady` is an always-on lamp and `dark` the map's own pin
- host tests: `tools/test_page_fp.js` (sentence per kind of step, answer order, both languages, values sent, planted slips), `tools/test_lamp_answers.js` (the mapping and its mutants), `tools/test_page_cards.js --browser` (the three cards within the information budget)
- a counted flash needs the probe to stop after N periods: not done here, it blinks until the question ends (HW-108); issue 2671

## note

Glass: the lit/steady/dark wording and the dark-glow swatch are unseen on the Waveshare Smart 86 Box; a tester reruns it.
