# WEB-92 — The flashing page embeds only the board names and makers it shows, and no fingerprint sample or board attribute

## need

The page carried the matcher's whole library (the fingerprint samples with their evidence texts and every reference
board's shape, technology, size and resolution) to every visitor, although since WEB-34 the service matches and the page
only names a board and suggests a maker and model. What is not shown is not shipped.

## accepts

- the library the page embeds has `format`, `v`, `version`, `sha256`, no `boards` samples, and a `catalogue` of `id`, `vendor`, `name` and `sku` for the entries that have at least one of them
- naming a board by its id and the contribution's maker and model suggestions give the same answers as with the whole library (page harness test)
- the page tests and the identify replay pass unchanged; the embedded library is under 40 % of its former bytes (test of the built page)
- a mutant that embeds a sample or an attribute fails the test

## note

Host tier only. Offline use: the board list already comes from the service (HW-1), so the page offers no more offline than before.
