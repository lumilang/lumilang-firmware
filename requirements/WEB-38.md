# WEB-38 — Every catalogue board has a public, indexed board page: what it is, its status and confirmations, how to install it, known issues and its sources, never a setup line or pin

## need

A board needs one evergreen address a search, a forum post or an expired support link can point at.

## accepts

- `boards/<id>/index.html` for every board the install page lists, and `boards/index.html`; `robots.txt` allows `/boards/` and still disallows the rest
- a page shows name, maker, chip, panel, touch, status (verified, experimental or not supported, with why), confirmation counts from `GET /v1/boards/{id}` in the browser, the install link, which opens the page on that board's card (`tools/test_page_session.js`), known issues, and each source with repository, commit and licence from the reference corpus
- no board page carries a setup line, a pin or a pin map; a test fails if one does
- the install page links each board to its page; `support/expired/` (noindex) says a support link expired and links the install page and the board list
- the site check requires a page per listed board
