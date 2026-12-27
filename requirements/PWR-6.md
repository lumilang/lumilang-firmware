# PWR-6 — A woken panel builds a document against the state published with it, never against the state of the screen before

## need

A sleeping panel boots with an empty state and the broker replays the retained document and state of the screen. A LumiLang page whose key is absent shows with its sibling pages, and the build is then refused for the pool they would need together: the hero calendar asks for 93,561 B of the LVGL pool when its state is missing and 53 KB when it is there. A wake that builds the document before the state therefore keeps the previous screen on the glass. The state must be in the panel before the document, whatever order the replay has.

## accepts

- lumilang-remote subscribes `state`, `patch` and `theme` before `doc`, so a retained replay brings the state first (host test over lumilang-remote)
- the hero calendar example loads with its own state and is refused with `ESP_ERR_NO_MEM` with none or with the weather screen's, at 800x480 in the target's 96 KB pool (render_harness, host)
- three timer wakes in a row that fetch the hero calendar report `built`, not `refused` (glass only; unverified until read from a board's `up/lumilang/report`)
