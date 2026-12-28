# WEB-78 — The page words the four full-screen colour questions and the stripes in plain sentences, and tests a chosen board by the flags the four colours a person names point to

## need

The colour step must be answerable by someone who does not know what a colour order or an inverted panel is. The page shows each
full-screen colour and a list of colour names in English and German.

## accepts

- draw.blue, draw.red, draw.green and draw.white are worded from the page's strings in both languages, each as one full sentence with a full-screen swatch preview, and one shared set of eleven colour buttons including I do not know, each drawn in its colour with its name (WEB-88)
- draw.stripes offers the page's ok, garbled, dark, again and unknown; the service's and probe's English is never shown
- a chosen board's screen test draws stripes, blue, white, red, green and the corner square (red and green last, WEB-88), and the four named colours decide the flags to flip by the SRV-80 table
- a set the table cannot place (fewer than three agreements, or a dead channel) fails the test with a visible card and never goes on to the install
- the answers, drawn words, applied swap, score and outcome go back as a `colour` line
- no card has a timer; an e-paper board keeps its own test (HW-98)
- host tests in tools/test_page_draw.js and test_page_probefirst.js assert the previews, both languages and the derived flags; a planted swapped blue/red entry turns them red

## note

The maintainer decided this order. Nothing is seen on glass.
