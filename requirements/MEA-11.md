# MEA-11 — A scenario file is measured on a board or the host, stored as benchmark records, and two runs are compared with their noise floor

## need

A one-frame figure is only useful if anyone can repeat the case and a later run can be held against it. The same
scenario list has to run on the board and on the host, leave records that carry their image, board, size and
tier, and a comparison has to say whether a difference is inside that case's own noise.

## accepts

- the command `python3 tools/framebench.py run SCENARIOS --board ID` asks the board ALIVE first, refuses a board another agent's STATE line claims, sends FRAME for each case and writes one record per case with the image sha, version, board, screen size and tier glass (`tools/test_framebench.py`)
- the command `python3 tools/framebench.py host SCENARIOS` runs the same cases on the host under callgrind and records Ir per phase beside the glass cycles, and the cycles per Ir of each case and phase
- the host is handed, and `--deploy` sends, the document with its `use`, ticks and needles written out, so both tiers draw one picture of a case (`tools/test_framebench.py`, `test_lumilang_deploy.py`)
- the command `python3 tools/framebench.py compare A.json B.json` prints per case before and after in the form of the repo's report rule (absolute, change, percent with its denominator, the case's noise floor) and calls a difference inside the noise floor inside the noise (`tools/test_framebench.py` shows both verdicts)
- the first scenario file names the three parking screens at their event frames (a drag step with d changing inside the keep-coming zone, and the entry into the slow-down zone) and six band documents at 1280x720

## note

The records follow MEASURING.md; the compare form is the project's rule for reporting numbers (quantity, set, tier, base to head, percent of what, limit).
