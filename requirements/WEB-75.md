# WEB-75 — The flashing page shows every failure it meets as a visible error with a way out, and never goes on past a failed, unsupported or untestable required step

## need

A board's touch that the probe could not test was closed as a verdict, the settings sent to a panel that never answered left the page at "sent, waiting", and the AI source's refusal showed nowhere. The maintainer decided that errors on the identify and setup page are clearly visible, and the person is never forwarded past a failed, unsupported or untestable required step.

## accepts

- a touch step that ends failed or untestable, whatever the cause, shows an error card in English and German saying touch could not be checked on this board and that this blocks the confirmation
- that card offers This board has no touch, the links Not this board and Ask for support where the page can (WEB-82), and Stop; Try again appears only where a retry can differ; there is no Skip
- such a step posts no untestable or skipped test line and no `sent` line, and an untestable record is no touch verdict
- only a passed record or the person's word of no touch lets the step end: a table in tools/test_page_touch.js over every outcome, every cause and a probe that prints no touch line catches a page that goes on past a failed, untestable or silent row
- 9 s after the panel was started without its announcement, the progress line turns to an error and the card offers Send, Listen again and the link Stop (tools/test_page_probefirst.js)
- settings sent and no answer from the board within 15 s turn the progress line to an error with Send again and the link Stop; the wait shows what is left of its 15 s (WEB-82)
- each wait ends on the board's answer, the person's press or its own bound, and Stop arms no later send; no timer runs where the person answers
- a candidates answer whose AI source failed shows one line on the page outside the card saying AI help failed and the search goes on, in both languages, with no status code or service text
- every request to the board service, a manifest or a firmware part ends at a deadline from one table of the page's serial code; a service that never answers, answers after 150 s or stalls its body shows a card naming it with Try again and Stop, in English and German (tools/test_page_waits.js)
- a serial write the port does not take ends after 5 s, is said in the log and in the link line, and the port is looked for again; the line queue is cleared on every relink, so a hung write blocks no later one
- the glass confirm countdown stops 15 s after the panel's own deadline and says the panel has not reported, with Ask again and Stop, until a late verdict ends the wait; the touch step and an e-paper confirm run no timer on the person (WEB-74)
- a page reloaded during a run says what was running and offers Resume (a detection) and Start over, from one tab-scoped session storage entry holding a step name only, no board, answer or consent (tools/test_page_waits.js, a reload at each card)
- a panel that never keeps its settings is sent them three times at most, then the page says so and sends nothing more; a candidate with no configuration the page can install says so and offers the list, writing nothing (tools/test_page_fp.js)
- a question the probe gave up on is said so and asked again on a press, and a test nobody finished offers the probe run again; a silence never ends a run (tools/test_page_fp.js)
- a screen check that was never asked, timed out or restarted does not move on to another board, and one that timed out or restarted offers to try again (tools/test_page_fp.js)

## note

Amends WEB-61: a controller the probe cannot drive no longer closes as an untestable verdict, and the failure card has no Skip. The display test of a picked board still continues on the owner's word when it cannot run (test_page_cannot.js); whether that is a required step is open. Unverified on glass.

WEB-74 says no timer ends the touch step: the person's wait stays untimed, and every machine wait inside it (a service call, a serial write) has its bound here. WEB-45 asks the same bound of the wait states; this entry holds the page-wide table of deadlines.
