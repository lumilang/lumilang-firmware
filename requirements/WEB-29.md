# WEB-29 — The install page lists every board the panel image can drive, and a board setup line leaves the server only when that board is chosen

## need

The install page offered one board of nine. A person with a board that other projects have wired should find it,
see that it is untried, and install it; and the whole set of pin maps should not be one download away.

## accepts

- the page lists the verified boards first, then the experimental ones with an "Experimental" badge and one line saying the pins come from a named source and have not been confirmed on a real screen
- the list can be searched by name, size and chip and is grouped by maker
- a board the panel image cannot drive is listed greyed with the reason, or behind "Show unsupported"; the page counts no boards, neither as verified, experimental or unsupported nor as a total (WEB-33)
- the page data holds what the list shows (id, name, maker, size, chip, bus, controller, tier, drivable or the reason, the source of an experimental board's pins) and no pin number; no setup line travels with the page (WEB-33)
- the page reads the list through `listBoards(query)` and a board's setup line through `fetchSetup(id)`, called only when the board is chosen (or detection chooses it); an API replaces those two functions without touching the rest
- an experimental board is chosen like any other and shows its attribution (the `source:` URL) and that its pins are unconfirmed, on the flashing page's card too (`tools/test_page.js`); its Install stays hidden until the board service supplies its line, and no per-board setup file is published
- a board whose image is built for less flash than the board has, or whose flash is assumed, says which and why under the card's More (HW-54, `tools/test_page_session.js`)
- each installable board keeps its own manifest holding only its chip's build, so the installer refuses another chip (`tools/test_mksite.py`, `tools/test_page.js`)

## note

The static page is the first client of the list; the board API (lumilang-fleet-api) serves the same shape later.
The touch-test sentence for experimental boards waits for the corner-touch confirmation; until then the notice says only
that the pins are unconfirmed.
