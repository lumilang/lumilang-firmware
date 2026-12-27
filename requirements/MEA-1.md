# MEA-1 — A number a decision leans on carries the premise it was measured under

## need

A figure recorded as a bare number is quoted weeks later by someone who cannot
know what it counted, what it was taken on or what has moved since. The figure
does not decay; its premise does, silently. Four WAMR flash costs coexist in
the tree, a factor of 3.3 apart with nothing to choose between them;
base-image and free-RAM figures survived a merge that made them false; the 64
KB LVGL pool was quoted as a ceiling nobody had measured; and three
measurements passed while measuring nothing (a mangled compile flag, an option
overridden by an existing sdkconfig, a 72-byte stub link).

A figure is evidence only when it carries its premise, written so a later
reader can disagree: what it counted, its boundary, what invalidates it, how
the harness was shown able to fail. A record is committed when a decision
starts leaning on the number (MEASURING.md, tools/benchcheck.py).

## accepts

- a benchmark record states in one file why it was taken, what was measured, the boundary of what is included, the baseline, the environment, the commands, how the harness was shown able to fail, its error sources and confidence, what invalidates it and the decision it was committed for; a record missing any of them fails a check
- could-not-measure is a distinct outcome from a measured zero: a record with no figure and no reason for its absence fails, so a 72-byte stub cannot travel as a measurement
- which configuration claims were read back out of the artefact the build produced, rather than out of the flags that were passed, is stated per record
- a confidence is a verdict a later reader can disagree with - one of a stated vocabulary, with the reason for it - and not a mood
- every requirement id a record cites resolves in the register, so changing a figure surfaces every decision resting on it
- a requirement quoting a measured figure names the record it came from, and a figure in a costs block with no record behind it fails the check
- the checker has itself been shown able to fail, by controls that run in CI beside reqtrace check
- the template and the checker share one field list, so a field cannot be added to one without the other failing

## note

Built 2026-09-03; `benchcheck selftest` breaks the worked example eight ways
and catches all eight. Two lines were knowingly unmet then: a requirement
quoting a figure naming its record (every costs block would fail on landing, a
migration and not a check), and the selftest running in CI. Nothing was
retro-fitted; the WAMR figures stay unreconciled. Later cases: 2026-09-03
RAM-MEASURING.md, after three agents re-derived the same RAM techniques;
2026-09-11 figures taken under compose-time delivery say nothing about
WASM-hosted plugins (PLG-60); 2026-09-12 no wall-clock figure from any glass
session anchors UI-34's estimate, hence the last accepts line. Reopen when a
decision is found leaning on an unlabelled figure.
