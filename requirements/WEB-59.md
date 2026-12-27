# WEB-59 — A card keeps its layout from first paint: buttons come and go by visibility, so nothing moves

## need

Buttons added or removed on a question shifted the layout under the owner's pointer, so a press landed on the wrong control (DEC-157).

## accepts

- each card is a header, a body and an action area of reserved height with fixed primary, secondary and link slots
- an inapplicable button is hidden by visibility or disabled, never removed
- a question's options sit in a fixed grid sized for its options
- the working indicator has a reserved slot and appears after about 400 ms
- the harness measures the action area's bounding box before and after each step and finds it unchanged, and no element above the buttons changes height after first paint except by a card change; the test fails on a planted removed button (`tools/test_page_cards.js`)
- at 400 px the same holds in one column

## note

Specified in `tools/PAGE-SPEC.md` §16. The shell's rows have fixed heights, the slots are grid cells, and the body scrolls inside its own box; `node tools/test_page_cards.js --browser` measures them in headless Chromium at 400 and 1280 px, including every run card replayed from the harness (a lab check: CI's image has no browser). A run's buttons sit in the slots; the board card's (flash plan, flashing) still sit in its body.
