# WEB-54 — After detection the owner can name the true board and report one the service does not know

## need

A detection session ends labelled by what the service guessed, and the guess was often wrong. The person at the desk knows the board's name. Without a way to say it, the sessions that taught the most stay unlabelled, and the unknown board has no route from the card to a person who can add it.

## accepts

- after a kept, reverted or declined detection the page offers "My board is a different one" with the full list; the pick is posted as `claimed_board` and recorded as claimed, never as proven
- the not-recognised card offers choose, describe and report, and posts what the person typed through the session
- a tie asks which board is the person's (WEB-51) and posts the answer as claimed
- nothing is posted when sharing is off (WEB-30)

## note

reports/probe-requirements/list.md G16 and G20. The contract field is SRV-38's; the page behaviour is open.
