# HW-9 — A bring-up session is recorded with the human in it

## need

The probe's transcript records what the probe emitted. That is half of a session, and the missing half decides whether a run can be reproduced: a person pressed reset, held BOOT, moved a cable, power-cycled the board, answered wrongly and corrected it, none of which the firmware observes.

The motivating case is a hole here now: a 7-inch board failed to come up and no recorded run of that failure exists, so nothing regresses against it and the next person starts from nothing, the situation we are permanently in with somebody else's hardware. Boards that did not work have the most valuable sessions and are the least likely to be kept. The mechanism exists and needs only the operator's side: recorded sessions are replayed and what the probe concluded asserted, so a pasted transcript becomes a regression test (as PLAB-7 does for network traffic).

## accepts

- a session records the operator's actions as well as the probe's output, in one transcript and in the order they happened
- an intervention the firmware cannot observe - a reset, a held strap, a moved cable, an answer given and then corrected - is recorded at the point it occurred
- a session that ended without identifying the board is recorded, and is the kind that must not be discarded
- the outcome is stated as a verdict a later reader can disagree with: what the board turned out to be, or what stopped the run
- a recorded session replays and asserts its own outcome, so a board's result is a regression test rather than a note
- which boards have been tried and what happened to each is readable as a table, without opening a transcript

## note

2026-10-14: The setup service's session trace (SRV-36, WEB-34) records each run.
