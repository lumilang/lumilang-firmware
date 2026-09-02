# What the calculator looks like

<!-- @req PLG-20 -->

What a person sees, in words, so that a render can be read against it. This is
the record of what was **agreed** about this screen: changing a sentence here
is a change to the product and needs the user's approval, and changing the
screen without changing this file is the drift this file exists to make
visible.

Written against the bench geometry — 320x240, rectangular, 150 dpi,
`hearth-dark`, gesture navigation. Sentences about *proportion* hold at every
geometry; the two that name a pixel say so.

    python3 .claude/skills/plugin/compare.py calculator --size 320x240

---

## The screen, in every state

A dark, warm off-black screen in **two parts and only two**: a single line of
value across the top, and a keypad filling everything below it. There is no
title, no application chrome and no back control drawn on the glass. At this
geometry a person can see the whole calculator without moving anything.

**The keypad dominates.** It takes roughly four fifths of the height, and it is
one wrapping flow of sixteen keys rather than a grid. What the document states
is a key: a physical size in millimetres — 9 x 7 mm on a compact panel, 9.5 x
8 mm on a regular one, 18 x 11 mm on a wide one — with 2 mm of background
between neighbours, which is the separation `TOUCH.md` rule 3 asks for. How
many go on a line is the container's answer and is written down nowhere: at
320x240 it is four rows of four, on a 480x320 or an 800x480 it is six, six and
four, and on the 1.28" round panel it is two a line. Each key is a rounded,
slightly lifted slab a little lighter than the screen behind it — dark on dark,
distinguished by shape rather than by contrast, so nothing on this screen
glows.

**At the bench geometry the keys read as a calculator at a glance**, from their
arrangement rather than from any label. Three columns of digits in the order a
calculator uses and a telephone does not — `7 8 9` on the top row, `0` at the
bottom left — and a fourth column down the right-hand edge that is the
arithmetic: divide, multiply, minus, plus, top to bottom. The bottom row is the
only one that breaks the grid's logic: `0`, then clear, then equals, then plus.

**That reading is a property of the panel and not of the document**, and saying
so is the point of the flow. The order of the keys never changes — `7` is
always first and `+` is always last — so wherever the columns survive they mean
what they meant here, and where the glass is a different shape they are simply
not there to be read.

**On a round panel the keypad is the inscribed square.** The body takes 70% of
the diameter and is centred, because the corners of a round display are not
there to put a key in (`TOUCH.md` rule 13). On the 1.43" round that still holds
all sixteen keys, four to a line. On the 1.28" round — 23 mm of usable glass,
three 7 mm targets across at most — it does not, so the keypad scrolls: the
keys below the fold are one drag away rather than gone, and the scrollbar says
so. That is the one geometry where the sentence above about seeing the whole
calculator at once is false, and it is false because the panel is smaller than
sixteen touchable keys, not because the layout chose it.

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
