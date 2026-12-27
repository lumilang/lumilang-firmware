# WEB-81 — The probing card shows that the probe is working, and names the board test once

## need

During a probe run a person watching a silent page cannot tell a slow board from a stuck one, and a sentence shown twice reads as a fault.

## accepts

- during a probe step the bar advances with each answered probe command and the card shows no step counter (test_page_probing.js)
- a probe command that gets no answer is logged to the console, and the card says in one plain sentence that the board is slow to answer
- "Testing your board" shows once during a probe run, as the card heading; the status line under the card repeats no card heading
- every probe-step line on the card is a full sentence, in English and German

## note

Glass: nothing on a board yet; the slow-board sentence follows the page's 30 s wait per command.
