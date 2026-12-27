# WEB-68 — The page's draw cards say in its own words what to look for, show it beside the question, and animate a blink at the rate the probe was told

## need

A sentence is a poor way to ask which picture is on a screen. The lamp, bars, red and green fill and stripes cards show
the person what to compare, in the page's own English and German words, and a blink moves at the rate the probe was told.

## accepts

- the questions lamp.lit, draw.bars, draw.corner and draw.stripes are worded from the page's strings in both languages, "I do not know" on each; the service's and probe's English is never shown
- a preview with an alternative text sits above the buttons: a steady lit swatch, a blinking swatch whose animation period is the command's blink= (data-rate in ms), the four bars red, green, blue, white in order (WEB-88 marks one), a black screen with a white square top left, a full-screen fill (WEB-78), the probe's colour ramps with their labels (WEB-106)
- under reduced motion the blink shows as a static white and black pair and a line of text; nothing moves
- every answer the probe offers is one button of a fixed grid, and the pins a lamp step drives sit behind Details
- host tests in tools/test_page_fp.js and tools/test_page_cards.js assert the preview elements, the rate attribute, the alternative text and both languages; a planted slip in the rate or the bar order turns them red

## note

Every swatch colour is what the probe writes; nothing on glass has been compared.
