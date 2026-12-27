# WEB-67 — The flashing page's photo question takes photos from this computer or from a phone by QR code, shows what arrived as thumbnails with Remove, and counts a phone photo as soon as it arrives

## need

The board is often on a bench next to a computer with no camera. The photo question must let the person use a phone, see what arrived, and remove a wrong picture before the model reads it, without consenting a second time.

## accepts

- the `ask.photo` card offers Upload here (the file box) and Via phone; Via phone mints a fresh upload link and shows it as a QR code with a text alternative and as text, and mints a new one after each use (Add more) and 30 s before it expires
- while the card is open and the tab visible, `GET /v1/setups/{id}` is polled every 3 s; the poll stops when the card closes
- each photo shows as a thumbnail with alt text, fetched with the session key from `GET /v1/setups/{id}/photos/{sha256}`, and a Remove button that deletes it
- a phone photo counts toward Continue as soon as it is listed; the card has no confirm button and never calls the confirm route
- one primary action, Continue, with the photos that arrived, and Skip sends nothing; photos chosen on this computer go up with the consent box ticked as today
- every new string has an English and a German key (`tools/test_page_strings.js`)

## note

Host tests: `tools/test_page_ask.js` against a fake service that follows the routes of SRV-67; the real API, a phone and a browser are not exercised here. Decisions DEC-164, amended by DEC-166.
