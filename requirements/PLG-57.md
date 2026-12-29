# PLG-57 — A capability is scoped to what a third-party plugin might need, not to the plugin set integrated today

## need

The maintainer decided on 2026-09-07 that requirements are not derived from the
current plugin set: users share their own plugins, we control nothing they do,
and they should reach their goals on a small esp32. This register committed
that failure once: PLG-39 sized a JSON read path against the two JSON plugins
here and concluded, correctly for those, that no streaming is needed, while
APIs return 10 to 200 KB lists and GraphQL has no ceiling. It read as a closed
question for every future plugin.

It recurs because it is structural (PLG-46). A capability makes one small
ESP32 enough for what a plugin needs, inside a boundary enforced regardless.
PLG-42's storage and PLG-12's budget stay real ceilings. A design note must
say which range it was evaluated against and what it does not cover, as MEA-1
asks of a figure.

## accepts

- a capability's `need` states what range of third-party input shape or
  size it was evaluated against, when that range bears on the design
  chosen, and distinguishes that range from what is currently integrated
- a conclusion reached by looking only at the currently integrated
  plugin set says so explicitly and names what it does not cover, rather
  than reading as a closed question for every plugin this architecture
  will ever host
- a capability that enforces a boundary against untrusted plugin content
  (WAMR's import surface, PluginFS's partition budget, `cap_https`'s
  buffer refusal) states that boundary in terms a plugin author can read
  before writing against it, not only in terms of the plugins that
  motivated it
- PLG-39 is the worked example: its note states the sizes its two
  integrated plugins produce, the wider range an arbitrary third-party
  API can produce, and that its "no true streaming" conclusion holds for
  the former and is not assumed to hold for the latter

## note

Written 2026-09-11 after PLG-39 needed exactly this amendment. This is
deliberately a `constraint` on how a design note is written, not a feature
with a build, the shape REG-1 and MEA-1 use to record process discipline as a
requirement with an `accepts` block rather than as CLAUDE.md prose, because
discipline that lives only in prose is something neither `reqtrace check` nor
a reviewer can point at. No code traces to it and none is expected (`status:
next`); its accepts are read at review time against a design note, as REG-1's
"which entries are lessons is a judgement" is.

2026-12-25: no image carries WAMR (DEC-437); a runtime-installed plugin is a MicroPython app (PLG-12).
