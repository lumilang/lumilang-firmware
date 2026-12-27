# WEB-35 — The flashing page starts at the board list, and detection is a helper one click away when the board is not listed

## need

A person who knows their board installs it without waiting or reading; one who cannot find it reaches detection in one click. Detection is the way in only when the list has no answer .

## accepts

- the page opens on the board list beside an empty side panel; choosing a board opens its card there, or in place of the list on a narrow screen (Back keeps the search)
- a large primary "Detect my board" button (48 px, full width on a phone) sits under the list, and a search matching nothing says "No board matches" with it; one click opens the detect panel: the probe's warning (WEB-24), the link to what identification records (WEB-26) and one "Start detection" button
- one card asks for the person at a time, one primary and one fallback action, the progress below it: no Web Serial (asks to switch to Chrome or Edge; a phone: not supported), plug in, choose the port, BOOT (only when the chip stays silent), local network access
- failures give the reason first with one way on, in English and German: no port chosen or listed, port busy, local network blocked, chip silent or unidentified (test_page_first.js), wrong chip, a write failed or cable lost, service down, flasher not loaded, no image fits the flash, a probe in safe mode (test_page.js)
- during detection the probe's questions are asked in that card with "I don't know" offered; whenever a card asks the owner the progress is one static "Waiting for your answer" with no bar or working note, and the tab title starts with "●"
- a candidate is one card with one primary button and no service text (DEC-141): "This looks like: {name}" with its step button primary; "Possibly: {name}", "Only the pin readings point to this board." and "Not this board" primary when only pin readings back it
- no candidate says "We don't know this board yet. What it measured is saved for 90 days so it can be added.", with the import and Back to the list; a detected board lands in the list, selected and badged "Detected", with its card open
- `/install/` serves this page, `#identify` opening its detect panel, and never names the unlisted slug (WEB-1; `tools/test_page_session.js`, `tools/test_mksite.py`)
- the port is asked for once per page visit: later runs reuse the held port, or the one granted port with the earlier USB ids, without the chooser; two matches, none or a port that will not open say why; a reused port never confirms a write (WEB-39)
- Start detection asks `hello` every 500 ms for 6 s, saying "Looking for a running probe"; a probe that answers on a restart gets one card, a current build offers "Continue with this probe" first, any other "Flash the current probe" first (WEB-39); on the first press only a current build is kept (WEB-42)
- with no card open the list is on screen, also after the local network card is dismissed; a port lost mid-run is said on the progress line within seconds, and its return is awaited a minute, then a card offers "Unplug the cable and plug it back in" and "Choose another port" (test_page_handover.js)
- the progress block leads with a bold status sentence of at least 18 px (polite live region), the percent large beside the bar, a row of at least 14 px (part, bytes, speed, time left), and the warning as a strong callout
- a probe that runs turns the detect card to "The probe is running. Do not unplug the board."; after a flash this page started, its session begins once without a press, within the earlier consent; "Start detection" shows only with the probe idle, the port found, and no card waiting (test_page_probing.js)
- a probe run reads no remembered pick, saved-board index, earlier setup or queued record (DEC-152): none changes a card, test plan, `claimed_board` or ranking request; a queued record is delivered on its own; `LumiLang:noreset` and `LumiLang:flash-baud:<vid>:<pid>` are transport quirks, read by no card (test_page_forget.js)
- the published page has no console log, command box or pin grid (`mksite.py --debug` adds them locally) and takes its board service only from its build, never its address (WEB-22)
- from the first press of Start detection, Install or Update, one busy state disables every serial-action control, aria-busy and with its reason; a second press opens nothing; downloading passes to writing without a gap (test_page_busy.js, test_page_double.js)

## note

A restart opens a fresh session; the old one stays in the browser's list, deletable.

hypothesis: Chrome keeps the grant of a device that re-enumerates under the same vendor and product; seen on no board, else the chooser.

One flow: `tools/fpflow.js` (WEB-34). The page has no Stop for a write. Glass: nothing on a board yet.

hypothesis: esptool-js 0.7.0 flashes a Tab5; its bundle names the P4 on a fake port only.
