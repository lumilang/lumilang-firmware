# WEB-61 — The flashing page runs the touch test as a card of its own, never reports success without a verdict, and never shows a skipped test as confirmed

## need

The page posted success after a reverted install, after no verdict and for a board that was never tested, and had no touch card. The owner saw a finished setup for a board whose touch and screen were dead.

## accepts

- the touch card says Touch the marks, shows one result, and on a failure offers Try again, This board has no touch, Not this board and Stop, in English and German (WEB-75); a skip or an owner's word of no touch is never shown as confirmed unless the owner said no touch
- the outcome is posted with success true only after a kept verdict and a touch verdict; no verdict after the panel's wait, a reverted attempt or a skip posts no success and the page says the board is not verified
- a skipped or unanswered check is posted as an attempt with verdict unknown, never kept (test_page_touch.js)
- the setup line the page flashes carries the touch keys the test established
- the ask.touch card (yes, no, I don't know) is the page's own words in both languages; the touch step waits behind the candidate's consent and announces step_touch; a controller the probe cannot drive (no_driver, e_paper) is an error card like any other failure, never a verdict (WEB-75)
- the touch result record is generic (marks or patches by id, the id hit or none, raw x and y), so a later colour-tap test reuses the card
- the page posts no untestable line for a controller the probe cannot drive (WEB-75); the server counts one only while the touch part is unknown (SRV-75, WEB-74)
