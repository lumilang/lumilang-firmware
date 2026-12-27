# WEB-74 — The flashing page runs the touch step without a timeout, always offers no touch, stamps arrival times on touch lines and sends the leave event

## need

A page that waits 30 s for a tap, relays a verdict and offers install after an untestable lets an untouched board through. The page is only the relay and the owner's voice: it carries the evidence, never edits a coordinate and never decides.

## accepts

- no timer ends the touch step; the probe's wait for a mark becomes a re-prompt, and Stop and This screen has no touch are always shown, in English and German
- each touch line is relayed unchanged with the page's own receive time in ms since the command was sent; a coordinate is never edited
- an `absent` touch result skips the step and the summary shows it; it never blocks the install
- the confirm step, the install offer and contribution stay unreachable while touch is present and the server has judged no pass, the page showing the server's reason in its own words
- the leave call is sent with keepalive before the write starts, awaited up to 2 s, retried once from local storage on the next load, and soft against a 404; it is not sent with sharing off
- the page harness drives a finger set, a refused set, an old server and a retry (tools/test_page_touch.js)

## note

Amends WEB-61: its no_driver closure no longer ends the step as a touch verdict. Unverified on glass.
