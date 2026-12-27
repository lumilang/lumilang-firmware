# WEB-82 — Every state of the install page shows one step, one callout, at most two buttons, and no action the state cannot perform

## need

An error laid over stale content read as a contradiction: a board that did not answer beside Install and Send,
a wait with no question, "does not say who it is" beside "the settings go to the board" (a tester's screenshot
of the Tab5 page). One step on screen, one decision in it .

## accepts

- the side card shows only the blocks of its current step (`data-view`); a block of an earlier or later step is hidden, a finished step is at most one summary line
- at most one callout (error, warning or notice) shows at a time, error over warning over notice; a failure with its own button is the whole card, one without falls back to its step's home, a notice folds the step's own notes
- at most two buttons per step, one primary and one secondary; more actions sit behind one closed More (WEB-108); a choice's inputs are not counted; a destructive action is never the primary and never in the primary's row
- when the panel shows the screen proof, its answer is on the page at once (the fold opens): one field and one button, a second button only for "I scanned it", the rest behind More
- a panel that answers while a probe run still offers an install ends that run: one card says what the panel holds, with nothing beside it (tools/test_page_wifi.js)
- no action is offered that the state cannot perform (Send without a port, Install without Web Serial); a waiting state names what it awaits and has one way out
- the ROM-loader connect (30 s) and its baud and flash-size steps (15 s) count down and offer Stop, which releases the port; a timeout says what to try for that step: BOOT held while replugging, another cable or port, closing other programs; the flash stage keeps a collapsed Details log with Copy log and no board address or secret (`tools/test_page_double.js`)
- a wait the page ends by itself shows what is left of its bound and the countdown ends with it, a question none (`tools/test_page_probing.js`, `tools/test_page_steps.js`; harness)
- `tools/test_page_steps.js` drives every state of the matrix on the page harness and fails naming R1 (other step visible), R2 (callouts), R3 (buttons) or R4 (impossible action, waiting without a question, no next action); a mutant that hides nothing is caught; `tools/page-steps-baseline.json` holds the states allowed to break a rule and only shrinks

## note

Specified in `tools/PAGE-SPEC.md` §17. Exception, DEC-145: the board card keeps Install and Update as two rows of equal weight, Install
saying beside it that it replaces everything on the board. Open, 2026-12-27, waits for a decision: on a board without LumiLang software offer only Install, highlighted, with the erase warning; that would narrow DEC-145 (WEB-108). Proved on the page harness; the render check is `tools/test_page_cards.js --browser`.

hypothesis (seen on no board): a ROM-loader connect that never answers is a board not in download mode, a native USB serial/JTAG chip (P4, Tab5) that re-enumerates under the page's open port instead of a UART bridge, or a port another program holds.

The looking-for-the-probe wait of the flash page has no exit of its own yet: a Stop there must end detection without flashing the board, and is not built.
