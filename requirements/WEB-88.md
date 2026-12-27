# WEB-88 — The colour question of the draw step asks one simple thing at a time, with the colour the screen should show, in colours people with red-green colour blindness can tell apart, and never by colour alone

## need

One question named four colours in a row, and a board whose bars were lilac, white, yellow and orange-red matched none of seven
tiles, so the answer carried nothing. The person is asked one thing at a time, told which colour should show, and answers on
tiles that are that colour and carry its name.

## accepts

- the bars card asks in turn: do coloured vertical stripes show (yes, nothing, something else); then the colour of the third bar, which should be blue; then of the right bar, which should be white; the preview marks the bar asked about
- the answers reach the probe as before: blue and white rgbw, red and white bgrw, yellow and black inverted, cyan and black inverted_bgr; a pair that fits none and something else garbled; nothing dark; cannot tell unknown
- every colour answer is a button in that colour with its name as text, ordered blue, yellow, white, black, cyan, magenta, grey, red, green, another colour, cannot tell; the full-screen fills run blue, white, red, green after the stripes
- `tools/colourblind.js` simulates protanopia, deuteranopia and tritanopia; a test asserts blue, yellow, white and black stay at least 20 CIE76 delta E apart in all three, that the pairs which do not are red with green and the like, listed after those, and that no tile lacks its name
- a planted tile colour, order or missing label turns the test red (`tools/test_page_colours.js`); both languages (`tools/test_page_strings.js`)

## note

The answers feed the colour.swapped, colour.inverted and image.garbled observations of HW-92 unchanged, so the service needs no change to read them. Fills are the better test where the service orders them (SRV-80): one decision per screen and a per-channel reading; the bars card keeps the service's current order. Nothing is seen on glass.
