# WEB-83 — The card for a candidate the probe could not draw on says the probe did not test it, in one sentence, and offers only the ways on

## need

An untested Tab5 read "Not installed: the probe did not pass this candidate", which says a test failed that never ran.

## accepts

- a candidate marked probe_draws false on an untested step shows one sentence saying the probe cannot draw on this board's display connection, so it was not tested and nothing is written to the board, in English and German
- the card keeps its one button, offers no install, and the sentence of a test that failed is not shown for it (`tools/test_page_fp.js`)
