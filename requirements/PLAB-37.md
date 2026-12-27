# PLAB-37 — The pre-push gate answers a Python or LumiLang C change in about half a minute

## need

An agent waits on every push for the hook, 8.1 hours across one day
of agent work (2026-10-15 measurement), at 43-54 s a push. Most of
it is a few ratchets re-reading the whole tree on every run, the
register through a pure-Python YAML parser among them. A gate that
costs less is run more often, and a slow one is where agents learn to
stop before it.

## accepts

- in a warm tinylab the hook takes 35 s at p50 for a Python-only change and 40 s for a LumiLang C change, the figures in the pull request
- the declared set is the same, and every ratchet reports the same findings as before, shown by comparing both outputs on the tree
