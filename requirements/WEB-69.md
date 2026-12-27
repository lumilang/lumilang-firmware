# WEB-69 — Each card of the flashing page shows only what its step needs, and a finished step leaves at most its summary line

## need

With an earlier step's text, logs and explanations still on screen the owner loses the step in front of them. The setup shows
only what the current step needs .

## accepts

- a card shows a heading of at most 8 words, a summary strip of at most 2 lines, and at most 2 sentences and 35 words of body text; the safety card has 3 bullets and one lead sentence instead
- beyond that a card holds only its step's controls (at most 3 in the body outside an answer grid), at most one closed Details disclosure, the primary, secondary and link slots and Back
- an observe-and-answer card (the lamp, the draw bars and corner pictures) draws a preview of what the probe showed with one sentence, and every answer the probe offers is a button of a fixed grid that is not counted against the budget
- the summary strip names the board in question unless the heading does, then the owner's answers in the page's words; never pins, chip, versions, scores, counts or percentages
- nothing of a finished card stays visible on the next: no text, control or slot button; My setups and the page footer show only on board selection
- pins, where the probe is written and what identification records sit behind Details; service notes and AI reasons never show on a card (DEC-141)
- `node tools/test_page_cards.js --browser` replays every run card of a harness detection run and of a chosen board's screen test at 400 and 1280 px, counts what is visible against the budget, finds nothing of the card before, and catches a planted third sentence and safety text left visible

## note

The numbers are in `tools/PAGE-SPEC.md` §16, from the setup visibility concept of 2026-10-16. A lab check: CI's image has no browser,
and `tools/test_page.js` holds the card sequence, slot and summary checks. The safety card is over its sentence and word budget on purpose: WEB-76 keeps the owner's note tracked in issue 2449; the browser check allows it 5 sentences and 70 words. Flash plan, flashing, Wi-Fi, screen check and done are not measured yet.
