# Docs — link, don't duplicate

How agent-facing docs in this repo get written, so a later agent can trust
what it finds instead of reading the same fact twice, once true and once
stale. `MEASURING.md` and `TESTING.md` are this doctrine applied to numbers
and to checks; this is the general case they're both instances of.

## Link, don't duplicate

A fact, a number or a procedure lives in exactly one document — its natural
owner — and everywhere else links to it plus at most one line saying what it
is. `RAM-MEASURING.md` does this right: it opens "This is `MEASURING.md`'s
doctrine (MEA-1) applied to..." and states only the RAM-specific method,
rather than re-deriving MEASURING.md's `boundary`/`negative_control`
argument again. A paragraph that could be "see X for Y" and instead restates
X is the mistake.

## Single source of truth per fact

Two docs stating the same fact is a defect to fix, not a style choice — pick
the owner, make the other one link to it.

## Stay current, not just small

A wrong doc is worse than a verbose one. When a fact changes, the document
that owns it is updated in the same PR as the change — not left for
whoever next notices it disagrees with the code. `tools/reqtrace.py check` catches one mechanical proxy for this — an
`@req` marker that no longer resolves — not staleness in what a resolving link says.

## Instructions state the rule, not the incident

`CLAUDE.md`, `developer.md`, a skill file: an agent reads these to know
what to do, not to research why. A citation inside instruction text — a PR
number, a report name, a measured figure — invites the reader to go chase
evidence instead of following the rule, for no operational gain. State the
rule plainly; the incident belongs in a decision (`tools/decisions.py new`), if anywhere.

## Write it lean, not just cleaned up later

Apply these while writing, not in a later cleanup pass
(`.claude/skills/doc-diet/SKILL.md` is for debt already piled up):

- **Enumerable content is a table or a list, not a paragraph.** A new
  `SKILL.md` section, a `CLAUDE.md` paragraph, a constraint list — if it's a
  key, a value or a constraint, write it as a table or list from the start;
  don't draft prose and compact it afterward.
- **A figure that will drift states the trend, not the exact number** —
  "roughly halves," "an order of magnitude" — unless a decision is sized
  against it (a RAM/byte budget, a node-count threshold), which stays exact.
- **Grep before restating.** Before writing a fact down, check whether it's
  already stated elsewhere in the tree; link to it instead of writing it a
  second time — "Link, don't duplicate" above, applied while writing rather
  than while auditing.
