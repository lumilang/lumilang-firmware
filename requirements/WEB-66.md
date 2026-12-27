# WEB-66 — The debug build of the flashing page can start the identification method on a board it already knows, as a test; the published page holds no trace of it

## need

The owner wants to try the method on boards that are already known. The test button and its result exist only in the debug build, so the published page and its contract stay as they are.

## accepts

- the debug build (`mksite.py --debug`) shows a test button beside a known board on the board selection card; it starts a normal probe-first run with an unknown board's start information: no claimed board, no remembered pick or earlier run (DEC-152), no named-board confirmation shortcut (DEC-145), no declared fact of that board used; the session carries the hidden label `test_for`
- the debug page shows the result on the done card
- the published build contains no test-mode string or code (test_page_testmode.js); debug build only

## note

Not tried on a board. Needs the API's SETUP_TEST_MODE (SRV-66).
