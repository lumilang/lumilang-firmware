# clock-faces — what a person sees

Rendered at 320 x 240, 167 dpi, `hearth-dark`, `gesture` navigation, which is
what the manifest's `designed_for` claims and the only geometry any of these
faces has been looked at on.

**Status: written from the approved design record, awaiting the user's
approval as a description of the screen.** `research/neon-watchface.md` is the
design work and the owner approved it; the sentences below are this plugin's
restatement of it, and under the `plugin` skill's step 3 they are not signed
off until he has read them here. Nothing was changed about how any face looks
in writing them.

---

## Every face, always

A dark field, filling the glass, with a single round dial centred on it and
nothing else — no title bar, no date, no chrome. The dial dominates
completely: it is most of the height of the panel and a person standing three
metres away sees a ring before they see anything inside it.

The time sits inside the ring, small — deliberately subordinate to it. It is
read at a glance rather than announced; the ring is the face and the digits
are what you look at once the ring has told you it is a clock.

There are no buttons anywhere and nothing that looks like one. The whole glass
is one target: a tap moves to the next face, and there is no other way to
reach one and nothing drawn to say so. That is a knowing trade — a face
carrying a "next" affordance would be a face with a button on it — and the
consequence is that a person who has never been told cycles the faces by
accident before they cycle them on purpose.

The four faces are one clock, not four apps. Cycling changes what the ring
looks like; it never changes what the panel is for, where the time is, or how
it is read.

## Face 1 — Halo

One ring, thick, and every part of it is the same warm colour: bright for the
seconds that have passed, warm and dim for the seconds still to come. It is a
lit tube, not a gauge — no grey anywhere, no gap at the bottom, no dot at the
leading end. A full circle beginning at twelve.

This is the face a board comes back on after a power cycle.

## Face 2 — Orbit

Three rings, concentric, at three weights, and each is telling you a different
thing: the outermost and heaviest is how far through the day it is, the middle
one how far through the hour, the innermost — a hairline, near white — how far
through the minute. Only the hairline visibly moves.

It shows more than any other face and it is the one you learn rather than
read. The digits at the centre are still what answers "what time is it".

## Face 3 — Neon sweep

Three rings again, but they are not three measurements — they are one. A wide
dim halo, a brighter middle, a thin near-white core, all filled to the same
point, so what a person sees is a single glowing stroke that fills as the
minute goes round rather than three rings that happen to agree.

Against Halo the difference is that the tube visibly *fills* rather than
merely being lit.

## Face 4 — Classical

The only face with no digits on it at all, and the only one you read the way
you read a wall clock. Four dim markers at twelve, three, six and nine — that
is the whole dial — and two pale dots travelling round it: a large one on an
inner circle for the hour, a small one further out for the minute. Nothing
else. The dial is deliberately quiet so the two dots are what the eye lands
on.

The hour dot creeps rather than jumping: at half past it sits between two
markers, where an hour hand would.

There are no hands and there will not be. An arc's stroke lies *at* a radius,
so a narrow one is a tick at the rim and not a spoke from the centre, and the
one thing in LumiLang that can be put at an arbitrary angle is an arc's knob —
which is a dot. That was chosen over changing the renderer.

It is also the cheapest face here by a wide margin, because it is the only one
with no seconds on it: it is redrawn when the minute turns, not sixty times a
minute.

---

## No time: two pictures, and they are not the same picture

Both are reached whatever face is showing, and each face expresses them in its
own dial. On Classical the two dots go entirely rather than falling back to
twelve — a dial reading 12:00 is a time somebody could believe, and it would
be indistinguishable from the same face working at noon.

**Asked, and nothing came back.** Every ring goes dark and neutral — the warm
colour is gone completely, and the dial reads as switched off rather than as
showing zero. Where the digits were, a short sentence: *no answer from the
time server*. A person who cannot see the code learns from this that the panel
tried, and that the thing to go and look at is the network.

**Nobody ever asked.** The same dead ring, and a different sentence: *no
network yet*. The distinction is the whole point of the screen — this one is
an image composed without a clock, and no amount of looking at the router
fixes it.

The two failing states are two pictures because the two sentences differ, not
because the layout does. What must never be true is that they draw the same
thing, and what must never be true is that either draws nothing: a blank dial
is the failure nobody files, because the person in front of it decides the
display is broken and stops.

The digits are never replaced by the sentence in the same label. `numeral` and
`display` are digits-only faces of about twenty glyphs, so a sentence rendered
in one comes out as boxes; the sentence is a second label in a text face, and
exactly one of the two is ever visible.

## What a wrong build would look like

- A dial that is warm while the sentence is showing — a failure state that
  looks lit is the one thing the no-time picture must never be.
- The seconds ring stuck: a still picture rather than a clock ticking.
- Digits truncated to `10...`, which is what happens when the numerals are
  drawn at a size the centre of the ring cannot hold.
- The five strokes of Neon sweep reading as separate rings rather than fusing
  into one tube. If that is what the glass shows, the fix is fewer and wider
  strokes, not more of them.
- A tap that turns the launcher's page instead of the face, or a swipe that
  changes the face instead of the page.
