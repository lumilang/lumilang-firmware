# WEB-31 — The install page finds a board's configuration by trial: candidates from the API, a glass test each, the person's observations, revert at any time

## need

A board the list does not name, or names wrongly, is found by trying configurations one after another on one flashed image, each confirmed on the glass and each with what the person saw.

## accepts

- the board search and a chosen board's line come from the API (WEB-33)
- after Detect or a pick, the page flashes the panel image once with the first candidate on trial, and proposes each next one as a setup line over serial, reflashing only for another image class
- while a test runs, the page asks what the screen shows with one-tap `obs/1` choices and an optional free-text field of at most 200 characters; "Nothing usable on screen" reverts at once (`setup restore`), "Picture right, touch wrong" switches the test to digits so the display fields are kept
- each attempt's verdict, test, observations and decision are posted as one `screen/2` batch, nothing with sharing off; after a kept configuration the page asks whether it looks right, and "looks wrong" fetches the next candidate
- tests: `tools/test_page.js` drives search, a reverted attempt with observations, the next candidate, a kept one, both buttons and the opt-out sending nothing

## note

Builds on WEB-24..26 and the in-flight confirmation work (HW-72, WEB-30).
