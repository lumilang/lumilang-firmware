# WEB-56 — A debug build of the flashing page shows one masked timeline of everything the page does, and the published page has none of it

## need

A developer debugging the flashing page has the raw log and a pin map, but no single record of what the page did in what order: serial lines, what it sent, the flasher's progress, state changes, service calls and errors. Reproducing a freeze means reading four places and guessing the order. The record must never reach a visitor, and must never show a secret when a screenshot or a log file is shared.

## accepts

- the `mksite.py --debug` page has a collapsible dock with one timeline of serial rx, serial tx, flasher, state, api, timer and error entries, each with milliseconds since load and the delta (tools/test_page_inspector.js)
- a row shows its raw text and the probe's JSON pretty-printed; the header names the page, link and flash states and the probe's hello build
- the dock filters by source and level, searches text, pauses autoscroll, copies the visible rows and downloads them as .log or .jsonl
- a planted Wi-Fi password, token, Authorization header, MAC and IP are masked in the dock, the copy and both downloads, and never stored unmasked
- the timeline holds at most 5000 entries, oldest dropped, and the dock remembers open or closed in sessionStorage
- at 400 px the dock adds no horizontal page scroll (headless Chromium; CI has no browser)
- the published pages hold none of the inspector's markup, code or strings; a planted marker fails the scan (tools/test_page_inspector.js)

## note

Debug capabilities stay out of published artifacts; there is no runtime URL switch. English only, like the rest of the debug view. The inspector reads the page's existing sinks; a new log point is one tagged line, which the published build removes.
