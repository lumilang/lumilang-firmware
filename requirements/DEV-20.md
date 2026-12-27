# DEV-20 — A touch controller that reports a press for over a minute is logged

## need

A phantom press from the controller went unnoticed for 30 minutes because
nothing said so. The panel must log it once, where the fleet reads logs.

## accepts

- when the hardware touch read has reported a press continuously for 60 s, one warning line with the point and the duration reaches the log (and `up/log` on a board with the log sink)
- the warning appears once per press, and again only after the hardware has lifted and pressed again
- the line carries no secret
