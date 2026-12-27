# WEB-73 — The flashing page asks the person to press every button on an e-paper board, lists the pins as they arrive, and survives a RESET press without a timeout

## need

Boards of one e-paper family differ by which buttons or knob they carry and where those are wired. The page lets the probe
listen (HW-117) before anything is driven: a card asks for one press of each button, shows the pins as they arrive, waits for
the person for as long as it takes, and treats a RESET press as the probe restarting, not as a failure or a button.

## accepts

- on an e-paper shortlist (every candidate's setup line names an SSD168* or UC81* controller, or the person answered epaper to the technology question) and with a probe attached, one card follows the identify step before any pin is driven
- the card says to press every button or turn the knob once, that BOOT is fine and that RESET is handled, and shows each pin as it arrives ("pin 14")
- the card has Done and There are none and no timeout: an unanswered card stays, never reads as a failure, and the page sends `listen pins=auto` again after each closing line until a button is pressed
- a RESET press (the probe's board line or ROM banner, or its state line after the link came back) shows "That was RESET, press the others"; the page keeps the pins heard so far, sends hello until the probe answers, sends listen again, and the result merges both runs
- Done puts one trace row `{t:"buttons", buttons:[pins], encoder:[[a,b]], reset:true}` into the probe lines sent to the service (encoder and reset only when seen), There are none puts `{t:"buttons", buttons:[], none:true}`; the identify record carries neither field, because the service does not accept them
- a card is not offered for a non-e-paper shortlist, without a probe, or twice in one run; a probe that refuses the command (older build, panel up) ends the card with `unavailable:true` and the run goes on
- the card is inside the information budget of WEB-69 (heading at most 8 words, two sentences, 35 words, three body controls), in English and German; scenarios in tools/test_page_listen.js fail when the card, the RESET handling or the trace row is removed

## note

Agreement only (J44), never evidence against a board. The service's evidence record has no buttons field yet, so the result
stays in the trace rows until it does. Unverified on glass.
