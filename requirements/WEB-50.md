# WEB-50 — The remembered-board banner is a memory with its origin, shows once before detection and never installs without the probe test

## need

A person who comes back to the page expects it to know their board. A remembered name that came from a probe guess is not the same as one they picked, and an install straight from memory skips the test that confirms the settings (DEC-136). The page may remember, say where the memory came from, and start nothing by itself.

## accepts

- the page keeps the last board in this browser's storage with its origin (`picked` or `detected`) and the time; no request carries it
- on load, before any detection, one banner reads "Last time: {board}, picked by you" or "..., detected by the probe", with Use it and Forget; it shows once per visit, in English and German
- Use it starts the probe-first install (WEB-42); nothing is written before the probe test passed (a test with a recorded write log)
- Forget removes the entry; a board no longer in the list shows no banner

## note

Origin matters because the DEV labels were at least 40 % wrong when they were `picked` or `claimed` (reports/certainty/design.md section 1.3). Nothing exists yet.
