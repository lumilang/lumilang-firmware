# FMT-23 — How well a model writes LumiLang from two sentences and the guide alone is measured by a repeatable one-shot benchmark

## need

A language, guide or checker change is judged by whether a model now writes LumiLang better or worse from what a user
actually says. Anecdotes from single sessions cannot show that. A fixed set of scenarios taken from lumilang/examples, each
with a two-sentence description, a board and state keys, is put to one model once per scenario with the pinned
one-call guide as its only help. What the first shot does wrong is counted the same way every time, and a later run is
compared with a committed baseline. The benchmark does not gate CI: a live run costs money and needs credentials.

## accepts

- `benchmarks/oneshot/scenarios.json` holds 5 to 10 scenarios (an id, a level, a board, two-sentence description, state keys with values, a reference or a witness, and small criteria) counting reserved slots, versioned by `set_version`; a change bumps the version and invalidates the baseline
- `benchmarks/oneshot/oneshot_run.py live` makes one tool-less call per scenario and sample, with no retry or repair, the guide as the cached system prefix pinned by id and sha256 (`guide/guide.lock.json`), the model and settings recorded, and no credential printed or written
- `benchmarks/oneshot/oneshot_score.py` scores each first shot with no network: JSON form, lumilangcheck errors and warnings by rule, a render on the board, touch and geometry findings, the criteria, node-kind and state-key distance and pixel similarity to the reference, size; the result file is stamped with guide id, model, date, set and scorer versions
- `benchmarks/oneshot/oneshot_compare.py` prints per-scenario deltas against a baseline and exits 1 when the clean-first-shot rate falls or verify errors per reply rise, and 3 when set, scorer, render setting, provider or model differ (`--across-providers` lifts the last two); a changed guide is compared and named with both ids in the header and the verdict line
- `benchmarks/oneshot/test_oneshot.py` holds known-bad replies to their verdicts and one mutant per scorer rule must be caught; `test_oneshot_pipeline.py` does the same through the real lumilangcheck and renderer
- `benchmarks/oneshot/oneshot_run.py cli` makes the same calls through headless `claude -p` on the CLI's own login, with no tools, no settings, memory or CLAUDE.md, no credential read or written by this tree, and stops after the first call when its input tokens exceed the guide's by more than 1500
- `benchmarks/oneshot/oneshot_run.py run --provider openai|deepseek` makes the same tool-less calls one at a time, the documentation as the system message and the instruction and scenario as the user message; its key is read from a file into the Authorization header only, and neither it nor a reasoning text is ever stored
- a provider run stamps its provider, the model id the API returned, the price basis (USD per million tokens and its date) and each call's usage with reasoning tokens apart, estimates its cost before any call, and stops before a call that could cross `--max-usd` (default USD 1)
- no prompt of the benchmark asks a model to explain or narrate; the reply is the document only
- a reserved slot is an id and the reason it waits, listed and never run
- the model gets the guide with pinned pages (`guide/pages.lock.json`, by sha256) after a `---` line; a scenario may name a `witness` meeting every criterion, a `reference` drawn with its own `reference_state` gets no state-key distance, and a `reference_pending` one none at all
- `responds` renders again with one key flipped and passes when at least 0.2% of the pixels change; `drawn_text` passes when its texts are on the screen, hidden widgets left out
- `bound_types` asks that a key is read by a node of the named types, `drawn_reads` by a node that is not a control

## note

One model, the first shot only, two-sentence prompts: it measures the guide and the checker together, not a user's
whole session. The committed baseline carries its own limits in `benchmarks/oneshot/README.md`.
