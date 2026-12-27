# WEB-77 — The flashing page shows what the touch bus measured, including the controllers it could be, in the touch question and in the conflict and cannot-be-checked cards

## need

The owner could not see why the page asked about touch, nor what the scan had found on the touch pins, so a yes or no was a guess against an unseen measurement. A found address is a clue, not an identification, and the page must say so.

## accepts

- the touch question card, the conflict card and the cannot-be-checked card list what the scan on the touch pins found: the address, the id byte if read, the controllers that signature could be and how sure the page is (address only, or id read), always worded as possibly and never as identified
- the question card offers Yes, No and I do not know; the conflict card offers Measure again, Correct my answer and Report; the cannot-be-checked card is an error that names why and offers no way on except the owner's no
- every string is a full sentence in English and German
- the page harness drives each card and shows a missing string failing (tools/test_page_touch.js)

## note

Page half of SRV-77. Unverified on glass. Goes with the visible-errors cards (J57).
