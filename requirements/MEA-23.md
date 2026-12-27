# MEA-23 — Every forced measurement has a ledger entry with a row cap and a reader, and a run over its cap is refused

## need

Agents and CI waited on measurements no decision read: a heap-headroom check measured every phase at two sizes on 43
documents while its decision read two phases, and the pre-push gate, gate waits and corpus-sweep polling held agents for
hours a day. A rule, skill or CI step could ask for any amount of measuring, and nothing said what it cost or who read
it, so the cost only grew.

## accepts

- `benchmarks/forced-measurements.yml` lists every measurement a rule, gate, skill, brief or CI asks for before ready, merge or an owner decision: source, tier, when it runs, its row cap (documents, phases, sizes, chips, runs per head) and its reader
- `python3 tools/measurecheck.py check` fails on an entry over its tier's ceiling without a `deep` reason, a reader or source that names nothing, a lab flash figure, or a CI figure step over 60 s on the gate tier
- it also fails on a measuring command in a skill, agent or CI part that no entry lists, an expired hold, and an empty or unreadable ledger
- a measuring tool calls `measurecheck.guard` before it runs and refuses a run over its entry's cap; `--deep REASON` runs it and prints a `Deep:` line for the PR body
- `measurecheck.py selftest` plants each fault, among them an over-budget entry and an over-budget run, and fails when one passes; CI runs it before `check`

## note

The first tool to call `guard` is `benchset.py` (`profile --only`, `affected --limit`); the others follow by issue.
