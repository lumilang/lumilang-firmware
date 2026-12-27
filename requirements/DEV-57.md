# DEV-57 — One tool sends a board its control verbs over the broker and says plainly when an answer is lost

## need

A board answers many control verbs on `dn/ctrl` and `up/ctrl` (touch, scroll, tree, health, power, plugin verbs), but only the flasher
speaks the channel, and only for PLUGLIST. Whoever wants to press a button on a board writes a one-off script, and a script that does
not tag its commands attributes a late answer to the next command. One command-line tool sends one or more verbs in order, waits for each
answer, prints it readably, and exits non-zero when the board refused or when an answer did not arrive whole.

## accepts

- `tools/panelctl.py <board id> <verb...>` sends each control line tagged, in order, and reads the reply bracket `@@BEGIN`..`@@DONE` of that tag only; a reply of another tag is ignored (test_panelctl.py)
- it exits 0 only when every step ended with its `@@DONE` and none carried `@@ERR`; an `@@ERR` or a missing `@@DONE` stops the run at that step, exits non-zero and names the step (test_panelctl.py)
- a reply line the broker loses is not success: a TREE whose `@@TREE_BEGIN` has no `@@TREE_END`, or whose bracket never closes, fails the step (test_panelctl.py)
- `press X Y [ms]` is DOWN, a hold of `ms` (default 80), then UP; `wake` sends WAKE; `tree` prints the dump as an indented outline; `--json` prints one JSON document of every step and its lines (test_panelctl.py)
- it dials with otaflash's connection class and its credentials from the environment, and prints no credential (test_panelctl.py)
- a verb the tool has no word for is sent as typed, so a new board verb needs no change here to be sent, only to be printed specially

## note

2026-11-27. Status `next`: proved against a fake broker on the host; no board has answered it yet. The tag bracket is LAB-13's, built in `ctrl_channel.c`. `perf` (P4 counters, then the S3 side) is the next verb and is not here.
