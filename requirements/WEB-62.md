# WEB-62 — The lamp cards say the screen backlight pins blink, and the lamp question offers blinks, dark, lit but steady and show me again

## need

The lamp step now blinks the pins it drives, so the person who agrees to it is told that, and the person who watches is asked what a blink looks like.
Every word is the page's own, in both languages; the service's English is never shown.

## accepts

- the consent card of a lamp step with `blink=` says the screen backlight pins blink for a few seconds, in English and German, on the card before any pin is driven; consent is asked once per candidate (DEC-134, DEC-140), so the group steps after it show no second card
- the question `lamp.lit` keeps its id and shows a button per option the step offers, in the page's strings, `lit` "It blinks", `dark` "It is dark", `steady` "It is lit but steady", `again` "Show me again", then "I don't know", which every question carries; a step without `blink=` (a probe older than HW-108) shows the earlier lit and dark wording
- the question says what the step drives, the frame blinking between white and black, or the pins blinking, and held low on the second pass
- an answer is sent to the probe as `@seq <value>` with the option's own value; "Show me again" is the probe's request, not an answer
- host tests in `tools/test_page_fp.js` cover the cards and strings in both languages, the four values reaching the probe, one consent for a lamp search of several steps; planted mutants of the blink wording, the option list and the consent turn them red
