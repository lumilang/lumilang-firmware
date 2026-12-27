# WEB-91 — A mirrored or turned picture is named on the screen check, and the page sends the corrected setup line and asks again

## need

A setup that draws but shows its text mirrored or turned fails only the eye, and a tester of the Waveshare Smart 86 Box
had no answer for it on the screen check: only "touch wrong", "nothing" and "skip". The person names what the text looks
like and the page derives the swap and mirror words, sends the corrected line and asks again, so a second install is not
needed. The panel keeps the last confirmed setup until one is kept (HW-73).

## accepts

- the screen check and the proof's mirror answer offer one link, "The text is mirrored or turned", opening seven sample letters (mirrored, upside down, mirrored top to bottom, turned either way, two mirrored turns), each a choice and not a button, in English and German
- the page composes the new `swap_xy`, `mirror_x` and `mirror_y` from the line it sent and the shape chosen, by the same order the panel draws in (swap, then mirror), sends the whole line again and the panel asks its check again
- at most three corrections are sent in one install; each is a line in Details naming the shape seen and the three words sent, and a fourth says the picture could not be corrected here
- while the check is asking, the kept verdict after a correction is recorded for the corrected line, never the first
- host tests: `tools/test_page_fp.js` (each shape gives the words that undo it, the line resent, the bound, both languages) and `tools/test_page_steps.js` (the card obeys one step, one decision); a planted slip in the composition is caught
- the detection's own letter question (a probe whose hello says `letter`) draws the same samples as its answers, each with its F, and each answer is a line in Details
- a line with `rot` or `rotm` is read as the panel shows it: the shape is undone on the triple the picture was turned under and the result turned back to the wiring; a test walks every rotation, glass and wiring
- touch is not derived here: the panel's own touch test derives the touch-only keys (HW-191), so the page sends the picture's words only, and says the panel's `derived` line once on the check, in English and German, until the verdict

## note

Glass: unseen. The shapes are derived from ESP-IDF 6.1's RGB software mirror (`rgb_lcd_rotation_sw.h`), which draws the swap first and the mirrors after.
