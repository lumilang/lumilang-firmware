# WEB-98 — A board the person picks keeps the setup session the page already holds, so a retry never opens another

## need

Asking for a chosen board's line is recorded in the person's session. A page that sends no session opens a new one on every press, so a retry starts over, each session holds only the pick, and what the person answered earlier is lost.

## accepts

- the page asks `POST /v1/boards/{id}/setup` with the identify session's id and key when it holds one, else with the session the first pick opened; the same board asked twice, or another board after it, opens no second session (test_page_probefirst.js)
- a pick with no session yet adopts the one the service answers with and sends it on the next ask
- a session the service refuses (401) is dropped and the line asked for once more without it, so the pick still proceeds
- after a pick, Install runs the probe's screen test with that board's line in the same session; the recorded stall, a retry opening a new session per ask (ten in 74 s, each holding only a pick), fails on main and passes here
