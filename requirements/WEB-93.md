# WEB-93 — Every text on the flashing page can be selected, and its Details copy a report that holds no secret

## need

A person who meets a fault on the flashing page needs to hand what happened to someone who can repair it: which
board the page named, what the scan saw, what was asked and answered. Text that cannot be selected, or that is
redrawn while it is selected, cannot be copied, and a copied log that carries the Wi-Fi password or the broker login
cannot be shared.

## accepts

- no style or handler makes page text unselectable, and a card part or status line is written only when its content changed, so a selection survives a redraw of the same content (`tools/test_page_details.js`; `node tools/test_page_cards.js --browser`, headless Chromium, with a mutant that rewrites it)
- the Details text is not rewritten while a selection is held in it and is drawn once the selection ends; the debug inspector's timeline does the same (`tools/test_page_inspector.js`)
- the page's Details hold one link-style control, Copy details, and one line saying what it copies, in English and German
- the Details are reachable on every card a run reaches, a failure included: they sit outside the progress block an outcome hides, so the one screen where a person needs the report still offers it (`tools/test_page_details.js`)
- the copied plain-text report (English) holds the page and panel versions, the manifests and channel, the chip and the last three bytes of the MAC, each i2c scan with its outcome and addresses, the ranked candidates with their source, and the board named and how
- the report also holds the questions asked and the answers given, the touch and screen outcomes and the last 50 log lines
- each question appears once, with the answer the board recorded for it; the probe's banner `ask` record, which carries no question, is not a question (`tools/test_page_details.js`; a mutant that counts it shows every question twice, answered `undefined`)
- the report carries the page's own verdict on a test - passed, failed with its reason, untestable with its cause, the colour score and the colours named - which no line the board prints holds
- scans of one pin pair held more than once are shown under the boot report that made each, from the probe's `stage` records, with the levels and rise behind any verdict but ok (`tools/test_page_details.js`; a mutant dropping the numbers fails)
- the MAC's last three bytes are there whenever this page wrote the chip; where it wrote nothing the line says the MAC is read off the chip only then, not a bare unknown
- a clipboard that is missing or refuses shows the same text selected in the Details, which opens
- the report never holds the Wi-Fi password, a broker `uri`, `id`, `pass` or `claim`, the whole MAC or a serial number: a planted one of each reaches neither the report nor the copied text, in a log line, a probe record or an answer (`tools/test_page_details.js`; a mutant without the mask fails)

## note

The report is the person's to send; nothing sends it. Service text that is an AI's reason stays out, as on the cards (DEC-141); the shortlist's own reasons, which are not an AI's, are in. Host tests and one headless Chromium run only: not seen on a board, and not tried in the browser the report came from.
