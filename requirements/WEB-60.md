# WEB-60 — Focus moves to the first control of the new card

## need

A keyboard or screen-reader user must land on the new step, not stay on a control that no longer exists.

## accepts

- on every card change focus is on the new card's first control, the primary button when it has one (`tools/test_page_cards.js`)
- Tab order is header, body, actions, link; the card change is announced once by the live region
- after a reload the first card takes focus the same way

## note

Specified in `tools/PAGE-SPEC.md` §16. A card change focuses the primary slot's button, else the body's first visible control, and the live region names the card; a step that focuses its own primary afterwards (the consent card, §11) keeps it.
