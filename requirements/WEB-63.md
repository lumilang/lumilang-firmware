# WEB-63 — The page shows the size, shape, technology and resolution questions as one fixed card in its own words, made from the option ids, with I do not know always

## need

The service chooses which screen question to ask and sends only ids and sizes. The page must word each one in English and German itself, from the numbers, without moving the card, and a late or missing answer must never lose what the probe already measured.

## accepts

- an `ask.diagonal`, `ask.shape`, `ask.tech` or `ask.resolution` card shows the page's question text and one button per option it has words for, made from the option id (a size 3.5 reads about 3.5 in, Etwa 3,5 Zoll; 800x480 reads 800 × 480); an option or key it has no words for is not shown (`tools/test_page_ask.js`)
- every question card ends with I do not know in the same last place in both languages; it posts no answer and the asked line, so the question is not asked again
- a size button posts its printed size, a typed size posts the number, and answers are posted as before: `{answers:{q:v},asked:[q]}`
- the card does not move: the same slots in the same order, a message slot that is reserved and only made visible, and an option grid sized for its options; a mutation that removes the slot is caught
- the card appears after the free measurements and before any drive; unanswered for twenty minutes it stays and drops nothing, and a late answer sends the probe lines that arrived meanwhile
- from connecting to the end of the probe the page does not blink, jump or change its scroll position while nobody touches it: NOT HELD, no test counts what moves over a whole probe run

## note

Built against a fake service in tools/test_page_ask.js; the real service, a real probe and a glass are not yet seen. The card sits in the existing box; the full-screen cards of PAGE-SPEC §16 are not built, so the fixed layout is checked structurally, not by measuring a box. Fixed layout: DEC-157.
