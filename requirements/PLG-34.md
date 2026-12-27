# PLG-34 — A plugin says what it can reach and what is wrong with it, and neither is a matter of opinion

## need

A plugin that breaks a rule is either refused or quietly shipped; the middle
is `gap`, which plugins lacked. Two questions before installing are on
different axes. **Can it reach my network?** Derived, never declared: a tag
computed from `requires` moves with the code, while a hand-written flag could
be wrong in the reassuring direction and be believed. Reach is a class
(`none`, `fixed`, `lan`, `any`) judged once per capability in `plugc.py`'s
REACH table.

**Is something wrong with it?** Declared in `plugin.json`'s `defects`: rule,
what is wrong, why tolerated, issue, date, re-check. `blocks` means it does
not work and the default set skips it; `degrades`, it works and is knowingly
wrong. Against a dumping ground: an undeclared violation and a stale
declaration both fail, every entry carries an issue, the total is printed
every run, and a defect goes in a manifest only when nothing re-evaluates it.

## accepts

- whether a plugin can reach the network is derived from its declared capabilities, and writing it in a manifest is refused
- every capability is classified for reach, and one that is not fails the boundary check rather than defaulting to harmless
- a plugin with a declared defect still builds, renders and tests; the check reports it
- an undeclared violation fails the boundary check, naming what broke
- a declaration for a rule the plugin no longer breaks fails
- every entry names a rule, an argument, an issue and a date, enforced by plugin/plugin.schema.json
- the count of declared defects is printed on every run
- the store shows both tags to a person, and a set shows the worst of what it contains, naming the plugin responsible

## note

`gap`: the last accepts line is knowingly unmet. `plugc.py` derives the tags
and `plugc trust` prints them, but `mkstore.py` does not carry them into the
catalogue or page and `plugin_manager.c` shows a set's name, not its tags;
both are in display-fleet#73 and unstarted. A requirement about honest flags
should not lie about its own state.
