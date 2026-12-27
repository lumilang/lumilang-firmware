# MEA-15 — Code in LumiLang and the linked LVGL that does the same job twice is found from a table of every function

## need

The three fillers, the opacity rounding (display-fleet#4410), the parent climbs and walks (#4452) and the shared
square root (#4416) were each found by accident. copycheck (CI-10) sees only pasted text, and a second copy of a
job is usually written differently. Finding them on purpose needs a list of every function with the job it does,
its bytes in the image and how often the corpus runs it, from one commit, repeatable by the next agent at the
cost of what changed since the last run.

## accepts

- `tools/duplicate_finder/duplicate_finder.py` builds the table from one commit's source and the esp32c3-4mb image's DWARF: every LumiLang and linked LVGL function is a row, an inlined one with the bytes of its inline copies and their callers
- each row carries a job tag from the frozen vocabulary `tools/duplicate_finder/vocabulary.tsv`, host callgrind self Ir summed over the corpus with lvbase's flags and the number of documents that run it
- a later run carries a row's tags when its file, name and body hash are unchanged, so only changed functions are tagged again
- the candidate lists group by tag and tag family and pair by job text, LumiLang against LVGL, shared leaf callees and body shingles, and drop a pair where one function reaches the other within two calls
- the Haiku prompts are files beside the tool, `.claude/skills/duplicate-finder/SKILL.md` is the procedure, and a run's data stays outside the repository
- `tools/duplicate_finder/test_duplicate_finder.py` runs every step but the image build and callgrind on a fixture tree, and fails when the wrapper filter is removed
