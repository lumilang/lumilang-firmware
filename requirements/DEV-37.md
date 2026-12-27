# DEV-37 — A maintainer reads a recorded setup session as a plain-English story of what was measured, offered, asked and decided, with every reason shown or marked missing

## need

After a development setup session the question is why the page offered the boards it did and asked what it asked. The answer is in the exported trace rows, but reading them means decoding JSON by hand. A maintainer needs the session told step by step in plain words, with the matcher's and the chooser's reasons beside each step, and a step with no recorded reason said so, since sessions recorded before SRV-63 and SRV-64 carry none.

## accepts

- `python3 tools/whypick.py <export.jsonl>` prints, per step, what the probe measured, which boards were offered and the matcher's explain for them, what the owner was asked and answered, how the candidate order changed, and the final outcome
- a ranking, offer or choice without a recorded reason prints `no reason recorded` and the step is marked; an export from before SRV-63 and SRV-64 still reads
- MAC addresses, IP addresses, Wi-Fi names and passwords and tokens never reach the output, whatever the rows hold
- an unreadable file, a line that is not JSON, or an export with no rows exits non-zero with the cause on stderr, and prints no story
- `--selftest` runs the story over `tools/whypick_fixture.jsonl` (planted secrets, one new-style and one old-style step) and fails if a secret leaks or a reason is not shown; no network

## note

Host tier only: reads an export file, no cluster access. Reading a session by id through the maintainer route is not built.
