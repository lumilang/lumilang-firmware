# PRO-4 — Frame processing must not starve input

## need

Work triggered by the server runs on the same task that samples touch.
An unbounded batch blocks input sampling and taps vanish — indistinguishable
from a broken button.

## accepts

- a tap during a state burst still registers
- no single service call processes more than a bounded number of frames

## note

`ui-client/` was deleted on 2026-09-04 and this entry's only marker — the
bounded drain in `ui_client_service()` — went with it. It is the same
absence as PRO-3 one step on: with no frames arriving there is no
server-driven batch on the LVGL task to bound, and nothing that could
starve touch sampling.

The property panel does hold in this area is UI-1's fourth `accepts` line
— a tap produces a visible change within 100 ms whatever the work behind
it takes — which is anchored in panel and is itself `gap`.
