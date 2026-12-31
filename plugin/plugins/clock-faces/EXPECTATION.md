# clock-faces — what a person sees

One clock with three designs, a tap or a sideways stroke apart. Each carries
its own colours, which follow the hour: bright at noon, warm at dawn and dusk,
dark and dim at night. The time is in 24 hours.

## Every design

The whole glass is one target: a tap, or a stroke from the right edge, shows
the next design, and a stroke from the left edge the one before. Three small
dots at the bottom, the shown one brighter, say there are more. The design
left up for five seconds is the one the panel comes back on after a restart.
There is no title bar and no button. A touch tints nothing: redrawing the whole
glass under a finger made a slow panel miss the swipe to Settings or home.

The weekday, day and month stand below the time, the month in short on a small
round glass. Glass over 900 px wide sets the day large.

## Design 1 — Landscape

A lake before two mountain ranges. The sun crosses the sky by day, the moon
and stars by night, and the sky, the slopes and the water take the light of
the hour. The figures stand behind the nearer range: when the minute turns the
old one sinks behind it and the new one rises. A small boat crosses the lake
once a minute; a cabin lights its window in the evening.

## Design 2 — Number drums

Four enamel drums with knurled brass edges behind windows, the numbers before
and after showing above and below. A drum rolls to the next number when its
minute turns. Weekday, day, month and seconds stand on small plates.

## Design 3 — Plaza

The time as four large stone figures on a paved square seen from above, their
shadows following the hour. A new figure rises out of the paving. A walker with
an umbrella goes round the figures once a minute; people and trees stand about.
On a chip without PSRAM there are only the figures, the walker and fewer paving
lines. Where memory is too short for a design, the landscape comes up instead.

## E-paper

One face of its own: black figures behind a drawn ridge, the date in white on
the black shore. No seconds and no animation, so the glass is redrawn once a
minute. A tap changes nothing and there are no dots.

## With no time

No figure or date is drawn: a clock standing at twelve is a time somebody could
believe. A sentence stands in the middle instead: "no answer from the time
server" when it asked and nothing came back, "no network yet" when it never
could ask. The scene is the one of midnight. Tapping still changes the design.

## Language

On a panel set to German the weekday, month and both sentences are German:
"Do 31. Dezember".

## What it must never do

- Show a time or a date when the panel has none.
- Tell the two kinds of no-time apart by anything but the words.
- Redraw when nothing on the glass moved.
- Keep a person from Settings or home: the strokes from the top and bottom
  edges work over every design.
