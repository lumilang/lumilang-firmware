# WEB-44 — One state of the page drives every indicator, and each state has one primary action

## need

The page showed a busy bar and "Waiting for the probe..." while it waited for the person, and cards with two equal buttons, so the owner could not tell whether to act or to wait. Each indicator (progress line, bar, tab title, busy lock, buttons) was set by its own code path, so they disagreed. One state, read by every indicator, cannot disagree, and a state with one primary action tells the owner what to do.

## accepts

- the page holds exactly one of `working`, `waiting_for_owner`, `idle`, `done`, `failed`; progress line, bar, tab title, busy lock and button enablement are computed from it and nothing else (a test sets each state and reads all five)
- in `waiting_for_owner` no bar advances and no spinner or animation runs, and the tab title starts with "●"; in `working` the title has no "●" (a test)
- while the page waits for the service's next step the state is `working` with one page-written sentence in English and German, drawn only after 400 ms; `waiting_for_owner` shows none and no animation (test_page_calm.js)
- each state shows one primary button; every other action is a text link or sits in a closed disclosure (a test counts primary buttons per card kind, English and German)
- no code outside the state's setter writes the progress line, the bar or the busy lock (a source scan fails on the current page)
- `failed` names the cause and its primary action follows from it (WEB-47); `done` offers the next board or the list, never a repeat of the step just finished
- the working indicator has a reserved slot, appears after about 400 ms and is the only thing that differs between `working` and `idle` in the layout (WEB-59)

## note

Freeze reports: reports/flashing-page-flow/report.md section 0 (silent stop with a busy bar), reports/detect-failed/report.md section 3. Refines the progress lines of WEB-35, which stays as it is. Nothing exists yet.
