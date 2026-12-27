# WEB-58 — The flashing page shows one full-screen card per step, and only a choice or a press moves to the next

## need

On one crowded page the owner loses focus and cannot see what to do. One card per step, covering most of the screen, keeps attention on the single question, and the order is the same on every run . A probe run never starts from an earlier run's pick or state.

## accepts

- the steps board selection, probe consent, probe running, each question, candidate and confirm, flash plan, flashing, Wi-Fi, screen and touch check, done or failed are each one card; a test lists the card shown at each step of a harness run
- a card shows one step, a Back link and nothing else scrolling in; only a choice or a press changes the card, and during a run the run's next step (a question, an offer, the probing card) replaces the card the press left
- on a run's card Back reads Stop: it ends the run, drives and sends nothing more, and returns to board selection
- a reload or new page session ends a probe run in progress and starts at the first card, never resuming a card or joining the run (DEC-152, DEC-158); only a flashing in progress (port handover) continues; a planted pick and an earlier run's state change no card of a new run
- board selection has no board count in the search, a compact firmware list and a large Detect my board button; "Use this board" acts at once while the firmware is fetched in the background (`tools/PAGE-SPEC.md` §16)
- the card change is instant under `prefers-reduced-motion`

## note

Specified in `tools/PAGE-SPEC.md` §16, DEC-157, DEC-158. Built: board selection, the board card, probe consent and safety, probe running, each question, the candidate offer and a chosen board's screen test are their own cards; `tools/test_page_cards.js` lists the card at each step of a harness run. Flash plan, flashing, Wi-Fi, screen check and done still draw in the board card. Stop returning to board selection is a default the owner may revise. The log inspector stays outside cards (WEB-56).
