# HW-4 — The probe proves the panel and the touch

## need

Chip, flash and an I2C address do not tell you a board works. The panel is what has to light up, and bring-up is where a wrong pin map, colour order or inverted axis hides, none of which a register reports because the display bus is write-only. So the probe drives the panel from the board file's pin map and asks what is on the screen. A wrong answer is diagnostic: solid blue where red was asked names a BGR panel, a dark screen the backlight or init, a garbled one the bus width or timing. Touch closes the loop: the panel draws a target, the operator taps it, and the coordinates land there or name the swap or mirror that moved them.

## accepts

- the probe brings up a panel using only the pin map from its board file; a bus this build cannot drive is reported as the answer, not replaced by the best-fitting map it can; a board file matched with a complete pin map is confirmed before the corpus is ranked
- a board file named on a map too sparse for the pin inventory to rank is tried before the harvested corpus (a panel's inputs are high-impedance, so it cannot reach a fractional agreement bar), surviving only what the run's own filters leave standing; being named buys a trial and nothing else
- no verdict contradicts the bus or panel size of a matched board file; the driver initialised is the one the candidate's controller names, and the choice is stated; a candidate confirmed by name outranks an equally-scored unnamed one
- after a failed backlight search, every stage that drives pins lets the operator say the backlight has just come on, and a blank screen reported after one reconsiders the backlight
- an RGB pin map is attempted rather than refused wherever the silicon can clock one; its timing is generated from the panel's resolution and corrected from what the operator describes, never looked up per board
- a bus whose failures are visible is asked about in what can be seen (rolling, shifted, torn), including a band scrolling through a lit screen (a wrong resolution, or a wrong porch at the right one)
- a band correction tries the declared resolution's own porches before another resolution; a map with no stated resolution is not driven on a bus with no controller to ask
- the four signals that make an RGB panel scan are proved before its sixteen colour lines are driven, by a test that changes the glass rather than reading a level
- a run reports the pin map it drove, not the one it ranked, wherever a correction moved them apart; a board whose pins are unknown is refused rather than driven on a guess
- the probe fills the panel with a named colour and asks what appeared; an unexpected answer is a specific diagnosis; a wrong colour on a bus that draws is corrected
- for a wrong colour the run predicts what each known cause (a map on file sharing the bus, red/blue or bytes swapped, lines reversed) would draw, tries the matching ones, confirms the redrawn pattern with one question and keeps the confirmed line order
- the operator is asked what class of display is attached (backlit LCD, e-paper, not known) before any pin is driven looking for a property only one class has, and the answer is recorded; a declared e-paper panel has no backlight searched for, a declared class drops only the maps a positive fact rules out, and no answer changes nothing
- reported touch coordinates are checked against where the target was drawn; an undocumented I2C touch bus is narrowed by its pull-ups and confirmed by a scan, and a pulled-up pair that answers nothing is not a bus; the touch transform is derived from taps
- bring-up runs as ordered stages, each narrowing what the board could be; a stage measures first and asks only what measurement cannot decide; a completed run emits a board definition pasteable into boards/
- a wrong orientation is corrected and redrawn in the session, not reported as a fault, and confirmed by the shape drawn, not only the corner it landed in
- a picture reported as offset is moved by the operator's distance converted to pixels from the glass's size (on rgb by trading back for front porch, on a controller by its window gap), redrawn, asked again and kept; an rgb offset is measured on a bus restarting its DMA every frame, so a one-off slip is not baked in

