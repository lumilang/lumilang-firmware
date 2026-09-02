# What the Sonos remote looks like

<!-- @req PLG-20 -->

What a person sees, in words, so that a render can be read against it. This is
the record of what was **agreed** about this screen: changing a sentence here
is a change to the product and needs the user's approval, and changing the
screen without changing this file is the drift this file exists to make
visible.

Written against the bench geometry — 320x240, rectangular, 150 dpi,
`hearth-dark`, gesture navigation, which is what the manifest's `designed_for`
asks for. Sentences about proportion hold at every geometry; where a
millimetre matters, `lumilang/TOUCH.md` owns it and this file does not repeat it.

    python3 .claude/skills/plugin/compare.py sonos-remote --size 320x240 \
        --state '{"zone":"...","track":"...","artist":"...","note":"",
                  "art":"none","vol":23,"voltxt":"23","play":"","live":true}'

---

## The screen, in every state

**It looks like a remote control.** Text at the top saying what is on and
where, buttons at the bottom for pressing, and a volume slider between them.
Nothing scrolls, nothing is hidden behind a menu, and everything a person came
here to press is reachable without moving anything.

The screen is three bands, top to bottom, and their proportions are the point:

1. **What is playing**, a block of text lines in the top third, left-aligned,
   ragged right, each line clipped rather than wrapped so the band never grows.
2. **How loud**, a single row across the middle: a minus key, a horizontal bar
   whose filled part is warm orange, the number, and a plus key.
3. **The transport**, the bottom two fifths: three large keys — previous, play
   or pause, next — of equal width, edge to edge.

**The transport keys are the biggest things on the screen** and they are meant
to be. They are pressed without looking, from across a room, by somebody
holding something else; the text is read once. Their glyphs are the largest
text the panel draws here.

**The text band has a hierarchy and it is read top-down**: the room, then the
track, then the artist and album together on one quieter grey line, then a
status line quieter still. A person glancing at it should get *where* and
*what* in that order and should not have to work out which is which.

**Colour is used sparingly and always means something.** The interface is warm
white on warm off-black; grey is "secondary"; orange appears in exactly two
places — the filled part of the volume bar, and the status line when it has
something to say.

**Nothing moves.** No scrolling marquee on a long title, no progress bar
creeping, no animation. The poll is every two seconds and the screen changes
when the answer does.

## While it is looking for a speaker

The room line reads `Sonos`, because there is no room yet, and the track line
is an ellipsis. The status line says `starting`, then `looking for a Sonos,
round 1 of 3` and counts. The volume row and the transport keys are already
there, drawn and pressable — the remote does not assemble itself in front of
the person.

## When there is no speaker

The status line says so in a sentence that also says what to do about it —
`no Sonos in 3 rounds - tap to retry` — and the screen otherwise stays exactly
as it is. It does not become an error screen. Any press is a request to look
again, and the status line changes to `looking again` on the press, before the
network has answered.

## While something is playing

The room name, then the track, then `artist - album`. The transport's middle
key shows pause rather than play, because it shows what pressing it will do.
The volume number matches the bar. The status line is empty: a remote that is
working has nothing to say.

## When the speaker refuses, or stops answering

The last known values stay on the screen and the status line says what
happened, in words, with the speaker's own error number in it —
`position refused (UPnP 402)` — or, when it has gone quiet,
`unreachable 12 s - showing last known`. This is the case the whole screen is
designed around: **a remote that blanks itself on a fault tells the person in
front of it nothing**, and the age of a stale value is part of showing it
(PLG-16).

---

## Standing mismatches

Found the first time this expectation was compared against a render
(2026-09-02). Each is a decision about the product, so **nothing has been
changed** — neither the screen nor the sentence it contradicts.

**1. The room and the track are typographically identical.** Both render at 22
px in the `title` face, so "the text band has a hierarchy read top-down" is
half true: there are three levels of prominence where the description promises
four, and the top two lines carry equal weight. A person cannot tell at a
glance which line is the room and which is the song — they have to know. The
document does not ask for a difference either: `zone` and `track` are both
`"font": "lg"`. The decision owed is which of the two is secondary. (On a
now-playing screen it is usually the room.)

    prominence, tallest text first:
       34 px  font title    (transport glyphs)
       22 px  font title   Zöne 1, A Test Track
       16 px  font label   Test Artist - Test Album, 23
       15 px  font caption  none

**2. The album-art status is on the glass.** The line under the artist shows
the literal word `none` — or `too big`, or `progressive` — which is this
plugin's own diagnostic about what became of the album art. The panel has no
image node, so the art is *named and not drawn*; that is a real constraint and
the note was a reasonable way to see it while the code was being written. It is
developer text on a consumer screen. The decision owed is whether it goes, or
moves behind something, or stays until the panel can draw an image.

**3. The status line is blank and full-width when there is nothing to say.**
A 314x15 label holding no text sits between the artist and the volume row in
every healthy state. Nothing is visibly wrong — it is background — but it is
the shape a placeholder has, and `compare.py` reports it as one. Worth a
decision rather than a shrug, because an empty labelled box is exactly what
"three placeholder boxes where three icons belong" looks like to this tool.

---

## What this screen is checked against, and what is not checked

The two halves are different and the difference matters.

**The layout** is graded by `lumilang/uicheck.py` against the tree dump, and it
has already changed this document: `btn_vol_down` and `btn_prev` were two
pixels apart, which is where a mis-aim does the wrong thing rather than
nothing, and the 13 px that now separates the volume row from the transport
row came out of the transport keys' height to pay for it.

**The behaviour** is driven by the recording in
`plugin/host/fixtures/sonos-remote/` — the redacted captures of a real
SYMFONISK Bookshelf — through `test_sonos_remote.c`, which asserts what the
panel *concluded*: that the room shown is the room `GetZoneAttributes`
reported, that the track shown is the one inside two levels of escaping, that
the volume shown is the number the speaker gave, and that a recorded UPnP 402
reaches the status line as a sentence.

**What neither can see** is discovery. There is no recorded SSDP reply in this
tree or in the reference implementation — the capture script records SOAP and
the description, and the SSDP probe records only which zones answered — so
every test here *scripts* the hit rather than replaying one.
`plugin/host/fixtures/sonos-remote/recording.json` says so under
`not_recorded`, and says what to keep to change that.
