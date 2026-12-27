# WEB-46 — The page follows a probe that is already running, after a flash, a reset or a reload, and flashes only when nothing answers

## need

A board that was flashed, reset or left running while the page reloaded keeps running the probe. A page that ignored it froze at "asking the board where it is" or wrote over a working probe, which needs download mode and a second confirmation. A board with native USB also re-enumerates on reset, so the port object the page holds is dead afterwards.

## accepts

- on load, after a flash and after a reset the page sends `hello` on the held or granted port; any answer, an `err` with a question open included, makes it the running probe: nothing is written (test_page_probing.js, "a board whose state says running loses it"; test_page_fp.js, `restartOnQuestion`)
- a probe whose `state` names an open question, found by a page that did not start that run, is reset and a new run begins at the first card; the earlier question is never shown and no join notice appears (DEC-158; test_page_restart.js; a board being written speaks no `state`)
- the page writes only when no `hello` is answered and the chip answers in download mode, after the confirmation of DEC-131
- when the port re-enumerates after a flash or reset, the page opens the new port object from the granted ports (same USB ids) and drops the old one; a test swaps the port object mid-run and the run goes on
- a restart clears the earlier run's state, holds and detected board, and opens a fresh session (test_page_fp.js, `restartAfterNo`, `restartAfterNotPassed`)
- a restart on the same board (chip, revision, flash, PSRAM) posts the earlier answers to the fresh session and sends the struck lines with its first candidate request; another board carries nothing (test_page_fp.js, `restartCarries`, `restartOtherBoard`)
- the port is asked for once per visit (WEB-35); a reused port never confirms a write
- once cards are built, a page that loads during a probe run ends that run and starts at the first card instead of following it (WEB-58, DEC-158; PENDING)

## note

DEC-136, DEC-145 and DEC-158 (a reload never joins a run in progress; it amends DEC-152); reports/detect-failed/report.md section 3 (stale hold flag, `hello` answered `err`). hypothesis: Chrome lists a native-USB device that re-enumerated under the same vendor and product again in getPorts as a new port object (WEB-35 note); seen on no board.
