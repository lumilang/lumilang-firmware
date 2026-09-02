# What the calculator looks like

<!-- @req PLG-20 -->

What a person sees, in words, so that a render can be read against it. This is
the record of what was **agreed** about this screen: changing a sentence here
is a change to the product and needs the user's approval, and changing the
screen without changing this file is the drift this file exists to make
visible.

Written against the bench geometry — 320x240, rectangular, **167 dpi**
(`TOUCH.md` §13; the bench is a 2.4" panel and its density is a property of
the glass, not a default), `hearth-dark`, gesture navigation. Sentences about
*proportion* hold at every geometry; the ones that name a millimetre or a
pixel say so.

    python3 plugin/host/harness.py render calculator --size 320x240 --dpi 167 \
        --png /tmp/calc --dump /tmp/calc

**Say the density, every time.** `compare.py` and `harness.py os` cannot be
told one and render at the 150 dpi default, which is not the density of any
panel in `TOUCH.md` §13. A screen graded at 150 dpi is a screen graded on a
panel this project does not own, and that is exactly how a keypad that was
three across on the bench, six across on the 3.5" board and four across
nowhere passed every check for a day.

---

## The screen, in every state

A dark, warm off-black screen in **two parts and only two**: a single line of
value across the top, and a keypad filling everything below it. There is no
title, no application chrome and no back control drawn on the glass. At this
geometry a person can see the whole calculator without moving anything —
except at the bench's own density, where the last row is a drag away; the
paragraph on the vertical budget below says why.

**The keypad dominates**, taking the whole of the panel below the value line.
It is **four columns of four keys**, and that is what the document says, in
structure: the keypad is a column of four rows, each row holds four keys, and
each key takes a quarter of its row. The column count is therefore a fact
about the document and not about the panel — it is four on a 320x240 bench, on
a 480x320 board and on an 800x480 dashboard, and it does not move when the
glass changes. What a key *measures* is what is left over: its share of the
row and of the keypad's height, with 2 mm of background between neighbours
(`TOUCH.md` rule 3) and a floor of 7 mm on each side (rule 1) that it may not
be shrunk below. So a key is about 9.6 x 7 mm on the bench, 16 x 9 mm on the
3.5" board and 35 x 19 mm on the 7" one: bigger panel, bigger target, same
keypad. Each key is a rounded, slightly lifted slab a little lighter than the
screen behind it — dark on dark, distinguished by shape rather than by
contrast, so nothing on this screen glows.

**The keys read as a calculator at a glance**, from their arrangement rather
than from any label, and now at every geometry rather than at one. Three
columns of digits in the order a calculator uses and a telephone does not —
`7 8 9` on the top row, `0` at the bottom left — and a fourth column down the
right-hand edge that is the arithmetic: divide, multiply, minus, plus, top to
bottom. The bottom row is the only one that breaks the grid's logic: `0`, then
clear, then equals, then plus.

**That reading is now a property of the document, and that is the change.**
It used to be a property of the panel: sixteen keys of a stated width flowed
into as many columns as the width happened to allow, so the same document was
five across on a host render of the bench, three across once a booted bench
took 4 mm a side for its gesture strips, six across on the 3.5" board and one
across on either round panel — and the arithmetic column existed only where
the flow happened to put it. The order of the keys is unchanged — `7` is always first
and `+` is always last — but the columns they fall into are now stated rather
than emergent.

**Where four targets do not fit, the calculator does not fit.** Four keys at
the 7 mm floor with 2 mm between them need 34 mm of glass across. Both round
panels have less — the 1.28" round has 23 mm of glass and about 16 mm of
inscribed square — so on those the keys overflow the panel and are clipped,
and `uicheck` reports it: `TOUCH-16` for the clipping and `TOUCH-1` for every
target the clip takes below the floor. That is the intended answer and not a
regression. A keypad that quietly became one column a line was not a
calculator that worked on a round panel; it was a different keypad that
reported nothing. The manifest's `designed_for` now says `rect` for the same
reason: the panel may still run this document — scaled into the inscribed
square, at whatever target size that leaves (`TOUCH.md` rule 14) — but the
store and the home screen may say that it was not drawn for that glass.

**The vertical budget is the bench's problem, and it is arithmetic.** Four
rows at the 7 mm floor with 2 mm between them are 34 mm tall, and the value
line, the gap under it and the body's padding are about 6 mm more. The bench
is 240 px at 167 dpi — 36.5 mm — so the whole of it does not fit by about
22 px, and the bottom row (`0 C = +`) sits below the fold. The keypad scrolls,
so that row is one drag away rather than gone, and the scrollbar says so. On
the 3.5" board, the 7" board and anything larger the four rows fit with room
to spare and nothing scrolls.

**Colour carries the grouping, and nothing else does.** Digits are the plain
warm white the rest of the interface uses. The five operator keys — the four
arithmetic signs and equals — are a warm orange, so the right-hand column and
the equals key read as one family and as *not* digits. Clear is a brighter
yellow, the only key of its colour on the screen, because it is the only key
that throws work away.

**The value is the most prominent thing on the screen.** It is the one thing a
person is actually trying to read: everything else is a control they aim at
without looking. It sits alone above the keypad, in the largest text the panel
has, with clear air around it.

**Nothing moves.** No cursor, no blink, no animation, no transition on a key
press other than the key's own press state. Two photographs of the same
calculator state are the same photograph. The keypad can be dragged where it
does not fit, and that is the only thing on this screen a finger can move.

## Fresh, before anything is pressed

A single `0` on the value line. The screen is never blank, not for one frame:
a calculator that comes up with an empty line looks broken rather than ready.

## Entering a number

The digits appear on the value line as they are pressed, at most eight of them.
The ninth press changes nothing — the number stops growing rather than
scrolling, wrapping, or shrinking to fit. Eight digits is what the line holds
at this size and it is a limit a person meets, not an error they are told about.

## After a division by zero

The value line reads `cannot divide by 0` — a sentence, in words, not a code
and not a symbol. It stays until the next key press, and any key clears it: a
calculator that has to be told twice that you have moved on is annoying in a
way that is entirely avoidable.

## Back

There is nothing on this screen to press for back — the gesture belongs to the
system. What the calculator does with it is not visible here and belongs in the
test: it consumes the gesture while there is an entry to clear, and declines it
when there is not, so back never becomes a key an app can swallow (UI-3).

---

## Standing mismatches

Found the first time this expectation was compared against a render
(2026-09-02). Each is a decision about the product rather than a bug with an
obvious fix, so **nothing has been changed** — neither the screen nor the
sentence it contradicts. That is the rule: an expectation moves only with the
user's approval, and so a mismatch stays here, in writing, until somebody
decides.

**1. The value is not the most prominent thing on the screen.** It renders at
exactly the size of a key's digit — 26 px, the `title` face — so the answer is
typographically indistinguishable from the `7` you pressed to get it. The
document does ask for a difference: the readout's style is `xl` and a key's is
`lg`. Both names land on the same rung of the ladder in `lumilang.c`
(`{"lg", "title"}, {"xl", "title"}`), so on a compact panel there is no step
above `title` to give it. `compare.py`'s prominence ladder shows the whole
screen as one rung:

    prominence, tallest text first:
       26 px  font title   0, 7, 8, 9, /, 4

No check in this tree can see this. `lumilangcheck` validates a document that asks
for two sizes; `uicheck` grades touch targets and finds sixteen good ones;
`glyphcheck` proves every digit exists in the face. The screen is wrong and
every gate is green.

The decision owed is whether the compact ladder needs a rung above `title`, or
whether this document should say something other than a font size — a taller
row, more air, an alignment — to make the value read as the answer.

**2. An error looks exactly like a value.** `cannot divide by 0` renders in the
same white, at the same size, in the same place as `12345678`. The theme has a
`warn` colour, and this screen already uses it — on the clear key. The decision
owed is whether the readout takes it when the value is not a number.

**3. The value is left-aligned, so digits grow rightwards from the left edge.**
Every calculator a person has used right-aligns, so the units column stays put
and a number does not appear to slide. This may be deliberate; the document
places a spacer after the label rather than before it, which is a choice
somebody made. It is written down here so that it is a choice somebody made
*on purpose*.

**4. The bench cannot show all sixteen keys at the touch floor** (found
2026-09-02, with the columns fix). The arithmetic is in the vertical-budget
paragraph above: 240 px at 167 dpi is 36.5 mm, and a value line plus four rows
of 7 mm keys is about 40 mm. Nothing in the document causes this and no
rearrangement inside it can fix it — it is a panel 3.5 mm too short for what
this screen is. Today the bottom row is below the fold and reachable by a drag.
The decision owed is whether that is right, or whether the bench takes a
rule 17 exemption instead — a `note` on the key rows and a target under the
floor, so that all sixteen keys are visible on the smallest panel we own. Both
answers are defensible; the current one is the one that never puts a target
under 7 mm, and rule 17 is explicit that the exemption is for the case where
"the function would otherwise not fit".

---

## How a finding here becomes a gate

This comparison is advisory and always will be — an LLM reading a screen is not
deterministic, and a check that can fail a build on a bad day is a check people
route around. What makes it worth running is that a finding does not have to
stay advisory.

Mismatch 1 is ready to graduate. Stated against the tree dump, it is
deterministic and cheap: **the readout's rendered text height is greater than
any key label's.** That belongs in `lumilang/uicheck.py`, beside the touch rules,
where it becomes a gate over every plugin's screen rather than a sentence about
this one — because "the thing the screen is about is bigger than the controls"
is not a fact about calculators.

There is a second one now, and it is about this file's own subject. **The
column count of a keypad is checkable**: four rows of four is a shape a tree
dump states, and a document that says it in structure can be asserted against.
Nothing checks it today, which is why three different keypads passed. Until
the layout language can say `cols: 4` outright — the design call taken on
2026-09-02 — the structure here is the statement, and the cheapest gate is a
per-plugin one: the keypad's rows all hold the same number of targets, and
that number does not change with the geometry.
